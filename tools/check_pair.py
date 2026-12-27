"""Offline, read-only PE version and package checks for native Windows builds."""
import argparse
import ctypes
import hashlib
import json
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
NAMES = {"dinput8.dll": ROOT / "build/dinput8.dll",
         "helper64.exe": ROOT / "helper/build/helper64.exe"}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def define(name, header="version.h"):
    text = (ROOT / header).read_text(encoding="utf-8")
    return re.search(r"^#define " + name + r"\s+(.+)$", text, re.M)[1].strip().strip('"')


def metadata():
    return {
        "version": define("MOD_VERSION"), "release_tag": "v" + define("MOD_VERSION"),
        "world": int(define("MOD_WORLD")),
        "wire": int(define("FGB_PROTO", "protocol_version.h")),
        "file_version": list(map(int, define("MOD_VERSION_RC").split(","))),
        "update_sequence": int(define("MOD_VERSION_NUM")),
        "reviewed_tag": "v1.0",
        "reviewed_revision": "2d14bfbb422ac2042b394bf6fa6f6df2f5b82ec8",
        "local_base": "37f55d4aa77ac3fa998cea03598b10181369c63c",
    }


def pe_version(path, fields):
    # Use version.dll without loading code from the image being examined.
    version = ctypes.WinDLL("version.dll", winmode=0x800, use_last_error=True)
    length = version.GetFileVersionInfoSizeW(str(path), None)
    require(0 < length <= 1024 * 1024, f"Bad VERSIONINFO size for {path}")
    data = ctypes.create_string_buffer(length)
    require(version.GetFileVersionInfoW(str(path), 0, length, data), f"No version for {path}")

    def query(name):
        p = ctypes.c_void_p()
        n = ctypes.c_uint()
        require(version.VerQueryValueW(data, name, ctypes.byref(p), ctypes.byref(n))
                and p.value and n.value, f"Missing {name} in {path.name}")
        return p, n.value

    ret = {}
    for key in fields:
        p, n = query("\\StringFileInfo\\040904B0\\" + key)
        ret[key] = ctypes.wstring_at(p, n).rstrip("\0")
    p, n = query("\\")
    require(n >= 52, "Short VS_FIXEDFILEINFO")
    nums = struct.unpack_from("<13I", ctypes.string_at(p, 52))
    require(nums[0] == 0xFEEF04BD, "Malformed version information")
    ret["file_version"] = [nums[2] >> 16, nums[2] & 65535, nums[3] >> 16, nums[3] & 65535]
    return ret


def shader_compiler():
    buffer = ctypes.create_unicode_buffer(1024)
    n = ctypes.windll.kernel32.GetSystemDirectoryW(buffer, len(buffer))
    require(0 < n < len(buffer), "System directory unavailable")
    path = Path(buffer.value) / "d3dcompiler_47.dll"
    return {"sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
            "file_version": pe_version(path, [])["file_version"]}


def inspect_image(path, name):
    data = path.read_bytes()
    pe = int.from_bytes(data[60:64], "little")
    require(data[:2] == b"MZ" and data[pe:pe + 6] == b"PE\0\0d\x86",
            f"{name} must be x86-64 PE")
    require(bool(data[pe + 23] & 32) == name.endswith(".dll"), f"Wrong image type for {name}")
    info = metadata()
    resource = pe_version(path, ("OriginalFilename", "FileVersion", "ProductVersion", "BridgeProtocol"))
    require(resource["OriginalFilename"] == name, f"Wrong filename for {name}")
    require(resource["file_version"] == info["file_version"] and
            resource["FileVersion"] == resource["ProductVersion"] == info["version"],
            f"Mismatched package for {name}")
    require(resource["BridgeProtocol"] == str(info["wire"]), f"Wrong wire version for {name}")
    # Detect accidental packaging of a developer build.
    lower = data.lower()
    for flag in ("bridgeprobe.txt", "fakeamd", "motioncap", "scope_fill.txt", "sweep.txt",
                 "bench_go.txt", "fgbridge_on.txt", "shot_go.txt", "bridge_go.txt",
                 "motioncap_run.txt", "fgb_fsr_noreact"):
        require(flag.encode() not in lower and flag.encode("utf-16le") not in lower,
                f"Development control in {name} ({flag})")
    digest = hashlib.sha256(data).hexdigest()
    want, local = (ROOT / (name + ".sha256")).read_text(encoding="ascii").strip().split(" *")
    require(local == name and re.fullmatch("[0-9a-f]{64}", want), f"Invalid baseline {name}")
    return {"sha256": digest, "baseline": want, "matches": digest == want, **resource}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--strict", action="store_true", help="require release baseline hashes")
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    result = {"identity": metadata(), "shader_compiler": shader_compiler()}
    bad = False
    for name, path in NAMES.items():
        try:
            item = inspect_image(path, name)
            if not item["matches"] and args.strict:
                bad = True
        except (OSError, ValueError, IndexError) as exc:
            item = {"error": str(exc), "matches": False}
            bad = True
        result[name] = item
    text = json.dumps(result, sort_keys=True, indent=2)
    print(text)
    if args.report:
        args.report.write_text(text + "\n", encoding="utf-8")
    return int(bad)


if __name__ == "__main__":
    sys.exit(main())
