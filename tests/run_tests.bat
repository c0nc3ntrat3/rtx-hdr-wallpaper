@echo off
setlocal EnableExtensions
set "ROOT=%~dp0.."
cd /d "%ROOT%" || exit /b 1

call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (
    echo [run_tests] failed to initialize the MSVC x64 toolchain
    exit /b 1
)

set "TAG=rtxhdr_run_tests_%RANDOM%%RANDOM%"
set "LOG_TP=%TEMP%\%TAG%_test_proxy_build.log"
set "LOG_PANEL_TEST=%TEMP%\%TAG%_test_panel_build.log"
set "LOG_PROXY_BUILD=%TEMP%\%TAG%_proxy_build.log"
set "LOG_PANEL_BUILD=%TEMP%\%TAG%_panel_build.log"
set "RC=0"

call :build_test_proxy
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :finish
call :run_test_proxy
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :finish

call :build_test_panel
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :finish
call :run_test_panel
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :finish

call :build_proxy
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :finish

call :build_panel
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :finish

:finish
call :cleanup
if "%RC%"=="0" echo [run_tests] ALL PASSED
if not "%RC%"=="0" echo [run_tests] FAILED with exit code %RC%
exit /b %RC%

:: ---------------------------------------------------------------- test_proxy
:build_test_proxy
echo [1/6] compile tests\test_proxy.cpp with /W4
cl /nologo /W4 /WX /EHsc /O2 /MT /utf-8 /DUNICODE /D_UNICODE ^
   /I src\shared /I src\proxy /Fo:tests\ tests\test_proxy.cpp ^
   d3d11.lib d3dcompiler.lib dxgi.lib dxguid.lib user32.lib ^
   /Fe:tests\test_proxy.exe > "%LOG_TP%" 2>&1
set "RC=%ERRORLEVEL%"
if exist "%LOG_TP%" type "%LOG_TP%"
if not "%RC%"=="0" exit /b %RC%
call :check_warnings "%LOG_TP%" test_proxy
if errorlevel 1 exit /b 1
exit /b 0

:run_test_proxy
echo [2/6] run tests\test_proxy.exe
tests\test_proxy.exe
exit /b %ERRORLEVEL%

:: ---------------------------------------------------------------- test_panel
:build_test_panel
echo [3/6] compile tests\test_panel.cpp with /DRTX_PANEL_TEST /W4
cl /nologo /W4 /WX /EHsc /O2 /MT /utf-8 /DUNICODE /D_UNICODE /DRTX_PANEL_TEST ^
   /I src\panel /I src\shared /Fo:tests\ tests\test_panel.cpp ^
   src\panel\panel_config.cpp src\panel\panel_display.cpp src\panel\panel_canvas.cpp ^
   src\panel\panel_render.cpp src\panel\panel_overlay.cpp src\panel\panel_main.cpp ^
   /Fe:tests\test_panel.exe > "%LOG_PANEL_TEST%" 2>&1
set "RC=%ERRORLEVEL%"
if exist "%LOG_PANEL_TEST%" type "%LOG_PANEL_TEST%"
if not "%RC%"=="0" exit /b %RC%
call :check_warnings "%LOG_PANEL_TEST%" test_panel
if errorlevel 1 exit /b 1
exit /b 0

:run_test_panel
echo [4/6] run tests\test_panel.exe
tests\test_panel.exe
exit /b %ERRORLEVEL%

:: ---------------------------------------------------------------- production builds
:build_proxy
echo [5/6] build src\proxy\build.bat and check /W4 warnings
call src\proxy\build.bat > "%LOG_PROXY_BUILD%" 2>&1
set "RC=%ERRORLEVEL%"
if exist "%LOG_PROXY_BUILD%" type "%LOG_PROXY_BUILD%"
if not "%RC%"=="0" exit /b %RC%
call :check_warnings "%LOG_PROXY_BUILD%" proxy
if errorlevel 1 exit /b 1
exit /b 0

:build_panel
echo [6/6] build src\panel\build.bat and check /W4 warnings
call src\panel\build.bat > "%LOG_PANEL_BUILD%" 2>&1
set "RC=%ERRORLEVEL%"
if exist "%LOG_PANEL_BUILD%" type "%LOG_PANEL_BUILD%"
if not "%RC%"=="0" exit /b %RC%
call :check_warnings "%LOG_PANEL_BUILD%" panel
if errorlevel 1 exit /b 1
exit /b 0

:: ---------------------------------------------------------------- helpers
:check_warnings
findstr /I /C:"warning C" "%~1" >nul
if not errorlevel 1 (
    echo [run_tests] compiler warning detected in %~2 build
    exit /b 1
)
findstr /I /C:"warning LNK" "%~1" >nul
if not errorlevel 1 (
    echo [run_tests] linker warning detected in %~2 build
    exit /b 1
)
exit /b 0

:cleanup
echo [cleanup] removing temporary test binaries, objects and data directories
del /q tests\test_*.exe 2>nul
del /q tests\*.obj 2>nul
for /d %%D in (tests\test_panel_tmp_data*) do rmdir /s /q "%%D" 2>nul
del /q "%LOG_TP%" "%LOG_PANEL_TEST%" "%LOG_PROXY_BUILD%" "%LOG_PANEL_BUILD%" 2>nul
exit /b 0
