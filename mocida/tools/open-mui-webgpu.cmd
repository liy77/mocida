@echo off
setlocal
set "edge=%ProgramFiles(x86)%\Microsoft\Edge\Application\msedge.exe"
if not exist "%edge%" set "edge=%ProgramFiles%\Microsoft\Edge\Application\msedge.exe"
if not exist "%edge%" set "edge=%LOCALAPPDATA%\Microsoft\Edge\Application\msedge.exe"
if not exist "%edge%" (
    echo Microsoft Edge nao encontrado.
    pause
    exit /b 1
)
if not exist "%~dp0MocidaUI-WebGPU.html" (
    echo Coloque este atalho junto de MocidaUI-WebGPU.html.
    pause
    exit /b 1
)
start "" "%edge%" --user-data-dir="%LOCALAPPDATA%\MocidaUI\WebGPU" --no-first-run --no-default-browser-check --new-window "%~dp0MocidaUI-WebGPU.html"
