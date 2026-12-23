# scrcpy-agent

**Let AI coding assistants see and control your real Android phone at ~10 ms per step — no APK to install, no root, and no slow `adb` scripts.**

[![Download Windows Release](https://img.shields.io/badge/Download-Windows%20Portable%20v5.2--agent.1-2ea44f?style=for-the-badge&logo=windows)](https://github.com/RoboForgeStudios/scrcpy/releases/latest)
[![Based on scrcpy v5.2](https://img.shields.io/badge/Based%20on-scrcpy%20v5.2-blue?style=for-the-badge)](https://github.com/Genymobile/scrcpy)
[![License](https://img.shields.io/badge/License-Apache%202.0-lightgrey?style=for-the-badge)](LICENSE)

> **Why this fork exists:** Standard Android automation (`adb shell screencap` + `uiautomator dump`) takes **~3.5 seconds** per step, sideloaded "control APKs" get flagged by Play Protect, and `AccessibilityService` apps get killed by battery optimization.  
> **`scrcpy-agent`** builds AI-ready screen capture, fast UI-tree reading, safety guardrails, and an MCP bridge directly into **`scrcpy` v5.2** — keeping everything as a lightweight `app_process` server with zero apps left on your phone.

*(This is a fork of [**Genymobile/scrcpy**](https://github.com/Genymobile/scrcpy) v5.2. The untouched original README is preserved in [`doc/README.scrcpy-upstream.md`](doc/README.scrcpy-upstream.md).)*

---

## Pick Your Way to Use It (30 Seconds)

| What you want to do | What to use | Plain-English explanation |
|---|---|---|
| **Control your phone from Claude Code / Cursor / Antigravity / Codex** | [`agent_mcp/`](agent_mcp/README.md) | Ready-to-use **MCP bridge** — lets your AI assistant tap, swipe, type, read the screen, and verify your app directly from IDE chat. Zero `pip install`. |
| **Speed up Google ARTEMIS** | [`integrations/artemis/`](integrations/artemis/README.md) | Drop-in driver (`ARTEMIS_DRIVER=scrcpy`) that speeds up ARTEMIS capture & input from ~3.4 s to ~12 ms while keeping all of ARTEMIS's LLM logic intact. |
| **Watch your phone & agent live on PC** | `run_agent_mirror.bat` | Opens the fast `scrcpy` mirror window with a live **Ghost Cursor** (shows every agent tap/swipe). Click inside the window to pause the agent (`PAUSED_BY_HUMAN`); resume with `agent.resume` or `android_resume`. |
| **Run the agent in the background without touching your screen** | `run_agent_sandbox.bat` | Starts an isolated **`720×1280` virtual display** with local keyboard (`--display-ime-policy=local`). Video stays isolated; see [Known Limitations](#known-limitations) for `ui.dump`. |
| **Drive your phone from Python / your own agent** | [`agent_mcp/scrcpy_agent_client.py`](agent_mcp/scrcpy_agent_client.py) | Zero-dependency Python SDK (or talk directly to `--agent-api=127.0.0.1:27185` with NDJSON). |

---

## Real Speed Comparison (Samsung Galaxy S23, Android 17, USB)

| Action (`1080×2340`, awake) | Stock `adb` | **`scrcpy-agent`** | Difference |
|---|---:|---:|---:|
| **Screenshot** | `1,236.9 ms` (`2,244 KB` PNG) | **`7.94 ms`** (`26.6 KB` JPEG) | **156× faster, 84× smaller** |
| **UI tree (warm)** | `2,210.0 ms` (`10.1 KB` XML) | **`2.55 ms`** (`1.4 KB` JSON) | **866× faster** |
| **Full step (frame + UI tree)** | `3,446.9 ms` | **`10.42 ms`** (MCP: `14.24 ms`) | **331× faster** |
| **Input round-trip ACK** | `95.5 ms` (`input keyevent 0`) | **`1.16 ms`** (MCP: `2.89 ms`) | **82× faster** |
| **Save last 30 s video clip** | separate `scrcpy --record` + `ffmpeg` | **`0.59 ms`** from RAM | **Instant** |

In a real **89-operation** test session inside a chess app (launch → skip splash → play moves `1. e4 d6 2. d4 e6` → tap Hint → save Opponent Twin → switch theme & languages EN/RU/KK → restore), **30 full observations** took **`1.65 s` total** (`3.75 MB` JPEG) vs **`~103.4 s`** (`65.7 MB` PNG) over stock `adb`.

---

## Quick Start (Windows — No Build Needed)

1. **Download & unzip** [`scrcpy-agent-win64-v5.2-agent.1.zip`](https://github.com/RoboForgeStudios/scrcpy/releases/latest) (all 103 runtime DLLs and `scrcpy-server` are bundled).
2. Make sure **`adb`** is installed (from Android SDK `platform-tools` — the `.bat` launchers and Python SDK auto-check `%LOCALAPPDATA%\Android\Sdk\platform-tools` even if it isn't in `PATH`) and **USB debugging** is enabled on your phone.
3. **Choose one:**
   - **Mirror + Agent HUD:** double-click `run_agent_mirror.bat` *(if you want MCP to attach to this already-open window instead of spawning a second instance, set `SCRCPY_AGENT_ATTACH=1` and `SCRCPY_AGENT_TOKEN=<token-from-console>`)*
   - **Background Virtual Display:** double-click `run_agent_sandbox.bat`
   - **Connect an AI IDE (MCP):** paste this into your MCP config (replace `<unzip-dir>` with where you unzipped the release):
     ```json
     {
       "mcpServers": {
         "scrcpy-agent": {
           "command": "python",
           "args": ["<unzip-dir>/agent_mcp/mcp_server.py"],
           "env": {
             "SCRCPY_AGENT_EXE": "<unzip-dir>/scrcpy.exe",
             "SCRCPY_DENY_PACKAGES": "com.bank.*,com.android.vending"
           }
         }
       }
     }
     ```
     Then ask your AI assistant:
     > *"Open my app on the connected phone, skip the splash screen, check if the login button works, and show me a screenshot."*

---

## How It Works

```mermaid
flowchart LR
    Phone["Android Phone<br/>(scrcpy-server via app_process,<br/>no APK / no root)"]
    Core["scrcpy-agent (C / SDL3 / FFmpeg)<br/>Fast frames + 64×64 diff + 30s RAM clip<br/>+ Ghost Cursor + Safety Policy"]
    MCP["agent_mcp/<br/>(Plug-and-play MCP for AI IDEs)"]
    ART["ARTEMIS<br/>(ScrcpyDriver)"]

    Phone <-->|"H.264/H.265 + binary control + warm UiAutomation"| Core
    Core <-->|"127.0.0.1 NDJSON + binary"| MCP
    Core <-->|"127.0.0.1 NDJSON + binary"| ART
```

### What's Inside This Repo
* **`agent_mcp/`** — Standalone **MCP server** + zero-dep Python SDK (auto-reconnect, splash-skipping `wait_ready`, deterministic `assert_state`). Start here if you just want your AI IDE to drive a phone.
* **`app/src/agent/`** — Isolated C modules inside `scrcpy`: localhost IPC (`agent_api`), MJPEG/raw frame store (`agent_frame_store`), `64×64` frame-diff (`agent_frame_diff`), Ghost Cursor HUD (`agent_hud`), `policy.toml` guardrails (`agent_policy`), and 30 s RAM video ring buffer (`agent_clip_buffer`).
* **`server/.../agent/`** — Lazy warm `UiAutomation` inside `scrcpy-server` (connects only on first `ui.dump`, caps heavy WebViews, flags `sparse_tree` for Canvas/games).
* **`integrations/artemis/`** — Copy-paste `ScrcpyDriver` kit for [`google/artemis`](https://github.com/google/artemis).
* **`examples/policy.example.toml`** — Sample allow/deny/confirm package rules and rate limit.
* **`doc/ai-agent-spec.md`** — Full technical spec, wire protocol, and benchmark log.
* **`AGENT_README.md`** — Detailed command reference and Windows build instructions (MSYS2 + Gradle).

---

## Safety & Dev UX Highlights
* **No cursor hijacking:** Run the agent on a `720×1280` virtual display while you keep using your phone normally.
* **Instant Human Takeover:** In mirror mode, clicking inside the window pauses the agent (`PAUSED_BY_HUMAN`) — handy for 2FA, logins, or CAPTCHAs.
* **Stale-screen protection:** Passing `expect_frame_id` rejects blind taps when the screen changed (`STALE_SCREEN`).
* **Policy guardrails + Raw Screen Proof:** Block or require confirmation for sensitive apps (`policy.toml`), and use `guard.confirm_proof` to inspect raw screen pixels rather than trusting an LLM summary.
* **30 s crash/bug clips:** `video.clip_save` dumps the last 30 s of encoded H.264/H.265 straight from RAM in `< 1 ms`.

---

## Known Limitations
* **Prebuilt release is Windows x64 only:** There are no Windows-specific APIs in `app/src/agent/`, so Linux/macOS users can build from source with `meson` + Gradle, though `.bat` launchers and prebuilt binaries are currently Windows-only.
* **Virtual display `ui.dump` scoping:** In sandbox mode (`--new-display`), video frames are strictly isolated to the virtual display, while `ui.dump` currently calls `getRootInActiveWindow()` — if you actively focus an app on the main screen, `ui.dump` may reflect that focused display. Filtering `UiAutomation.getWindows()` by `virtualDisplayId` is next on the roadmap.
* **MCP screenshot delivery:** `android_observe` saves a JPEG to disk and returns `screenshot_path` inside JSON text (works seamlessly in coding IDEs with file-read tools), rather than returning an inline base64 MCP `image` content block.
* **Human takeover resume:** Clicking inside the mirror window pauses the agent immediately (amber HUD indicator). To resume, call `agent.resume` over TCP or the `android_resume` MCP tool (a window hotkey is not wired yet).
* **Full `policy.toml` via CLI:** `confirm_packages` and `max_actions_per_minute` are loaded via `--agent-policy=<path>`; MCP env vars cover `SCRCPY_ALLOW_PACKAGES` and `SCRCPY_DENY_PACKAGES`.

## Build from Source & Docs
* **Full build guide (Windows MSYS2 + Gradle) & API reference:** [`AGENT_README.md`](AGENT_README.md)
* **Technical spec & roadmap:** [`doc/ai-agent-spec.md`](doc/ai-agent-spec.md)
* **Original upstream `scrcpy` v5.2 documentation:** [`doc/README.scrcpy-upstream.md`](doc/README.scrcpy-upstream.md)

## License & Credit
Forked from [**Genymobile/scrcpy**](https://github.com/Genymobile/scrcpy) v5.2 under the **Apache-2.0** license.  
For official upstream `scrcpy` releases, always use <https://github.com/Genymobile/scrcpy>.
