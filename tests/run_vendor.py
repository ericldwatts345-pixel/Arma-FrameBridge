"""Run a synthetic D3D11 -> real helper -> D3D12 route without starting Arma."""
import argparse
import datetime
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from package import vendor_files, INPUT, manifest, require
from check_pair import NAMES, inspect_image

BUILD = ROOT / "build"
ROUTES = {
    "smoke": [("real", "sr-only"), ("realsample", "sr-only"), ("real1440", "world-toggle")],
    "world": [("real1440", name) for name in (
        "world", "world-off", "world-sweep", "world-rotor", "world-escort", "world-depth", "world-depth-off",
        "world-overlay", "world-menu", "world-toggle", "idle")],
    "switch": [("real1440", name) for name in ("restart", "staged")],
    "failure": [("real1440", name) for name in ("loss", "no-restart", "resize")],
    "fsr": [("real1440", name) for name in ("fsr", "fsr-menu")],
    "multi": [("real1440", name) for name in ("3x", "4x")],
}


def execute(args, folder, log, seconds=150):
    env = dict(os.environ, TMP=str(folder), TEMP=str(folder))
    with log.open("wb") as out:
        result = subprocess.run(args, cwd=ROOT, env=env, stdout=out, stderr=subprocess.STDOUT,
                                creationflags=subprocess.CREATE_NO_WINDOW, timeout=seconds)
    result.check_returncode()
    return log.read_bytes()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runtime", type=Path, help="trusted archive or root containing FrameBridge and licenses")
    parser.add_argument("--suite", choices=list(ROUTES), default="smoke")
    parser.add_argument("--case", choices={route for group in ROUTES.values() for _, route in group})
    args = parser.parse_args()
    # Make a clean, pinned runtime. Do not run a helper from a supplied ZIP.
    image = NAMES["helper64.exe"]
    verified = inspect_image(image, image.name)["sha256"]
    work = BUILD / ("vendor-" + datetime.datetime.now().strftime("%y%m%d-%H%M%S-%f"))
    work.mkdir()
    print("Preserving logs and synthetic captures in", work, flush=True)
    require(len(str(work)) < 150, "Choose a shorter checkout path")
    for name, data in vendor_files(args.runtime).items():
        path = work / name
        path.parent.mkdir(exist_ok=True, parents=True)
        path.write_bytes(data)
    local = work / "FrameBridge"
    helper = local / image.name
    shutil.copyfile(image, helper)
    require(hashlib.sha256(helper.read_bytes()).hexdigest() == verified, "Helper changed during staging")
    publisher = BUILD / "publisher_test.exe"
    if not publisher.exists():
        subprocess.run([sys.executable, "-B", "tests/run.py", "cpu", "--case", "publisher"], cwd=ROOT, check=True)
    for name in manifest(INPUT / "vendor.sha256"):
        if name.endswith(".dll"):
            company = "AMD" if Path(name).name.startswith("amd_") else "NVIDIA"
            execute([publisher, company, work / name], work, work / (Path(name).name + ".log"))
    print("Publisher checks passed", flush=True)
    failures = []
    for variant, case in ([("real1440", args.case)] if args.case else ROUTES[args.suite]):
        print(variant, case, flush=True)
        try:
            log = work / (variant + "-" + case + ".log")
            result = execute([BUILD / (variant + ".exe"), helper, local, "--" + case], work, log)
            require(b"all bridge live tests passed" in result, "Missing success record")
        except (subprocess.SubprocessError, OSError, ValueError) as exc:
            print(f"FAILED {case}  {exc}", flush=True)
            failures.append((variant, case))
            if isinstance(exc, subprocess.TimeoutExpired):
                break
    require(not failures, f"Vendor failures {failures}")
    print("All selected real helper tests passed")


if __name__ == "__main__":
    main()
