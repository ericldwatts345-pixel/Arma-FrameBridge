@echo off
rem Builds dinput8.dll of "Upscaling and Framegen for Arma 3" (and with "build.bat test" also runs the tests).
rem Needs llvm-mingw 20261006 (UCRT, x86_64 host), its bin folder on PATH. See README.md.
setlocal
cd /d "%~dp0"
if "%CC%"=="" set "CC=x86_64-w64-mingw32-clang"
if "%WINDRES%"=="" set "WINDRES=x86_64-w64-mingw32-windres"
if not exist build mkdir build

call compile_world.bat || exit /b 1
rem dinput8.rc: the version resource (Properties > Details)
"%WINDRES%" -O coff -o build/dinput8_res.o dinput8.rc || exit /b 1
rem --no-insert-timestamp keeps the build reproducible: the same compiler gives the same file; not stripped (see dinput8.rc)
"%CC%" -O2 -Wall -Wextra -DWORLD_EMBEDDED -DFGB_RELEASE -shared -static -Wl,--no-insert-timestamp -o build/dinput8.dll proxy.c bridgeprobe.c fgbridge.c fgpanel.c armarender.c build/dinput8_res.o dinput8.def shader_programs.c -lgdi32 || exit /b 1
echo built build\dinput8.dll

if "%~1"=="" exit /b 0
if /i "%~1"=="test" goto suite
if /i "%~1"=="cpu" goto suite
if /i "%~1"=="warp" goto suite
if /i "%~1"=="gpu" goto suite
echo Usage: build.bat [cpu^|warp^|gpu^|test]
exit /b 2
:suite
python -B tests\run.py %1 || exit /b 1
exit /b 0
