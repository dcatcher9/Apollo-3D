// Named-pipe server that carries SDS5 messages between Sunshine 3D and the device registry,
// with the queue of pending controller feedback.
using System.IO.Pipes;
using System.Threading.Channels;

namespace Sunshine.Ds5Sidecar;

// One pending snapshot per controller and effect. Keep insertion order so that a
// continuously changing motor cannot starve a second device or a final reset.
internal sealed class FeedbackQueue
{
    private readonly LinkedList<Protocol.Message> _pending = new();
    private readonly Dictionary<(byte, Protocol.MessageType), LinkedListNode<Protocol.Message>> _index = new();

    internal void Update(Protocol.Message message)
    {
        lock (_pending)
        {
            var key = (message.Payload[0], message.Type);
            if (_index.TryGetValue(key, out var node))
            {
                // Each report carries both effects but only flags the changed sides.
                if (message.Type == Protocol.MessageType.AdaptiveTriggers)
                    message.Payload[2] |= node.Value.Payload[2];
                node.Value = message;
            }
            else
                _index.Add(key, _pending.AddLast(message));
        }
    }

    internal void Forget(byte device)
    {
        lock (_pending)
        {
            var node = _pending.First;
            while (node != null)
            {
                var next = node.Next;
                if (node.Value.Payload[0] == device)
                {
                    _index.Remove((device, node.Value.Type));
                    _pending.Remove(node);
                }
                node = next;
            }
        }
    }

    internal bool TryRead(out Protocol.Message message)
    {
        lock (_pending)
        {
            if (_pending.First is not { } node)
            {
                message = default;
                return false;
            }
            message = node.Value;
            _pending.RemoveFirst();
            _index.Remove((message.Payload[0], message.Type));
            return true;
        }
    }
}

internal sealed class VirtualDeviceHostServer : IAsyncDisposable
{
    private readonly string _pipeName;
    private readonly bool _skipOwnerVerificationForTests;
    private readonly DeviceRegistry _devices;
    private readonly Channel<Protocol.Message> _controlOutgoing;
    private readonly Channel<Protocol.Message> _realtimeOutgoing;
    private readonly FeedbackQueue _feedback = new();
    private readonly Channel<bool> _outgoingSignal = Channel.CreateBounded<bool>(1);
    private NamedPipeServerStream? _pipe;
    private CancellationTokenSource? _sessionCancellation;

    internal VirtualDeviceHostServer(string pipeName, bool skipOwnerVerificationForTests = false)
    {
        _pipeName = pipeName;
        _skipOwnerVerificationForTests = skipOwnerVerificationForTests;
        _controlOutgoing = Channel.CreateUnbounded<Protocol.Message>(new UnboundedChannelOptions
        {
            SingleReader = true,
            SingleWriter = false,
        });
        _realtimeOutgoing = Channel.CreateBounded<Protocol.Message>(new BoundedChannelOptions(32)
        {
            SingleReader = true,
            SingleWriter = false,
            FullMode = BoundedChannelFullMode.DropOldest,
        });
        _devices = new DeviceRegistry(Emit);
    }

    internal async Task RunAsync(CancellationToken stoppingToken)
    {
        while (!stoppingToken.IsCancellationRequested)
        {
            await using var pipe = new NamedPipeServerStream(
                _pipeName,
                PipeDirection.InOut,
                1,
                PipeTransmissionMode.Byte,
                PipeOptions.Asynchronous | PipeOptions.WriteThrough |
                PipeOptions.CurrentUserOnly | PipeOptions.FirstPipeInstance,
                64 * 1024,
                64 * 1024);
            _pipe = pipe;
            await pipe.WaitForConnectionAsync(stoppingToken);
            if (!_skipOwnerVerificationForTests && !OwnerVerification.ClientIsElevated(pipe))
            {
                // Core does not retry a failed launch within a session, so a
                // rejected client must not burn the sidecar: drop the connection
                // and keep waiting for the real owner.
                Console.Error.WriteLine("Rejected a non-elevated DualSense sidecar pipe client");
                _pipe = null;
                continue;
            }
            using var linked = CancellationTokenSource.CreateLinkedTokenSource(stoppingToken);
            _sessionCancellation = linked;
            var writer = WatchWriterAsync(pipe, linked);
            try
            {
                await ReadLoopAsync(pipe, linked.Token);
            }
            catch (OperationCanceledException) when (linked.IsCancellationRequested)
            {
                // Writer failure or host shutdown canceled a pending read.
            }
            catch (EndOfStreamException)
            {
                // The owning Sunshine process disconnected. The sidecar exits after
                // destroying every device instead of becoming an orphan service.
            }
            catch (IOException) when (!pipe.IsConnected)
            {
                // Windows may surface a broken owner pipe as ERROR_BROKEN_PIPE or
                // ERROR_NO_DATA instead of a zero-byte read. Treat both as EOF.
            }
            finally
            {
                try
                {
                    linked.Cancel();
                    _controlOutgoing.Writer.TryComplete();
                    _realtimeOutgoing.Writer.TryComplete();
                    try
                    {
                        await writer;
                    }
                    catch (OperationCanceledException)
                    {
                        // Expected when the owner or host cancellation stops the writer.
                    }
                    catch (IOException error)
                    {
                        Console.Error.WriteLine($"DualSense sidecar pipe writer stopped: {error.Message}");
                        // A pending WriteAsync/FlushAsync reports a broken owner pipe as
                        // IOException on Windows. Cleanup must still destroy every device.
                    }
                }
                finally
                {
                    _devices.ReleaseAllDevices();
                    _pipe = null;
                    _sessionCancellation = null;
                }
            }

            // The owner session ended; exit instead of serving a second owner.
            return;
        }
    }

    private async Task ReadLoopAsync(Stream pipe, CancellationToken cancellationToken)
    {
        var helloSeen = false;
        var headerBytes = new byte[Protocol.HeaderSize];
        while (!cancellationToken.IsCancellationRequested)
        {
            await ReadExactlyAsync(pipe, headerBytes, cancellationToken);
            var header = Protocol.DecodeHeader(headerBytes);
            var payload = new byte[header.PayloadLength];
            if (payload.Length != 0)
                await ReadExactlyAsync(pipe, payload, cancellationToken);

            if (!helloSeen && header.Type != Protocol.MessageType.Hello)
                throw new InvalidDataException("hello must be the first sidecar message");

            try
            {
                switch (header.Type)
                {
                    case Protocol.MessageType.Hello:
                        if (helloSeen || payload.Length != 4)
                            throw new InvalidDataException("Invalid hello payload");
                        helloSeen = true;
                        Emit(new Protocol.Message(
                            Protocol.MessageType.HelloReply,
                            header.RequestId,
                            Protocol.UInt32((uint)_devices.Capabilities)));
                        break;
                    case Protocol.MessageType.Attach:
                        _devices.Attach(header.RequestId, payload);
                        break;
                    case Protocol.MessageType.Detach:
                        _devices.Detach(header.RequestId, payload);
                        break;
                    case Protocol.MessageType.InputState:
                        _devices.GetController(payload).SubmitInput(payload);
                        break;
                    case Protocol.MessageType.Touch:
                        _devices.GetController(payload).SubmitTouch(payload);
                        break;
                    case Protocol.MessageType.Motion:
                        _devices.GetController(payload).SubmitMotion(payload);
                        break;
                    case Protocol.MessageType.Battery:
                        _devices.GetController(payload).SubmitBattery(payload);
                        break;
                    case Protocol.MessageType.Shutdown:
                        _sessionCancellation?.Cancel();
                        return;
                    default:
                        throw new InvalidDataException($"Unsupported sidecar message {header.Type}");
                }
            }
            catch (Exception ex) when (ex is not OperationCanceledException)
            {
                Emit(new Protocol.Message(
                    Protocol.MessageType.Error,
                    header.RequestId,
                    Protocol.ErrorPayload(-1, ex.Message)));
            }
        }
    }

    private void Emit(Protocol.Message message)
    {
        if (message.Type is Protocol.MessageType.Rumble or Protocol.MessageType.Led or Protocol.MessageType.AdaptiveTriggers)
            _feedback.Update(message);
        else if (message.Type == Protocol.MessageType.HapticsPcm)
            _realtimeOutgoing.Writer.TryWrite(message);
        else
        {
            if (message.Type == Protocol.MessageType.DetachReply)
                _feedback.Forget(message.Payload[0]);
            _controlOutgoing.Writer.TryWrite(message);
        }
        // A single pending signal is enough to drain every queue.
        _outgoingSignal.Writer.TryWrite(true);
    }

    private async Task WatchWriterAsync(Stream pipe, CancellationTokenSource session)
    {
        try
        {
            await WriteLoopAsync(pipe, session.Token);
        }
        finally
        {
            session.Cancel();
        }
    }

    private async Task WriteLoopAsync(Stream pipe, CancellationToken cancellationToken)
    {
        while (!cancellationToken.IsCancellationRequested)
        {
            await _outgoingSignal.Reader.ReadAsync(cancellationToken);
            while (!cancellationToken.IsCancellationRequested)
            {
                Protocol.Message message;
                if (_controlOutgoing.Reader.TryRead(out message))
                {
                    // Reliable request replies always take priority over feedback.
                }
                else if (_feedback.TryRead(out message) || _realtimeOutgoing.Reader.TryRead(out message))
                {
                    // High-rate audio/feedback is bounded and may be superseded.
                }
                else
                {
                    break;
                }

                var frame = Protocol.Encode(message);
                await pipe.WriteAsync(frame, cancellationToken);
                await pipe.FlushAsync(cancellationToken);
                if (message.Type == Protocol.MessageType.AudioPolicyViolation)
                {
                    // Flush the reason before ending the owner session. Core
                    // consumes it and relaunches this controller in HID-only
                    // mode, so input survives while suspect PCM is disabled.
                    _sessionCancellation?.Cancel();
                    return;
                }
            }
        }
    }

    private static async Task ReadExactlyAsync(Stream stream, Memory<byte> destination, CancellationToken cancellationToken)
    {
        var read = 0;
        while (read < destination.Length)
        {
            var count = await stream.ReadAsync(destination[read..], cancellationToken);
            if (count == 0)
                throw new EndOfStreamException();
            read += count;
        }
    }

    public ValueTask DisposeAsync()
    {
        _sessionCancellation?.Cancel();
        _devices.Dispose();
        _outgoingSignal.Writer.TryComplete();
        _pipe?.Dispose();
        return ValueTask.CompletedTask;
    }
}
