@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d "%~dp0"
cl /nologo /EHsc /O2 /LD /utf-8 /I . /I ..\..\sdk\include dxgi_proxy.cpp ngx_hdr.cpp ^
   ..\..\sdk\lib\x64\nvsdk_ngx_s.lib d3d11.lib dxgi.lib d3dcompiler.lib advapi32.lib user32.lib ole32.lib ^
   /Fe:dxgi.dll /link /DEF:dxgi.def /IMPLIB:dxgi_impl.lib
