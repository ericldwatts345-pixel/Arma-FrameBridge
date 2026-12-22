# Arma3-DLSS

NVIDIA DLSS and AMD FidelityFX Super Resolution (FSR) upscaling and frame generation for **Arma 3 (Windows x64, Direct3D 11)**.

This is the World 23 modification of JGdaCaesar's Upscaling and Framegen for Arma 3. The repository's first release is tagged **v1.0**; the unchanged binaries identify themselves internally as `1.0.1 beta (local World 23)`.

## Download and install

Download `Arma3-DLSS-v1.0.zip` from [Releases](../../releases). Do not download GitHub's automatic source archives if you just want to play.

1. Close Arma 3 and back up any existing `dinput8.dll` and `FrameBridge` folder.
2. Move the old FrameBridge folder out of the game directory to prevent a stale Workshop update marker from replacing this build.
3. Extract the archive directly into your Arma 3 installation directory beside `arma3_x64.exe`. Preserve the folder structure:

   ```
   Arma 3/
     arma3_x64.exe
     dinput8.dll
     FrameBridge/
       helper64.exe
       settings.txt
       README.txt
       ...runtime DLLs and licenses...
   ```

4. Start 64-bit Arma 3 **without BattlEye**. Use singleplayer, the editor, or servers that do not require BattlEye.
5. Set Sampling to 100%, FSAA and PPAA off in Arma's video options.
6. Press F11 in-game for settings. The supplied configuration selects World motion, native DLAA, sharpening off and 2x frame generation. Check `arma3dlss.log` for World 23.

To uninstall, close the game and use the supplied `FrameBridge/uninstall.bat` or remove this mod's installed DLL and FrameBridge folder; restore your backup if you had a previous version.

## Features and compatibility

| GPU | Upscaling / native AA | Frame generation |
| --- | --- | --- |
| GeForce RTX 50 | DLSS / DLAA | NVIDIA, up to 4x |
| GeForce RTX 40 | DLSS / DLAA | NVIDIA 2x |
| GeForce RTX 20 / 30 | DLSS / DLAA | AMD FSR 2x |
| Other supported DX12 GPUs | AMD FSR | AMD FSR 2x |

Actual availability depends on hardware, drivers and capability checks. Windows 10/11 x64, a recent GPU driver, and Direct3D 12 support are required. Enable hardware-accelerated GPU scheduling for NVIDIA frame generation.

The mod bridges Direct3D 11 game rendering to a Direct3D 12 helper, reconstructs camera and object motion, and supports native-resolution AA, Quality and Performance modes, configurable sharpening, frame caps, V-Sync and an FPS counter. Generated frame rates are not the same as game simulation rates or input responsiveness.

World 23 is a test-derived build with world-depth viewport selection, temporal resets, pose history, foreground/background handling and opt-in diagnostic captures. Artifacts and compatibility issues remain possible.

## Source and development

- Root C and header files: DirectInput forwarding, D3D11 hooks, motion reconstruction, composition, settings and transport.
- `helper/`: the D3D12 helper, NVIDIA Streamline integration, AMD FidelityFX integration.
- `tests/`: synthetic GPU and lifecycle tests.
- `.github/workflows/build.yml`: inherited build and checksum verification workflow.
- [Development history and original technical documentation](docs/DEVELOPMENT-HISTORY.md).
- [Build instructions](docs/BUILD.md).
- [Release notes](docs/RELEASE-v1.0.md).

The two custom binaries must be used as a matching pair. The original checksums are retained in the source tree; the ready-to-install ZIP includes a per-file SHA-256 manifest.

## License and credits

Original foundation: **JGdaCaesar**, Upscaling and Framegen for Arma 3. The original [LICENSE](LICENSE) remains in force; this project is source-available, not open source. Permission to redistribute this modified build was granted by the original author, as confirmed by the repository owner.

NVIDIA, AMD and other third-party components remain under their respective licenses included in the release. Arma 3 belongs to Bohemia Interactive. This is an unofficial modification and is not endorsed by Bohemia Interactive, NVIDIA or AMD.
