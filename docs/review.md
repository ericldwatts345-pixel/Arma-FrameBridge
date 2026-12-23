# Arma FrameBridge · Review of all 84 findings

The current implementation covers the 32 reliability, 35 performance and 17 maintenance items in the original review report. Each row points to an implementation or reference and the relevant check. The check column describes evidence or a validation boundary. A code change does not establish that every driver, failure mode or in-game scene has been tested.

See [test results and remaining limitations](testing.md), [version history](../CHANGELOG.md) and [reproduction instructions](../README.md). The fixtures separate game-side work, vendor submissions and visible presentation. In particular, see Microsoft's [Present status documentation](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-present), [fence completion contract](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12fence-getcompletedvalue) and [signature verification API](https://learn.microsoft.com/en-us/windows/win32/api/wintrust/nf-wintrust-winverifytrust).

## Reliability

| ID | Implementation | Check or limitation |
|---|---|---|
| [R1](../fgpanel.c) | Deactivate input before any waits. Reset Raw Input, DirectInput, cursor and key state on stop. | Live bridge and all three terminal fallback cases. |
| [R2](../renderer/retirement.inl) | Cap recovery at three attempts. No restart capability or failed recovery ends shared submissions. | Three real replacements with injected loss, fourth loss and no-restart each reached 12 visible fallback frames. |
| [R3](../renderer/foreground.inl) | Scope the back-buffer view to weapon and reticle composition. Keep the UI view separate. | Real ResizeBuffers succeeded after 48 synthetic frames with weapon passes. |
| [R4](../renderer/motion_storage.inl) | Hold deferred copy sources and destinations until emission or cancellation. Reject invalid spans. | Motion lifetime tests cover 32 deferred buffers, overflow and teardown. |
| [R5](../renderer/retirement.inl) | Release session and motion resources on failed startup and fallback. Delay reclamation while a worker still owns them. | Failed starts, forced exits, repeated restart handle counts and fallback. No exhaustive driver allocation-failure campaign. |
| [R6](../renderer/submission.inl) | Publish one settings snapshot per producer. Track SR submission and output by frame ID. Commit queued F11 edits after the handoff. | Protocol ring, F11 edits and real FG toggles. |
| [R7](../renderer/hud_replay.inl) | Validate the conversion and resource views before publishing rendered-size scene color. | Native and 75% producer checks, plus actual SR-only routes. |
| [R8](../fgbridge.c) | Map depth at destination pixel centers using the actual output and render sizes. | Seven pixel comparisons including odd sizes, ultrawide and 4K. Zero mismatches. |
| [R9](../helper/submit.h) | Check both queue submissions. Issue reuse credit only after signaling. Separate retirement, occlusion and display credit. | All mocked submission stages, device removal on producer flush and failed producer waits. |
| [R10](../helper/present12.cpp) | Require setup resources and successful initialization. Keep optional timestamps independent of rendering. | Real initialization and CPU submission checks. Hardware allocation failures remain possible. |
| [R11](../helper/present12.cpp) | Keep accepted SDK settings distinct from requests. Failed evaluation suspends FG and uses a checked fallback. | Real backend changes and suspension receipts. No claim that every vendor failure was induced. |
| [R12](../helper/present12.cpp) | Require successful GPU drains, presenter join and child exit before reuse. Quarantine uncertain owners. | Watchdog and lifecycle fixtures, real staged replacement and recovery. |
| [R13](../renderer/swapchain.inl) | Match device and window, preserve the prior chain until creation succeeds and discard failed candidates. | Auxiliary window, failed replacement and successful later chain. |
| [R14](../bridgeprobe.c) | Route test presents to visible output when available. For helper-owned output, check parent visibility and device status without frame work. | 48 consecutive probes, hidden parent, minimize, restore and native fallback. |
| [R15](../renderer/fallback.inl) | Preflight supported formats and fallback creation. Recheck descriptors, throttle retries and surface persistent failure or device loss. | RGBA8, sRGB, BGRA and MSAA descriptor checks and resize tests. Unsupported initial chains stay native. |
| [R16](../renderer/hud_replay.inl) | Classify depth and stencil access. Use a read-only view or independent pre-draw copy for writable tests. Avoid double composition after a failed split. | D24S8 replay, preserved depth and unsplit coverage cases. |
| [R17](../renderer/motion_storage.inl) | Track mapped resources by context and subresource. Copy only the defined projection span. | Overlapping projection and transform writes in both unmap orders. |
| [R18](../shader_cache.h) | Publish complete records and release displaced shader identities. Defer reclamation while readers own records. | Concurrent publication and address reuse tests. |
| [R19](../renderer/startup.inl) | Expose optional shared layers only with valid resources, handles and required views. Clean partial attempts. | Layer fallback and consumer combinations. Hardware-specific allocation limits remain. |
| [R20](../motion_replay.h) | Retain original stream and constant-buffer bindings through replay and restoration. | Stale projection, transform, bone and dropped replay cases. |
| [R21](../instance_layout.h) | Validate instance layout, step and bounds before assuming one transform per instance. | Layout and shuffled instancing fixtures with unmatched cases. |
| [R22](../renderer/retirement.inl) | Track CPU, SR GPU and final GPU progress independently. Close wait admission before emergency release. | A sleeping helper with CPU 9/9 and SR GPU 9/10 stopped. Increasing targets and idle controls passed. |
| [R23](../helper/present12.cpp) | Query tearing support and only request it on compatible AMD swapchains. | FSR route on RTX hardware. An AMD GPU was unavailable. |
| [R24](../renderer/settings.inl) | Serialize dimension pairs and generations under a short lock. Keep engine work outside the lock and Present. Expire stale requests. | Re-entrant request, concurrent replacement, cancellation, timeout and terminal stop fixtures. |
| [R25](../fgpanel.c) | Model custom Sampling independently of SR. Check every model index and share enabled-state rules for input. | Both axes at 50%, two-thirds, 75%, 80%, native and above native. |
| [R26](../renderer/settings.inl) | Rank candidate surfaces using scene evidence and engine size. Require confirmation before changing measured Sampling and preserve player intent. | 75% transition starts without jitter. Custom dimensions and unrelated saves covered. |
| [R27](../armarender.c) | Snapshot both requested dimensions before the engine applies video settings. Restore only to the same validated engine. | Alias, separate-buffer and no-override fixtures. |
| [R28](../renderer/motion_classify.inl) | Commit the debug pool as a unit, allocate data on demand, stop at the record limit and release incomplete pools. | Four forced partial failures and capture limits in motion lifetime tests. |
| [R29](../renderer/retirement.inl) | Manage helper children on the window owner. Resize to the parent client area, hide during minimization and remove retired windows. | Three replacements with parent resizes, minimize, restore and terminal fallback. |
| [R30](../bridgeprobe.c) | Revalidate developer staging texture dimensions and format before copying a back buffer. | Probe and swapchain replacement tests. Release controls are excluded. |
| [R31](../release_pair.h) | Check helper identity, version and wire number before starting. Keep the verified file pinned. | Missing protocol, wrong revision, wrong wire and matching fixtures. |
| [R32](../armarender.c) | Accept only a validated layout. Give an explicit F11 notice for unsupported automatic Sampling and keep manual control. | Unknown timestamp, changed method, changed slot and secondary settings-hook tests. |

## Performance and capture

| ID | Implementation | Check or limitation |
|---|---|---|
| [P1](../fgbridge.c) | Share a validated raw depth copy across camera and object consumers for each frame. | The rotor fixture recorded 600 shared inputs without duplicate copies. |
| [P2](../frame_consumers.h) | Compute UI demand before replay. Keep the ordinary game HUD regardless of split-layer demand. | SR-only tests skipped UI replay. Overlay and active FG routes retained it. |
| [P3](../renderer/motion_storage.inl) | Avoid cold Fast-mode object allocation. Allocate on first use and clear stale history on transitions. | Cold Fast, injected setup failure, Full and World reuse. |
| [P4](../fgbridge.c) | Restrict motion snapshots to the rendered rectangle and count copied bytes. | Native, odd-sized and poisoned-border checks. |
| [P5](../frame_consumers.h) | Plan reactive masks only for active FSR inputs or named diagnostics. | 256 feature combinations and actual FSR runs. |
| [P6](../fgbridge.c) | Leave filtered color in place where downstream consumers do not require a separate writeback. | SR-only path performed zero writes back to shared output. |
| [P7](../fgb_proto.h) | Preserve the fixed rendered-frame cap across FG pauses. Remove an automatic cap during suspension. | 2×, 4×, automatic, overflow and menu cases. |
| [P8](../helper/present12.cpp) | Bound active waiting in AMD pacing. Retain a deadline and final short wait. | FSR and FSR menu. No end-to-end latency claim. |
| [P9](../bridgeprobe.c) | Cache third-party hook resolution until the observed target changes. | Repeated stable checks resolve once. |
| [P10](../renderer/motion_storage.inl) | Classify constant-buffer writes once and reuse the result. | Concurrent maps and projection identity tests. |
| [P11](../motion_feedback.h) | Poll without blocking. Preserve producer age, generations and sample ownership. | Busy, out-of-order, expired, wrapped and recycled inputs. |
| [P12](../renderer/optics_replay.inl) | Remove unused UV passes and their floating-point surfaces. Keep the two consumed replays. | Native and 75% lens and reticle matches. |
| [P13](../scene_history.h) | Make capture history opt-in. Apply session, memory, disk and free-space limits without deleting recordings. | F11 switch, full burst, limits and disabled-state checks. |
| [P14](../renderer/hud_replay.inl) | Restrict the weapon mask work to the active render region. | Native and below-native coverage checks. |
| [P15](../renderer/submission.inl) | Use wake and acknowledgment events with an authoritative counter, short bounded spin and process-exit detection. | Delayed acknowledgments and exit races. Full game context-switch and input-latency measurements are outstanding. |
| [P16](../frame_consumers.h) | Bypass reconstruction and motion passes when both features are off and there is no diagnostic consumer. | Idle route re-enabled SR halfway through 240 frames. |
| [P17](../optics_targets.h) | Use compact constant textures for the retained optics inputs. | Every constant texel checked at native and odd sizes. |
| [P18](../fg_compose.h) | Draw raw coverage separately and write corrected UI into the shared destination. Keep a fallback copy path. | Byte agreement across direct and fallback paths including failed statistics. |
| [P19](../fg_compose.h) | Make statistics resources optional and independent of required composition. | Injected statistics failure produced identical pixels. |
| [P20](../shader_programs.c) | Precompile 35 fixed programs with a shared source catalog and verify identity before use. | Compared fresh shader bytes and six mismatch cases. |
| [P21](../shaders/motion.h) | Clear only the summary prefix, retain eligible first comparisons and skip empty ownership work. | Profiled small and large groups including 64/65 boundaries. Retained direct atomics where group reduction cost more. |
| [P22](../motion_index.h) | Use an exact spatial index to narrow repeated-mesh candidates and retain deterministic tie behavior. | 27,136 ID comparisons and 2,091 competing-owner decisions. |
| [P23](../bridge_log.h) | Move diagnostic I/O off ordinary draws and exclude development stack and marker work from release paths. | Bootstrap, live fixtures and release marker scan. |
| [P24](../fgpanel.c) | Batch panel and cursor work and restore shader, class and pipeline bindings. | Panel drawing, input, state and composition fixtures. |
| [P25](../scene_history.h) | Retire completed recording pools and independently close partial development captures. Keep detached jobs alive until completion. | Capture limits, cancellation and completed writer records. |
| [P26](../renderer/foreground.inl) | Read the original lens image and write the filled shared input directly when supported. | Exact pixel comparison against the copy path. |
| [P27](../shaders/color.h) | Select a separate fill program when no prior motion match is usable. | No-lens, large-lens and missing-history comparisons. |
| [P28](../fgbridge.c) | Avoid a second full-color menu copy with a compatible helper. Invalidate stale projection state. | Menu and idle checks with real presentations. |
| [P29](../optics_targets.h) | Size optics by render or output space according to their consumer. | Odd resolutions, native and sampled lens tests. |
| [P30](../bridgeprobe.c) | Bound sampler lookup and defer eviction when changing bias or device. | Repeated below-native draws and cache size tests. |
| [P31](../projection_store.h) | Reuse identical projections and reduce work in the pairing loop. | Duplicate projection and exact reference pairing tests. |
| [P32](../detail_capture.h) | Detach ready pixels under a per-frame byte budget. Write on a worker and report requested, queued, written and skipped layers. | 42 asynchronous crops, cancellation and limits. |
| [P33](../renderer/retirement.inl) | Run normal replacement waits on a worker while the owner displays game frames. Keep emergency recovery conservative. | Real staged switch with continuous fallback presentation. |
| [P34](../rider_motion.h) | Skip prior-color work when reliable range evidence rules out nearby carried objects. | Near and distant controls including independent motion. |
| [P35](../fgbridge.c) | Defer world snapshots and prior raw depth until needed. Invalidate unavailable history. | Cold Fast, idle, World and reactivation tests. |

## Maintenance and packaging

| ID | Implementation | Check or limitation |
|---|---|---|
| [M1](../renderer/settings.inl) | Batch F11 edits into one atomic replacement. Defer a live switch save until success and exclude temporary sweeps. | File counts, byte comparisons and mock switch checks. |
| [M2](../tools/package.py) | Remove Workshop startup updates. Stage and verify a complete, versioned pair with pinned vendor files. | Interrupted transactions, unknown files, identities and package manifest. |
| [M3](../bridge_path.h) | Check bounded Unicode paths across the proxy, renderer and helper. Fail closed on overflow. | Unicode launch and path boundary cases. |
| [M4](../package/README.txt) | Separate the shipped, recovery and Auto setup profiles. Maintain one installation reference and a typed settings model. | Missing, malformed and valid settings, option round trips and F11 checks. |
| [M5](../tools/bench.py) | Join producer IDs and late measurements, preserve stalls and distinguish measured counts, estimates and suspensions. | Schema 2 fixtures, mixed modes, helper switch and 1,300 ms interval. |
| [M6](../tests/run.py) | Separate CPU, WARP, hardware, helper and strict release checks. Continue other cases when one fails. | Local suite runs. Remote runners were not used. |
| [M7](../renderer/retirement.inl) | Separate session, settings, capture, motion, replay and shader ownership. Isolate legacy replay behind a development build. | Stable protocol sizes, shader identity and live route checks. |
| [M8](../package/transaction.h) | Preserve unknown proxies, user settings and backups. Recover interrupted installation, rollback and removal. | Temporary game-directory fixtures and an upgrade from the preceding supported build. |
| [M9](../tools/check_pair.py) | Verify both PE identities and the whole assembled ZIP. Keep version, wire, source and update identities distinct. | Local checks and a static workflow review. No remote attestation or publication. |
| [M10](../fgpanel.c) | Share refresh and cap policy. Prefer SDK capability results and retain unknown states across switches. | Simulated 144 Hz, 60 Hz and unknown, rejected NVIDIA features and mixed mode. |
| [M11](../build_mode.h) | Separate developer controls at compilation and ignore test markers in the player build. | Release bootstrap and both binary marker scans. |
| [M12](../helper/publisher.h) | Verify trusted signatures and expected organization for each runtime. Hold verified files while loading. | All 11 pinned vendor DLLs, an unsigned image and an unrelated signed image. |
| [M13](../.github/workflows/build.yml) | Pin four Node 24 actions by commit. Keep ordinary jobs read-only. Split attestation and attachment, with no overwrite. | Parsed job graph, permissions and event gates. No publishing run. |
| [M14](../LICENSE) | Retain the license, remove conflicting release guidance and require explicit distribution approval. | Personal local build only. No change to third-party rights. |
| [M15](../tests/sequences_test.h) | Add repeatable temporal tests for changing viewpoints, foreground, rotor, foliage, night sights and fine geometry. | See the testing notes. Generated display images require separate observation. |
| [M16](../docs/testing.md) | Record actual game build, hardware, driver, resolutions and testing boundaries. | Prior game evidence separated from new synthetic tests. |
| [M17](../CHANGELOG.md) | Map the local base to the reviewed tree and preserve old notes. Add a reproduction and privacy template. | Matching source IDs and issue template checked. |
