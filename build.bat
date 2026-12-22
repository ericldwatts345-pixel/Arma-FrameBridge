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
"%CC%" -O2 -Wall -Wextra -DWORLD_EMBEDDED -shared -static -Wl,--no-insert-timestamp -o build/dinput8.dll proxy.c update.c bridgeprobe.c fgbridge.c fgpanel.c armarender.c build/dinput8_res.o dinput8.def -lgdi32 || exit /b 1
echo built build\dinput8.dll

if /i not "%~1"=="test" exit /b 0
rem the tests run the mod's glue on a real Direct3D 11 device with a stubbed helper (a GPU is needed)
rem camera precision and weapon highlight reconstruction
"%CC%" -O2 -Wall -static -o build/render_test.exe tests/render_test.c -ld3d11 -lgdi32 || exit /b 1
build\render_test.exe || (echo render_test FAILED & exit /b 1)
"%CC%" -O2 -Wall -static -DWORLD_EMBEDDED -o build/world_test.exe tests/world_test.c -ld3d11 -lgdi32 || exit /b 1
build\world_test.exe || (echo world_test FAILED & exit /b 1)
rem helper startup failure, shutdown and repeated process replacement
"%CC%" -O2 -Wall -static -o build/helper_lifecycle_test.exe tests/helper_lifecycle_test.c -lgdi32 || exit /b 1
build\helper_lifecycle_test.exe || (echo helper_lifecycle_test FAILED & exit /b 1)
rem the self-update (update.c) on throwaway folders
"%CC%" -O2 -Wall -Wextra -static -o build/selfupd_test.exe tests/selfupd_test.c || exit /b 1
build\selfupd_test.exe > build\selfupd_test.txt || (echo selfupd_test FAILED & exit /b 1)
"%CC%" -O2 -Wall -static -o build/bridgeprobe_test.exe tests/bridgeprobe_test.c fgbridge.c fgpanel.c armarender.c -ld3d11 -ldxgi -ldxguid -lgdi32 || exit /b 1
build\bridgeprobe_test.exe > build\bridgeprobe_test.txt || (echo bridgeprobe_test FAILED & exit /b 1)
"%CC%" -O2 -Wall -Wextra -static -o build/armarender_test.exe tests/armarender_test.c || exit /b 1
build\armarender_test.exe || (echo armarender_test FAILED & exit /b 1)
"%CC%" -O2 -Wall -static -o build/bridgelive_test.exe tests/bridgelive_test.c fgpanel.c armarender.c -ld3d11 -ldxgi -lgdi32 || exit /b 1
build\bridgelive_test.exe > build\bridgelive_test.txt || (echo bridgelive_test FAILED & exit /b 1)
"%CC%" -O2 -Wall -static -DSAMPLING -o build/bridgelive_sampling.exe tests/bridgelive_test.c fgpanel.c armarender.c -ld3d11 -ldxgi -lgdi32 || exit /b 1
build\bridgelive_sampling.exe > build\bridgelive_sampling.txt || (echo bridgelive_test SAMPLING FAILED & exit /b 1)
echo all tests passed
