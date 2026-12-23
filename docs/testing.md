# World 24 test notes

## What has been tested

The local system has Windows build 26300, GeForce RTX 5070 with 12,227 MiB reported by the driver, and NVIDIA driver 617.42. The installed Arma executable reports 2.22 and PE timestamp `6B23F301`. The World 24 tests use synthetic scenes outside the game. A controlled, recorded Arma 3 play test is still needed. The local game build uses manual Sampling. Automatic engine resizing remains restricted to the verified layout with timestamp `6ABB7A6F` and matching method, slot and live object checks.

| Environment | Configuration and scene | Evidence and boundary |
|---|---|---|
| Prior World 23 gameplay | Native 2560 × 1440, World motion, 13 retained bursts and 1,059 real frames | All bursts report a 2× request and one extra frame in their metadata. The latest log confirms the backend for that run. Earlier logs were unavailable. No generated RGB or matched FG-off control was present. |
| World 24 CPU | Protocol and settings, mocked queue failures, delayed helper, installer, shaders, parser | 9 checks. Includes 768,000 option round trips, both binary identities, stale protocol and a stalled GPU dependency with no outstanding CPU frame. |
| D3D11 hardware and software | RTX 5070 and Windows WARP. Includes small deterministic image sequences and depth mapping up to 3840 × 2160 | 6 hardware checks including native and 75% live stubs, plus 3 WARP checks. No pixel mismatches in the seven depth fixtures. These are component tests. |
| Synthetic DLSS and FSR | D3D11 producer and actual D3D12 helper. 1280 × 720 native and 960 × 540 input smoke cases. 2560 × 1440 World, FG off/on, menus, camera motion, overlays, restart and failure cases | The live harness exercises the renderer and vendor runtimes in foreground test windows. Its input is synthetic. Check individual logs before interpreting displayed counts. FSR counts are estimates. |
| Other systems | AMD or Intel hardware, RTX 20/30/40, other drivers, HDR, other Arma versions, multiple physical monitors | Untested here. Running AMD FSR on an RTX GPU does not establish AMD hardware compatibility. Unsupported initial swapchain formats remain on the original path. A real buffer resize can leave the mod on native fallback until relaunch. |

## Subsequent gameplay observation

After the synthetic tests, the repository owner reported playing World 24 for several hours. Overall player-facing behavior was largely unchanged or better than World 23. They also tried FSR and reported that with reconstruction and frame generation enabled, helicopter motion looked as clean as if frame generation were disabled. This is an informal observation; no matching logs, capture sequence, settings record or FPS measurements were supplied for this report. It does not establish universal compatibility or quantify the change.

## What changed in the image

* Three World 23 cabin bursts contained 243,089 high-speed vector samples. All agreed with the stationary-world projection to within four pixels. Of these, 242,882 were under opaque overlay pixels. This is consistent with the wrong background motion leaking through small carried surfaces. The recording cannot prove how an interpolated frame looked. A separate fast ground pan was consistent with real camera motion, so the fix avoids a global speed clamp.
* The new carried-surface test deliberately puts fast terrain behind a narrow opening. The old path failed all 5,436 sampled gap pixels. The final test expanded the cases to 10,872 and measured zero wrong vectors, with no changes in ten exclusion cases. The foreground path also tracks the actual raster underlay separately from the filled depth.
* In 27-frame tests, slow foliage and sway had no incorrect sky removals. The fast blade retained 90,428 separations in 99,792 eligible samples. Night-vision and moving-scope tests each kept 9,099 marks. These counts describe the synthetic input layers.
* A native-AA fixture supplies known line widths and subpixel positions at speeds from 0 to 80 pixels per frame. With deliberately erased lines, mean absolute brightness error on the 0–255 scale fell from 39.083 with the earlier recovery filter to 11.839. The unfiltered input scored 43.950. The intact, isolated speckle and glare controls had zero changes greater than two levels. This measures the recovery filter independently of FG. It cannot recover a feature completely missing from the raw image.
* In an isolated shuffled 16,384-object stress test, indexed pairing took 4.58 ms versus 898.30 ms for the exhaustive reference on this run. All 27,136 compared IDs and 2,091 ownership decisions matched. Small identical-coordinate cases can cost more. In a separate 1440p large-lens fixture the median went from 441.7 µs to 385.5 µs with direct output and 368.4 µs without matching history. None of these numbers predict overall game FPS.

## First play test

Use the [single installation guide](../package/README.txt). Keep a known World 23 backup. Confirm the log names World 24 and the actual upscaler and FG backend. Leave other settings fixed between passes. Start at 100% Sampling, World motion, native AA and sharpening off. F11 **Auto setup** is a hardware recommendation that can switch to Full and Medium. It is distinct from the shipped profile. A valid existing settings file is preserved.

1. With capture history off, fly the same daylight passenger route. Watch the rotor against the sky and trees, then look across the door strut, pilot and seats. Compare the same camera movements with FG off and 2×. Brief high-speed blades may still break up.
2. Walk beside a moving escort, switch weapons, enter and leave the optic, and pan past wire and vehicle antennas in both directions. Repeat a short section at night. Include one fast turn into glare.
3. Open and close the Zeus map and pan it. Check text, cursor, compass, the first moving frame after close and whether F11 returns input. If the game reports that automatic Sampling is unavailable, change Sampling in Arma. Try 75%, then return to 100%.
4. Enable **F11 → Capture History** only when recording. Wait for it to warm up. Press Scroll Lock or Ctrl+Shift+F10 just after the issue and allow the save to finish. Capture a separate run for performance. Use an external high-frame-rate recording if the artifact only appears on generated frames.

`World24-*` folders contain `capture-status.txt` after completion. A partial or missing marker warrants checking files before analysis. Rolling captures include `timeline.csv`, `layers.bin`, `decisions.bin`, `inputs.bin`, raw frames and previews when available. Prior-mode samples require a recent switch and valid, contiguous history. Quotas can shorten captures. Ctrl+Shift+F9 records cropped layers separately. See the [benchmark reference](benchmark.md) and [issue template](../.github/ISSUE_TEMPLATE/rendering.md). Review images and logs for private data before sharing.

## Verification and release boundaries

The exact pair is pinned in `dinput8.dll.sha256` and `helper64.exe.sha256`. The package manifest includes the reference source revision, the reviewed public revision and tag, the World number, update sequence, wire protocol and PE version. The old Workshop sequence does not enable updates. A source build can be checked without executing a downloaded game mod. A candidate hash mismatch is reported separately for each image. Tag and release builds use strict matching. Archives require a complete local reassembly and a byte comparison of every entry.

No remote release, attestation or publication was performed during the original local validation. The repository source update is distinct from a binary release. The workflow pins checkout, upload, download and attest to full commits. Push and PR builds have read-only repository access. A manual validation for the authorized revision can check the ZIP without publication. Publishing would require written permission, an approved exact revision, approved vendor source, and an eligible repository. The release and provenance jobs remain separately gated. A failed provenance check prevents attachment, and existing assets are never overwritten. See [GitHub’s action hardening guidance](https://docs.github.com/en/actions/reference/security/secure-use) and [artifact attestation requirements](https://docs.github.com/en/actions/concepts/security/artifact-attestations).
