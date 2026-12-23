# scrcpy-agent (AI-Native Fork of scrcpy v5.2)

[![Base](https://img.shields.io/badge/scrcpy-v5.2-blue)](https://github.com/Genymobile/scrcpy)
[![License](https://img.shields.io/badge/license-Apache%202.0-green)](LICENSE)
[![Protocol](https://img.shields.io/badge/IPC-NDJSON%20%2B%20Binary%20TCP-purple)](#agent-api-reference)
[![MCP](https://img.shields.io/badge/MCP-Zero--Dep%20Server-orange)](agent_mcp/README.md)

**A low-latency IPC transport, warm `UiAutomation` engine, and MCP bridge built directly into `scrcpy` v5.2 for Android AI agents.**

> **No helper APK. No root. No `AccessibilityService` to get killed by battery optimization.**  
> Reuses `scrcpy`'s existing `app_process` server, H.264/H.265 stream, and `InputManager` socket — with all additions isolated under `app/src/agent/`, `server/src/main/java/com/genymobile/scrcpy/agent/`, and `agent_mcp/` for easy upstream rebasing.

---

## Benchmarks (Real Samsung Galaxy S23, Android 17 / API 37, USB)

| Operation (`1080×2340`, Awake) | `adb` baseline | `scrcpy-agent` | Speedup / Savings |
|---|---:|---:|---:|
| **Screenshot** | `1,236.9 ms` (`2,244 KB` PNG) | **`7.94 ms`** (`26.6 KB` MJPEG q=80) | **156× faster, 84× smaller** |
| **Virtual Display (`720×1280`)** | — | **`7.1 KB`** MJPEG | **323× smaller vs PNG** |
| **UI tree (cold connect)** | `2,210.0 ms` (`10.1 KB` XML) | **`37.66 ms`** (`1.4 KB` compact JSON) | **59× faster** |
| **UI tree (warm)** | `2,210.0 ms` | **`2.55 ms`** (`1.0 ms` on device) | **866× faster** |
| **Full observe (frame + UI)** | `3,446.9 ms` | **`10.42 ms`** (MCP incl. disk save: `14.24 ms`) | **331× faster** |
| **Input ACK round-trip** | `95.5 ms` (`input keyevent 0`) | **`1.16 ms`** (MCP: `2.89 ms`) | **82× faster** |
| **Save last 30s H.264 clip** | separate `scrcpy --record` + `ffmpeg` | **`0.59 ms`** from RAM ring buffer | **Instant** |

In a real 89-operation interactive session on **Sigma Zero** (launch → splash skip → play chess moves `1. e4 d6 2. d4 e6` → request Hint → save Opponent Twin → switch theme & language across EN/RU/KK → restore):
- **30 full observations** took **`1.65 s` total** (`3.75 MB` JPEG) vs **`~103.4 s`** (`65.7 MB` PNG) over stock `adb` (**63× faster**).
- **27 taps** (including 40 ms hold + Android ACK) had a median of **`46.88 ms`** (~6.9 ms transport overhead).

---

## Architecture

```mermaid
flowchart LR
    subgraph Android["Android Device (app_process, no APK)"]
        SC["scrcpy-server v5.2+<br/>SurfaceEncoder / NewDisplayCapture"]
        CTRL["Controller<br/>INJECT_EVENTS + ACTION_ACK + REPLACE_TEXT"]
        UIA["AgentUiAutomation<br/>(lazy warm UiAutomation, node/depth cap)"]
    end

    subgraph Host["Host: scrcpy.exe (C / SDL3 / FFmpeg)"]
        DEC["Video Decoder (HW/SW)"]
        STORE["app/src/agent/<br/>frame_store + 64×64 diff + 30s clip buffer"]
        GUARD["agent_policy<br/>token + allow/deny/confirm + rate limit"]
        API["TCP 127.0.0.1<br/>NDJSON + Binary Frame Payload"]
        HUD["SDL3 Ghost Cursor<br/>+ Instant Human Takeover"]
    end

    subgraph Clients["AI Consumers"]
        MCP["agent_mcp/mcp_server.py<br/>(zero-dep stdio MCP)"]
        ART["ARTEMIS ScrcpyDriver<br/>(ARTEMIS_DRIVER=scrcpy)"]
        SDK["agent_mcp/scrcpy_agent_client.py<br/>(Python SDK)"]
    end

    SC -->|H.264/H.265| DEC
    SC -->|AVPackets| STORE
    DEC --> STORE
    DEC --> HUD
    UIA -->|DeviceMessage+| API
    API -->|ControlMessage+| CTRL
    STORE --> GUARD --> API
    API <--> MCP
    API <--> ART
    API <--> SDK
```

---

## Features Added

* **Localhost IPC Bridge (`app/src/agent/agent_api.{h,c}`):** NDJSON command/event channel + raw binary frame payload on `127.0.0.1:<port>` with per-session bearer token authentication (auto-generated if omitted and printed as `AGENT_API_READY port=<port> token=<token>`).
* **Zero-New-Deps Frame Store & Diff (`agent_frame_store.{h,c}`, `agent_frame_diff.{h,c}`):** Thread-safe last `AVFrame` (with `av_hwframe_transfer_data()` for `d3d11va`), fast MJPEG export via already-linked `libavcodec`, `raw_nv12`/`raw_y`, `64×64` luma diff, `roi_bbox`, `wait_change`, and `wait_stable`.
* **Lazy Warm `UiAutomation` (`server/.../agent/AgentUiAutomation.java`):** Only connects on the first `ui.dump` so it never conflicts with external `UIAutomator2`. Enforces `max_nodes`/`max_depth` caps for heavy WebViews, emits `sparse_tree` for games/Canvas, supports `ACTION_SET_TEXT` replacement, and listens for foreground activity changes.
* **Safety & Guardrails (`agent_policy.{h,c}`):** `--agent-policy=<policy.toml>` supports `allow_packages`, `deny_packages`, `confirm_packages` (trailing `*` prefix wildcards), `max_actions_per_minute` rate limiting, `expect_frame_id` stale-screen guard (`STALE_SCREEN`), and `guard.confirm_proof` (raw MJPEG proof instead of an LLM summary).
* **AI Ghost Cursor & Instant Human Takeover (`agent_hud.{h,c}`):** Draws expanding tap crosshairs, fading swipe trails, and an emerald/amber status indicator in the SDL3 mirror window. Clicking inside the window pauses the agent (`PAUSED_BY_HUMAN`) and pushes `agent.paused`.
* **30s RAM Ring-Buffer Clips (`agent_clip_buffer.{h,c}`):** Captures up to 30 s / 16 MB of encoded H.264/H.265 `AVPacket`s; `video.clip_save` writes a keyframe-aligned raw stream to disk in `< 1 ms` with zero re-encoding.
* **Zero-Dep Python SDK + Standalone MCP (`agent_mcp/`):** Works with Python 3.10+ and **zero `pip install` dependencies**. Includes auto-reconnect and `wait_ready(min_nodes=...)` to skip splash screens.
* **Windows Timer Fix (`app/src/util/thread.c`):** Fixes early wakeup assertions in `sc_cond_timedwait()` under Windows millisecond timer granularity.

---

## Quick Start (Build on Windows)

### Prerequisites
1. **Android SDK** (`platform-tools` + SDK Platform matching `server/build.gradle`) and **JDK 17–21**.
2. **MSYS2** (`winget install --id MSYS2.MSYS2 -e --source winget`).
3. Install `UCRT64` build packages inside MSYS2:
   ```bash
   pacman -Sy --needed \
     mingw-w64-ucrt-x86_64-gcc \
     mingw-w64-ucrt-x86_64-meson \
     mingw-w64-ucrt-x86_64-ninja \
     mingw-w64-ucrt-x86_64-pkgconf \
     mingw-w64-ucrt-x86_64-ffmpeg \
     mingw-w64-ucrt-x86_64-sdl3 \
     mingw-w64-ucrt-x86_64-libusb
   ```

### Build Server + Client
```powershell
# 1. Build scrcpy-server APK (Gradle)
$env:ANDROID_HOME = "$env:LOCALAPPDATA\Android\Sdk"
.\gradlew.bat :server:assembleDebug --no-daemon

# 2. Build scrcpy.exe (MSYS2 UCRT64)
$env:MSYSTEM = "UCRT64"; $env:CHERE_INVOKING = "1"
C:\msys64\usr\bin\bash.exe -lc "meson setup build-agent -Dcompile_server=false -Dportable=true --buildtype=debugoptimized && ninja -C build-agent"

# 3. Copy server next to executable (portable mode)
Copy-Item -Force server\build\outputs\apk\debug\server-debug.apk build-agent\app\scrcpy-server
```

---

## Running `scrcpy-agent`

Add runtime DLLs and `adb` to your shell `PATH` once (or use the included `.bat` launchers):
```powershell
$env:PATH = "C:\msys64\ucrt64\bin;$env:LOCALAPPDATA\Android\Sdk\platform-tools;" + $env:PATH
```

### 1. Fast Human Mirror (no agent)
```powershell
.\build-agent\app\scrcpy.exe --hwdec=d3d11va --video-buffer=0
```

### 2. Mirror + AI Agent + Ghost Cursor HUD
Or double-click [`run_agent_mirror.bat`](run_agent_mirror.bat):
```powershell
.\build-agent\app\scrcpy.exe --hwdec=d3d11va --video-buffer=0 --no-audio --agent-api=127.0.0.1:27185
```
* **Green dot** (top-left) = agent active.
* **Click inside the mirror window** = instant **Human Takeover** (amber dot, blocks agent actions with `PAUSED_BY_HUMAN`). Resume via `agent.resume` over TCP or the `android_resume` MCP tool.

### 3. AI Sandbox (Isolated Virtual Display)
Or double-click [`run_agent_sandbox.bat`](run_agent_sandbox.bat):
```powershell
.\build-agent\app\scrcpy.exe --new-display=720x1280/280 --display-ime-policy=local --no-audio --agent-api=127.0.0.1:27185
```
Keeps the phone's main screen free and forces soft keyboards onto the virtual display (`--display-ime-policy=local`).

### 4. Headless Daemon with Policy Guardrails
```powershell
.\build-agent\app\scrcpy.exe --no-window --no-audio --agent-api=127.0.0.1:27185 --agent-policy=examples\policy.example.toml
```

---

## Connecting to AI IDEs (MCP)

Works out of the box with **Antigravity**, **Claude Code**, **Cursor**, and **Codex** — no `pip install` needed:

```json
{
  "mcpServers": {
    "scrcpy-agent": {
      "command": "python",
      "args": ["<scrcpy-dir>/agent_mcp/mcp_server.py"],
      "env": {
        "SCRCPY_AGENT_EXE": "<scrcpy-dir>/build-agent/app/scrcpy.exe",
        "SCRCPY_DENY_PACKAGES": "com.bank.*,com.android.vending"
      }
    }
  }
}
```

Available MCP tools (16): `android_observe` *(inline JPEG)*, `android_tap_element`, `android_type_into`, `android_wait_for`, `android_handle_dialog`, `android_compose_audit`, `android_tap`, `android_swipe`, `android_type`, `android_key`, `android_launch_app`, `android_wait_stable`, `android_assert_state`, `android_device_info`, `android_pause`, `android_resume`.

---

## ARTEMIS Integration (`ARTEMIS_DRIVER=scrcpy`)

To accelerate [**google/artemis**](https://github.com/google/artemis) with `scrcpy-agent` (replacing `adb shell input`, `screencap`, and `uiautomator dump` while keeping all of ARTEMIS's LLM planner, Web UI, and MCP tools intact), see [`integrations/artemis/README.md`](integrations/artemis/README.md).

---

## Python SDK Example

```python
import sys
sys.path.insert(0, "agent_mcp")
from scrcpy_agent_client import ScrcpyAgentClient

with ScrcpyAgentClient.spawn(headless=True) as client:
    client.start_app("com.android.settings")
    client.wait_ready(expect_package="com.android.settings", min_nodes=8)
    obs = client.observe(settle_quiet_ms=150)
    print(obs["width"], obs["height"], obs["ui_tree"]["count"], len(obs["image_bytes"]))
    client.tap(540, 1200, expect_frame_id=obs["frame_id"], sync=True)
```

---

## `--agent-api` Reference

All messages are newline-delimited JSON (`\n`). Binary responses (`frame.grab`, `ui.dump`, `guard.confirm_proof`) send a JSON header with `binary_len` immediately followed by `binary_len` raw bytes.

| Command | Purpose |
|---|---|
| `auth` | Authenticate with per-session bearer `token` (required first command) |
| `device.info` | Device serial, resolution, `frame_id`, last foreground `package`/`activity` |
| `frame.grab` | Return latest frame (`mjpeg`, `raw_nv12`, `raw_y`) + `changed_ratio` + `roi` |
| `frame.wait_change` | Block until a frame after `since_frame_id` changes by `>= min_diff` |
| `frame.wait_stable` | Block until screen stays quiet (`<= max_diff`) for `quiet_ms` |
| `ui.dump` | Warm `UiAutomation` compact JSON nodes `[i, text, desc, rid, cls, [x1,y1,x2,y2], flags]` |
| `input.tap` / `input.swipe` | Inject touch gesture (`expect_frame_id` guards against `STALE_SCREEN`) |
| `input.text` / `input.replace_text` | Inject text or atomically replace focused input via `ACTION_SET_TEXT` |
| `input.key` | Inject Android keycode |
| `action.sync` | FIFO ping returning `device_ts_ns` once all prior actions were injected |
| `app.start` | Launch package (enforced by `allow`/`deny`/`confirm` policy) |
| `clip.set` | Set clipboard (with optional paste) |
| `display.rotate` / `display.resize` / `screen.power` | Display & power controls |
| `agent.pause` / `agent.resume` / `guard.status` | Human takeover & guardrail state |
| `guard.confirm_proof` | Return raw MJPEG proof of current screen |
| `video.clip_save` | Save last `last_seconds` of encoded H.264/H.265 ring buffer to disk |

Push events (no `id`): `screen.changed`, `activity.changed`, `agent.paused`.

---

## Known Limitations & Roadmap

* **Virtual display `ui.dump` scoping:** Supported on Android 11+ (API 30+) via `UiAutomation.getWindowsOnAllDisplays()` filtered by `virtualDisplayId`.
* **Compose resource IDs:** Apps built with Jetpack Compose only expose `resource_id` when `testTagsAsResourceId = true` is enabled; compact `text`, `contentDescription`, `bounds`, and interaction `flags` cover the gap.
* **Technical specification & full benchmarks:** see [`doc/ai-agent-spec.md`](doc/ai-agent-spec.md).

---

## Upstream Attribution

This project is a fork of the official [**Genymobile/scrcpy**](https://github.com/Genymobile/scrcpy) (v5.2), licensed under **Apache-2.0**.  
For the original `scrcpy` documentation and official downloads, see [`README.md`](README.md).
