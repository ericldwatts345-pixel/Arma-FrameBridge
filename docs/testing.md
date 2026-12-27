# Arma FrameBridge test notes

## What has been tested

The development system runs Windows build 26300 with a GeForce RTX 5070. Arma 3 version 2.22 with PE timestamp `6B23F301` uses manual Sampling. Automatic engine resizing requires the verified layout with timestamp `6ABB7A6F` and matching method, slot and live object checks.

The v1.1 checks run outside the game. The gameplay observations below come from earlier development builds. A controlled in-game comparison of the final release is still outstanding.

| Environment | Configuration and scene | Evidence and boundary |
|---|---|---|
| v1.1 CPU | Protocol and settings, mocked queue failures, delayed helper, packaging, shaders and parsing | 9 checks passed, including recovery from a late native FSR frame and rejection of incomplete GPU work. |
| v1.1 D3D11 | RTX 5070 and Windows WARP. Includes image sequences and depth mapping up to 3840 × 2160 | 8 hardware checks and 5 software checks passed. The F11 test checks for visible text, clipping and overlapping fields at 720p, 1080p, 1440p and 2160p. |
| Earlier development gameplay | Native 2560 × 1440, World motion, 13 bursts and 1,059 real frames | All bursts report a 2× request and one extra frame in their metadata. They contain no generated RGB or matched FG-off control. |
| Earlier synthetic DLSS and FSR checks | D3D11 producer and actual D3D12 helper. 1280 × 720 native, 960 × 540 input and 2560 × 1440 World cases | The live harness exercises the renderer and vendor runtimes in foreground test windows. Its input is synthetic. FSR displayed counts are estimates. |
| Other systems | AMD or Intel hardware, RTX 20/30/40, other drivers, HDR, other Arma versions, multiple physical monitors | Untested here. Running AMD FSR on an RTX GPU does not establish AMD hardware compatibility. Unsupported initial swapchain formats remain on the original path. A real buffer resize can leave the mod on native fallback until relaunch. |

## Vehicle and camera observations

In one development session the cabin tracker found a pose for 34,058 of 34,080 interior frames. The counter spans all interiors. It measures tracking availability and cannot establish the appearance of an interpolated frame or isolate a specific vehicle.

A 99-frame outdoor capture showed 24 continuous camera transitions where a change in the near clipping plane disabled depth history. Replaying the recorded camera matrices through the corrected path retained all 24 pairs and still reset on the abrupt change. The automated tests also cover matching depths, mixed edges, visible and hidden poses, lens exclusions and a moving twig across the same change in projection.

## What changed in the image

* Three earlier-development cabin bursts contained 243,089 high-speed vector samples. All agreed with the stationary-world projection to within four pixels. Of these, 242,882 were under opaque overlay pixels. This is consistent with the wrong background motion leaking through small carried surfaces. The recording cannot prove how an interpolated frame looked. A separate fast ground pan was consistent with real camera motion, so the fix avoids a global speed clamp.
* The new carried-surface test deliberately puts fast terrain behind a narrow opening. The old path failed all 5,436 sampled gap pixels. The final test expanded the cases to 10,872 and measured zero wrong vectors, with no changes in ten exclusion cases. The foreground path also tracks the actual raster underlay separately from the filled depth.
* In 27-frame tests, slow foliage and sway had no incorrect sky removals. The fast blade retained 90,428 separations in 99,792 eligible samples. Night-vision and moving-scope tests each kept 9,099 marks. These counts describe the synthetic input layers.
* A native-AA fixture supplies known line widths and subpixel positions at speeds from 0 to 80 pixels per frame. With deliberately erased lines, mean absolute brightness error on the 0–255 scale fell from 39.083 with the earlier recovery filter to 11.839. The unfiltered input scored 43.950. The intact, isolated speckle and glare controls had zero changes greater than two levels. This measures the recovery filter independently of FG. It cannot recover a feature completely missing from the raw image.
* In an isolated shuffled 16,384-object stress test, indexed pairing took 4.58 ms versus 898.30 ms for the exhaustive reference on this run. All 27,136 compared IDs and 2,091 ownership decisions matched. Small identical-coordinate cases can cost more. In a separate 1440p large-lens fixture the median went from 441.7 µs to 385.5 µs with direct output and 368.4 µs without matching history. None of these numbers predict overall game FPS.

## First play test

Use the [single installation guide](../package/README.txt). Keep a known-good backup. Confirm successful initialization and the actual upscaler and FG backend in the log. Leave other settings fixed between passes. Start at 100% Sampling, World motion, native AA and sharpening off. F11 **Auto setup** is a hardware recommendation that can switch to Full and Medium. It is distinct from the shipped profile. Back up and restore settings.txt manually when upgrading.

1. With capture history off, fly the same daylight passenger route. Watch the rotor against the sky and trees, then look across the door strut, pilot and seats. Compare the same camera movements with FG off and 2×. Brief high-speed blades may still break up.
2. Walk beside a moving escort, switch weapons, enter and leave the optic, and pan past wire and vehicle antennas in both directions. Repeat a short section at night. Include one fast turn into glare.
3. Open and close the Zeus map and pan it. Check text, cursor, compass, the first moving frame after close and whether F11 returns input. If the game reports that automatic Sampling is unavailable, change Sampling in Arma. Try 75%, then return to 100%.
4. Ride in a tracked vehicle as a passenger. Look across the seats and windows while turning the camera. Check the movement outside and any bright trails left by passing lights.

## Recording a problem

Enable **F11 → Capture History**, wait for **Ready**, then press **Scroll Lock** or **Ctrl+Shift+F10** just after the issue. Allow the save to finish. Each burst can contain up to 96 previous frames, three following frames and six native images. Use an external high-frame-rate recording if the artifact only appears on generated frames. Turn Capture History off for performance measurements.

FrameBridge permits 12 history requests per run and up to 16 GiB of World 24 captures across runs, with a 2 GiB free-space reserve. Both capture modes share the disk budget. If the limit is reached, close the game and move older `World24-*` folders outside the Arma 3 directory. FrameBridge leaves earlier captures in place.

`World24-*` folders contain `capture-status.txt` after completion. A partial or missing marker warrants checking files before analysis. Rolling captures include `timeline.csv`, `layers.bin`, `decisions.bin`, `inputs.bin`, raw frames and previews when available. Prior-mode samples require a recent switch and valid, contiguous history. Quotas can shorten captures. Ctrl+Shift+F9 records cropped layers separately. See the [benchmark reference](benchmark.md) and [issue template](../.github/ISSUE_TEMPLATE/rendering.md). Review images and logs for private data before sharing.

## Verification and release boundaries

The release pair is pinned in `dinput8.dll.sha256` and `helper64.exe.sha256`. Run `python -B tools/check_pair.py --strict` after building both files. The report identifies the current release tag and PE versions separately from the historical review and Workshop metadata. Tag and release builds check both hashes. The package verifier reassembles and compares every entry. The player ZIP contains the mod and README. The optional source snapshot stores its revision and per-file hashes in `source.json`.

To verify a downloaded player ZIP, run `Get-FileHash .\Arma-FrameBridge-v1.1.zip -Algorithm SHA256` and compare the result with `Arma-FrameBridge-v1.1.zip.sha256` on the [release page](https://github.com/ericldwatts345-pixel/Arma-FrameBridge/releases/tag/v1.1).

The [workflow](../.github/workflows/build.yml) pins actions to full commits. Push and PR builds have read-only repository access. The optional distribution jobs require an approved revision and vendor source. Automated attachment requires a matching artifact digest and successful attestation. Manually uploaded assets can be checked with the published checksum and [reproduction steps](BUILD.md). See the [license](../LICENSE) before distributing any files.
