"""Check the exact release layout and manual copy/removal in a disposable game."""
import argparse
from pathlib import Path
import sys
import tempfile
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import package as pkg


def fixture(tmp):
    vendors = {name: name.encode() for name in pkg.manifest(pkg.INPUT / "vendor.sha256")}
    binaries = {}
    for name in ("dinput8.dll", "helper64.exe"):
        binaries[name] = tmp / name
        binaries[name].write_bytes(name.encode())

    def inspect(path, name):
        return {"matches": True, "sha256": pkg.digest(path.read_bytes())}

    with patch.object(pkg, "NAMES", binaries), patch.object(pkg, "inspect_image", inspect), \
            patch.object(pkg, "vendor_files", return_value=vendors), \
            patch.object(pkg, "package_id", return_value=("a" * 40, False)):
        return pkg.runtime(tmp)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", type=Path)
    parser.add_argument("--candidate", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        archive = args.archive or tmp / "test.zip"
        files = pkg.runtime(archive, args.candidate) if args.archive else fixture(tmp)
        expected = set(pkg.manifest(pkg.INPUT / "vendor.sha256")) | {
            "dinput8.dll", "README.txt", "FrameBridge/helper64.exe",
            "FrameBridge/settings.txt", "FrameBridge/licenses/Arma3UpscalingFramegen.txt"}
        pkg.require(set(files) == expected, "Unexpected release contents")
        if not args.archive:
            pkg.create_zip(archive, files)
        pkg.verify_zip(archive, files)
        game = tmp / "Arma 3 [test]"
        game.mkdir()
        backup = tmp / "backup"
        backup.mkdir()
        (game / "arma3_x64.exe").write_bytes(b"fixture")
        (game / "dinput8.dll.old").write_bytes(b"unrelated")
        with zipfile.ZipFile(archive) as z:
            z.extractall(game, sorted(expected - {"README.txt"}))
        for name in ("dinput8.dll", "FrameBridge/helper64.exe"):
            pkg.require((game / name).read_bytes() == files[name], "Binary mismatch")
        pkg.require(files["README.txt"] == pkg.crlf(pkg.INPUT / "README.txt"), "Unexpected README content")
        settings = Path("FrameBridge/settings.txt")
        (game / settings).write_bytes(b"custom")
        for name in ("dinput8.dll", "FrameBridge"):
            (game / name).rename(backup / name)
        pkg.require((backup / settings).read_bytes() == b"custom" and
                    {p.name for p in game.iterdir()} == {"arma3_x64.exe", "dinput8.dll.old"},
                    "Manual removal failed")
        print("Minimal ZIP, binary hashes, manual copy, backup and removal passed")


if __name__ == "__main__":
    main()
