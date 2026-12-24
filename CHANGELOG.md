# Arma FrameBridge changelog

## v1.0 · 23 December 2026

Public release `v1.0`. Internal binary version `1.0.1 beta`, Windows file version `1.0.1.24`, bridge protocol `4`, historical Workshop update sequence `2`. `the Build information section of the ZIP README.txt` identifies the exact source revision, proxy and helper hashes. `source.json` identifies the matching source tree.

* The game and helper check queue submission, display and retirement separately. F11 switches can continue presenting game frames during startup. Input returns immediately on shutdown. Abandoned waits, unsupported buffers and partial initialization have explicit fallback paths.
* Corrected below-native depth mapping, pre-draw HUD depth and stencil handling, deferred buffer ownership, repeated-mesh matching, ordered feedback and settings changes at frame boundaries.
* Recovered supported cabin motion across narrow first-person gaps. Tightened recurring sky separation to protect slowly moving vegetation. Added geometry checks for thin wires crossing bright sky.
* Reduced redundant texture copies, startup shader compilation, CPU polling, classification traffic, unused optics storage and work when features are off.
* F11 now separates effective and requested choices. Recording is opt-in and bounded. A completion record, layer counters and producer-indexed benchmark data help distinguish incomplete captures, suspension and estimated displays.
* Removed the in-game updater. Added a verified package, manual installation and removal instructions, source snapshot and independent verification suites. See the [review index](docs/review.md) for individual changes and test boundaries.

## Earlier development baseline

Local revision `37f55d4aa77ac3fa998cea03598b10181369c63c` added zoom-aware motion, crossing-blade separation and pacing. The supplied review cites [the original imported source tree](https://github.com/ericldwatts345-pixel/Arma-FrameBridge/commit/2d14bfbb422ac2042b394bf6fa6f6df2f5b82ec8). Of the 56 local paths checked at that revision, 50 matched by Git blob ID, including all C/C++ sources, headers, tests, original license and binary baselines. Four batch files matched after line ending normalization. The README and ignore list differed. The two histories have different commit IDs.

## Upstream and earlier work

Starting point [JSa25/Arma3UpscalingFramegen 1.0.1 beta](https://github.com/JSa25/Arma3UpscalingFramegen/commit/6eab5d4843b5529aba81f92e71456a316936810b) supplied the DirectInput proxy, capture hooks, Full and Fast motion paths and external helper. Earlier development builds added World motion, pose and instance pairing, foreground and sky reconstruction, layered diagnostic history, helicopter and escort handling and map suspension. The [older notes](docs/DEVELOPMENT-HISTORY.md) preserve those experiments.
