# Web API

Sunshine 3D's Web UI uses an HTTPS JSON API. It is an administration interface for the Windows
host, not a public remote-control protocol. Keep it on the host or a trusted local network.

Requests from this PC or a network allowed by `origin_web_ui_allowed` use the local trust boundary
and do not require a sign-in. If WAN Web UI access is explicitly enabled, authenticate with
`POST /api/login` and retain the returned `auth` cookie. State-changing requests must also carry an
`Origin` header whose HTTPS host and port match the request. A reverse proxy must preserve `Host`.

The API is consumed by the bundled Web UI and may evolve with it. Integrations should tolerate new
response fields and should never write configuration files behind Sunshine 3D's back.

## Pairing and authentication

| Method | Route | Purpose |
|---|---|---|
| `POST` | `/api/login` | Authenticate WAN Web UI access |
| `POST` | `/api/pin` | Complete primary four-digit PIN pairing |
| `POST` | `/api/otp` | Create the secondary QR/one-time pairing payload |
| `POST` | `/api/password` | Change Web UI credentials |

## Applications and host control

| Method | Route | Purpose |
|---|---|---|
| `GET`, `POST` | `/api/apps` | List or save applications |
| `POST` | `/api/apps/close` | Close the active application |
| `POST` | `/api/apps/delete` | Delete an application entry |
| `POST` | `/api/apps/reorder` | Reorder applications |
| `POST` | `/api/covers/upload` | Upload or fetch an application cover |
| `GET` | `/api/logs` | Read the current host log |
| `GET` | `/api/runtime-status` | Read encoder readiness, the depth model state and the latest fatal message |
| `POST` | `/api/restart` | Restart Sunshine 3D |
| `POST` | `/api/quit` | Stop Sunshine 3D |

## Devices and presentation

| Method | Route | Purpose |
|---|---|---|
| `GET` | `/api/clients/list` | List paired and active clients |
| `POST` | `/api/clients/update` | Change a client's permissions |
| `POST` | `/api/clients/disconnect` | Disconnect the active client |
| `POST` | `/api/clients/unpair` | Remove one paired client |
| `POST` | `/api/clients/unpair-all` | Remove every paired client |
| `GET`, `POST` | `/api/ar-glasses` | Inspect or select the Windows local-AR display |
| `GET`, `POST` | `/api/local-monitor` | Read the local display state, or start, stop, switch the 3D source, or adjust local 3D. When `position_control` is true, POST `{"action":"position","strength":2.00,"zero_adjustment":0.00}` to set both axes together. The single-axis actions remain available |
| `GET` | `/api/game3d/setup` | Read the Game 3D setup offer for the current game |
| `POST` | `/api/game3d/setup/decision` | Record the install or never choice for an offered game |

Changing an active client's input permissions takes effect at the input dispatch boundary. Losing
keyboard, mouse, controller, touch, or pen permission discards queued input for that category and
releases its held state before later input can run. Categories that retain permission keep their
held state. Controller revocation sends neutral state while retaining the announced device for a
later grant; session teardown frees it. Removing both view and launch permissions disconnects the
stream and releases every category.

## Configuration

| Method | Route | Purpose |
|---|---|---|
| `GET`, `POST` | `/api/config` | Read or save host configuration |
| `GET` | `/api/configLocale` | Read locale metadata |
| `GET` | `/api/version` | Read the host version the navigation bar shows |
| `GET`, `POST` | `/api/host3d/subtitle-apps` | List the applications Host 3D may protect subtitles in, or turn protection on or off for one |

The field-level contract is documented in [Configuration](configuration.md).

## Offline Host 3D conversion

| Method | Route | Purpose |
|---|---|---|
| `POST` | `/api/offline-sbs/browse` | Browse the host PC's local fixed/removable files under the bound interactive user |
| `GET` | `/api/offline-sbs/capabilities` | Report whether the native worker and codecs are available |
| `GET`, `POST` | `/api/offline-sbs/jobs` | List jobs or create a conversion |
| `GET` | `/api/offline-sbs/jobs/{id}` | Read one job |
| `POST` | `/api/offline-sbs/jobs/{id}/cancel` | Cancel one job |
| `DELETE` | `/api/offline-sbs/jobs/{id}` | Clear one finished job; its converted video is kept |

The job schema, path restrictions, media behavior, and GPU lease are owned by
[Offline Host 3D conversion](whole-clip-sbs-pipeline.md). Do not infer them from this route index.
Conversion creation accepts an absolute local `input_path` and a safe `.mkv` or `.mp4`
`output_name` basename. The manager derives the destination from the canonical input directory;
clients cannot select an unrelated output directory, and existing files are never overwritten.
The browse route is loopback-only and uses an origin-checked JSON `POST`. Its optional `path` field
opens a directory (or the parent of an existing file); an empty path lists local drives.
`type=file|directory|any` filters selectable entries, while directories remain present for
navigation. One browse runs at a time and stops adding entries when its two-second enumeration
deadline is observed; an individual operating-system filesystem call can return later. Each
request allows at most 256 path components, 4,096 inspected entries, and a 512 KiB serialized
response. A bounded result reports `truncated` when more entries exist. A success response contains
`status`, `path`, `parent`, `entries`, and `truncated`; each entry contains its UTF-8 `name`,
absolute `path`, `type`, and whether it is `selectable` for the requested filter.

This restriction follows the existing appliance trust model: Sunshine 3D trusts machine-local
processes and accounts as host-control callers. Loopback is not per-Windows-user authentication.
Do not expose the no-credential local Web UI on a Windows host where local accounts are mutually
untrusted.

## Examples

Each example shows the method, the path and, for a `POST`, a JSON request body. Responses are JSON
and carry a boolean `status`, except `GET /api/apps`, which returns the application library.

### GET /api/apps

Get the list of available applications.

```http
GET /api/apps
```

### POST /api/apps

Save an application. To save a new application the UUID must be empty. To update an existing
application, provide its current UUID.

```http
POST /api/apps
Content-Type: application/json

{"name": "Hello, World!", "uuid": "aaaa-bbbb"}
```

The body accepts these fields:

```json
{
  "name": "Application Name",
  "output": "Log Output Path",
  "cmd": "Command to run the application",
  "exclude-global-prep-cmd": false,
  "elevated": false,
  "auto-detach": true,
  "wait-all": true,
  "exit-timeout": 5,
  "prep-cmd": [
    {
      "do": "Command to prepare",
      "undo": "Command to undo preparation",
      "elevated": false
    }
  ],
  "detached": [
    "Detached command"
  ],
  "image-path": "Full path to the application image. Must be a png file.",
  "uuid": "aaaa-bbbb"
}
```

### GET /api/clients/list

Get the list of paired clients.

```http
GET /api/clients/list
```

### POST /api/config

Save the configuration settings.

```http
POST /api/config
Content-Type: application/json

{"key": "value"}
```

> [!IMPORTANT]
> It is recommended to save only the settings that differ from the default behavior.

### POST /api/pin

Complete PIN pairing with the PIN the client shows and a friendly client name.

```http
POST /api/pin
Content-Type: application/json

{"pin": "1234", "name": "My PC"}
```
