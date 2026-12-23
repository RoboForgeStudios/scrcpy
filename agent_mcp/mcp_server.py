"""Zero-dependency standalone MCP server (stdio JSON-RPC 2.0) for `scrcpy-agent`.

Connects AI coding assistants (Antigravity, Claude Code, Cursor, Codex, etc.)
directly to a real Android device over `scrcpy --agent-api` with ~10ms full
observations (JPEG + warm UiAutomation tree) and sub-2ms input round-trips.

Usage:
    python mcp_server.py
Optional env vars:
    SCRCPY_AGENT_EXE      Path to compiled scrcpy.exe
    SCRCPY_SERIAL         Target Android device serial
    SCRCPY_AGENT_PORT     Local TCP port (default: 27185)
    SCRCPY_AGENT_TOKEN    Optional fixed bearer token
    SCRCPY_SANDBOX        Set to "1" to run on a 720x1280 virtual display
    SCRCPY_ALLOW_PACKAGES Comma-separated allowlist for app.start
    SCRCPY_DENY_PACKAGES  Comma-separated denylist for app.start
    SCRCPY_SNAPSHOT_DIR   Directory to save JPEG snapshots for android_observe
"""

from __future__ import annotations

import base64
import json
import os
from pathlib import Path
import sys
import tempfile
import traceback
from typing import Any

# Allow sibling import regardless of cwd
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from scrcpy_agent_client import AgentApiError, ScrcpyAgentClient

KEY_MAP = {
    "home": 3,
    "back": 4,
    "call": 5,
    "end_call": 6,
    "up": 19,
    "down": 20,
    "left": 21,
    "right": 22,
    "center": 23,
    "volume_up": 24,
    "volume_down": 25,
    "power": 26,
    "enter": 66,
    "delete": 67,
    "tab": 61,
    "space": 62,
    "escape": 111,
    "app_switch": 187,
    "paste": 279,
}

TOOLS: list[dict[str, Any]] = [
    {
        "name": "android_observe",
        "description": "Capture current Android screen as an INLINE JPEG image (plus optional disk save) and ultra-fast compact UI tree (~10ms total). Returns frame_id, dimensions, sparse_tree flag, display_id, and UI nodes [idx, text, desc, rid, cls, [x1,y1,x2,y2], flags].",
        "inputSchema": {
            "type": "object",
            "properties": {
                "settle_quiet_ms": {"type": "integer", "default": 120, "description": "Smart frame-diff wait before capturing (0 to skip)."},
                "quality": {"type": "integer", "default": 80, "description": "JPEG quality (1-100)."},
                "max_nodes": {"type": "integer", "default": 250, "description": "Cap on UI tree nodes (protects against heavy WebViews)."},
                "include_ui": {"type": "boolean", "default": True, "description": "Include compact UI tree JSON."},
                "include_image": {"type": "boolean", "default": True, "description": "Return inline base64 JPEG image block directly to the LLM."},
                "save_to_disk": {"type": "boolean", "default": False, "description": "Also save JPEG to SCRCPY_SNAPSHOT_DIR and include screenshot_path."},
            },
        },
    },
    {
        "name": "android_tap_element",
        "description": "PREFERRED over pixel coordinates! Semantically finds a visible UI element by text, contentDescription, resource_id/testTag, or class using warm ~2.5ms UiAutomation and taps its center with ACK.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "text": {"type": "string"},
                "desc": {"type": "string"},
                "rid": {"type": "string", "description": "Short resource-id or Compose testTag."},
                "cls": {"type": "string"},
                "exact": {"type": "boolean", "default": False},
                "clickable_only": {"type": "boolean", "default": False},
                "index": {"type": "integer", "default": 0},
                "timeout_ms": {"type": "integer", "default": 2500},
            },
        },
    },
    {
        "name": "android_type_into",
        "description": "Focus an input field matching rid/desc/text (optional) and set/replace its text atomically.",
        "inputSchema": {
            "type": "object",
            "required": ["value"],
            "properties": {
                "value": {"type": "string"},
                "rid": {"type": "string"},
                "desc": {"type": "string"},
                "text": {"type": "string"},
                "clear": {"type": "boolean", "default": True},
            },
        },
    },
    {
        "name": "android_wait_for",
        "description": "Wait until a UI element matching text/rid/desc appears (replaces blind sleep).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "text": {"type": "string"},
                "rid": {"type": "string"},
                "desc": {"type": "string"},
                "timeout_ms": {"type": "integer", "default": 8000},
            },
        },
    },
    {
        "name": "android_handle_dialog",
        "description": "Detect and safely handle common Android system permission/alert dialogs (Allow / While using / Don't allow / Cancel / OK) in EN/RU/KK.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "action": {"type": "string", "enum": ["allow", "deny", "dismiss"], "default": "allow"},
                "tap": {"type": "boolean", "default": True},
            },
        },
    },
    {
        "name": "android_compose_audit",
        "description": "Audit current screen AI-testability (checks resource_ids / Jetpack Compose testTagsAsResourceId exposure and gives fix guidance).",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "android_tap",
        "description": "Tap coordinates (x, y) in device pixels via scrcpy control channel (~1ms). Pass expect_frame_id from android_observe to reject stale clicks.",
        "inputSchema": {
            "type": "object",
            "required": ["x", "y"],
            "properties": {
                "x": {"type": "integer"},
                "y": {"type": "integer"},
                "duration_ms": {"type": "integer", "default": 40},
                "times": {"type": "integer", "default": 1},
                "expect_frame_id": {"type": "integer"},
                "sync": {"type": "boolean", "default": True},
            },
        },
    },
    {
        "name": "android_swipe",
        "description": "Swipe from (x1, y1) to (x2, y2) in device pixels.",
        "inputSchema": {
            "type": "object",
            "required": ["x1", "y1", "x2", "y2"],
            "properties": {
                "x1": {"type": "integer"},
                "y1": {"type": "integer"},
                "x2": {"type": "integer"},
                "y2": {"type": "integer"},
                "duration_ms": {"type": "integer", "default": 300},
                "expect_frame_id": {"type": "integer"},
                "sync": {"type": "boolean", "default": True},
            },
        },
    },
    {
        "name": "android_type",
        "description": "Type or atomically replace text in the focused Android input field.",
        "inputSchema": {
            "type": "object",
            "required": ["text"],
            "properties": {
                "text": {"type": "string"},
                "clear": {"type": "boolean", "default": False, "description": "Replace existing text via ACTION_SET_TEXT / Ctrl+A+Del."},
            },
        },
    },
    {
        "name": "android_key",
        "description": "Press a named Android key (home, back, enter, delete, app_switch, power, volume_up, volume_down, tab, escape) or numeric keycode.",
        "inputSchema": {
            "type": "object",
            "required": ["key"],
            "properties": {
                "key": {"type": ["string", "integer"]},
                "sync": {"type": "boolean", "default": True},
            },
        },
    },
    {
        "name": "android_launch_app",
        "description": "Launch an Android app by package name (enforced by allowlist/denylist policy).",
        "inputSchema": {
            "type": "object",
            "required": ["package"],
            "properties": {
                "package": {"type": "string"},
            },
        },
    },
    {
        "name": "android_wait_stable",
        "description": "Wait using frame-diff until the screen stops animating (replaces blind sleep).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "quiet_ms": {"type": "integer", "default": 150},
                "timeout_ms": {"type": "integer", "default": 3000},
                "max_diff": {"type": "number", "default": 0.01},
            },
        },
    },
    {
        "name": "android_assert_state",
        "description": "Deterministic verifier checking actual device state (package name, visible text, or frame advance) to prevent false 'done' claims.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "expect_package": {"type": "string"},
                "expect_text": {"type": "string"},
                "expect_changed_since": {"type": "integer"},
            },
        },
    },
    {
        "name": "android_device_info",
        "description": "Return connected device serial, resolution, frame_id, and last foreground package/activity.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "android_pause",
        "description": "Pause agent input actions (sets PAUSED_BY_HUMAN state and amber HUD indicator).",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "android_resume",
        "description": "Resume agent input actions after human takeover (clicking inside the mirror window) or android_pause.",
        "inputSchema": {"type": "object", "properties": {}},
    },
]

_client: ScrcpyAgentClient | None = None


def get_client() -> ScrcpyAgentClient:
    global _client
    if _client is not None:
        return _client
    port = int(os.environ.get("SCRCPY_AGENT_PORT", "27185"))
    token = os.environ.get("SCRCPY_AGENT_TOKEN") or None
    if token and os.environ.get("SCRCPY_AGENT_ATTACH") == "1":
        _client = ScrcpyAgentClient("127.0.0.1", port, token)
    else:
        _client = ScrcpyAgentClient.spawn(
            serial=os.environ.get("SCRCPY_SERIAL") or None,
            port=port,
            token=token,
            headless=os.environ.get("SCRCPY_WINDOW") != "1",
            sandbox=os.environ.get("SCRCPY_SANDBOX") == "1",
            allow_packages=os.environ.get("SCRCPY_ALLOW_PACKAGES") or None,
            deny_packages=os.environ.get("SCRCPY_DENY_PACKAGES") or None,
        )
    return _client


def dispatch_tool(name: str, args: dict[str, Any]) -> list[dict[str, Any]]:
    c = get_client()

    if name == "android_observe":
        obs = c.observe(
            settle_quiet_ms=int(args.get("settle_quiet_ms", 120)),
            quality=int(args.get("quality", 80)),
            max_nodes=int(args.get("max_nodes", 250)),
            include_ui=bool(args.get("include_ui", True)),
        )
        meta: dict[str, Any] = {
            "frame_id": obs["frame_id"],
            "width": obs["width"],
            "height": obs["height"],
            "changed_ratio": obs["changed_ratio"],
            "roi": obs["roi"],
            "screenshot_bytes": len(obs["image_bytes"]),
            "ui_meta": obs["ui_meta"],
            "ui_tree": obs["ui_tree"],
        }
        if args.get("save_to_disk", False):
            snap_dir = Path(os.environ.get("SCRCPY_SNAPSHOT_DIR", Path(tempfile.gettempdir()) / "scrcpy_agent_snaps"))
            snap_dir.mkdir(parents=True, exist_ok=True)
            snap_path = snap_dir / f"frame_{obs['frame_id']}.jpg"
            snap_path.write_bytes(obs["image_bytes"])
            meta["screenshot_path"] = str(snap_path)

        content: list[dict[str, Any]] = [
            {"type": "text", "text": json.dumps(meta, ensure_ascii=False)},
        ]
        if args.get("include_image", True) and obs["image_bytes"]:
            content.append({
                "type": "image",
                "data": base64.b64encode(obs["image_bytes"]).decode("ascii"),
                "mimeType": "image/jpeg",
            })
        return content

    if name == "android_tap_element":
        res = c.tap_element(
            text=str(args.get("text", "")),
            desc=str(args.get("desc", "")),
            rid=str(args.get("rid", "")),
            cls=str(args.get("cls", "")),
            exact=bool(args.get("exact", False)),
            clickable_only=bool(args.get("clickable_only", False)),
            index=int(args.get("index", 0)),
            timeout_ms=int(args.get("timeout_ms", 2500)),
        )
    elif name == "android_type_into":
        res = c.type_into(
            str(args["value"]),
            rid=str(args.get("rid", "")),
            desc=str(args.get("desc", "")),
            text=str(args.get("text", "")),
            clear=bool(args.get("clear", True)),
        )
    elif name == "android_wait_for":
        res = c.wait_for(
            text=str(args.get("text", "")),
            rid=str(args.get("rid", "")),
            desc=str(args.get("desc", "")),
            timeout_ms=int(args.get("timeout_ms", 8000)),
        )
    elif name == "android_handle_dialog":
        res = c.handle_dialog(
            str(args.get("action", "allow")),
            tap=bool(args.get("tap", True)),
        )
    elif name == "android_compose_audit":
        res = c.compose_audit()
    elif name == "android_tap":
        res = c.tap(
            int(args["x"]),
            int(args["y"]),
            duration_ms=int(args.get("duration_ms", 40)),
            times=int(args.get("times", 1)),
            expect_frame_id=args.get("expect_frame_id"),
            sync=bool(args.get("sync", True)),
        )
    elif name == "android_swipe":
        res = c.swipe(
            int(args["x1"]),
            int(args["y1"]),
            int(args["x2"]),
            int(args["y2"]),
            duration_ms=int(args.get("duration_ms", 300)),
            expect_frame_id=args.get("expect_frame_id"),
            sync=bool(args.get("sync", True)),
        )
    elif name == "android_type":
        res = c.input_text(str(args["text"]), clear=bool(args.get("clear", False)))
    elif name == "android_key":
        k = args["key"]
        code = KEY_MAP[k.lower()] if isinstance(k, str) and k.lower() in KEY_MAP else int(k)
        res = c.press_key(code, sync=bool(args.get("sync", True)))
    elif name == "android_launch_app":
        res = c.start_app(str(args["package"]))
    elif name == "android_wait_stable":
        res = c.wait_stable(
            quiet_ms=int(args.get("quiet_ms", 150)),
            timeout_ms=int(args.get("timeout_ms", 3000)),
            max_diff=float(args.get("max_diff", 0.01)),
        )
    elif name == "android_assert_state":
        res = c.assert_state(
            expect_package=args.get("expect_package"),
            expect_text=args.get("expect_text"),
            expect_changed_since=args.get("expect_changed_since"),
        )
    elif name == "android_device_info":
        res = c.device_info()
    elif name == "android_pause":
        res = c.pause()
    elif name == "android_resume":
        res = c.resume()
    else:
        raise ValueError(f"Unknown tool: {name}")

    return [{"type": "text", "text": json.dumps(res, ensure_ascii=False)}]


def send(msg: dict[str, Any]) -> None:
    sys.stdout.write(json.dumps(msg, ensure_ascii=False) + "\n")
    sys.stdout.flush()


def handle(req: dict[str, Any]) -> None:
    method = req.get("method")
    req_id = req.get("id")
    params = req.get("params") or {}

    # Notifications have no id
    if req_id is None:
        return

    if method == "initialize":
        send({
            "jsonrpc": "2.0",
            "id": req_id,
            "result": {
                "protocolVersion": "2024-11-05",
                "capabilities": {"tools": {}},
                "serverInfo": {"name": "scrcpy-agent", "version": "0.3.0"},
            },
        })
        return

    if method == "tools/list":
        send({"jsonrpc": "2.0", "id": req_id, "result": {"tools": TOOLS}})
        return

    if method == "tools/call":
        tname = params.get("name", "")
        targs = params.get("arguments") or {}
        try:
            content = dispatch_tool(tname, targs)
            send({
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "content": content,
                    "isError": False,
                },
            })
        except AgentApiError as e:
            send({
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "content": [{"type": "text", "text": json.dumps(e.response, ensure_ascii=False)}],
                    "isError": True,
                },
            })
        except Exception as e:
            sys.stderr.write(traceback.format_exc())
            sys.stderr.flush()
            send({
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "content": [{"type": "text", "text": str(e)}],
                    "isError": True,
                },
            })
        return

    if method == "ping":
        send({"jsonrpc": "2.0", "id": req_id, "result": {}})
        return

    send({
        "jsonrpc": "2.0",
        "id": req_id,
        "error": {"code": -32601, "message": f"Method not found: {method}"},
    })


def main() -> None:
    try:
        for line in sys.stdin:
            line = line.strip()
            if not line:
                continue
            handle(json.loads(line))
    finally:
        if _client is not None:
            _client.close()


if __name__ == "__main__":
    main()
