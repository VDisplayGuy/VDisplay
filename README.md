# VDisplay

A free, minimal IddCx virtual display driver for streaming games to Parsec/Moonlight with zero added latency.

Existing solutions like [Virtual Display Driver (VDD)](https://github.com/itsmikethetech/Virtual-Display-Driver) are bloated, and Parsec's built-in virtual display requires a paid Teams subscription. VDisplay is **completely free**, works out of the box with sane defaults, and stays out of your way.

## Features

- **Zero-copy swapchain** — acquires and releases frames immediately, no intermediate buffers
- **Hardware cursor support** — offloads cursor rendering to the GPU, no CPU compositing overhead
- **MMCSS priority boost** — display thread runs at elevated priority via `AvSetMmThreadCharacteristics`
- **Lean codepath** — single .cpp + single .h, no allocations in the hot path, no leaks, no bloat
- **Dynamic EDID cloning** — reads the primary monitor's EDID from registry (works in Session 0) and generates a matching EDID with randomized serial
- **Custom EDID support** — provide your own EDID file when adding a display, or let it clone the primary monitor automatically
- **GPU selection** — auto-selects best GPU (most VRAM), per-monitor override via API/UI, D3D device cache per adapter
- **Multi-monitor support** — up to 4 virtual displays, add/remove at runtime
- **Embedded web control panel** — local-network-only HTTP server on port 51450 with REST API, RFC1918/loopback filtering only
- **UMDF 2.0 user-mode driver** — no kernel-mode code, no BSOD risk
- **Completely free** — MIT licensed, no subscriptions, no telemetry, no strings attached

## VDisplay vs VDD

### Codebase

| Metric | VDisplay | VDD | Ratio |
|--------|----------|-----|-------|
| Source files | **2** | 5 | 2.5x fewer |
| C/C++ lines | **1,476** | ~3,454 | 2.3x smaller |
| Config files | **0** (web UI) | 3 (XML + TXT + EDID profiles) | — |
| Scripts | **2** | 14 PowerShell scripts | 7x fewer |
| Companion apps | **None** | Virtual Audio Driver (separate driver tree) | — |
| Build system | **1 batch file** | .sln + .vcxproj + build.bat | — |

### Hot Path (Frame Processing Loop)

| Aspect | VDisplay | VDD |
|--------|----------|-----|
| Loop body | **33 lines** | 118 lines (3.6x larger) |
| Allocations per frame | **0** | `ComPtr` ctor/dtor + `stringstream` ops |
| COM wrappers in loop | **None** — raw `Release()` | `ComPtr<IDXGIResource>` every iteration |
| API version branch per frame | **None** | `IDD_IS_FUNCTION_AVAILABLE` every iteration |
| E_PENDING timeout | **17ms** (1 frame at 60 Hz) | 100ms (6 frames wasted) |
| DXGI retry max backoff | **16ms** | 100ms |
| Terminate check during retry | **Yes** — checks between each retry | No — `Sleep()` blocks, can stall 500ms |
| Terminate check per iteration | **Yes** — top of every loop | Only in E_PENDING branch |
| MMCSS priority class | **DisplayPostProcessing** (higher) | Distribution (lower) |
| Logging in hot path | **None** | `stringstream` formatting |
| D3D device cache | **Yes** — per-LUID with stale detection | Yes — per-LUID with shared_ptr |

### Architecture

| Feature | VDisplay | VDD |
|---------|----------|-----|
| Runtime add/remove displays | **Yes** — clean per-slot teardown | No — restarts entire adapter |
| Configuration | **REST API + Web UI** | Named pipes + XML + registry |
| IPC mechanism | **HTTP on localhost** (any language, any tool) | Named pipe (Windows-only) |
| GPU selection | **Auto best GPU + per-monitor API** | Per-monitor selection |
| EDID handling | **Clone primary + custom via API** | XML profiles + custom files |
| HDR | Not yet | Yes (ST.2086, DCI-P3, Rec.2020) |

## Requirements

- Windows 10/11 (x64)
- Visual Studio 2019+ with C++ Desktop workload
- Windows SDK 10.0.26100.0+
- WDK NuGet package: `nuget install Microsoft.Windows.WDK.x64`

## Build

```
build.bat
```

The build script auto-detects Visual Studio, Windows SDK, and WDK NuGet paths. Override the WDK location with `set WDK=path\to\extracted\c`.

## Install

Run as Administrator in PowerShell:

```powershell
.\install.ps1
```

This will:
1. Create a self-signed code signing certificate (if needed)
2. Sign the driver DLL and catalog
3. Install the driver via devcon or pnputil

## Uninstall

```powershell
.\uninstall.ps1
```

## Web Control Panel

Once installed, open `http://localhost:51450` in your browser. The control panel lets you:

- Add/remove virtual displays (up to 4)
- Upload a custom EDID file when adding a display
- Download the active EDID from any display
- Select which GPU each display uses (auto-selects best GPU by default)

The web server only accepts connections from local/private network addresses (127.x, 10.x, 172.16-31.x, 192.168.x). Default settings (single display cloning your primary monitor) should work for most streaming setups without touching the control panel.

To change resolution or refresh rate, use **Windows Display Settings** or your streaming software (Parsec/Moonlight). The driver exposes all standard modes (720p through 4K, 48-240 Hz) and lets Windows pick.

### API Endpoints

#### `GET /api/displays`

List all virtual displays.

**Response:**

```json
[
  { "id": 0, "w": 1920, "h": 1080, "hz": 60, "modeCount": 64, "active": true, "gpu": "000000000000c842" }
]
```

- `id` — display slot (0-3)
- `w`, `h` — native resolution from the EDID's preferred timing
- `hz` — native refresh rate from the EDID's preferred timing
- `modeCount` — number of pre-exposed display modes
- `active` — whether the display is currently connected
- `gpu` — hex-encoded LUID of the GPU rendering this display

---

#### `POST /api/displays`

Add a new virtual display. If no body is provided, the display clones the primary monitor's EDID. If the system is headless (no physical monitor), a built-in fallback EDID with modern resolutions/Hz is used.

**Request body (optional):**

```json
{ "edid": "<base64-encoded EDID>" }
```

The EDID must be a valid 128-byte block starting with the standard header (`00 FF FF FF FF FF FF 00`). If validation fails, the primary monitor's EDID is used instead.

**Response:**

```json
{ "ok": true }
```

**Errors:**

```json
{ "error": "max 4 displays" }
```

**Example -- add with default EDID:**

```bash
curl -X POST http://localhost:51450/api/displays
```

**Example -- add with custom EDID file:**

```bash
curl -X POST http://localhost:51450/api/displays \
  -H "Content-Type: application/json" \
  -d "{\"edid\":\"$(base64 -w0 custom.edid)\"}"
```

---

#### `DELETE /api/displays/:id`

Remove a virtual display by slot ID.

**Response:**

```json
{ "ok": true }
```

**Errors:**

```json
{ "error": "invalid id" }
{ "error": "not active" }
```

**Example:**

```bash
curl -X DELETE http://localhost:51450/api/displays/1
```

---

#### `GET /api/displays/:id/edid`

Download the EDID of an active display as base64.

**Response:**

```json
{ "edid": "AP///////wAF4yKz...", "size": 128 }
```

- `edid` — base64-encoded 128-byte EDID block
- `size` — EDID size in bytes

**Errors:**

```json
{ "error": "invalid id" }
{ "error": "not active" }
{ "error": "no edid" }
```

**Example:**

```bash
curl -s http://localhost:51450/api/displays/0/edid | jq -r .edid | base64 -d > display0.edid
```

---

#### `GET /api/gpus`

List available GPUs (excludes software adapters).

**Response:**

```json
[
  { "name": "AMD Radeon RX 9070 XT", "vram": 17095983104, "luid": "000000000000c842" }
]
```

- `name` — GPU adapter description
- `vram` — dedicated video memory in bytes
- `luid` — hex-encoded adapter LUID (use with `PUT /api/displays/:id/gpu`)

---

#### `PUT /api/displays/:id/gpu`

Set the preferred GPU for a display. The driver auto-selects the most powerful GPU by default. Set `luid` to `"0000000000000000"` to reset to auto.

The preference takes effect on the next swapchain assignment (mode change or remove + re-add).

**Request body:**

```json
{ "luid": "000000000000c842" }
```

**Response:**

```json
{ "ok": true }
```

**Example:**

```bash
curl -X PUT http://localhost:51450/api/displays/0/gpu \
  -H "Content-Type: application/json" \
  -d '{"luid":"000000000000c842"}'
```

## Project Structure

```
VDisplay/
  Driver.cpp      -- IddCx driver + multi-monitor management
  WebServer.h     -- Embedded HTTP server + control panel UI
  VDisplay.inf    -- Driver INF file
  build.bat       -- Portable build script (auto-detects toolchain)
  install.ps1     -- Portable install script (auto-detects signtool/devcon)
  uninstall.ps1   -- Portable uninstall script
  LICENSE         -- MIT License
```

## License

[MIT](LICENSE)
