// dinput8.dll proxy for Arma 3 (arma3_x64.exe imports DINPUT8.dll, so this loads before the game's startup code runs).
// "Upscaling and Framegen for Arma 3": with the package's FrameBridge folder (helper64.exe, NVIDIA's and AMD's files) or
// the dev file bridgeprobe.txt in the game folder it installs the frame bridge; otherwise it only forwards DirectInput.
// Log: arma3dlss.log next to this DLL.
// Singleplayer / BattlEye off only: the mod does nothing to get past BattlEye.
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "version.h"

int install_bridgeprobe(HMODULE m, const wchar_t *dir, void (*log)(const char *fmt, ...));  // bridgeprobe.c
void update_check(const wchar_t *dir, void (*log)(const char *fmt, ...));                     // update.c
extern void (*g_dev_di8_created)(void *di);   // bridgeprobe.c: the F11 panel hides its keys / clicks from the game

static wchar_t g_dir[MAX_PATH], g_log_path[MAX_PATH];

static void wlog(const char *fmt, ...) {
    FILE *f = _wfopen(g_log_path, L"a");
    if (!f) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(f, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list a;
    va_start(a, fmt);
    vfprintf(f, fmt, a);
    va_end(a);
    fputc('\n', f);
    fclose(f);
}

// ---- dinput8 forwarding (the real DLL is loaded on first use, never inside DllMain)
static HMODULE g_real;

static FARPROC real_proc(const char *name) {
    if (!g_real) {
        wchar_t path[MAX_PATH];
        UINT n = GetSystemDirectoryW(path, MAX_PATH);
        if (n == 0 || n > MAX_PATH - 14) return NULL;
        wcscat(path, L"\\dinput8.dll");
        g_real = LoadLibraryW(path);
        if (!g_real) return NULL;
    }
    return GetProcAddress(g_real, name);
}

HRESULT WINAPI stub_DirectInput8Create(HINSTANCE h, DWORD v, REFIID r, LPVOID *o, LPUNKNOWN u) {
    typedef HRESULT(WINAPI * fn)(HINSTANCE, DWORD, REFIID, LPVOID *, LPUNKNOWN);
    fn f = (fn)real_proc("DirectInput8Create");
    if (!f) return E_FAIL;
    HRESULT hr = f(h, v, r, o, u);
    if (SUCCEEDED(hr) && o && *o && g_dev_di8_created) g_dev_di8_created(*o);
    return hr;
}
HRESULT WINAPI stub_DllCanUnloadNow(void) {
    typedef HRESULT(WINAPI * fn)(void);
    fn f = (fn)real_proc("DllCanUnloadNow");
    return f ? f() : S_FALSE;
}
HRESULT WINAPI stub_DllGetClassObject(REFCLSID c, REFIID r, LPVOID *o) {
    typedef HRESULT(WINAPI * fn)(REFCLSID, REFIID, LPVOID *);
    fn f = (fn)real_proc("DllGetClassObject");
    return f ? f(c, r, o) : E_FAIL;
}
HRESULT WINAPI stub_DllRegisterServer(void) {
    typedef HRESULT(WINAPI * fn)(void);
    fn f = (fn)real_proc("DllRegisterServer");
    return f ? f() : E_FAIL;
}
HRESULT WINAPI stub_DllUnregisterServer(void) {
    typedef HRESULT(WINAPI * fn)(void);
    fn f = (fn)real_proc("DllUnregisterServer");
    return f ? f() : E_FAIL;
}

// the log keeps its newest ~256 KB once it passes 1 MB (as Rome 2's engine fix), at game start
static void log_trim(void) {
    FILE *f = _wfopen(g_log_path, L"rb");
    if (!f) return;
    long n = (fseek(f, 0, SEEK_END), ftell(f));
    static char keep[256 * 1024];
    size_t k = 0;
    if (n > 1024 * 1024 && !fseek(f, n - (long)sizeof keep, SEEK_SET)) k = fread(keep, 1, sizeof keep, f);
    fclose(f);
    if (!k) return;
    char *s = memchr(keep, '\n', k);   // from a whole line
    if (!s) return;
    s++;
    if ((f = _wfopen(g_log_path, L"wb"))) { fwrite(s, 1, k - (size_t)(s - keep), f); fclose(f); }
}

static int exists(const wchar_t *name) {
    wchar_t p[MAX_PATH];
    _snwprintf(p, MAX_PATH, L"%ls\\%ls", g_dir, name);
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(self);
    wchar_t exe[MAX_PATH];
    if (!GetModuleFileNameW(self, g_dir, MAX_PATH) || !GetModuleFileNameW(NULL, exe, MAX_PATH)) return TRUE;
    wchar_t *slash = wcsrchr(g_dir, L'\\');
    if (!slash) return TRUE;
    *slash = 0;
    _snwprintf(g_log_path, MAX_PATH, L"%ls\\arma3dlss.log", g_dir);
    const wchar_t *base = wcsrchr(exe, L'\\');
    base = base ? base + 1 : exe;
    if (_wcsicmp(base, L"arma3_x64.exe") != 0) return TRUE;   // launcher, server, 32-bit exe: forward DirectInput only
    log_trim();
    SYSTEMTIME t;
    GetLocalTime(&t);
    wlog("======== Upscaling and Framegen for Arma 3 %s - game started %04d-%02d-%02d %02d:%02d ========", MOD_VERSION, t.wYear,
         t.wMonth, t.wDay, t.wHour, t.wMinute);
    // BattlEye allows no unknown DLL in the game: with it the mod stays off (DirectInput forwarded only)
    if (GetModuleHandleW(L"BEClient_x64.dll")) { wlog("BattlEye is loaded: the mod stays off (start the game without BattlEye to use it)"); return TRUE; }
    if (!exists(L"bridgeprobe.txt")) update_check(g_dir, wlog);   // a newer Workshop copy: the DLL for the next start, its FrameBridge now
    // dev: bridgeprobe.txt; release: the package's FrameBridge folder
    if (exists(L"bridgeprobe.txt") || exists(L"FrameBridge\\helper64.exe")) install_bridgeprobe(GetModuleHandleW(NULL), g_dir, wlog);
    else wlog("FrameBridge\\helper64.exe not in the game folder: the mod is off, DirectInput forwarded only");
    return TRUE;
}
