# Upscaling and Framegen for Arma 3

NVIDIA DLSS and AMD FSR upscaling and frame generation for Arma 3 (64-bit, Direct3D 11). **Beta.**

- **Upscaling:** DLAA / Native AA, Quality, Performance - NVIDIA DLSS on GeForce RTX, AMD FSR on every other card
- **Frame generation:** NVIDIA DLSS Frame Generation 2x / 3x / 4x (RTX 40 / 50), AMD FSR Frame Generation 2x (others)
- **Motion vectors per object:** soldiers, vehicles, swaying grass and bushes, your weapon and hands get their own
  motion to reduce smearing and ghosting
- Settings panel in game (**F11**): mode, frame generation, upscaler, motion vectors, sharpness, DLSS preset, frame
  cap, V-Sync, FPS counter

Singleplayer, the editor and servers without BattlEye only: with BattlEye the mod stays off by itself.

## Local World 22 build

Use the matching DLL and helper. Start with World motion, native DLAA and
2× frame generation. F11 changes the FG multiplier. Scroll Lock or
Ctrl+Shift+F10 saves a burst to a World22-* folder in the game directory.
At 1440p a full burst uses about 351 MiB. Leave several seconds between
bursts. The existing World11-history-off.txt opt-out still works. The
World20, World21 and World22 variants of the -motion64.txt switch all
select the smaller motion buffers.

* Nearby animated draws can reuse their actual previous clip positions.
  One eighth of each existing stream can hold a generation of poses.
  A match requires compatible geometry, a consecutive record and a usable
  animation pool. The regular paired replay is the fallback.
* World motion at native size checks reprojected depth across the frame
  to distinguish camera translation from a moving cabin. It also checks
  repeated coverage of a sloped plane over distant depth. An independent
  set of points must confirm that plane. These are geometric tests, so
  they can miss a rotor or misidentify another moving surface.
* The native NVIDIA FG path can separate a dark sweep from sky or distant
  terrain, tag the estimated background with its own depth and motion, and
  recompose the foreground. The split leaves the displayed real frame
  intact. Edge recovery before the split can affect real frames with
  FG on or off. No generated RGB frames are saved.

The W21D byte layout keeps the earlier codes and adds 6 for a gap filled
from animated neighbors and 7 for the rotating plane. Bit 3 still marks
separation. Bit 4 marks a newly revealed background, bit 5 a previously
occluded pose and bit 6 a visible pose. Bit 7 retains the pre-repair speed
flag. The timeline adds pose_gap, rotor_plane, pose_visible, pose_hidden,
revealed and terrain_split. A separated pixel with depth below 1 is a
finite background. FG layer summaries in the game log sample one pixel
in 64. Counts of pose history draws are cumulative.

Both Windows build scripts call compile_world.bat to compile six D3D11
compute programs from the current HLSL with the system d3dcompiler_47.dll.
The runtime can fall back to compiling the source. Run build.bat test
and build_gpu_tests.bat before the live helper tests. The new 1440p
cases --world-rotor and --world-escort exercise a sloped sweep over
a horizon and animated instances with an extra per-frame pose input.
The existing --world-sweep case also checks rejection of a flat panel
by the rotor detector.

## Local World 21 build

Install the matching dinput8.dll and FrameBridge/helper64.exe. For a first
test use World motion at native resolution with DLAA. Near surfaces get a
local depth and color check before reconstruction. Small animated groups
can keep their own motion across a change of draw order. Native NVIDIA
frame generation can split a short, dark sweep from previously visible sky
and put its contribution in the recomposited layer. The real frame stays
intact during this split.

When a persistent, nearly opaque interface covers the scene, frame generation
can pause while the scene is still being drawn. It resumes automatically.
The requested F11 setting stays in place. A 3D Zeus camera or a translucent
panel may leave generation active.

Press Scroll Lock or Ctrl+Shift+F10 after the artifact. Allow a few seconds
between captures. The World21-* folders contain up to 99 samples each,
about 350 MiB at 1440p, up to 12 bursts per launch. After seeing a live
scene the history can also record a menu without a camera. Keep the
World11-history-off.txt opt-out and either World20-motion64.txt or
World21-motion64.txt for the smaller motion buffers if needed.

The World 20 raw and layer formats are retained. The timeline records
requested and effective extra frames, overlay and no-scene pauses, and
counts for the new passes. The real RGB preview precedes FG separation.
The final depth and motion may describe a separated background. UI alpha
then includes its foreground. Generated RGB frames are not recorded.

decisions.bin starts with W21D and little-endian uint32 width, height and
frame count. One byte per top-down sample follows in timeline order.
Bits 0–2 select 0 unchanged, 1 patch, 2 stationary, 3 camera rotation,
4 sky motion restored or 5 new coverage over sky. Bit 3 marks the FG
split. Bit 7 marks motion faster than 15% of the width before local
correction when that pass ran.

The GPU tests add --world-sweep and --world-overlay to the World 20
cases below. Run build.bat test and build_gpu_tests.bat first.

## Local World 20 build

Use the matching DLL and helper. At native resolution with World motion,
the bridge estimates motion in the first-person depth range separately.
It checks neighboring proposals against the surface, tracks sky recently
exposed by moving geometry, and tests for repeating reconstruction errors.
Instanced triangle lists use independent record indices. Frame generation
pauses on frames with no scene and resets on a mode change.

Scroll Lock or Ctrl+Shift+F10 saves a rolling World20-* burst. Allow a few
seconds for the writer. Up to 12 bursts per launch, about 340 MiB each at
1440p with 2 GiB of disk space reserved. World11-history-off.txt in the
game directory still disables history. World20-motion64.txt selects the
smaller motion buffers.

World 19 raw files stay compatible. The timeline adds per-frame reset,
pass, speed and layer counters. Low-depth counts use the saved depth, so
normalized near-world values can also fall below the viewport minimum.
Optional layers.bin starts with W20L followed by little-endian uint32
width, height, frame count and flags (bit 0 final color, bit 1 UI alpha).
Each frame is top-down BGRA8 in timeline order, with the game's final
RGB and the bridge's UI opacity. It excludes interpolated output.

After build.bat test and build_gpu_tests.bat, use real1440.exe with the
helper path, runtime directory and --world-depth, --world-depth-off,
--world-menu or --fsr-menu to exercise the integrated tests.

## Local World 19 build

Use matching DLL and helper. World motion checks that a vector agrees
with static-world reprojection before replacing it with camera rotation.
The native filter recognizes diagonal wires. Opaque weapon tracking
rejects mismatched pixels within an otherwise matching tile.

Scroll Lock or Ctrl+Shift+F10 saves World19-* history. A short history
is labeled Short. The previously unused high byte of the first raw word
now stores round(16 * log2(1 + min(speed,8191))) for motion before the
FG adjustment, in pixels per rendered frame. When comparison is unavailable
the final vector supplies both samples. The fourth word still holds the
final half-float vector. The optional buffer switch is World19-motion64.txt.

## Local World 18 build

Use matching DLL and helper. World motion retains viewport correction.
The CPU now tracks up to 8192 pairing records per frame, independently
of the 4096 GPU replay segments. The two streams still request 128 MiB
each. The optional comparison file is now World18-motion64.txt.

At native resolution the World filter checks the previous depth footprint
for cabin edges, recovers missing thin lines on bright backgrounds and
reduces residuals in fast, low-contrast surfaces. Save World18-* history
with Scroll Lock or Ctrl+Shift+F10.

## Local World 17 build

Install the matching DLL and helper. World motion reads the full-size
viewport for the selected camera. Three matching samples with at least
two thirds of the votes are required to undo a compressed depth range.
Otherwise the bridge assumes 0 to 1. The game keeps its original depth.
Check the "World 17 depth viewport" log and the depth_min and depth_max
columns of World17-* history captures (Scroll Lock or Ctrl+Shift+F10).
The optional 64 MiB comparison file is now World17-motion64.txt.

## Local World 16 build

Install the matching DLL and helper. Each of the two object position
buffers now requests 128 MiB. If creation of the pair or its views
fails, the mod retries at 96 and then 64 MiB per buffer. For comparison,
an empty `World16-motion64.txt` in the game folder at launch limits each
buffer to 64 MiB. Removing that file restores the automatic choice.

The log reports the allocation and separate cumulative totals for total
space, instance allowance, segment and record limits. Rejected MiB are
summed across draws for one stream. They do not measure peak demand.
Larger buffers allow more work and can reduce base frame rate.

World mode uses mesh ranges for ordinary rigid draws. A unique rigid
match rotating near a fixed pivot can bypass the per-vertex velocity
limit. Its depth-tested mask protects those pixels from later cockpit
corrections. Reordered instances in triangle lists are rejected by record
using a 32-bit mask. Records above 32 share bits, so a jump can still
exclude another good record. Other topologies retain whole-draw rejection.

Opaque weapon tracking adds vertical and diagonal candidates. Native
NVIDIA FG now compares the previous separated image to its matching
depth. Unseen background and translucent rotor effects remain estimates.

The helper takes a frame-specific snapshot of the camera, jitter, reset
and reconstruction settings. It acknowledges SR after submitting the
fence signal. Reported reconstruction failure uses the current input,
with bilinear scaling below native resolution, and resets history.
This can cost extra CPU wait time. Monitor rendered frame time in game.

Scroll Lock or Ctrl+Shift+F10 saves World16-* bursts with the previous
layout. They show the inputs to interpolation. Check the displayed
result separately during flight, scope changes and vertical weapon motion.

## Local World 15 build

World motion now drops previous depth and weapon history and clears motion
vectors on large view changes or scene gaps over 100 ms. Both processes
check a nine-point grid at the far clip plane for abrupt rotation or zoom.
The camera-relative transform no longer needs an assumed ground height.
This can miss pure translation, particularly with an infinite far plane.

The game and helper negotiate a per-frame reset bit using the existing
shared field. The helper snapshots the reset before acknowledging the
frame and passes it through to presentation. Older helpers continue to
receive the original scalar flag.

Look for `World 15 temporal reset` in the game log. Scroll Lock or
Ctrl+Shift+F10 saves a World 15 burst using the World 14 format.
These samples show the inputs to frame generation. Interpolated output
still needs visual inspection in game.

## Local World 14 build

At native resolution with World motion and NVIDIA frame generation, a final
check runs after reconstruction and before the helper tags the inputs for
presentation. The previous scene, depth and camera transform help reject
extreme vectors on nearby surfaces when a local match has substantially
better color and compatible depth. History skips and resets bypass this check.

A separate experiment addresses moving silhouettes against sky. If the
vector agrees with large static-scene parallax and both candidate positions
were clear sky, the pass keeps camera rotation alone. This cannot recover
true blade motion. Watch for a frozen or doubled edge during rotor spin-up.

The overlay pass drops invisible faint coverage and redundant opaque
coverage where the final image equals the underlying scene. Opaque samples
also require matching neighbors. The weapon redraw is protected. The
World 14 FG layers log reports sampled faint and opaque coverage, cleared
pixels, depth-color matches and sky substitutions over 240 eligible frames.
The check reuses existing textures with an extra full-frame motion copy.

Scroll Lock or Ctrl+Shift+F10 saves World14-* folders. The rolling history
keeps the pre-UI scene image and now records the final submitted motion
vectors. The fg_changed column and bit 7 of the flag byte identify samples
where this pass changed motion. Generated images remain outside the capture.

## Local World 13 build

With World motion at native resolution the bridge checks large vectors again
after the object pass. For nearby surfaces it requires strong camera parallax,
a failed depth match at the proposed previous position and a close match at
the rotation-only position. A separate check prevents extreme object motion
from spreading to neighboring gaps. Repeating surfaces can still fool this
test. It cannot recover the true motion of individual spinning blades.

When NVIDIA frame generation is active in this configuration, the bridge
compares the final image to the scene plus the premultiplied overlay before
handing them to the helper. For a mismatch over 2.5 color levels out of 255
on a covered pixel, it solves for the overlay color, increasing opacity only
as needed to represent that color. It also checks invalid premultiplication.
It leaves uncovered pixels, rendered frames and the scene unchanged. The
pass adds one full-resolution dispatch and copy and about 14 MiB at 1440p.

The log samples one pixel per 8 by 8 tile over 240 eligible frames. Look for
World 13 FG layers to compare repairs, remaining errors and differences on
uncovered pixels. The last count can include late overlays or post effects.
The sampling grid can miss small features.

Scroll Lock or Ctrl+Shift+F10 saves to World13-* in the game directory.
The World 11 history controls and World 12 file format below still apply.
These captures precede final UI composition and frame interpolation.

## Local World 12 build

At native resolution in World mode the camera pass checks for nearby
surfaces that move with the camera. If static-world motion exceeds 8% of
screen width, its predicted depth is unsupported, and a rotation-only
projection under 4% of width matches previous depth within 5%, the pass
uses that smaller vector. Object motion and the weapon pass still follow.
The extra depth image costs about 14 MiB at 1440p. A similar surface at the
wrong distance can fool this check. Spinning blades remain a difficult case.

The opaque weapon tracker checks horizontal offsets in six-pixel steps
through 42 pixels and refines the winning coarse match within three pixels.
The vertical search stays at three pixels. Repetitive markings can cause
false matches. The earlier World 10 notes describe the original search.

The rolling capture controls below still apply. Folders now start with
World12-. The new near_slow column (flag bit 6) counts sampled near pixels
with large camera motion but small final motion, including object overrides.
It measures disagreement, so it cannot attribute a correction to one pass.
The World11-history-off.txt switch remains supported.

## Local World 11 build

Press **Scroll Lock** or **Ctrl+Shift+F10** soon after an artifact. Leave
the game in focus until Saved appears. The hotkeys below this section
describe older builds. Ctrl+Shift+F9 now saves a separate three-frame
center crop for detailed buffer inspection, with a possible hitch.

The rolling buffer holds up to 96 previous HUD-less game scenes and adds
up to three more. At 60 rendered frames per second this gives about 1.6
seconds of history. A higher base rate shortens that time. It pauses for
readback and writing, then refills. Six rolling saves per launch are
allowed. Background windows and desktop pixels are never sampled.
Game content can be visible in these local files. Nothing is uploaded.

At 1440p expect about 270 MiB of textures before driver padding, continuous
GPU copies, about 255 MiB of temporary CPU memory during save and 298 MiB
on disk per full burst. The extra work can affect performance. Create an
empty World11-history-off.txt in the game directory before launch to disable
rolling capture. Removing the file and relaunching enables it again.

Each World11-<pid>-<tick> folder contains chronological BMP previews,
up to six recent native BMPs (fewer at high resolutions) and packed samples.
At 1440p the last three pre-trigger scenes and three subsequent ones have
native images. Each raw file starts with three little-endian uint32 values
for width, height and DXGI format 3. Each sample has four 32-bit words.

1. Render input as 0x00RRGGBB
2. Scene output as 0xFFRRGGBB where FF contains flags
3. Depth as float32
4. Motion in render pixels as float16 X then Y

Timeline rows with negative relative indices precede the trigger. Times are
milliseconds relative to the key poll. The six flag counts in bit order
cover invalid samples, motion over 15 percent of input width, depth steps,
motion steps, deviation from camera reprojection and color disagreement.
The hottest tile uses zero-based coordinates in a 16 by 9 grid, or -1
when unscored. These are clues. Independent object motion can trigger
them legitimately. Thin features can fall between compact samples.

The helper's cumulative presentation count can lag. It cannot identify
which generated frame contained a defect. Generated images and final UI
are outside this capture point. World 11 also strengthens the current
scene contribution at extreme motion splits when temporal color disagrees.
This can trade trails for shimmer. Test rotor edges and fast pans together.

## Local World 10 build

At native sampling in World mode the bridge checks opaque weapon pixels
against the current and previous unjittered weapon redraws. Each 8 by 8
tile searches up to three pixels per axis. Missing history or uncertain
matches keep the weapon still. This can understate fast swings. The extra
history costs about 28 MiB at 2560 by 1440, plus a copy and GPU matching.
Glass retains its existing handling. For terrain behind a covered edge,
the bridge checks neighboring exposed samples when the HDR image contains
a clear value. Only matched pixels receive background color, depth and motion.

Ctrl+Shift+F10 still saves up to six local bursts. Look for World10-* in the
game directory. Additional files are depth before reconstruction, gldr and
gldo for both weapon depths, and mvBeforeFill before final motion repair.
The log records the camera reprojection for each captured frame. The game
captures still exclude generated frames.

## Local World 9 build

Use World at native sampling for the weapon separation pass. The bridge retains
the first eligible depth image and retries the color snapshot on target changes.
With only depth available it looks for a pair of exposed, consistent sky pixels.
A successful fill now supplies background depth and motion as well as color.
The camera can override a frequently written near projection when at least four
main draws and a valid current view support a world projection.

Ctrl+Shift+F10 saves up to six three-frame bursts under World9-* per session.
A corner message confirms the save or reports a problem. Keep the artifact in
the center and allow the confirmation to appear. The World 8 format below
still applies, with two additional weapon redraws glr and glo where available.
The log includes camera and jitter values for each captured frame. The burst
contains rendered frames only. The helper was rebuilt for matching version
metadata and retains the World 8 algorithms.

## Local World 8 build

Install the matching local dinput8.dll and FrameBridge/helper64.exe together.
The helper derives camera parameters from the current view and resets temporal
history when the camera transform fails. GPU allocator waits have a five second
limit. A failed panel save keeps the previous settings file.

At native sampling with World and reconstruction enabled, the bridge takes a
color and depth snapshot before the first eligible camera-locked draw after the
world starts. MSAA uses an extra depth copy, nearest-depth pass and color resolve.
This costs GPU time and memory. Where both gun masks cover a pixel and a nearby
visible reference agrees, the temporal input uses background color, depth and
camera motion. The final weapon still comes from the separate redraw. The log
counts snapshots, not how many pixels qualify.

For a local diagnostic press Ctrl+Shift+F10 in game with the artifact centered.
Up to three bursts per session save three frames each under World8-* in the game
folder. Expect a hitch. No upload. These center crops can contain visible game
content. Each raw file starts with little-endian uint32 width, height and DXGI
format, followed by tightly packed rows. The normal native sequence is early
color and wdp depth, colour before bridge processing, din/dz/mv reconstruction
inputs, sr after World filtering and out after compositing before the HUD.
Unavailable stages are omitted. There are no interpolated images in this dump.

## Local World 7 build

World can lend instanced geometry up to 16 MiB of unused space per stream-output
buffer after the previous split fills. The total stays at 64 MiB per buffer.
It keeps at least 16 MiB for later single draws and reclaims the original
32 MiB reserve when those draws need it. Recently reordered batches are still
checked on the GPU while their redundant redraws are briefly deferred.

A vehicle already moving on entry can regain tracking after two similar
displacements with a unique previous candidate. A single jump remains
insufficient. The animation pass remembers up to four bone texture views,
using the previous draw's actual view even when the game rotates them.
More tracked geometry and animation texture copies can increase GPU cost.
Periodic messages report allocation pressure, recovered matches, and animation
pool usage. Counts describe draws and resource use, not visual defects.

At native resolution World gives the current image more weight where motion
changes sharply between neighbors and the reconstruction disagrees. This
can help silhouettes in motion but can increase shimmer. A color check reduces
red or blue trails where the source is neutral. Neither correction can restore
detail absent from the source or identify the cause of a game-side effect.
After buffer uploads the bridge checks that it still receives the next draw,
including scope glass and rim draws.

Compare a rotor starting up, cockpit versus external views, low flight over
trees, and walking or vaulting against a bright background. If a wall changes
color after an impact, compare the same surface with frame generation off and
the bridge's Super Resolution off. Keep other effects unchanged for comparison.

### World 6 background

At native resolution in World mode, the existing reticle pass extends smooth,
bright, far-background color a short distance under opaque weapon edges before
temporal reconstruction. The separate weapon overlay still uses the original
game colors. The goal is to reduce the second silhouette as a weapon crosses
the sky, with frame generation on or off. Both weapon masks must agree on
opaque coverage. The change leaves the depth and motion fields intact.

This estimates occluded color from nearby samples. It can soften small details
or produce a halo against mixed backgrounds. The log counts eligible frames
as `weapon sky passes`, not pixels changed. Compare the same sweep over open
sky and the horizon with generation off and at 2x.

### World 5 background

World checks for movement before reusing a still-object measurement or skipping
a distant model. After masking the weapon and optics, it records the camera
vectors and compares them with the per-object result. A missing vector can
inherit motion from opposite neighbors if their depths and relative movement
agree. This protects newly exposed background from one-sided motion spreading.
The resulting field feeds both reconstruction and frame generation. The mask
itself stays out of the motion samples. Particles without depth or object data
can still leave trails. Motion repair adds two GPU copies and a compute pass
when World has object draws. The log counts passes, not corrected pixels.

All modes guard against invalid projections and preserve perspective when a
bad vertex match falls back to camera motion. Scope glass transitions more
gradually between reconstructed and redrawn reticle color. At native resolution
World also checks for a dark outline just outside an opaque weapon against a
bright background. This can soften fine details touching the silhouette.

Compare the same pan past a sunlit optic, a vehicle starting and stopping,
and an antenna crossing sky and terrain with Frame Generation off and at 2x.
The log includes recent rendered frame time P99 and interval motion pass cost
when measurements are available. The frame cap and helper are unchanged.

### World 4 background

At native resolution, World uses a symmetric 3Ãƒâ€”3 neighborhood to limit stale colors.
It preserves fine markings that already have contrast in the reconstructed image.
For missing lines and points, a quadratic filter reduces brightness changes across
the eight sampling positions. Very thin objects may look softer. Near bright highlights
the shader fades sharpening and detail recovery, while smooth sunlit areas use a
stricter threshold for lingering colors. These changes affect the scene before the
weapon and UI layers. They cannot remove blur already present in the game input.

F11's Frame Generation row shows the selected setting and the measured ratio of
shown to game frames. Allow the readout to settle after a switch. Periodic log
reports include the current setting and the ratio across the report interval,
which can include time on both settings. The Sharpness row is separate.

### World 3 background

With World motion and DLAA or Native AA, the bridge compares reconstructed pixels with
the current scene before compositing the weapon and UI. It corrects colors outside the
local range and partially restores missing thin lines and points. This runs even with
Sharpness off and can increase shimmer on fine textures. Quality and Performance skip it.
The log counts these frames under `World filtered`.

World also checks the final camera transform against four earlier samples from the same
projection in the same frame. The `camera outliers` counter counts replacements when the
earlier samples agree and the last transform would move nearby geometry substantially.

For an in-game comparison, select DLAA and World, then turn mod Sharpness off.
Pan across a vehicle antenna, watch insects against the sky, look down while walking,
then aim past a bright sky. Repeat with frame generation at 2x and off. Generated frames
can introduce their own trails after the correction pass.

### Changes retained from World 2

World 2 keeps double precision through the camera motion calculation in all motion modes.
It fades weapon detail reconstruction in clipped glare. The separate scope glass and reticle
paths are unchanged. Perspective models drawn on the back buffer or after the scene copy now
skip scene jitter, per-object tracking and the weapon mask. The log reports how many projection
writes this excludes. The map compass still needs an in-game check.

The F11 Sharpness caption warns when a multisampled scene is detected. To isolate ground shimmer,
compare the same stationary view with Arma FSAA and PPAA off, Arma sharpening at zero and
mod Sharpness off. Reintroduce sharpening on one side at a time. Compare generation off and 2x.
No profile settings are changed by this build.


This private build is based on JSa25/Arma3UpscalingFramegen commit 6eab5d4 (1.0.1 beta).
It changes the game-side DLL only. The helper and its protocol are unchanged.

For an existing 1.0.1 beta installation, close Arma, back up the original mod DLL outside the game
folder, and copy `build/dinput8.dll` beside `arma3_x64.exe`. Keep the matching `FrameBridge` folder.
If another tool owns `dinput8.dll`, do not overwrite it. To roll back, select Full, close Arma and
restore the original DLL. A newer Workshop version may replace this local build.

### F11 motion vectors

| Choice | What gets tracked |
|---|---|
| Full (default) | World objects and first-person geometry |
| Fast | Camera motion with the existing first-person mask |
| World | World objects with the same first-person mask and lens handling as Fast |

World skips per-object tracking for camera-locked draws. Test it against Full with DLAA on and
frame generation off, then repeat with generation enabled. Compare turning your head, moving
vehicles, reloading and aiming through glass. The mask may help when weapon vectors are wrong
and may leave trails when the weapon moves independently. No mode guarantees artifact-free frames.

### Other changes

- Selecting NVIDIA as the backend now preserves Super Resolution Off across restarts.
- Backend switches release the old job and process handles after the watchdog exits. A stalled
  final frame triggers fallback instead of passing an unfinished frame to a new helper.
- The first present and the first scene with upscaling get up to 15 seconds each for GPU initialization.
  Later stalls have a 3-second limit. A slow present keeps the game from overwriting pending frame data.
- An unexpected helper exit wakes GPU waits through the watchdog. The overlay keeps its shown-frame
  total across restarts and applies the active GPU's frame-generation limits to the cap.
- The motion and sharpening passes now save room for all D3D11 shader class instances.

### In-game test

Use the same short Eden Editor scene for each pass. Leave BattlEye off. Start with native sampling,
FSAA and PPAA off, DLAA on, Full motion and frame generation off. Pan past trees, turn your head
while holding a rifle, reload, look through a scope and open the map. Repeat with World and Fast.
Then try 2x with the same camera path and the game focused. Compare the compass, gun edges,
moving vehicles and reticle. Test 3x and 4x only after checking 2x.

F11 shows Game and Shown FPS. Game P99 is the second-slowest of the last 120 game frame intervals
in milliseconds. Lower is smoother. It excludes generated frames and resets on gaps over one second.
Allow 120 frames after changing settings. Save the settings, a short clip of any artifacts, and
`arma3dlss.log` and `fgbridge_helper.log` from the game directory before launching again.

### Synthetic GPU checks

With the pinned compiler on PATH, run `build_gpu_tests.bat`. Use a separate copy of the 1.0.1
FrameBridge runtime. Pass full paths to its helper and folder. Keep the test window focused for
NVIDIA frame generation. Example commands for Command Prompt follow.

```bat
set "FB=C:\path\to\FrameBridge"
build\real1440.exe "%FB%\helper64.exe" "%FB%" --sr-only
build\real1440.exe "%FB%\helper64.exe" "%FB%" --world
build\realsample.exe "%FB%\helper64.exe" "%FB%" --restart
build\real.exe "%FB%\helper64.exe" "%FB%" --3x
build\real.exe "%FB%\helper64.exe" "%FB%" --4x
build\real.exe "%FB%\helper64.exe" "%FB%" --fsr
```

The RTX 5070 passed these synthetic runs. Native 1440p DLAA completed 240 frames, including
Full to World and back. At 960x540 into 1280x720, 2x completed a 600-frame run including a
restart after disabling generation. NVIDIA reported 2.00, 3.00 and 3.99 shown frames per present
during the respective generation phases. FSR ran at 2x on the same card, with the shown count
estimated by the helper. These ratios measure the synthetic test, not a speedup in Arma.

Run `build.bat test` to exercise settings, helper lifecycle, render sizes and D3D11 motion vectors.
The synthetic graphics tests use a stub helper. They cannot verify DLSS image quality or game FPS.
The local checksum in `dinput8.dll.sha256` is for this build. The upstream 1.0.1 beta DLL SHA-256 is
`626f3a6ea25711cb5a6438ae191395c2ed12da8dab5868ab7eda3f7b6617d184`.

## Upstream download and install

Get `Arma3UpscalingFramegen_<version>.zip` from [Releases](../../../releases), close the game and extract it into the
Arma 3 folder (the one with `arma3_x64.exe`). Start the game without BattlEye, set FSAA and PPAA off in Arma's video
options, press F11. Full instructions, requirements and licences: `FrameBridge\README.txt` in the download.

Installed from the Steam Workshop item instead (subscribe, run its `install.bat` once), the mod updates itself: when
Steam updates the item, the new version is copied in the next time the game starts. The download from Releases does
not update itself; extract a newer one over it.

## How it works

`dinput8.dll` is loaded by the game (it forwards DirectInput to Windows). It watches the game's Direct3D 11 frame,
takes the picture before the UI is drawn, the depth and the camera, jitters the projection, builds motion vectors
(the camera's, plus each moving object's from its vertex shader run twice with this and last frame's constants) and
hands everything to `FrameBridge\helper64.exe`. That 64-bit Direct3D 12 helper runs NVIDIA Streamline (DLSS, DLSS
Frame Generation, Reflex) or AMD FSR and presents the result in the game's window. The game's files and settings are
never changed.

| File | What it does |
|---|---|
| `proxy.c` | The `dinput8.dll` proxy: forwards DirectInput, starts the mod in `arma3_x64.exe` when `FrameBridge\helper64.exe` is next to it (never with BattlEye), keeps the log short |
| `update.c` | The self-update for Steam Workshop installs: at each start, a newer `dinput8.dll` in the subscribed item (the one its `install.bat` recorded) replaces this one for the next start, and its `FrameBridge` files follow; no network, never a downgrade |
| `bridgeprobe.c` | Hooks on the game's Direct3D 11 device: finds the scene, depth and camera, jitter, per-object motion vectors, the settings and the F11 panel's actions |
| `fgbridge.c` | The hand-off to the helper: shared textures and fences, camera motion vectors, sharpening (AMD FidelityFX RCAS, MIT licence), pacing |
| `fgpanel.c` | The F11 settings panel |
| `armarender.c` | Arma's render size (the upscaler's modes): finds the game's own setting by its code pattern and refuses to touch anything that does not match |
| `fgb_proto.h` | The block shared between `dinput8.dll` and the helper |
| `helper/` | `helper64.exe`, the 64-bit Direct3D 12 helper: NVIDIA Streamline (DLSS, DLSS Frame Generation, Reflex) or AMD FSR upscaling and frame generation, and the present to the game's window |
| `tests/` | The glue run on a real Direct3D 11 device with a stubbed helper: motion vectors, masks, pacing, the panel, settings, the release layout |

`dinput8.dll` and `helper64.exe` are one release: both are built from this repository. NVIDIA's and AMD's files ship
unmodified in the download.

## Building

Needs [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) release 20261006 (UCRT, x86_64 host), its `bin` folder on
`PATH`. Run `build.bat` (`build.bat test` also runs the tests; they need a Direct3D 11 GPU). The build is
reproducible: `build\dinput8.dll` has exactly the SHA-256 in `dinput8.dll.sha256`, for this checkout.

The helper: `helper\build_helper.bat` with NVIDIA's Streamline SDK 2.14.16 and the AMD FSR SDK 2.4.0 headers (where to
get them and their checksums are in the script); `helper\build\helper64.exe` has exactly the SHA-256 in
`helper64.exe.sha256`. GitHub builds both ([Build workflow](../.github/workflows/build.yml)) and fails unless both hashes
match.

## License

See [LICENSE](../LICENSE): the source is published for review and for building it yourself, it is not open source.

This project uses NVIDIA DLSS, NVIDIA Reflex and NVIDIA Streamline. NVIDIA, GeForce RTX, DLSS, Reflex and Streamline
are trademarks and/or registered trademarks of NVIDIA Corporation. AMD, FidelityFX and FSR are trademarks of Advanced
Micro Devices, Inc. This project is not made or endorsed by NVIDIA, AMD or Bohemia Interactive.
