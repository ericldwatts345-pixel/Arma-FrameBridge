# Reading an Arma FrameBridge benchmark

Add the word `benchmark` to line four of `FrameBridge/settings.txt` while the game is closed. The next bridge session writes a CSV under `bench` in the game directory. Remove the word to stop recording on subsequent launches. The release ignores development marker files. Timing queries can change performance. Keep these settings identical across comparisons.

Run this from the extracted source directory with Python 3.9 or newer.

```powershell
python tools/bench.py "C:\path\to\bench_<date>_<time>_<pid>_<sequence>.csv" --group motion sr_backend accepted_x history
```

The summary includes every recorded interval, including stalls of at least one second, with nearest-rank percentiles. Compare matching views, recording state, output and input sizes, cap, backend, motion mode and FG setting. Examine cold starts, scope entry, overlays and renderer switches separately. The script keeps reports from different count sources separate.

## Schema 2

* `frame` is the game presentation index. `producer` is the shared bridge frame ID, empty during direct transitions. `path` separates bridge, failed handoff and transition. `qpc_ms` uses the game process performance counter since an arbitrary origin, sampled after the handoff. `frame_ms` is the interval between those samples. It includes stalls. It measures neither input latency nor scan-out.
* `handoff_ms` measures the game bridge submission including pacing. `sr_ack_ms` measures the separate CPU wait for the helper to queue SR, before handoff. `sr_submit_ms` is wall time in the helper's SR call with Reflex sleep removed. `reflex_ms` reports that sleep. `display_thread_ms` includes GPU waits, pacing and presentation. `present_ms` isolates the CPU call to DXGI Present. These overlap. Do not add them. Reflex simulation markers are adjacent in the helper and cannot establish input latency.
* The four `gpu_*_ms` fields cover the game GPU timestamp interval, the HUD-less step, object motion processing and the helper SR pass. These are local durations on separate GPU queues, with no cross-queue clock assumption. Game queries are normally read six frames late. The helper reads the completed SR slot's original frame ID. Idle and failed queries, disjoint clocks and unresolved tail samples leave empty fields. The game holds eight rows for the join and flushes every 30 rows. Exiting can leave a short unflushed tail. No extrapolation is done.
* The dimensions describe output and observed game render targets. `sr_requested` is the player's preset. `sr_applied` describes whether that producer furnished SR output. `desired_x` is the player selection, `requested_x` is the multiplier submitted after clamping, and `accepted_x` is the helper mode after suspension. A mode does not measure displayed frames.
* `count_source` is `dxgi` for a successful direct presentation, `nvidia` for the SDK's observed count, `amd_estimate` for an estimate, `occluded` for a non-visible status, `failed` for an unsuccessful call or `missing` when no result is available. `count` refers to that observation. Asynchronous presentations need not correspond one-to-one to the current scene. The mod does not record generated scan-out images.
* Scene codes 0, 1 and 2 mean no scene, normal and covered. `suspension` gives the reason FG was paused. `game_reset` is the producer request. `reset` includes helper decisions such as a gap or invalid camera. The remaining fields record the active motion policy, filtering, cap selection, helper limit per displayed frame in microseconds, V-Sync preference, history, sweep and game-side work. Object and motion CPU durations are wall times on the game thread. The reader treats blank durations as missing.
