@echo off
rem Builds helper\build\helper64.exe of "Upscaling and Framegen for Arma 3" (it ships in the same release as dinput8.dll).
rem Needs llvm-mingw 20261006 (UCRT, x86_64 host), its bin folder on PATH, and two sets of headers (not in this repository):
rem   STREAMLINE: NVIDIA's Streamline SDK 2.14.16 unpacked (github.com/NVIDIA-RTX/Streamline, release v2.14.16,
rem               streamline-sdk-v2.14.16.zip, SHA-256 32041e51db0cab709a271b72a352281b690c2abbd669a827809401a5dd23956b)
rem   FFX:        AMD FSR SDK 2.4.0's Kits\FidelityFX folder (github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK, tag v2.4.0,
rem               commit 7539ae8b; the headers used are listed with their SHA-256 in fsr_sdk_headers.sha256)
setlocal
cd /d "%~dp0"
if "%STREAMLINE%"=="" (echo Set STREAMLINE to the unpacked Streamline SDK 2.14.16 folder first. & exit /b 1)
if not exist "%STREAMLINE%\include\sl.h" (echo sl.h not found in "%STREAMLINE%\include". & exit /b 1)
if "%FFX%"=="" (echo Set FFX to the AMD FSR SDK 2.4.0 Kits\FidelityFX folder first. & exit /b 1)
if not exist "%FFX%\api\include\ffx_api.h" (echo ffx_api.h not found in "%FFX%\api\include". & exit /b 1)
set FI=-I"%FFX%\api\include" -I"%FFX%\upscalers\include" -I"%FFX%\framegeneration\include"
if not exist build mkdir build
rem fgb_proto.h (the block shared with dinput8.dll) and version.h are in the repository root
x86_64-w64-mingw32-clang -O2 -Wall -Wextra -I.. -c -o build\helper64.o helper64.c || exit /b 1
x86_64-w64-mingw32-clang++ -O2 -Wall -Wno-unused-parameter -std=c++17 -I.. -I"%STREAMLINE%\include" %FI% -c -o build\present12.o present12.cpp || exit /b 1
x86_64-w64-mingw32-clang++ -O2 -Wall -Wno-unused-parameter -std=c++17 -Wno-unknown-pragmas -I.. %FI% -c -o build\ffx12.o ffx12.cpp || exit /b 1
x86_64-w64-mingw32-windres -I .. -O coff -o build\helper64_res.o helper64.rc || exit /b 1
rem --no-insert-timestamp keeps the build reproducible: the same compiler gives the same file
x86_64-w64-mingw32-clang++ -s -Wl,--no-insert-timestamp -o build\helper64.exe build\helper64.o build\present12.o build\ffx12.o build\helper64_res.o -ld3d11 -ld3d12 -ldxgi -ldxguid -lwintrust -lshell32 || exit /b 1
echo built helper\build\helper64.exe
