"""Create a source snapshot from a clean Arma FrameBridge checkout."""
import argparse
import io
import json
from pathlib import Path
import re
import subprocess
import tarfile

from package import create_zip, verify_zip, package_id, digest
from check_pair import ROOT, metadata, require

PREFIX = f"Arma-FrameBridge-{metadata()['release_tag']}-Source/"


def snapshot():
    revision, _ = package_id(False)
    # Use the exact tree, independent of ignored build outputs or autocrlf.
    raw = subprocess.check_output(["git", "-C", str(ROOT), "archive", "--format=tar", revision])
    files = {}
    with tarfile.open(mode="r:", fileobj=io.BytesIO(raw)) as archive:
        for item in archive:
            if item.isdir():
                continue
            name = item.name
            require(item.isfile() and re.fullmatch(r"[A-Za-z0-9._/-]+", name) and
                    not any(x in ("", ".", "..", "build", ".git") for x in name.split("/")) and
                    not name.lower().endswith((".dll", ".exe", ".bin", ".raw", ".log", ".zip", ".pdb")),
                    f"Unexpected source archive entry {name}")
            require(name not in files and name != "source.json", "Repeated or reserved entry")
            value = archive.extractfile(item).read().replace(b"\r\n", b"\n")
            if name.endswith((".bat", ".cmd")):
                value = value.replace(b"\n", b"\r\n")
            files[name] = value
    for entry in ["LICENSE", "build.bat", "helper/build_helper.bat", "bridgeprobe.c",
                  "shaders/color.h", "renderer/submission.inl", "tools/package.py"]:
        require(entry in files, "Missing " + entry)
    info = dict(metadata(), revision=revision,
                sha256={name: digest(data) for name, data in sorted(files.items())})
    files["source.json"] = (json.dumps(info, indent=2, sort_keys=True) + "\n").encode()
    return {PREFIX + name: data for name, data in files.items()}


def verify_tree():
    info = json.loads((ROOT / "source.json").read_bytes())
    require(re.fullmatch("[0-9a-f]{40}", info["revision"]), "Invalid source revision")
    for name, sha in info["sha256"].items():
        path = (ROOT / name).resolve()
        require(path.is_relative_to(ROOT) and path.is_file() and digest(path.read_bytes()) == sha,
                "Missing or changed source file " + name)
    print(f"Verified {len(info['sha256'])} source files for {info['revision']}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=["build", "verify", "check-tree"])
    parser.add_argument("archive", type=Path, nargs="?")
    args = parser.parse_args()
    if args.operation == "check-tree":
        verify_tree()
        return
    if not args.archive or not (ROOT / ".git").exists():
        parser.error("build/verify require a clean Git checkout and a ZIP path")
    files = snapshot()
    path = args.archive.resolve()
    if args.operation == "build":
        create_zip(path, files)
    verify_zip(path, files)
    print(f"Verified {len(files)} ZIP entries")
    print(digest(path.read_bytes()), "*" + path.name)


if __name__ == "__main__":
    main()
