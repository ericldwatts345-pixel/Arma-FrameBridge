# Building Arma FrameBridge

Start with a clean checkout of the `v1.1` tag. Use llvm-mingw 20261006 UCRT x86_64 on PATH and Python 3.10 or newer. Point `STREAMLINE` to the extracted Streamline 2.14.16 SDK root and `FFX` to the FidelityFX 2.4.0 `Kits/FidelityFX` directory. The [build workflow](../.github/workflows/build.yml) records the compiler and SDK archive pins. AMD headers are listed in [fsr_sdk_headers.sha256](../helper/fsr_sdk_headers.sha256).

## Build and test

```powershell
.\build.bat
.\helper\build_helper.bat
python -B tools/check_pair.py --strict --report build/pair-check.json
python -B tests/run.py cpu
python -B tests/run.py warp
python -B tests/run.py gpu
```

Run commands separately and stop on failure. `build.bat test` builds the proxy and runs the CPU and hardware tests together. WARP is a separate software D3D11 pass. The generator compiles 40 programs with Windows `d3dcompiler_47.dll`. The reference compiler file version is 10.0.26100.10248. Different compiler bytes can affect reproduction. Strict checking requires both hashes to match. Inspect `build/pair-check.json` for the release tag, protocol, compiler version and both binary hashes.

## Vendor tests and player package

Close the game before running vendor tests. They display synthetic scenes in foreground windows and use the newly built helper. Supply a trusted release ZIP for the pinned vendor libraries and license files. The fixture checks those files and preserves logs under `build`.

```powershell
.\build_gpu_tests.bat
python -B tests/run_vendor.py C:\local\Arma-FrameBridge-v1.1.zip --suite smoke
```

Other suites are `world`, `switch`, `failure`, `fsr` and `multi`. Only run suites the hardware supports. To rebuild a personal ZIP, choose a new output filename outside the source tree.

```powershell
python -B tools/package.py build ..\Rebuilt.zip --runtime C:\local\Arma-FrameBridge-v1.1.zip
python -B tools/package.py verify ..\Rebuilt.zip
python -B tests/package_test.py --archive ..\Rebuilt.zip
```

## Source snapshots

Run `python -B tools/source_archive.py build ..\Local-source.zip` in a clean checkout to create a snapshot with a revision and per-file hashes. Run `python -B tools/source_archive.py check-tree` inside the extracted snapshot to verify it. GitHub's automatic source downloads omit `source.json`. For verified packaging, use the Git checkout or a snapshot created with the script.

See [verification and release boundaries](testing.md#verification-and-release-boundaries) for the automated release checks.

