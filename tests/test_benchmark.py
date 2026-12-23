"""Hand-worked route with a long stall and six delayed GPU results."""
import csv
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import bench


def main():
    rows = []
    clock = 0
    for n in range(12):
        row = dict.fromkeys(bench.FIELDS, "")
        dt = 1300 if n == 7 else 20
        clock += dt
        row.update(schema="2", frame=n + 1, producer=n, path="bridge",
                   frame_ms=dt, qpc_ms=clock, handoff_ms=0.25,
                   gpu_interval_ms=n + 1 if n < 6 else "", scene=2 if n == 3 else 1,
                   sr_backend="nvidia" if n < 6 else "amd", reset=int(n == 7),
                   motion=["fast", "full", "world"][n // 4], requested_x="2",
                   accepted_x="1" if n == 3 else "2", suspension="overlay" if n == 3 else "none",
                   count_source="nvidia" if n < 6 else "amd_estimate", count=1 if n == 3 else 2)
        if n == 11:
            row.update(count_source="failed", count=0, accepted_x="")
        rows.append(row)
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "route.csv"

        def load():
            with path.open("w", newline="", encoding="utf-8") as stream:
                writer = csv.DictWriter(stream, bench.FIELDS)
                writer.writeheader()
                writer.writerows(rows)
            return list(bench.read_rows(path))

        result = bench.summarize(load())
        assert result["frames"] == 12 and result["elapsed_ms"] == 1520 and result["stalls_1s"] == 1
        assert result["reported_by_source"] == {"nvidia": 11, "amd_estimate": 10, "failed": 0}
        assert result["timing_ms"]["gpu_interval_ms"] == {
            "samples": 6, "missing": 6, "mean": 3.5, "p95": 6, "p99": 6, "max": 6}
        for i, key, value in [(3, "accepted_x", 2), (4, "producer", 2), (11, "count", 1),
                              (9, "frame_ms", -1), (8, "gpu_interval_ms", "nan")]:
            original = rows[i][key]
            rows[i][key] = value
            try:
                load()
            except ValueError:
                pass
            else:
                raise AssertionError(f"accepted bad {key}")
            rows[i][key] = original
    print("v2 reader verified producer order, missing samples, suspension, failure and 1300 ms stall")


if __name__ == "__main__":
    main()
