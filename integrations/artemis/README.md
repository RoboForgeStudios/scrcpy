# ARTEMIS Integration (`ScrcpyDriver`)

Plug `scrcpy-agent` directly into [**google/artemis**](https://github.com/google/artemis) to replace slow `adb shell input`, `screencap -p` (~1.2 s), and `uiautomator dump` (~2.2 s) with a persistent `scrcpy --agent-api` session (**~11.9 ms** `get_screen_data()`, **~3.5 ms** input ACK, **~5.2 ms** `get_current_package()`).

> All of ARTEMIS's LLM logic (Flash/Pro planner, MCP tools, Web UI, replay viewer, AndroidWorld) stays **100% intact**. When `ARTEMIS_DRIVER=scrcpy` is set, `UnifiedMobileController` automatically routes screen capture and input through `ScrcpyDriver`, with automatic fallback to `AndroidAdbDriver`.

## Setup for Any User

1. Copy [`scrcpy_driver.py`](scrcpy_driver.py) into `<artemis_repo>/artemis/drivers/android/scrcpy_driver.py`.
2. In `<artemis_repo>/artemis/drivers/factory.py`, right before `return AndroidAdbDriver(...)`, add:
   ```python
   if os.environ.get("ARTEMIS_DRIVER", "").lower() == "scrcpy":
       from artemis.drivers.android.scrcpy_driver import ScrcpyDriver

       logger.info("Using ScrcpyDriver (--agent-api) with ADB fallback")
       return ScrcpyDriver(
           device_id=ctx.device.device_id,
           adb_client=ctx.adb_client,
           ui_adb_client=getattr(ctx, "ui_adb_client", None),
           width=ctx.device.device_width,
           height=ctx.device.device_height,
       )
   ```
3. Run ARTEMIS with environment variables:
   ```powershell
   $env:ARTEMIS_DRIVER = "scrcpy"
   $env:SCRCPY_AGENT_MCP_DIR = "<path-to-this-repo>\agent_mcp"
   $env:SCRCPY_AGENT_EXE = "<path-to-this-repo>\build-agent\app\scrcpy.exe"
   # Optional: run inside isolated 720x1280 virtual display
   # $env:SCRCPY_SANDBOX = "1"
   # Optional: show Ghost Cursor mirror window while ARTEMIS runs
   # $env:SCRCPY_WINDOW = "1"
   ```
   On Linux/macOS:
   ```bash
   export ARTEMIS_DRIVER=scrcpy
   export SCRCPY_AGENT_MCP_DIR=/path/to/scrcpy/agent_mcp
   export SCRCPY_AGENT_EXE=/path/to/scrcpy/build-agent/app/scrcpy
   ```
   If `scrcpy-agent` is not found or fails to connect, `ScrcpyDriver` logs a warning and falls back cleanly to `AndroidAdbDriver`.
