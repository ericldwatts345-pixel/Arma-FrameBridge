# Arma FrameBridge

**[Download v1.1 for Arma 3](https://github.com/ericldwatts345-pixel/Arma-FrameBridge/releases/download/v1.1/Arma-FrameBridge-v1.1.zip)** · [What changed](CHANGELOG.md#v11)

Version 1.1 improves motion tracking inside vehicles and around moving soldiers, optics, and thin branches. F11 keeps FPS and frame times visible when a warning appears.

## Graphics card support

FrameBridge requires DirectX 12 feature level 12_0 or higher. The table shows expected features by GPU family. So far, [FrameBridge testing](docs/testing.md) covers the **GeForce RTX 5070**.

| Graphics card | Upscaling | Frame generation |
| --- | --- | --- |
| NVIDIA GeForce RTX 50 series | DLSS or FSR | DLSS up to 4x or FSR 2x |
| NVIDIA GeForce RTX 40 series | DLSS or FSR | DLSS 2x or FSR 2x |
| NVIDIA GeForce RTX 20 and 30 series | DLSS or FSR | FSR 2x |
| AMD Radeon RX 5000, 6000, 7000 and 9000 series | FSR | FSR 2x |

## Install

1. Download **Arma-FrameBridge-v1.1.zip** from the [v1.1 release](https://github.com/ericldwatts345-pixel/Arma-FrameBridge/releases/tag/v1.1). Close Arma 3 and wait for `helper64.exe` to exit.
2. In Steam, right-click **Arma 3** and select **Manage > Browse local files**.
3. Open the ZIP. Drag **dinput8.dll** and the **FrameBridge** folder into the folder containing **arma3_x64.exe**.

**Upgrading?** Follow [Uninstall](#uninstall) first. Install the new DLL and folder together. Never overwrite another mod's DLL or merge folders. To keep your settings, restore only `FrameBridge/settings.txt` from your backup.

## Usage

1. Launch 64-bit Arma 3 with **BattlEye disabled**. Use FrameBridge only in local single-player or the editor.
2. In Arma's video settings, set **Sampling** to **100%** and turn **FSAA** and **PPAA** off.
3. Press **F11** in-game to open FrameBridge. Choose your upscaler and adjust frame generation and sharpening. Check the panel to see which settings are active.

If F11 reports that automatic Sampling is unavailable, set **Sampling** in Arma's video settings. Use **100%** for DLAA or Native AA. The warning stays below the live readings.

**Game** counts rendered frames. **Shown** includes generated frames. FSR frame generation displays an estimate (**Est.**). **Game P99** is the 99th percentile of the last 120 game frame times in milliseconds. Lower values mean shorter delays on the slower frames.

## Recommended settings

If your GPU supports both, try **NVIDIA DLSS** and **AMD FSR** in the same mission. Change **Upscaler** in **F11** and wait for the switch to finish. Restart Arma 3 if the panel still says the change will apply at the next start.

- **Super Resolution** — **DLAA** for NVIDIA DLSS or **Native AA** for AMD FSR
- **Frame Generation** — Try **2x** if available.
- **Motion Vectors** — Use **World**. **Full** and **Fast** are untested.
- **Sharpness** — **Off**
- **V-Sync** — **On**

**Auto setup** can select Full motion and Medium sharpness. Check these two settings after using it.

For a visual issue, enable **Capture History** in F11, wait for **Ready**, then press **Scroll Lock** just after it happens. Leave recording off for normal play. See the [capture guide](docs/testing.md#recording-a-problem) for storage limits and what the files show.

## Uninstall

1. Close Arma 3 and wait for `helper64.exe` to exit.
2. Move the **FrameBridge** folder and its matching **dinput8.dll** to an empty backup folder outside Arma 3. This keeps your settings for later.

## What's improved over the original?

FrameBridge builds on JSa25's original [Arma 3 Upscaling & Frame Generation](https://github.com/JSa25/Arma3UpscalingFramegen) mod.

### Visual quality

- Reduced ghosting around weapons, vehicles and moving objects.
- Improved clarity when aiming through scopes and optics.
- Better motion tracking for helicopters, rotor blades and vehicle interiors.
- Reduced smearing around trees, power lines and objects against the sky.
- Improved image stability when zooming and turning the camera.
- Better separation of the HUD from the game world.

### Performance

- Added a third motion tracking mode, **World** — up from the original two.
- Reduced unnecessary GPU workload and video memory usage.
- Reduced CPU overhead during frame generation.
- Improved frame pacing for smoother gameplay.
- Precompiled 40 shaders to reduce startup processing.
- Eliminated unnecessary rendering work when upscaling and frame generation are disabled.

### Stability and usability

- Improved recovery from freezes and rendering failures.
- Fixed settings resetting between game launches.
- Improved switching between DLSS and FSR.
- Fixed issues with mouse and keyboard input during shutdown.
- Improved map handling with frame generation enabled.
- Updated the F11 menu to show which settings are actually active.
- Added built-in benchmarking and diagnostic recording.
