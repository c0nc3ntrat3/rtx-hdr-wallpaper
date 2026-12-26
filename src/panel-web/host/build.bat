@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (
   echo [panel-web] failed to initialize the MSVC x64 toolchain
   exit /b 1
)
cd /d "%~dp0"

powershell -NoProfile -ExecutionPolicy Bypass -File ensure_webview2.ps1
if errorlevel 1 (
   echo [panel-web] failed to prepare the WebView2 SDK
   exit /b 1
)

set "SDK=..\..\..\.build-cache\webview2\1.0.4402.50"
if not exist "%SDK%\build\native\include\WebView2.h" (
   echo [panel-web] WebView2.h missing
   exit /b 1
)
if not exist "%SDK%\build\native\x64\WebView2LoaderStatic.lib" (
   echo [panel-web] WebView2LoaderStatic.lib missing
   exit /b 1
)

if exist "..\ui\dist\index.html" (
   copy /Y "..\ui\dist\index.html" "ui_bundle.html" >nul
) else (
   copy /Y "host_fallback.html" "ui_bundle.html" >nul
)
if errorlevel 1 exit /b 1

rc /nologo /fo host_res.res host_res.rc
if errorlevel 1 exit /b 1

del /q *.obj 2>nul
cl /nologo /W4 /WX /EHsc /O2 /MT /utf-8 /DUNICODE /D_UNICODE ^
   /I . /I ..\..\panel /I ..\..\shared /I "%SDK%\build\native\include" ^
   host_main.cpp host_webview.cpp host_bridge.cpp host_shims.cpp ^
   ..\..\panel\panel_config.cpp ..\..\panel\panel_display.cpp ^
   ..\..\panel\panel_canvas.cpp ..\..\panel\panel_overlay.cpp ^
   host_res.res "%SDK%\build\native\x64\WebView2LoaderStatic.lib" ^
   user32.lib gdi32.lib gdiplus.lib dwmapi.lib dxgi.lib comdlg32.lib ^
   shell32.lib ole32.lib oleaut32.lib advapi32.lib runtimeobject.lib ^
   /Fe:RtxHdrPanelWeb.exe /link /SUBSYSTEM:WINDOWS
set "RC=%ERRORLEVEL%"
if "%RC%"=="0" (
   rem Build directories under sandboxed workspaces can carry a Low mandatory label;
   rem an EXE inheriting Low integrity cannot write its WebView2 user-data directory.
   icacls RtxHdrPanelWeb.exe /setintegritylevel Medium >nul 2>&1
)

del /q *.obj *.res ui_bundle.html 2>nul
exit /b %RC%
