"""Shared checkpoint loading for mask evaluation. Training state stays off the GPU."""


def scoring_state(checkpoint):
    import torch
    # A resumable checkpoint can also contain optimizer moments and RNG tensors.
    # Only the model is moved to the scoring device by the selected loader.
    state = torch.load(checkpoint, map_location='cpu', weights_only=True)
    if not isinstance(state, dict) or not isinstance(state.get('model'), dict):
        raise ValueError(f'{checkpoint}: expected a model state dictionary')
    return {key: state[key] for key in ('model', 'kind', 'args') if key in state}


def named_nets(arguments, device):
    """Validate the whole comparison before loading any weights. Yield in argument order."""
    import model2
    from model import cap_gpu

    paths = {}
    for arg in arguments:
        name, _, path = arg.partition('=')
        name = name.strip()
        if not name or not path.strip():
            raise SystemExit(f'expected name=checkpoint, got {arg!r}')
        if name in paths:
            raise SystemExit(f'duplicate checkpoint name: {name}')
        paths[name] = path
    if not paths:
        raise SystemExit('provide at least one name=checkpoint')
    if device.type == 'cuda':
        cap_gpu(device)
    for name, path in paths.items():
        # simple.py run installs its compatibility loader here before running a scorer.
        yield name, model2.load(scoring_state(path), device)
