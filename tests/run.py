"""Independent Windows checks. build.bat generates the fixed shader table first."""
import argparse
from pathlib import Path
import os
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
CC = os.environ.get("CC") or "x86_64-w64-mingw32-clang"
CXX = os.environ.get("CXX") or "x86_64-w64-mingw32-clang++"
RC = os.environ.get("WINDRES") or "x86_64-w64-mingw32-windres"
SHADERS = ["shader_programs.c"]
RENDER = [*SHADERS, "-ld3d11", "-lgdi32"]
LINK = ["fgpanel.c", "armarender.c", *RENDER, "-ldxgi"]
FULL = ["fgbridge.c", *LINK]
CPU = ["protocol", "submit", "armarender", "lifecycle", "bootstrap", "publisher",
       "package", "benchmark", "programs"]
DEVICE = ["world", "sight", "render", "motion_lifetime", "panel"]
GPU = [*DEVICE, "bridgeprobe", "bridgelive", "bridgelive_sampling"]


def run(*args, log=None, timeout=180):
    print("  ", " ".join(map(str, args)), flush=True)
    if log is None:
        subprocess.run(args, cwd=ROOT, check=True, timeout=timeout)
        return
    with log.open("wb") as out:
        result = subprocess.run(args, cwd=ROOT, timeout=timeout, stdout=out, stderr=subprocess.STDOUT)
    lines = log.read_text(encoding="utf-8", errors="replace").splitlines()
    print("\n".join(lines[-(16 if result.returncode else 3):]))
    result.check_returncode()


def version_fixtures():
    # VERSIONINFO-only stand-ins. Never launch the mock helpers.
    rc = (ROOT / "helper/helper64.rc").read_text(encoding="utf-8")
    data = {
        "matching": rc,
        "legacy": "\n".join(line for line in rc.splitlines() if "BridgeProtocol" not in line) + "\n",
        "incompatible": rc.replace('FGB_PROTO_STR', '"999"'),
        "other_revision": rc.replace('MOD_VERSION_STR', '"Other World build"'),
    }
    fixture = BUILD / "fixture.c"
    fixture.write_text("int main(void){return 0;}\n", encoding="ascii")
    files = {}
    for name, text in data.items():
        src, obj, out = [BUILD / ("fixture-" + name + ext) for ext in (".rc", ".o", ".exe")]
        src.write_text(text, encoding="utf-8")
        run(RC, "-I", ROOT, "-O", "coff", "-o", obj, src)
        run(CC, "-static", "-o", out, fixture, obj)
        files[name] = out
    return [files["matching"], BUILD / "dinput8.dll", files["legacy"], files["incompatible"], files["other_revision"]]


def check(case, warp=False):
    if case in ("package", "benchmark"):
        run(sys.executable, "-B", "tests/package_test.py" if case == "package" else "tests/test_benchmark.py")
        return
    flags = ["-O2", "-Wall", "-static"]
    flags.append("-DFGB_RELEASE" if case == "bootstrap" else "-DFGB_DEV")
    if warp:
        flags.append("-DFGB_WARP")
    if case in ("programs", "world", "sight", "panel"):
        flags.append("-DWORLD_EMBEDDED")
    if case in ("bootstrap", "publisher"):
        flags.append("-municode")
    if case in ("protocol", "armarender", "programs", "bootstrap", "publisher"):
        flags.append("-Wextra")
    source = {"lifecycle": "helper_lifecycle", "bridgelive_sampling": "bridgelive"}.get(case, case)
    if case == "bridgelive_sampling":
        flags.append("-DSAMPLING")
    cpp = case in ("submit", "publisher")
    if cpp:
        flags.append("-std=c++17")
    links = {
        "world": RENDER, "sight": RENDER, "render": RENDER, "motion_lifetime": FULL, "panel": RENDER,
        "bridgelive": LINK, "bridgelive_sampling": LINK, "bridgeprobe": [*FULL, "-ldxguid"],
        "lifecycle": [*SHADERS, "-lgdi32"], "programs": SHADERS, "bootstrap": ["-ldxguid"],
        "publisher": ["-lwintrust", "-lcrypt32"]
    }
    stem = ("warp_" if warp else "") + (case if case == "bridgelive_sampling" else source + "_test")
    exe = BUILD / (stem + ".exe")
    run(CXX if cpp else CC, *flags, "-o", exe, f"tests/{source}_test." + ("cpp" if cpp else "c"),
        *links.get(case, []))
    if case == "publisher":
        run(exe, "neither", BUILD / "dinput8.dll")
        run(exe, "neither", Path(os.environ["SystemRoot"]) / "System32/version.dll")
        return
    arguments = version_fixtures() if case == "bootstrap" else []
    run(exe, *arguments, log=BUILD / (stem + ".txt"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("suite", choices=("cpu", "warp", "gpu", "test"), type=str.lower)
    parser.add_argument("--case", choices=[*CPU, *GPU], action="append")
    args = parser.parse_args()
    cases = {"cpu": CPU, "warp": DEVICE, "gpu": GPU, "test": CPU + GPU}[args.suite]
    if args.case:
        if not set(args.case).issubset(cases):
            parser.error("case not in selected suite")
        cases = args.case
    BUILD.mkdir(exist_ok=True)
    failed = []
    for case in cases:
        t = time.monotonic()
        print(f"=== {args.suite} / {case} ===", flush=True)
        try:
            check(case, args.suite == "warp")
        except (OSError, subprocess.SubprocessError, ValueError) as exc:
            print(f"FAILED {case}  {exc}", file=sys.stderr, flush=True)
            failed.append(case)
        else:
            print(f"PASS {case} ({time.monotonic()-t:.2f}s)", flush=True)
    if failed:
        print("Failures", *failed)
        return 1
    print(len(cases), args.suite, "checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
