# Building World 23

Use a Windows x64 build environment with Direct3D 11/12 and the pinned llvm-mingw 20261006 UCRT x86_64 toolchain on PATH. The inherited workflow identifies the download URLs and hashes.

1. Run `build.bat` in the repository root. It compiles the embedded World compute shaders and creates `build/dinput8.dll`.
2. For the helper, unpack NVIDIA Streamline SDK 2.14.16 and AMD FSR SDK 2.4.0 headers. Set `STREAMLINE` to the unpacked Streamline SDK root, and `FFX` to the AMD SDK's `Kits/FidelityFX` directory. See `helper/build_helper.bat` and `helper/fsr_sdk_headers.sha256`.
3. Run `helper\build_helper.bat` to create `helper/build/helper64.exe`.
4. Compare the SHA-256 of each output to the corresponding root checksum file. Use the two matching binaries together.
5. Run `build.bat test` and `build_gpu_tests.bat` on a Windows system with a compatible GPU. These synthetic tests do not establish real-world game performance or image quality.

The source archive and supplied binaries were checked against their hashes before this release. A new Windows compilation and in-game test were not performed in this workspace; the inherited CI job is provided for independent reproduction.

Do not commit proprietary SDK DLLs, build outputs or local game diagnostics into the source tree. The ready-to-install release package contains the supplied runtime files and associated notices.
