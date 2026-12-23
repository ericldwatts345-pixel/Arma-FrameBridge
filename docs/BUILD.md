# Building Arma FrameBridge

Use llvm-mingw 20261006 UCRT x86_64 on PATH and Python 3.10 or newer. Point `STREAMLINE` to the extracted Streamline 2.14.16 SDK root and `FFX` to the FidelityFX 2.4.0 `Kits/FidelityFX` directory. The [build workflow](../.github/workflows/build.yml) records the compiler and SDK archive pins. AMD headers are listed in [fsr_sdk_headers.sha256](../helper/fsr_sdk_headers.sha256). The source ZIP includes the shader sources, generator, checks, tests and packaging tools. It excludes vendor binaries, SDKs, personal captures and logs.

```powershell
# From the extracted source only
python -B tools/source_archive.py check-tree
# From either a checkout or a checked source tree
.\build.bat
.\helper\build_helper.bat
python -B tools/check_pair.py --strict --report build/pair-check.json
python -B tests/run.py cpu
python -B tests/run.py warp
python -B tests/run.py gpu
```

Run commands separately and stop on failure. `build.bat test` builds the proxy and runs the CPU and hardware tests together. WARP is a separate software D3D11 pass. The generator compiles 35 programs with Windows `d3dcompiler_47.dll`. The reference compiler file version is 10.0.26100.10248. Different compiler bytes can affect reproduction. A normal candidate check reports differences for each binary. Strict checking requires both hashes to match. Keep the private release pins intact when investigating a mismatch.

For vendor tests, close the game. These tests display synthetic scenes in foreground test windows. They use the newly built helper. Supply a local trusted compatible package with the pinned runtime libraries for the pinned libraries and license files. The fixture verifies the sources and preserves logs under `build`.

```powershell
.\build_gpu_tests.bat
python -B tests/run_vendor.py C:\local\Arma-FrameBridge-v1.0.zip --suite smoke
```

Other suites are `world`, `switch`, `failure`, `fsr` and `multi`. Only run suites the hardware supports. To rebuild a personal ZIP, choose a new output filename outside the source tree.

```powershell
python -B tools/package.py build ..\Rebuilt.zip --runtime C:\local\Arma-FrameBridge-v1.0.zip
python -B tools/package.py verify ..\Rebuilt.zip
python -B tests/package_test.py --archive ..\Rebuilt.zip
```

The source snapshot can be created from a clean local checkout with `python -B tools/source_archive.py build ..\Local-source.zip`. GitHub push and PR checks have read-only access. Manual package validation and isolated release jobs require an explicitly approved revision and distribution permission. Distribution jobs require explicit approval and operate only on the approved revision. See [verification and release boundaries](testing.md#verification-and-release-boundaries).

