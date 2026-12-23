@echo off
setlocal
set "PATH=%~dp0;%LOCALAPPDATA%\Android\Sdk\platform-tools;%PATH%"
if exist "C:\msys64\ucrt64\bin" set "PATH=C:\msys64\ucrt64\bin;%PATH%"

set "SCRCPY_EXE=%~dp0scrcpy.exe"
if not exist "%SCRCPY_EXE%" set "SCRCPY_EXE=%~dp0build-agent\app\scrcpy.exe"

if not exist "%SCRCPY_EXE%" (
    echo [ERROR] scrcpy.exe not found next to this script or in build-agent\app\.
    echo Download a release ZIP or see AGENT_README.md for build instructions.
    pause
    exit /b 1
)

echo Starting scrcpy-agent mirror window (Ghost Cursor + Human Takeover)...
echo API endpoint: 127.0.0.1:27185 (token printed below as AGENT_API_READY)
echo Click inside the window to pause the agent; resume via agent.resume or android_resume MCP tool.
"%SCRCPY_EXE%" --hwdec=d3d11va --video-buffer=0 --no-audio --agent-api=127.0.0.1:27185 %*
endlocal
