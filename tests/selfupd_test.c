// Test for update.c (as Rome 2's selfupd_test) on throwaway folders: a fake game DLL held open (renaming a DLL in use)
// and a fake Workshop item, each with a version marker. A newer DLL -> installed, .old removed on the next start; same /
// older / no marker / not a PE file / cut short / no item -> nothing changes. FrameBridge follows the running DLL only:
// copied when the item's is that version and the installed one older, never a downgrade, a busy file -> tried again.
// update_check end to end: <lib>\steamapps\common\Arma 3 and <lib>\steamapps\workshop\content\107410\<item>.
// usage: selfupd_test.exe   (a temp folder; a name with "update" in an exe's name would make Windows ask for admin rights)
#include <stdarg.h>
#include "../update.c"

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static int g_logged;
static char g_last[512];
static void say(const char *fmt, ...) { va_list a; va_start(a, fmt); vsnprintf(g_last, sizeof g_last, fmt, a); va_end(a); puts(g_last); g_logged++; }

// A minimal fake DLL: "MZ" and a PE header with one section ending at 0x400 (or past the file's end with `cut`, a
// download Steam has not finished), then the version marker (0 = none); or `body` alone if given.
static void make_(const wchar_t *path, int version, const char *body, int cut) {
    FILE *f = _wfopen(path, L"wb");
    if (body) {
        fputs(body, f);
    } else {
        static char pad[0x400];
        memset(pad, 0, sizeof pad);
        pad[0] = 'M'; pad[1] = 'Z';
        *(DWORD *)(pad + 0x3C) = 0x80;
        IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(pad + 0x80);
        nt->Signature = IMAGE_NT_SIGNATURE;
        nt->FileHeader.NumberOfSections = 1;
        nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER32);
        IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
        sec->PointerToRawData = 0x200;
        sec->SizeOfRawData = cut ? 0x10000 : 0x200;
        fwrite(pad, 1, sizeof pad, f);
        if (version) fprintf(f, "Arma3UpscalingFramegen-version:%d", version);
    }
    fclose(f);
}
static void make(const wchar_t *path, int version, const char *body) { make_(path, version, body, 0); }
static int exists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }
static void text(const wchar_t *dir, const wchar_t *name, const char *s) {
    wchar_t p[MAX_PATH];
    swprintf(p, MAX_PATH, L"%ls\\%ls", dir, name);
    FILE *f = _wfopen(p, L"wb");
    fputs(s, f);
    fclose(f);
}
static int same(const wchar_t *dir, const wchar_t *name, const char *s) {
    wchar_t p[MAX_PATH];
    char buf[256] = {0};
    swprintf(p, MAX_PATH, L"%ls\\%ls", dir, name);
    FILE *f = _wfopen(p, L"rb");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    return n == strlen(s) && !memcmp(buf, s, n);
}
static void rmtree(const wchar_t *dir) {
    wchar_t pat[MAX_PATH], p[MAX_PATH];
    swprintf(pat, MAX_PATH, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            swprintf(p, MAX_PATH, L"%ls\\%ls", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) rmtree(p); else DeleteFileW(p);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}
static void mkdirs(const wchar_t *path) {   // every level
    wchar_t p[MAX_PATH];
    wcscpy(p, path);
    for (wchar_t *s = p + 3; *s; s++) if (*s == L'\\') { *s = 0; CreateDirectoryW(p, NULL); *s = L'\\'; }
    CreateDirectoryW(p, NULL);
}

int main(void) {
    wchar_t root[MAX_PATH], self[MAX_PATH], ws[MAX_PATH], old_[MAX_PATH];
    GetTempPathW(MAX_PATH, root);
    wcscat(root, L"arma3_selfupd");
    rmtree(root);
    CreateDirectoryW(root, NULL);
    swprintf(self, MAX_PATH, L"%ls\\dinput8.dll", root);
    swprintf(ws, MAX_PATH, L"%ls\\ws_dinput8.dll", root);
    swprintf(old_, MAX_PATH, L"%ls.old", self);

    // ---- the DLL
    CHECK(file_version(L"no such file") == 0);
    make(self, 4, NULL);
    CHECK(file_version(self) == 4);
    HANDLE held = CreateFileW(self, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);   // as Windows holds a loaded DLL
    CHECK(held != INVALID_HANDLE_VALUE);
    CHECK(update_from(self, ws, 4, say) == 0);   // unsubscribed
    make(ws, 4, NULL);
    CHECK(update_from(self, ws, 4, say) == 0);   // same version
    make(ws, 3, NULL);
    CHECK(update_from(self, ws, 4, say) == 0);   // older: never downgrade
    make(ws, 0, NULL);
    CHECK(update_from(self, ws, 4, say) == 0);   // no marker
    make(ws, 0, "Arma3UpscalingFramegen-version:9 but not a PE file");
    CHECK(update_from(self, ws, 4, say) == 0);   // not a DLL
    CHECK(g_logged == 0 && file_version(self) == 4);
    make_(ws, 5, NULL, 1);
    CHECK(update_from(self, ws, 4, say) == 0);   // newer but cut short: left for the next start
    CHECK(g_logged == 1 && strstr(g_last, "not complete yet") && file_version(self) == 4);
    make(ws, 5, NULL);
    CHECK(update_from(self, ws, 4, say) == 1);   // newer: installed while the old file is in use
    CHECK(file_version(self) == 5 && exists(old_) && file_version(old_) == 4);
    CloseHandle(held);
    CHECK(update_from(self, ws, 5, say) == 0 && !exists(old_));   // next start: up to date, .old cleaned up
    wchar_t me[MAX_PATH];
    GetModuleFileNameW(NULL, me, MAX_PATH);
    CHECK(file_version(me) == MOD_VERSION_NUM);   // this binary's own marker (the bare prefix in it is skipped)

    // ---- FrameBridge: follows the running DLL's version only
    wchar_t gfb[MAX_PATH], wfb[MAX_PATH], p[MAX_PATH], id[24];
    swprintf(gfb, MAX_PATH, L"%ls\\FrameBridge", root);
    swprintf(wfb, MAX_PATH, L"%ls\\ws_FrameBridge", root);
    CHECK(addon_update_from(gfb, wfb, 2, say) == 0 && !exists(gfb));   // not installed: the update never installs it
    CreateDirectoryW(gfb, NULL);
    CHECK(!addon_item(gfb, id, 24));                                    // no install record (GitHub zip, manual copy)
    text(gfb, L"source.txt", "workshop_item=12a\r\n");
    CHECK(!addon_item(gfb, id, 24));
    text(gfb, L"source.txt", "workshop_item=..\\..\\x\r\n");
    CHECK(!addon_item(gfb, id, 24));
    text(gfb, L"source.txt", "workshop_item=3829001234\r\n");
    CHECK(addon_item(gfb, id, 24) && !wcscmp(id, L"3829001234"));
    text(gfb, L"version.txt", "addon_version=1\r\n1.0 beta\r\n");
    text(gfb, L"settings.txt", "super_resolution=quality\r\n");
    text(gfb, L"helper64.exe", "old helper");
    CHECK(addon_update_from(gfb, wfb, 2, say) == 0);                    // the item is gone
    CreateDirectoryW(wfb, NULL);
    swprintf(p, MAX_PATH, L"%ls\\licenses", wfb);
    CreateDirectoryW(p, NULL);
    text(wfb, L"helper64.exe", "new helper");
    text(p, L"license.txt", "license");
    text(wfb, L"version.txt", "addon_version=3\r\n");
    CHECK(addon_update_from(gfb, wfb, 2, say) == 0);                    // not the running DLL's version (a newer DLL first)
    text(wfb, L"version.txt", "addon_version=1\r\n");
    CHECK(addon_update_from(gfb, wfb, 1, say) == 0);                    // same as installed
    CHECK(same(gfb, L"helper64.exe", "old helper"));
    text(wfb, L"version.txt", "addon_version=2\r\n1.1 beta\r\n");
    swprintf(p, MAX_PATH, L"%ls\\helper64.exe", gfb);
    HANDLE busy = CreateFileW(p, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(addon_update_from(gfb, wfb, 2, say) == 0 && addon_version(gfb) == 1);   // a file in use: version.txt stays, next start again
    CloseHandle(busy);
    CHECK(addon_update_from(gfb, wfb, 2, say) == 3 && addon_version(gfb) == 2);   // helper, license, version.txt
    CHECK(same(gfb, L"helper64.exe", "new helper") && same(gfb, L"licenses\\license.txt", "license"));
    CHECK(same(gfb, L"settings.txt", "super_resolution=quality\r\n") && same(gfb, L"source.txt", "workshop_item=3829001234\r\n"));
    text(gfb, L"version.txt", "addon_version=3\r\n");
    CHECK(addon_update_from(gfb, wfb, 2, say) == 0 && addon_version(gfb) == 3);   // never a downgrade

    // ---- update_check end to end: the item next to the game in the same Steam library
    wchar_t game[MAX_PATH], item[MAX_PATH], ifb[MAX_PATH], gdll[MAX_PATH], idll[MAX_PATH];
    swprintf(game, MAX_PATH, L"%ls\\lib\\steamapps\\common\\Arma 3", root);
    swprintf(item, MAX_PATH, L"%ls\\lib\\steamapps\\workshop\\content\\107410\\3829001234", root);
    swprintf(ifb, MAX_PATH, L"%ls\\FrameBridge", item);
    swprintf(gdll, MAX_PATH, L"%ls\\dinput8.dll", game);
    swprintf(idll, MAX_PATH, L"%ls\\dinput8.dll", item);
    mkdirs(game); mkdirs(ifb);
    swprintf(p, MAX_PATH, L"%ls\\FrameBridge", game);
    CreateDirectoryW(p, NULL);
    make(gdll, MOD_VERSION_NUM, NULL);
    text(p, L"version.txt", "addon_version=0\r\n");
    text(p, L"helper64.exe", "old helper");
    g_logged = 0;
    update_check(game, say);                                            // no source.txt: says so, changes nothing
    CHECK(g_logged == 1 && strstr(g_last, "no self-update") && same(p, L"helper64.exe", "old helper"));
    text(p, L"source.txt", "workshop_item=3829001234\r\n");
    make(idll, MOD_VERSION_NUM + 1, NULL);
    text(ifb, L"version.txt", "addon_version=" STR(MOD_VERSION_NUM) "\r\n");   // the item's FrameBridge is ahead of the running DLL's? no: equal
    text(ifb, L"helper64.exe", "new helper");
    update_check(game, say);                                            // a newer DLL: swapped in, FrameBridge waits for it
    CHECK(file_version(gdll) == MOD_VERSION_NUM + 1 && same(p, L"helper64.exe", "old helper"));
    make(gdll, MOD_VERSION_NUM, NULL);                                  // (back to this build's number for the next case)
    make(idll, MOD_VERSION_NUM, NULL);
    update_check(game, say);                                            // the DLL is current: FrameBridge of its version copied in
    CHECK(same(p, L"helper64.exe", "new helper") && addon_version(p) == MOD_VERSION_NUM);
    rmtree(root);
    printf("all self-update tests passed\n");
    return 0;
}
