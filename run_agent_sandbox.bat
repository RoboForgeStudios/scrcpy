@echo off
setlocal
set "PATH=C:\msys64\ucrt64\bin;%LOCALAPPDATA%\Android\Sdk\platform-tools;%PATH%"
set "SCRCPY_EXE=%~dp0build-agent\app\scrcpy.exe"

if not exist "%SCRCPY_EXE%" (
    echo [ERROR] %SCRCPY_EXE% not found. See AGENT_README.md for build instructions.
    pause
    exit /b 1
)

echo Starting scrcpy-agent AI Sandbox (virtual display 720x1280/280, local IME)...
echo API endpoint: 127.0.0.1:27185 (token printed below as AGENT_API_READY)
"%SCRCPY_EXE%" --new-display=720x1280/280 --display-ime-policy=local --no-audio --agent-api=127.0.0.1:27185 %*
endlocal
