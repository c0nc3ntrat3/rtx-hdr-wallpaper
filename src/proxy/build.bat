@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d "%~dp0"
rem /W4 applies to the proxy sources; /external:W0 keeps third-party NGX SDK
rem headers from emitting C4100 noise, and _CRT_SECURE_NO_WARNINGS covers
rem ngx_hdr.cpp's pre-existing _wfopen usage (that file is out of scope here).
cl /nologo /W4 /EHsc /O2 /LD /utf-8 /D_CRT_SECURE_NO_WARNINGS /external:W0 /I . /I ..\shared /external:I ..\..\sdk\include ^
   dxgi_proxy.cpp proxy_config.cpp proxy_pipeline.cpp proxy_swapchain.cpp ngx_hdr.cpp ^
   ..\..\sdk\lib\x64\nvsdk_ngx_s.lib d3d11.lib dxgi.lib d3dcompiler.lib advapi32.lib user32.lib ole32.lib ^
   /Fe:dxgi.dll /link /DEF:dxgi.def /IMPLIB:dxgi_impl.lib
set "RC=%ERRORLEVEL%"
rem Never leave compiler intermediates behind (binaries are git-ignored as well).
del /q *.obj dxgi_impl.lib dxgi_impl.exp 2>nul
exit /b %RC%
