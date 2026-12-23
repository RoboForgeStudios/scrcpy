# `scrcpy-agent` Standalone MCP Server

Zero-dependency stdio MCP server wrapping `scrcpy --agent-api`.
Provides ~10ms full observations (JPEG + warm `UiAutomation` UI tree) and sub-2ms Android round-trip ACKs.

## MCP Config (Antigravity / Claude Code / Cursor / Codex)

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

### Optional Environment Variables
- `SCRCPY_SERIAL` — target device serial
- `SCRCPY_WINDOW=1` — show mirror window alongside agent control
- `SCRCPY_SANDBOX=1` — run in an isolated `720x1280/280` virtual display with `--display-ime-policy=local`
- `SCRCPY_ALLOW_PACKAGES` / `SCRCPY_DENY_PACKAGES` — comma-separated package policy (supports trailing `*` prefix wildcard)
- `SCRCPY_AGENT_ATTACH=1` + `SCRCPY_AGENT_TOKEN=...` — attach to an already running `scrcpy --agent-api` daemon instead of spawning one
