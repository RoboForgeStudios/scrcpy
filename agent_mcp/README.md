# `agent_mcp` — Connect Your AI Assistant to a Real Android Phone

**What is this folder?**  
This is the plug-and-play **MCP (Model Context Protocol) bridge** for `scrcpy-agent`. It lets AI coding assistants (**Antigravity, Claude Code, Cursor, Codex**) directly **see your Android phone's screen, read UI buttons, tap, swipe, type, and verify results** right from your IDE chat — in **~10–15 ms per observation**, with **zero `pip install` dependencies**.

> **Why not just use `adb`?**  
> Stock `adb` takes ~3.5 seconds to grab a screenshot + UI XML dump on every step. `agent_mcp` talks to `scrcpy-agent` over a persistent local connection (`--agent-api`), so your AI agent responds almost instantly and uses ~84× smaller JPEGs.

---

## What You Can Ask Your AI To Do

* *"Open my app on the connected phone, skip the splash screen, and send me a screenshot of the main page."*
* *"Test the login flow, type a test email, verify whether any popup appears, and report back."*
* *"Switch the app language to Russian and check if any text gets cut off."*

---

## 1-Minute Setup

Add this to your IDE's MCP config (replace `<scrcpy-dir>` with where you unzipped the release or cloned this repo):

```json
{
  "mcpServers": {
    "scrcpy-agent": {
      "command": "python",
      "args": ["<scrcpy-dir>/agent_mcp/mcp_server.py"],
      "env": {
        "SCRCPY_AGENT_EXE": "<scrcpy-dir>/scrcpy.exe",
        "SCRCPY_DENY_PACKAGES": "com.bank.*,com.android.vending"
      }
    }
  }
}
```

*(If you built from source instead of using the release ZIP, set `SCRCPY_AGENT_EXE` to `<scrcpy-dir>/build-agent/app/scrcpy.exe`.)*

---

## Tools Exposed to the AI

| Tool | What it does |
|---|---|
| `android_observe` | Captures an **inline JPEG image** (`type: "image"`) + compact UI tree (`~10–15 ms`) with `frame_id`, `display_id`, and clickable bounds (`save_to_disk=true` also writes `screenshot_path`) |
| `android_tap_element` | **Preferred over pixels:** semantically finds a visible node by `text`, `desc`, `rid`/`testTag`, or `cls` and taps its center with Android ACK |
| `android_type_into` | Focuses a field matching `rid`/`desc`/`text` and replaces its text atomically |
| `android_wait_for` | Waits until an element matching `text`/`rid`/`desc` appears (replaces blind `sleep`) |
| `android_handle_dialog` | Detects & handles common system permission/alert dialogs (`allow`/`deny`/`dismiss`, EN/RU/KK) |
| `android_compose_audit` | Checks whether the active screen exposes `resource_id`s / Compose `testTagsAsResourceId` and suggests fixes |
| `android_tap` | Taps `(x, y)` with optional `expect_frame_id` (prevents clicking outdated coordinates) |
| `android_swipe` | Swipes from `(x1, y1)` to `(x2, y2)` |
| `android_type` | Types or replaces text inside the focused input field |
| `android_key` | Presses a key (`home`, `back`, `enter`, `delete`, `app_switch`, or numeric keycode) |
| `android_launch_app` | Launches an app by package name (respects allow/deny policy) |
| `android_wait_stable` | Waits until screen animations stop (replaces blind `sleep`) |
| `android_assert_state` | Verifies real state (package name, visible text, or frame changed) so the AI doesn't falsely claim "done" |
| `android_device_info` | Returns device serial, resolution, `frame_id`, and foreground package/activity |
| `android_pause` | Pauses agent input actions (amber indicator in mirror HUD) |
| `android_resume` | Resumes agent input actions after a human clicks inside the mirror window or calls `android_pause` |

---

## Optional Environment Variables

* `SCRCPY_SERIAL` — pick a specific phone when multiple devices are connected
* `SCRCPY_WINDOW=1` — open the `scrcpy` mirror window with the live **Ghost Cursor** (click inside the window to pause the agent)
* `SCRCPY_SANDBOX=1` — run the agent on an isolated `720×1280` virtual display so your main phone screen stays free
* `SCRCPY_ALLOW_PACKAGES` / `SCRCPY_DENY_PACKAGES` — comma-separated package rules (supports trailing `*` wildcard)
* `SCRCPY_AGENT_ATTACH=1` + `SCRCPY_AGENT_TOKEN=...` — connect to an already running `scrcpy --agent-api` window (e.g. `run_agent_mirror.bat`) instead of spawning a second instance on port `27185`
* `SCRCPY_SNAPSHOT_DIR` — directory where `android_observe` saves JPEG files (defaults to `<temp>/scrcpy_agent_snaps`)

> **Notes:**
> * `android_observe` returns an inline base64 JPEG `image` content block directly to the AI model; pass `save_to_disk: true` if you also want a local file path.
> * Full `policy.toml` rules (`confirm_packages`, `max_actions_per_minute`) are applied via CLI flag `--agent-policy=<path>` on `scrcpy.exe`; MCP env vars cover `allow`/`deny` package lists.

## Files in This Folder
* `mcp_server.py` — Standalone stdio MCP server (Python 3.10+, standard library only).
* `scrcpy_agent_client.py` — Reusable Python SDK (also supports auto-reconnect and `wait_ready(min_nodes=...)`).
