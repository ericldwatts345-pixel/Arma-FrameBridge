@echo off
setlocal
cd /d "%~dp0"
if "%CC%"=="" set "CC=x86_64-w64-mingw32-clang"
if not exist build mkdir build
"%CC%" -O2 -Wall -Wextra -static -o build/compile_world.exe compile_world.c -lgdi32 || exit /b 1
build\compile_world.exe || exit /b 1
