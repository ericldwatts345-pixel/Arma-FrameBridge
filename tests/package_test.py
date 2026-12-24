"""Run drag-and-drop fixtures on disposable folders, never on a game."""
import argparse
import ctypes
from ctypes import wintypes
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from package import assemble, PREFIX, manifest, SETTINGS, INPUT, digest, require

DLL = "dinput8.dll"
HELPER = "FrameBridge/helper64.exe"
SET = "FrameBridge/settings.txt"
CUSTOM = b"\r\n\r\n0\r\ndlaa worldmotion techfsr sharpoff history\r\n"


def mock_archive(root):
    names = list(manifest(INPUT / "vendor.sha256")) + [
        DLL, HELPER, SET, "FrameBridge/README.txt", "FrameBridge/version.txt",
        "FrameBridge/build.json", "FrameBridge/licenses/Arma3UpscalingFramegen.txt"]
    files = {name: name.encode() for name in names}
    files[SET] = SETTINGS
    for name, data in assemble(files).items():
        p = root / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)



def game_folder(root, case):
    target = root / case
    target.mkdir()
    (target / "arma3_x64.exe").write_bytes(b"Not an executable")
    (target / "dinput8.dll.old").write_bytes(b"Unrelated backup")
    return target


def invoke(manager, action, game=None, success=True):
    args = [manager / "WorldManager.exe", action]
    if game:
        require((game / "arma3_x64.exe").read_bytes() == b"Not an executable", "Unsafe target")
        args.append(game)
    result = subprocess.run(args, capture_output=True, timeout=60)
    require(result.returncode == (0 if success else 1),
            f"{action} exited {result.returncode} {result.stdout!r} {result.stderr!r}")
    if game:
        require((game / "dinput8.dll.old").read_bytes() == b"Unrelated backup", "Unrelated backup lost")
    return result.stdout + result.stderr


def expect(game, state):
    require((game / DLL).is_file() == state and (game / "FrameBridge").is_dir() == state,
            f"Partial game state {game}")


def with_locked(path, action):
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    k.CreateFileW.restype = wintypes.HANDLE
    k.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                              wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    k.CloseHandle.argtypes = [wintypes.HANDLE]
    handle = k.CreateFileW(str(path), 0x80000000, 1, None, 3, 0, None)
    require(handle != ctypes.c_void_p(-1).value, f"Lock failed {path}")
    try:
        action()
    finally:
        k.CloseHandle(handle)


def copy_pair(root, game):
    payload = root / PREFIX
    require({p.name for p in payload.iterdir()} == {DLL, "FrameBridge"}, "Unexpected drop contents")
    shutil.copytree(payload, game, dirs_exist_ok=True)


def manager_tests(tmp, root):
    game = game_folder(tmp, "Arma 3 [test] \u00e9")
    invoke(root, "verify")
    require(not (root / "Install.cmd").exists(), "Installer shipped")
    require(subprocess.run([root / "WorldManager.exe", "install", game], capture_output=True).returncode == 2,
            "Installer still enabled")
    expect(game, False)
    copy_pair(root, game)
    expect(game, True)
    require((game / SET).read_bytes() == SETTINGS, "Package settings")
    (game / SET).write_bytes(CUSTOM)
    (game / "FrameBridge/source.txt").write_bytes(b"workshop_item=123\n")
    (game / "FrameBridge/custom.bin").write_bytes(b"Personal")
    invoke(root, "uninstall", game)
    expect(game, False)
    invoke(root, "rollback", game)
    require(not (game / "FrameBridge/source.txt").exists(), "Restored Workshop marker")
    extras = list(game.glob("WorldBackups/W24-*/previous/FrameBridge/custom.bin"))
    require(len(extras) == 1 and extras[0].read_bytes() == b"Personal", "Lost extras")
    require((extras[0].parent / "source.txt").exists(), "Lost Workshop marker")
    invoke(root, "uninstall", game)
    expect(game, False)
    invoke(root, "rollback", game)
    expect(game, True)
    require((game / SET).read_bytes() == CUSTOM, "Rollback lost settings")
    invoke(root, "rollback", game)
    expect(game, False)
    print("Manual copy, uninstall, rollback twice, custom settings, extras, marker and .old passed")

    absent = game_folder(tmp, "no-settings")
    copy_pair(root, absent)
    (absent / SET).rename(tmp / "held-settings")
    invoke(root, "uninstall", absent)
    invoke(root, "rollback", absent)
    require(not (absent / SET).exists(), "Restored defaults over missing settings")
    (absent / SET).write_bytes(b"")
    invoke(root, "uninstall", absent)
    invoke(root, "rollback", absent)
    require(not (absent / SET).read_bytes(), "Lost empty settings")
    print("Missing and empty settings restored exactly")

    # Deliberately lock the old proxy against renaming on a verified install.
    locked = game_folder(tmp, "locked")
    copy_pair(root, locked)
    with_locked(locked / DLL, lambda: invoke(root, "uninstall", locked, False))
    expect(locked, True)
    require(len(list(locked.glob("WorldBackups/*/restored.dat"))) == 1, "Failed to unwind a locked update")
    with_locked(locked / "arma3_x64.exe", lambda: invoke(root, "uninstall", locked, False))
    require(len(list(locked.glob("WorldBackups/*/complete.dat"))) == 0, "Busy game altered")
    print("Locked activation and game exclusion passed")

    foreign = game_folder(tmp, "foreign")
    (foreign / DLL).write_bytes(b"Unknown")
    invoke(root, "uninstall", foreign, False)
    (foreign / "FrameBridge").mkdir()
    (foreign / HELPER).write_bytes(b"Something else")
    invoke(root, "uninstall", foreign, False)
    require((foreign / DLL).read_bytes() == b"Unknown" and (foreign / HELPER).read_bytes() == b"Something else"
            and not (foreign / "WorldBackups").exists(), "Changed unrelated files")
    shutil.copyfile(root / PREFIX / DLL, foreign / DLL)
    invoke(root, "uninstall", foreign, False)
    require((foreign / HELPER).read_bytes() == b"Something else", "Replaced an unknown helper")

    payload = root / PREFIX
    original = (payload / SET).read_bytes()
    (payload / SET).write_bytes(original + b"extra")
    invoke(root, "verify", success=False)
    expect(game, False)
    (payload / SET).write_bytes(original)
    unexpected = payload / "FrameBridge/unlisted.dll"
    unexpected.write_bytes(b"Unlisted")
    invoke(root, "verify", success=False)
    unexpected.rename(tmp / "unused")
    notice = payload / "FrameBridge/licenses/Arma3UpscalingFramegen.txt"
    notice.rename(tmp / "notice")
    invoke(root, "verify", success=False)
    (tmp / "notice").rename(notice)
    invoke(root, "verify")
    print("Unknown proxy, mismatched helper, unexpected DLL, altered settings, missing notice passed")


def interrupted(tmp, root):
    payload = root / PREFIX
    for step in range(5):
        game = game_folder(tmp, "interrupt" + str(step))
        shutil.copyfile(payload / DLL, game / DLL)
        shutil.copytree(payload / "FrameBridge", game / "FrameBridge")
        (game / SET).write_bytes(CUSTOM)
        tx = game / "WorldBackups/W24-0000000000000001"
        old, stage = tx / "previous", tx / "stage"
        old.mkdir(parents=True)
        shutil.copytree(payload, stage)
        (tx / "pending.dat").write_bytes(b"W24T\x18\x18")
        for a, b, name in [(game, old, DLL), (game, old, "FrameBridge"),
                           (stage, game, "FrameBridge"), (stage, game, DLL)][:step]:
            # Every path is in a fresh, isolated fixture under build/.
            require((a / name).resolve().is_relative_to(tmp) and (b / name).resolve().is_relative_to(tmp),
                    "Non-local transaction")
            (a / name).rename(b / name)
        invoke(root, "uninstall", game, False)
        if step == 4:
            original = (game / DLL).read_bytes()
            (game / DLL).write_bytes(b"New owner")
            invoke(root, "rollback", game, False)
            require((game / DLL).read_bytes() == b"New owner", "Replaced intervening edit")
            (game / DLL).write_bytes(original)
        invoke(root, "rollback", game)
        require((game / SET).read_bytes() == CUSTOM and (tx / "restored.dat").exists(),
                f"Failed to recover step {step}")
        expect(game, True)
    print("All five interrupted move states and an intervening edit passed")


def previous(tmp, root, source):
    target = game_folder(tmp, "upgrade23")
    (target / "FrameBridge").mkdir()
    pins = manifest(INPUT / "previous.sha256")
    with zipfile.ZipFile(source) as z:
        for name in (DLL, HELPER):
            data = z.read(name)
            require(digest(data) == pins[name], "Wrong prior build")
            (target / name).write_bytes(data)
    (target / SET).write_bytes(CUSTOM)
    (target / "FrameBridge/uninstall.bat").write_bytes(b"legacy")
    (target / "FrameBridge/source.txt").write_bytes(b"workshop_item=123")
    invoke(root, "uninstall", target, False)
    for name in pins:
        require(digest((target / name).read_bytes()) == pins[name], "World 23 hash mismatch")
    require((target / SET).read_bytes() == CUSTOM and (target / "FrameBridge/source.txt").exists(),
            "Changed World 23 files")
    print("World 23 removal refused")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate", action="store_true")
    parser.add_argument("--archive", type=Path)
    parser.add_argument("--previous", type=Path)
    args = parser.parse_args()
    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=build) as name:
        tmp = Path(name).resolve()
        require(tmp.parent == build.resolve(), "Unsafe fixture folder")
        root = tmp / "archive"
        if args.archive:
            from package import assemble, runtime, verify_zip
            files = assemble(runtime(args.archive, args.candidate))
            verify_zip(args.archive, files)
            for rel, data in files.items():
                dest = root / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(data)
        else:
            mock_archive(root)
        manager_tests(tmp, root)
        interrupted(tmp, root)
        if args.previous:
            previous(tmp, root, args.previous)


if __name__ == "__main__":
    main()
