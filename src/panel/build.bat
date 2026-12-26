@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (
   echo [panel] failed to initialize the MSVC x64 toolchain
   exit /b 1
)
cd /d "%~dp0"
del /q *.obj 2>nul
cl /nologo /W4 /WX /EHsc /O2 /MT /utf-8 /DUNICODE /D_UNICODE /I . /I ..\shared ^
   panel_config.cpp panel_display.cpp panel_canvas.cpp ^
   panel_render.cpp panel_overlay.cpp panel_main.cpp ^
   user32.lib gdi32.lib gdiplus.lib dwmapi.lib dxgi.lib comdlg32.lib shell32.lib ole32.lib advapi32.lib ^
   /Fe:RtxHdrPanel.exe /link /SUBSYSTEM:WINDOWS
set "RC=%ERRORLEVEL%"
del /q *.obj 2>nul
exit /b %RC%
