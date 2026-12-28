@echo off
chcp 65001 >nul 2>&1
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1"
if errorlevel 1 (
    echo.
    echo [ERR] Installation did not complete. Check install-error.log in this folder or %%LOCALAPPDATA%%\RtxHdrWallpaper\logs\install.log.
    pause
)
endlocal
