# Arma FrameBridge

NVIDIA DLSS / DLAA, AMD FidelityFX Super Resolution (FSR), and frame generation for Arma 3 on Windows x64.

**Public release v1.0** · Internal version 1.0.1 beta · Bridge protocol 4

Arma FrameBridge is a substantial rework of the renderer bridge, motion reconstruction, presentation lifecycle, diagnostics, and packaging. It builds on JGdaCaesar’s original Arma 3 upscaling and frame generation mod.

## Download status

Download **Arma-FrameBridge-v1.0-DragDrop.zip** from [v1.0](../../releases/tag/v1.0). The release includes the complete verified Windows x64 installation package and its checksum.

Do not mix DLLs, helpers, or runtime folders from different builds. GitHub’s automatic source archives are not installable game packages.

## Features

- NVIDIA DLSS upscaling and DLAA, plus AMD FSR upscaling and native AA.
- NVIDIA and AMD frame generation backends, selected according to hardware and runtime capability.
- Fast, Full, and World motion reconstruction, including camera, object, foreground, and sky handling.
- In-game F11 controls for reconstruction, frame generation, motion, sharpening, and pacing.
- Controlled native fallback, helper recovery, and optional diagnostic captures.

The game remains Direct3D 11. A proxy captures real rendered frames, depth, and motion information, then hands the reconstructed inputs to a separate Direct3D 12 helper for vendor processing and presentation. Generated frames improve perceived motion smoothness; they do not increase Arma’s simulation rate.

## Key improvements

| Area | Improvement |
| --- | --- |
| Reliability | Checked queue submissions and GPU retirement, bounded helper recovery, safer input restoration, and continuous presentation during normal restarts. |
| Image quality | Better treatment of cabin gaps, moving foregrounds, thin geometry, sky separation, HUD depth and optics. |
| Performance | Fewer texture copies, less polling, indexed motion pairing, precompiled fixed shaders, and skipped work when features are inactive. |
| Settings | Requested and effective settings tracked separately; safer backend switching; explicit Sampling fallback. |
| Packaging | Verified matching binaries, drag-and-drop installation, removal and rollback; in-game Workshop updater removed. |
| Diagnostics | Optional bounded capture history, producer-indexed benchmarks, and clearer recording completion status. |

The current release implements changes addressing 84 reviewed reliability, performance and maintenance findings. See the [full review matrix](docs/review.md) for the implementation evidence and remaining validation limits.

## Installation

1. Close Arma 3 and its helper. In Steam, right-click Arma 3 and select **Manage > Browse local files**.
2. Open **Copy into Arma 3** in the ZIP. Drag **dinput8.dll** and the **FrameBridge** folder directly beside **arma3_x64.exe**. Keep the ZIP.
3. Launch 64-bit Arma 3 with BattlEye disabled. Use local single-player or the editor only.
4. Set Sampling to 100% and turn FSAA and PPAA off. Press **F11** to check the active settings.

**Upgrading?** Before copying, move both old FrameBridge items to a fresh backup outside the game. Never merge folders or overwrite another mod's DLL. Restore only your saved `FrameBridge/settings.txt`. Manual installation creates no automatic backup.

**Removal** — Extract the full ZIP outside the game and run `Uninstall.cmd` for the default Steam library. See the [installation guide](package/README.txt) for other paths, verification and rollback.

## Compatibility and testing

The documented test machine was a GeForce RTX 5070 (12 GB) on Windows, using Arma 3 2.22. Both DLSS and FSR were exercised in synthetic helper tests. Availability depends on GPU, driver, operating system and SDK capability checks; compatibility with other GPU families or game versions is not yet established by those tests.

The repository owner subsequently played this build for several hours and reported largely unchanged or improved gameplay quality relative to the preceding development build, including particularly clean helicopter presentation with FSR and frame generation enabled. This is qualitative feedback, not a controlled comparison or measured performance result.

Automatic Sampling adjustment is restricted to a validated engine layout. Use Arma’s manual video settings when F11 reports that automatic adjustment is unavailable.

## Documentation

| Document | Purpose |
| --- | --- |
| [Installation and recovery](package/README.txt) | Install, upgrade, rollback, remove, and capture. |
| [Changelog](CHANGELOG.md) | Release changes and upstream lineage. |
| [Testing and compatibility](docs/testing.md) | Test evidence, limits and reproducible in-game checks. |
| [84-finding review](docs/review.md) | Detailed implementation and validation status. |
| [Building from source](docs/BUILD.md) | Compiler, SDKs, tests and packaging. |
| [Benchmark reference](docs/benchmark.md) | Interpret producer, GPU and display measurements. |
| [Historical development notes](docs/DEVELOPMENT-HISTORY.md) | Older development builds, retained for reference only. |

## Credits and license

Original foundation and copyright: **JGdaCaesar** — [Arma3UpscalingFramegen](https://github.com/JSa25/Arma3UpscalingFramegen). The repository owner has confirmed that the original author granted permission to redistribute this modification.

The original [license](LICENSE) remains in force. The source is available for inspection and personal builds; it is not open source. This repository does not grant downstream redistribution rights. Vendor components retain their respective licenses. Arma 3 belongs to Bohemia Interactive. This is an unofficial mod.

**Project direction, modifications, testing and maintenance:** Eric Watts (2026).
