"""Build and verify a local World 24 test ZIP. No download or publication."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile
import zipfile

from check_pair import ROOT, NAMES, inspect_image, require

INPUT = ROOT / "package"
SETTINGS = b"\r\n\r\n1\r\ndlaa sharpoff worldmotion\r\n"


def digest(value):
    return hashlib.sha256(value).hexdigest()


def crlf(path):
    return path.read_text(encoding="utf-8").replace("\n", "\r\n").encode("utf-8")


def manifest(path):
    items = {}
    for row in path.read_text(encoding="ascii").splitlines():
        sha, name = row.split(" *")
        require(re.fullmatch("[a-f0-9]{64}", sha) and name not in items and
                re.fullmatch(r"(?:FrameBridge/(?:licenses/)?)?[A-Za-z0-9_][A-Za-z0-9._-]*", name),
                f"Bad inventory entry {name}")
        items[name] = sha
    return items


def package_id(candidate):
    if (ROOT / ".git").exists():
        def git(*args):
            return subprocess.check_output(["git", "-C", str(ROOT), *args], text=True).strip()
        rev = git("rev-parse", "HEAD")
        dirty = bool(git("status", "--porcelain=v1", "--untracked-files=normal"))
        require(candidate or not dirty, "Use a clean source tree for a verified package")
    else:
        rev = json.loads((ROOT / "source.json").read_bytes())["revision"]
        dirty = False
    require(re.fullmatch("[0-9a-f]{40}", rev), "Missing source commit")
    return rev, dirty


def vendor_files(source):
    pins = manifest(INPUT / "vendor.sha256")
    require(len(pins) == 16 and sum(n.endswith(".dll") for n in pins) == 11,
            "Need 11 pinned libraries and five third-party notices")
    result = {}
    if source.is_dir():
        for name in pins:
            path = source / name
            require(path.resolve().is_relative_to(source.resolve()), "Vendor path escapes input")
            result[name] = path.read_bytes()
    else:
        with zipfile.ZipFile(source) as archive:
            for name in pins:
                keys = [n for n in (name, "Payload/" + name, "Copy into Arma 3/" + name) if n in archive.namelist()]
                require(len(keys) == 1 and archive.namelist().count(keys[0]) == 1, f"Ambiguous input {name}")
                require(archive.getinfo(keys[0]).file_size < 100 * 1024 * 1024, "Oversized vendor file")
                result[name] = archive.read(keys[0])
    for name, sha in pins.items():
        require(digest(result[name]) == sha, f"Vendor component differs from pinned bytes {name}")
    return result


def runtime(source, candidate=False):
    payload = vendor_files(source)
    rev, dirty = package_id(candidate)
    details = [f"Source revision: {rev}", f"Build: {'candidate' if candidate else 'verified'}"]
    if dirty:
        details.append("Modified working tree")
    for name, path in NAMES.items():
        info = inspect_image(path, name)
        require(candidate or info["matches"], "Unreproduced build " + name)
        details.append(f"{name} SHA-256: {info['sha256']}")
        data = path.read_bytes()
        require(digest(data) == info["sha256"], "Binary changed during packaging")
        payload[name if name.endswith(".dll") else "FrameBridge/" + name] = data
    payload["README.txt"] = crlf(INPUT / "README.txt") + (
        "\r\nBuild information\r\n" + "\r\n".join(details) + "\r\n").encode("ascii")
    payload["FrameBridge/licenses/Arma3UpscalingFramegen.txt"] = (ROOT / "LICENSE").read_bytes()
    payload["FrameBridge/settings.txt"] = SETTINGS
    require(len(payload) == 21, "Unexpected payload size")
    return payload


def create_zip(output, files):
    # Never replace an existing deliverable. A private temporary filename
    # is promoted only after a full read and exact inventory verification.
    require(not output.exists(), f"Output already exists {output}")
    with tempfile.TemporaryDirectory(dir=output.parent) as folder:
        partial = Path(folder) / "check.zip"
        with zipfile.ZipFile(partial, "x", compression=zipfile.ZIP_DEFLATED, compresslevel=5) as archive:
            for name, data in sorted(files.items()):
                item = zipfile.ZipInfo(name, (2026, 12, 17, 0, 0, 0))
                item.create_system = 0
                item.external_attr = 32
                archive.writestr(item, data, zipfile.ZIP_DEFLATED, 5)
        verify_zip(partial, files)
        partial.rename(output)


def verify_zip(archive_path, files):
    with zipfile.ZipFile(archive_path) as archive:
        require(archive.namelist() == sorted(files), "Unexpected names, order or duplicate entries")
        for name, wanted in sorted(files.items()):
            entry = archive.getinfo(name)
            require(entry.file_size == len(wanted) and entry.external_attr == 32 and
                    entry.compress_type == zipfile.ZIP_DEFLATED and archive.read(entry) == wanted,
                    f"Invalid ZIP entry {name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("build", "verify"))
    parser.add_argument("archive", type=Path)
    parser.add_argument("--runtime", type=Path, help="Local folder or previous package containing FrameBridge")
    parser.add_argument("--candidate", action="store_true", help="report untagged test identity and allow hash changes")
    args = parser.parse_args()
    if args.operation == "build" and not args.runtime:
        parser.error("build needs --runtime")
    path = args.archive.resolve()
    files = runtime(args.runtime or path, args.candidate)
    if args.operation == "build":
        create_zip(path, files)
    verify_zip(path, files)
    print(f"Verified {len(files)} ZIP files and both PE identities")
    print(digest(path.read_bytes()), "*" + path.name)


if __name__ == "__main__":
    main()
