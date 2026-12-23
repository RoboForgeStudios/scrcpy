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

echo Starting scrcpy-agent AI Sandbox (virtual display 720x1280/280, local IME)...
echo API endpoint: 127.0.0.1:27185 (token printed below as AGENT_API_READY)
echo Note: video capture is isolated to the virtual display; ui.dump virtualDisplayId filtering is planned next.
"%SCRCPY_EXE%" --new-display=720x1280/280 --display-ime-policy=local --no-audio --agent-api=127.0.0.1:27185 %*
endlocal
