# `scrcpy-agent` — AI-Native Fork Specification (v3.0)

> **Status:** v3.0 — Architecture & decisions finalized.
> **Upstream base:** `scrcpy` v5.2 (`RoboForgeStudios/scrcpy`).
> **Companion consumer:** `ARTEMIS` (`<artemis-dir>`) + standalone MCP wrapper.

---

## 1. Finalized Design Decisions

| # | Area | Decision |
|---|---|---|
| 1 | Product shape | Shared daemon inside `scrcpy` (`--agent-api`) + thin `ScrcpyDriver` for `ARTEMIS` + thin standalone MCP wrapper for IDEs |
| 2 | IPC transport | Local TCP `127.0.0.1:<port>`: **NDJSON** (commands/events) + **binary payload** for frames (minimal C code, cross-platform) |
| 3 | UI tree strategy | **Phased hybrid:** MVP uses fast frames + `frame_diff` (no conflict with `UIAutomator2` in `ARTEMIS`); Phase 2 adds warm `UiAutomation` inside `scrcpy-server` (~13ms, replaces `UIAutomator2`) |
| 4 | Display mode | Both via flags: physical screen default (max OEM compatibility) + opt-in AI Sandbox (`--new-display=720x1280/280 --display-ime-policy=local`) |
| 5 | Security / Guardrails | MVP: per-session bearer token on `127.0.0.1` + basic package allowlist/denylist; Phase 4: full `policy.toml` + Raw Screen Proof |
| 6 | Build & Media | C client (MSYS2/CI) + Java server (Gradle); MVP frame export via already-linked FFmpeg (`libavcodec` MJPEG / raw) — **zero new C dependencies** |
| 7 | Repo layout | Isolated modules: `app/src/agent/` and `server/src/main/java/com/genymobile/scrcpy/agent/` (minimal upstream diff) |
| 8 | Target & MVP KPI | Real Android device over USB (+ Wi-Fi/emulator). **KPI:** `input < 20ms`, `frame grab < 50ms`, `ARTEMIS` step **>= 2–3x faster** than `adb_driver` |

---

## 2. Environment & Platform Constraints

- **Already linked in `app/meson.build`:** `libavformat`, `libavcodec`, `libavutil`, `libswresample`, `sdl3` (no `libswscale` / `libwebp` in MVP).
- **Android constraint:** Only **one** `UiAutomation` connection can be active at a time on Android — Phase 2 `AgentUiAutomation` must be flag-gated (`--agent-ui-tree`) so it never collides with an external `UIAutomator2`.
- **Virtual display gotcha:** Always pass `--display-ime-policy=local` in AI Sandbox mode so the soft keyboard opens on the virtual display instead of the physical phone screen.

---

## 3. Target Module Layout

```text
app/src/agent/
  agent_api.h / agent_api.c          # TCP 127.0.0.1 server, token auth, NDJSON router
  agent_frame_store.h / .c           # Thread-safe last AVFrame + MJPEG/raw export
  agent_frame_diff.h / .c            # Luma downsample diff, roi_bbox, wait_change/wait_stable
  agent_policy.h / .c                # Package allowlist/denylist (MVP), policy.toml (Phase 4)
  agent_hud.h / .c                   # (Phase 4) AI Ghost Cursor + SDL3 HUD

server/src/main/java/com/genymobile/scrcpy/agent/
  AgentCommands.java                 # (Phase 2) REPLACE_TEXT, BATCH, SWIPE_BEZIER, ACK
  AgentUiAutomation.java             # (Phase 2) Warm UiAutomation + node cap + sparse_tree
  AgentDeviceEvents.java             # (Phase 2) Foreground package/activity + IME state
```

Minimal hooks in core files: `options.h`, `cli.c`, `scrcpy.c`, `app/meson.build`, plus `sc_frame_sink` registration.

---

## 4. `--agent-api` Wire Protocol (NDJSON + Binary Frame)

Launch:
```bash
scrcpy --agent-api=127.0.0.1:27185 --agent-token=<secret> [--no-window]
# AI Sandbox:
scrcpy --agent-api=127.0.0.1:27185 --new-display=720x1280/280 --display-ime-policy=local --no-audio
```
If `--agent-token` is omitted, `scrcpy` generates a random token and prints `AGENT_API_READY port=<port> token=<token>` to `stdout`.

- **Auth (required first message):**
  `{"id":1,"cmd":"auth","token":"..."}` -> `{"id":1,"ok":true,"protocol":1,"width":1080,"height":2400,"serial":"..."}`
- **MVP commands:**
  - `frame.grab` (`{format:"mjpeg"|"raw_nv12"|"raw_rgb", quality:80}`) -> JSON header with `frame_id`, `ts_ms`, `width`, `height`, `changed_ratio`, `roi`, `binary_len` followed immediately by `binary_len` raw bytes.
  - `frame.wait_change` (`{since_frame_id, timeout_ms, min_diff}`)
  - `frame.wait_stable` (`{quiet_ms:150, timeout_ms:3000, max_diff:0.01}`)
  - `input.tap` (`{x, y, duration_ms?, times?, delay_ms?, expect_frame_id?}`) -> returns `STALE_SCREEN` if frame changed when `expect_frame_id` is set.
  - `input.swipe` (`{x1, y1, x2, y2, duration_ms, expect_frame_id?}`)
  - `input.text` (`{text, clear?:true, method?:"auto"|"paste"|"inject"}`)
  - `input.key` (`{keycode, meta_state?, action?}`)
  - `app.start` (`{package}`) / `device.info` / `clip.get` / `clip.set`
- **Push events (no `id`):**
  - `screen.changed` (MVP)
  - `activity.changed`, `action.ack` (Phase 2)
  - `logcat.crash`, `guard.confirm_required` (Phase 4)

---

## 5. Community Insights (Reddit, Dec 2026)

1. **`app_process` + `.dex` beats APK & `AccessibilityService`:** avoids Play Protect sideload blocks (`Freedive`) and OS battery kills (`Oktobot`).
2. **Warm `UiAutomation` (~13ms):** proven by `phonedriver` (`r/androiddev/1y6akz3`) vs 2.2–11.5s `uiautomator dump`.
3. **Stale UI guard & deterministic verifier:** prevent blind taps on old frames and close the `"done"` vs `"actually done"` gap.
4. **Heavy WebView & Canvas/games:** cap UI tree nodes/depth and emit `sparse_tree` to fall back to vision.
5. **Security & UX vs `OpenAI Skydive`:** non-hijacking virtual display + Ghost Cursor + Raw Screen Proof for sensitive confirmations.

---

## 6. TODO Roadmap

### Phase 0 — Build & Baseline
- [x] Verify Android SDK & Gradle build for `scrcpy-server` (`:server:assembleDebug` **BUILD SUCCESSFUL**, `android-37.2` installed, config cache stored).
- [ ] Set up Windows C-client build toolchain (`MSYS2` + `mingw-w64` + `meson` + `ninja`, or WSL distro for `cross_win64.txt`) and add `adb`/`scrcpy` to `PATH`.
- [x] Measure ADB baseline on real **Samsung Galaxy S23 (`SM-S911B`, Android 17 / API 37, `1080×2340 @ 480dpi`)**:
  - Unlocked (`Awake`, launcher):
    - `adb shell echo ok`: median **70.2 ms** (65.3–89.7 ms)
    - `adb shell input keyevent 0`: median **95.5 ms** (89.0–164.8 ms)
    - `adb dumpsys window` (focus): median **138.0 ms** (117.9–150.2 ms)
    - `adb exec-out screencap -p` (2.24 MB PNG): median **1236.9 ms** (1158.4–1249.4 ms)
    - `adb uiautomator dump` (10.1 KB XML): median **2210.0 ms** (2161.6–2214.2 ms)
  - `DOZE` state (reference): `echo` 394.2 ms, `dumpsys` 206.0 ms, `screencap` (23 KB) 741.3 ms, `uiautomator dump` 3174.8 ms (max 7773.7 ms)
- [x] Audit `SurfaceEncoder.java`: `KEY_REPEAT_PREVIOUS_FRAME_AFTER = 100ms`, `KEY_PRIORITY = 0`, `KEY_LATENCY = 1` already enabled; `KEY_I_FRAME_INTERVAL = 10s` (lower for ring-buffer clips), `KEY_LOW_LATENCY` not explicitly set.
- [ ] *(Pending screen wake / C-client build)* Run active-screen input baseline (`--with-input`) and verify `--new-display=720x1280/280 --display-ime-policy=local` touch mapping on `SM-S911B`.

> **Implementation note for Phase 1:** In `app/src/scrcpy.c`, hook `agent_frame_store` using the existing `HAVE_V4L2` `sc_frame_source_add_sink` pattern. When `hwdec_mode` uses `d3d11va` (`screen != NULL`), handle GPU `AVFrame` via `av_hwframe_transfer_data()` (or software decode in `--no-window` mode).

### Phase 1 — MVP Fast Bridge (`app/src/agent/`) — DONE
- [x] Add `--agent-api`, `--agent-token`, `--agent-allow-packages`, `--agent-deny-packages` to `options.h`, `options.c`, `cli.c`, `scrcpy.c`, `app/meson.build`.
- [x] Implement `agent_frame_store` as an `sc_frame_sink` (thread-safe last `AVFrame`, `d3d11va` transfer, MJPEG via `libavcodec` with monotonic PTS, `raw_nv12`, `raw_y`).
- [x] Implement `agent_frame_diff` (`64×64` luma downsample, `changed_ratio`, `roi_bbox`, `wait_change`, `wait_stable`).
- [x] Implement `agent_policy` (allowlist/denylist with trailing `*` wildcard).
- [x] Implement `agent_api` (TCP `127.0.0.1`, token auth, NDJSON + binary frame payload, `STALE_SCREEN` guard, push `screen.changed`).
- [x] Route `input.tap`, `input.swipe`, `input.text`, `input.key`, `app.start`, `clip.set`, `display.rotate`, `display.resize`, `screen.power`, `device.info` into `sc_controller`.
- [x] Build cleanly with MSYS2 `UCRT64` (`gcc 16.2`, `meson`, `ninja`, `ffmpeg 9.1`, `sdl3 3.4.22`) — zero warnings in all `agent/` files.
- [x] Live benchmark on unlocked **Galaxy S23 (`SM-S911B`, Android 17, `1080×2340`)**:
  - `device.info`: **0.10 ms** (0.09–0.24 ms) vs `dumpsys window` 138.0 ms
  - `input.key (KEYCODE_UNKNOWN)` enqueue: **0.14 ms** (0.11–0.24 ms) vs `adb shell input keyevent 0` 95.5 ms
  - `frame.grab (mjpeg q=80)`: **7.94 ms** (6.65–10.11 ms, **26.6 KB**) vs `screencap -p` 1236.9 ms (**2,244 KB**) — **156× faster, 84× smaller**
  - `frame.grab (raw_y)`: **24.10 ms** (21.49–35.98 ms, 2,468 KB)
  - `frame.wait_stable (100ms)`: **0.17 ms** (already quiet)
  - `STALE_SCREEN` guard & `POLICY_DENIED` verified live.

### Phase 2 — Warm `UiAutomation` & Server Protocol (`server/.../agent/`) — DONE
- [x] Implement lazy `AgentUiAutomation.java` (zero conflict with external `UIAutomator2` unless `ui.dump` is called), strict `max_nodes`/`max_depth` WebView caps, `sparse_tree` flag, and `ACTION_SET_TEXT` replacement.
- [x] Add `TYPE_AGENT_GET_UI_TREE` (23), `TYPE_AGENT_ACTION_PING` (24), `TYPE_AGENT_REPLACE_TEXT` (25) to `ControlMessage` / `ControlMessageReader` / `control_msg.{h,c}` (non-droppable).
- [x] Add `TYPE_ACTION_ACK` (3), `TYPE_FOREGROUND_CHANGED` (4), `TYPE_UI_TREE` (5) to `DeviceMessage` / `DeviceMessageWriter` / `device_msg.{h,c}` / `receiver.{h,c}` / `controller.{h,c}`.
- [x] Expose `ui.dump`, `action.sync`, `input.replace_text`, `activity.changed` push event, and live `package`/`activity` in `device.info` inside `agent_api.{h,c}`.
- [x] Live benchmark on unlocked **Galaxy S23 (`SM-S911B`, Android 17, `1080×2340`)**:
  - `action.sync` (real Android round-trip ACK): **1.16 ms** median (0.93–2.60 ms) vs `adb shell input keyevent 0` 95.5 ms (**82× faster**)
  - `ui.dump #1` (cold `UiAutomation` connect): **37.66 ms** (device 35 ms, 1.4 KB compact JSON)
  - `ui.dump` **WARM (15 calls)**: **2.55 ms** median (1.92–8.22 ms, device median **1.0 ms**) vs `adb uiautomator dump` 2,210.0 ms (**866× faster!**)
  - **Combined `frame.grab (mjpeg)` + `ui.dump`**: **10.42 ms** median (8.41–13.09 ms) vs `adb screencap + uiautomator dump` 3,446.9 ms (**331× faster!**)

### Phase 3 — `ARTEMIS` Driver & Standalone MCP — DONE
- [x] Build zero-dependency Python SDK (`agent_mcp/scrcpy_agent_client.py`) with auto-spawn, token auth, `observe`, `wait_change`/`wait_stable`, `tap`/`swipe`/`input_text`/`press_key` with `expect_frame_id` & `sync`, and `assert_state`.
- [x] Build zero-dependency standalone MCP stdio server (`agent_mcp/mcp_server.py` + `agent_mcp/README.md`) exposing 9 tools for Antigravity, Claude Code, Cursor, and Codex.
- [x] Implement `ScrcpyDriver` in `<artemis-dir>\artemis\drivers\android\scrcpy_driver.py` with `AndroidAdbDriver` fallback and wire into `factory.py` (`ARTEMIS_DRIVER=scrcpy`).
- [x] Verified live on **Galaxy S23 (`SM-S911B`, Android 17, `1080×2340`)**:
  - `ScrcpyDriver.connect()`: **835.8 ms**
  - `ScrcpyDriver.get_screen_data()` (10x): **11.89 ms** median (10.19 ms min, 26.3 KB JPEG, 11 filtered elements) vs `adb_driver` ~3,447 ms (**290× faster**)
  - `ScrcpyDriver.get_current_package()`: **5.16 ms** vs `dumpsys window` 138.0 ms (**27× faster**)
  - `ScrcpyDriver.press_key(0)` (with Android ACK): **3.53 ms** median vs `adb shell input keyevent 0` 95.5 ms (**27× faster**)
  - Standalone MCP `android_observe #2` warm: **14.24 ms** (incl. JPEG saved to disk + JSON-RPC)
  - Standalone MCP `android_assert_state`: **11.42 ms**
  - Standalone MCP `android_key(0)` (with Android ACK): **2.89 ms** (device RTT **2.38 ms**)
- [ ] *(Optional follow-up)* Replace separate `scrcpy --record` subprocess in `artemis/utils/video.py` with unified session ring-buffer clip saving (moved alongside Phase 4 `video.clip_save`).

### Phase 4 — Dev UX, Security & Polish — DONE
- [x] Implement `agent_hud.{h,c}` (AI Ghost Cursor: expanding tap crosshair/ripples, fading swipe trails, emerald/amber status pill and border in SDL3 mirror window).
- [x] Implement Instant Human Takeover (manual click in mirror window pauses agent & pushes `{"event":"agent.paused","reason":"human_takeover"}`; `agent.pause`, `agent.resume`, `guard.status`).
- [x] Extend `agent_policy.{h,c}` with `--agent-policy=<policy.toml>` (`allow_packages`, `deny_packages`, `confirm_packages`, `max_actions_per_minute`) + `guard.confirm_proof` (raw MJPEG screen proof).
- [x] Implement `agent_clip_buffer.{h,c}` (`sc_packet_sink` 30s / 16 MB RAM ring buffer, `video.clip_save` dumps raw H.264/H.265 from keyframe in **0.59 ms** with zero re-encoding).
- [x] Verified all Phase 4 controls live on **Galaxy S23 (Android 17)**: `guard.status`, `CONFIRM_REQUIRED`, `POLICY_DENIED`, `guard.confirm_proof` (25.4 KB raw JPEG), `PAUSED_BY_HUMAN`, `RATE_LIMITED`, and `video.clip_save` (19.6 KB in **0.59 ms**).
- [x] Verified **AI Sandbox (`--new-display=720x1280/280 --display-ime-policy=local`)** live on S23: `720×1280` frame in **7.1 KB JPEG** (323× smaller than PNG!).
  - *Note for v4.0:* filter `UiAutomation.getWindows()` by `virtualDisplayId` so `ui.dump` targets the sandbox display specifically when the main screen is focused.
