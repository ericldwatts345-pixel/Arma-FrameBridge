@echo off
setlocal
cd /d "%~dp0"
if "%CC%"=="" set "CC=x86_64-w64-mingw32-clang"
if not exist build mkdir build
call compile_world.bat || exit /b 1
set "FLAGS=-O2 -static -DREAL_BRIDGE -DWORLD_EMBEDDED"
set "SRC=tests/bridgelive_test.c fgbridge.c fgpanel.c armarender.c -ld3d11 -ldxgi -lgdi32"
"%CC%" %FLAGS% -o build/real.exe %SRC% || exit /b 1
"%CC%" %FLAGS% -DSAMPLING -o build/realsample.exe %SRC% || exit /b 1
"%CC%" %FLAGS% -DTEST_1440P -o build/real1440.exe %SRC% || exit /b 1
