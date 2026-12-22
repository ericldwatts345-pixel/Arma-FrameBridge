// Self-update from the Steam Workshop copy (as Rome 2's / Attila's update.c). Steam keeps the subscribed item at
// steamapps\workshop\content\107410\<item>\ (dinput8.dll + FrameBridge\) up to date; install.bat, run from there once,
// copies it into the game folder and writes FrameBridge\source.txt with the item's id. Only that item is followed. At
// each start: if the item's dinput8.dll carries a higher version marker, it replaces ours for the next start (a loaded
// DLL can be renamed: ours becomes dinput8.dll.old, deleted on the next start). The DLL and the helper are one release,
// so FrameBridge follows the DLL that runs: when the item's FrameBridge is this DLL's version and the installed one is
// older, it is copied in before the helper starts (version.txt last). Never downgrades, uses no network, ignores files
// without the marker or not fully downloaded, and on any failure keeps what is installed and says so in the log.
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "version.h"
static const char MARKER[] = "Arma3UpscalingFramegen-version:";
#define STR_(x) #x
#define STR(x) STR_(x)
__attribute__((used)) static const char g_marker[] = "Arma3UpscalingFramegen-version:" STR(MOD_VERSION_NUM);

// The version marker in a file, or 0 (missing, unreadable, not a PE file, or no marker).
static int marker_in(const char *buf, size_t n) {
    if (n < 0x400 || buf[0] != 'M' || buf[1] != 'Z') return 0;
    for (size_t i = 0; i + sizeof MARKER <= n; i++)  // room for the prefix and at least one digit
        if (buf[i] == 'A' && memcmp(buf + i, MARKER, sizeof MARKER - 1) == 0) {
            int v = 0;
            for (size_t j = i + sizeof MARKER - 1; j < n && buf[j] >= '0' && buf[j] <= '9' && v < 100000; j++)
                v = v * 10 + (buf[j] - '0');
            if (v) return v;  // the bare prefix (MARKER itself) is in the file too; skip it
        }
    return 0;
}
static int file_version(const wchar_t *path) {
    enum { CAP = 2 << 20 };
    FILE *f = _wfopen(path, L"rb");
    if (!f) return 0;
    char *buf = HeapAlloc(GetProcessHeap(), 0, CAP);
    size_t n = buf ? fread(buf, 1, CAP, f) : 0;
    fclose(f);
    int v = buf ? marker_in(buf, n) : 0;
    if (buf) HeapFree(GetProcessHeap(), 0, buf);
    return v;
}

// 1 if the file is at least as long as its own PE header says (the end of its last section): a Workshop download Steam
// has not finished passes the version marker, which sits early in the file
static int pe_complete(const wchar_t *path) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    static unsigned char h[4096];
    DWORD n = 0, size = GetFileSize(f, NULL);
    BOOL ok = ReadFile(f, h, sizeof h, &n, NULL);
    CloseHandle(f);
    if (!ok || n < 0x40 || h[0] != 'M' || h[1] != 'Z') return 0;
    DWORD pe = *(DWORD *)(h + 0x3C);
    if (pe > n - sizeof(IMAGE_NT_HEADERS32)) return 0;
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(h + pe);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    DWORD end = 0;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if ((unsigned char *)(sec + i + 1) > h + n) return 0;
        if (sec[i].PointerToRawData + sec[i].SizeOfRawData > end) end = sec[i].PointerToRawData + sec[i].SizeOfRawData;
    }
    return end && size != INVALID_FILE_SIZE && size >= end;
}

// self = this DLL's path, ws = the Workshop copy. Returns 1 if the game folder now holds the newer version.
static int update_from(const wchar_t *self, const wchar_t *ws, int mine, void (*log)(const char *fmt, ...)) {
    wchar_t old_[MAX_PATH], new_[MAX_PATH];
    if (wcslen(self) + 5 >= MAX_PATH) return 0;
    swprintf(old_, MAX_PATH, L"%ls.old", self);
    swprintf(new_, MAX_PATH, L"%ls.new", self);
    DeleteFileW(old_);  // left by the previous update; not loaded any more
    if (GetFileAttributesW(ws) == INVALID_FILE_ATTRIBUTES) return 0;  // unsubscribed since
    int theirs = file_version(ws);
    if (theirs <= mine) return 0;
    if (!pe_complete(ws)) {
        log("update: the Workshop has version %d, but its file is not complete yet (Steam still downloading?) - next start", theirs);
        return 0;
    }
    if (!CopyFileW(ws, new_, FALSE) || file_version(new_) != theirs || !pe_complete(new_)) {
        log("update: the Workshop has version %d, but copying it failed (error %lu) - run install.bat in the Workshop "
            "folder to update", theirs, GetLastError());
        DeleteFileW(new_);
        return 0;
    }
    if (!MoveFileExW(self, old_, MOVEFILE_REPLACE_EXISTING)) {
        log("update: the Workshop has version %d, but this DLL could not be renamed (error %lu) - run install.bat",
            theirs, GetLastError());
        DeleteFileW(new_);
        return 0;
    }
    if (!MoveFileExW(new_, self, MOVEFILE_REPLACE_EXISTING)) {
        DWORD e = GetLastError();
        MoveFileExW(old_, self, MOVEFILE_REPLACE_EXISTING);  // put ours back
        DeleteFileW(new_);
        log("update: installing version %d failed (error %lu) - run install.bat", theirs, e);
        return 0;
    }
    log("update: installed version %d from the Steam Workshop; it takes effect the next time the game starts", theirs);
    return 1;
}

// FrameBridge\version.txt: "addon_version=N" (tools/pack_release.sh; none = 0)
static int addon_version(const wchar_t *dir) {
    wchar_t p[MAX_PATH];
    char buf[64] = {0};
    if (swprintf(p, MAX_PATH, L"%ls\\version.txt", dir) < 0) return 0;
    FILE *f = _wfopen(p, L"rb");
    if (!f) return 0;
    fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    const char *v = strstr(buf, "addon_version=");
    return v ? atoi(v + 14) : 0;
}

// the Workshop item id install.bat wrote, digits only, or 0
static int addon_item(const wchar_t *game_fb, wchar_t *id, int n) {
    wchar_t p[MAX_PATH];
    char buf[64] = {0};
    if (swprintf(p, MAX_PATH, L"%ls\\source.txt", game_fb) < 0) return 0;
    FILE *f = _wfopen(p, L"rb");
    if (!f) return 0;
    fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    const char *v = strstr(buf, "workshop_item=");
    if (!v) return 0;
    v += 14;
    int k = 0;
    while (v[k] >= '0' && v[k] <= '9' && k < n - 1 && k < 20) id[k] = (wchar_t)v[k], k++;
    id[k] = 0;
    return k > 0 && (!v[k] || strchr("\r\n \t", v[k]));
}

static int sync_dir(const wchar_t *dst, const wchar_t *src, int *copied) {
    wchar_t pat[MAX_PATH], s[MAX_PATH], d[MAX_PATH];
    if (swprintf(pat, MAX_PATH, L"%ls\\*", src) < 0) return 1;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 1;
    int failed = 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..") || !_wcsicmp(fd.cFileName, L"version.txt")) continue;
        if (swprintf(s, MAX_PATH, L"%ls\\%ls", src, fd.cFileName) < 0 || swprintf(d, MAX_PATH, L"%ls\\%ls", dst, fd.cFileName) < 0) {
            failed++;
            continue;
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            CreateDirectoryW(d, NULL);
            failed += sync_dir(d, s, copied);
            continue;
        }
        if (CopyFileW(s, d, FALSE)) (*copied)++;
        else failed++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return failed;
}

// game_fb = <game>\FrameBridge, ws_fb = the item's FrameBridge, want = the running DLL's version: copied only when the
// item has exactly that version and the installed one is older. Returns the number of files copied.
static int addon_update_from(const wchar_t *game_fb, const wchar_t *ws_fb, int want, void (*log)(const char *fmt, ...)) {
    if (GetFileAttributesW(game_fb) == INVALID_FILE_ATTRIBUTES) return 0;  // not installed: never install it
    if (GetFileAttributesW(ws_fb) == INVALID_FILE_ATTRIBUTES) return 0;    // unsubscribed since
    int theirs = addon_version(ws_fb), mine = addon_version(game_fb);
    if (theirs != want || theirs <= mine) return 0;
    wchar_t s[MAX_PATH], d[MAX_PATH];
    int copied = 0, failed = sync_dir(game_fb, ws_fb, &copied);
    if (!failed && (swprintf(s, MAX_PATH, L"%ls\\version.txt", ws_fb) < 0 || swprintf(d, MAX_PATH, L"%ls\\version.txt", game_fb) < 0 ||
                    !CopyFileW(s, d, FALSE)))
        failed++;
    if (failed)
        log("update: FrameBridge version %d from the Steam Workshop: %d file(s) could not be copied - run install.bat in the "
            "Workshop folder", theirs, failed);
    else
        log("update: FrameBridge version %d installed from the Steam Workshop (was %d, %d files)", theirs, mine, copied + 1);
    return failed ? 0 : copied + 1;
}

// dir = the game folder (steamapps\common\Arma 3, this DLL's); the item is in the same library's steamapps\workshop.
// Before the helper starts.
void update_check(const wchar_t *dir, void (*log)(const char *fmt, ...)) {
    wchar_t me[MAX_PATH], game_fb[MAX_PATH], ws[MAX_PATH], id[24];
    if (swprintf(me, MAX_PATH, L"%ls\\dinput8.dll", dir) < 0 || swprintf(game_fb, MAX_PATH, L"%ls\\FrameBridge", dir) < 0) return;
    if (!addon_item(game_fb, id, 24)) { log("update: not installed from the Steam Workshop (no FrameBridge\\source.txt) - no self-update"); return; }
    wcscpy(ws, dir);
    for (int up = 0; up < 2; up++) {  // strip "Arma 3", common
        wchar_t *s = wcsrchr(ws, L'\\');
        if (!s) return;
        *s = 0;
    }
    if (wcslen(ws) + 64 >= MAX_PATH) return;
    wchar_t ws_dll[MAX_PATH], ws_fb[MAX_PATH];
    swprintf(ws_dll, MAX_PATH, L"%ls\\workshop\\content\\107410\\%ls\\dinput8.dll", ws, id);
    swprintf(ws_fb, MAX_PATH, L"%ls\\workshop\\content\\107410\\%ls\\FrameBridge", ws, id);
    // our version from our own file, the way the item's is read, so the two can never disagree and reinstall each start
    int mine = file_version(me);
    if (update_from(me, ws_dll, mine ? mine : MOD_VERSION_NUM, log)) return;   // the new DLL brings its FrameBridge next start
    addon_update_from(game_fb, ws_fb, MOD_VERSION_NUM, log);
}
