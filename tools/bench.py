"""Read the local World 24 benchmark v2. Python 3.9+, standard library only."""
import argparse
import collections
import csv
import json
import math
import statistics
from pathlib import Path

FIELDS = "schema,frame,producer,path,qpc_ms,frame_ms,stall,handoff_ms,sr_ack_ms,sr_submit_ms,reflex_ms,display_thread_ms,present_ms,gpu_interval_ms,gpu_hud_ms,gpu_motion_ms,gpu_sr_ms,output_w,output_h,render_w,render_h,sr_requested,sr_backend,sr_applied,fg_backend,desired_x,requested_x,accepted_x,count_source,count,reset,game_reset,scene,suspension,motion,sharp,preset,cap,limit_us,vsync_off,history,sweep,draws,still,far_skips,so_vertices,object_cpu_ms,motion_cpu_ms,rehooks,record_copies".split(",")
TIMES = [name for name in FIELDS if name.endswith("_ms") and name != "qpc_ms"]
COUNTS = {"missing", "dxgi", "nvidia", "amd_estimate", "occluded", "failed"}


def read_rows(path):
    """Reject incomplete or misaligned rows, preserve absent intervals as None."""
    with Path(path).open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        if reader.fieldnames != FIELDS:
            raise ValueError("expected World 24 benchmark schema v2")
        last_id = -1
        last_frame = -1
        last_clock = -1
        for n, row in enumerate(reader, 2):
            if None in row or None in row.values() or row["schema"] != "2":
                raise ValueError(f"invalid or incomplete record at line {n}")
            frame = int(row["frame"])
            if frame <= last_frame:
                raise ValueError(f"non-increasing game frame at line {n}")
            last_frame = frame
            if row["producer"]:
                producer = int(row["producer"])
                if producer <= last_id:
                    raise ValueError(f"non-increasing producer at line {n}")
                last_id = producer
            if row["count_source"] not in COUNTS:
                raise ValueError(f"unknown source at line {n}")
            if (row["count_source"] == "missing") != (row["count"] == ""):
                raise ValueError(f"inconsistent presentation count at line {n}")
            if row["count_source"] in {"occluded", "failed"} and row["count"] != "0":
                raise ValueError(f"nonvisible display credit at line {n}")
            if row["suspension"] in {"no_scene", "overlay", "sr_failure"} and row["accepted_x"] not in {"", "1"}:
                raise ValueError(f"FG active during suspension at line {n}")
            for name in TIMES + ["qpc_ms"]:
                value = float(row[name]) if row[name] else None
                if value is not None and (not math.isfinite(value) or value < 0):
                    raise ValueError(f"invalid {name} at line {n}")
                row[name] = value
            if row["frame_ms"] is None or row["qpc_ms"] is None or row["qpc_ms"] < last_clock:
                raise ValueError(f"invalid game clock at line {n}")
            if last_clock >= 0 and abs(row["qpc_ms"] - last_clock - row["frame_ms"]) > .05:
                raise ValueError(f"missing record or inconsistent game interval at line {n}")
            last_clock = row["qpc_ms"]
            yield row


def stats(values):
    ordered = sorted(v for v in values if v is not None)
    count = len(ordered)
    if count == 0:
        return {"samples": 0, "missing": len(values)}
    return {
        "samples": count, "missing": len(values) - count,
        "mean": round(statistics.fmean(ordered), 4),
        "p95": ordered[math.ceil(.95 * count) - 1],
        "p99": ordered[math.ceil(.99 * count) - 1],
        "max": ordered[-1],
    }


def summarize(rows):
    if not rows:
        raise ValueError("no frame records")
    total = sum(r["frame_ms"] for r in rows)
    counts = collections.Counter()
    sources = collections.Counter()
    for row in rows:
        kind = row["count_source"]
        sources[kind] += 1
        if row["count"]:
            counts[kind] += int(row["count"])
    return {
        "frames": len(rows),
        "elapsed_ms": round(total, 4),
        "game_fps": round(1000 * len(rows) / total, 3) if total else None,
        "stalls_1s": sum(r["frame_ms"] >= 1000 for r in rows),
        "reset_frames": sum(r["reset"] == "1" for r in rows),
        "suspensions": dict(collections.Counter(r["suspension"] for r in rows)),
        "source_frames": dict(sources),
        "reported_by_source": dict(counts),
        "timing_ms": {k: stats([r[k] for r in rows]) for k in TIMES},
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path)
    parser.add_argument("--group", nargs="+", choices=FIELDS, help="separate distributions by exact column values")
    opts = parser.parse_args()
    try:
        rows = list(read_rows(opts.csv))
        result = {"all": summarize(rows)}
        if opts.group:
            groups = collections.defaultdict(list)
            for row in rows:
                key = ", ".join(f"{k}={row[k]}" for k in opts.group)
                groups[key].append(row)
            result["groups"] = {k: summarize(v) for k, v in groups.items()}
        print(json.dumps(result, indent=2, allow_nan=False))
    except (OSError, ValueError, csv.Error) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
