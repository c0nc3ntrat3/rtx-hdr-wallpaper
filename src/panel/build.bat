@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d "%~dp0"
cl /nologo /EHsc /O2 /MT /utf-8 /DUNICODE /D_UNICODE panel.cpp ^
   user32.lib gdi32.lib gdiplus.lib dwmapi.lib dxgi.lib comdlg32.lib shell32.lib ole32.lib advapi32.lib ^
   /Fe:RtxHdrPanel.exe /link /SUBSYSTEM:WINDOWS
