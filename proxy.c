// dinput8.dll proxy for Arma 3 (arma3_x64.exe imports DINPUT8.dll, so this loads before the game's startup code runs).
// Only the local manual package is eligible for startup. The loader
// never changes installed binaries. The project is for offline play.
// Log: arma3dlss.log next to this DLL.
// Singleplayer / BattlEye off only: the mod does nothing to get past BattlEye.
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "version.h"
#include "build_mode.h"
#include "bridge_path.h"

int install_bridgeprobe(HMODULE m, const wchar_t *dir, void (*log)(const char *fmt, ...));  // bridgeprobe.c
extern void (*g_dev_di8_created)(void *di);   // bridgeprobe.c: the F11 panel hides its keys / clicks from the game

extern void (*g_log_tick)(void);
static wchar_t g_dir[MAX_PATH], g_log_path[MAX_PATH];

#include "bridge_log.h"

// ---- dinput8 forwarding (the real DLL is loaded on first use, never inside DllMain)
static HMODULE g_real;

static INIT_ONCE input_once=INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK load_input(PINIT_ONCE once,void *param,void **ctx){
    (void)once;(void)param;(void)ctx;
    log_maintain();
    {
        wchar_t path[MAX_PATH];
        UINT n = GetSystemDirectoryW(path, MAX_PATH);
        if(!n || n>=_countof(path))return FALSE;
        wchar_t library[MAX_PATH];
        if(!BRIDGE_PATH(library,L"%ls\\dinput8.dll",path))return FALSE;
        g_real=LoadLibraryW(library);
        return g_real!=NULL;
    }
}
static FARPROC real_proc(const char *name){
    if(!InitOnceExecuteOnce(&input_once,load_input,NULL,NULL))return NULL;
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

static int exists(const wchar_t *name) {
    wchar_t p[MAX_PATH];
    if(!BRIDGE_PATH(p,L"%ls\\%ls",g_dir,name))return 0;
    DWORD attr=GetFileAttributesW(p);
    return attr!=INVALID_FILE_ATTRIBUTES && !(attr&FILE_ATTRIBUTE_DIRECTORY);
}

static BOOL activate_proxy(const wchar_t *exe,int protected_client){
    wchar_t *slash = wcsrchr(g_dir, L'\\');
    if (!slash || !slash[1]) return TRUE;
    *slash = 0;
    if(!BRIDGE_PATH(g_log_path,L"%ls\\arma3dlss.log",g_dir))return TRUE;
    const wchar_t *base = wcsrchr(exe, L'\\');
    base = base ? base + 1 : exe;
    if (_wcsicmp(base, L"arma3_x64.exe") != 0) return TRUE;   // launcher, server, 32-bit exe: forward DirectInput only
    SYSTEMTIME t;
    GetLocalTime(&t);
    wlog("======== Upscaling and Framegen for Arma 3 %s - game started %04d-%02d-%02d %02d:%02d ========", MOD_VERSION, t.wYear,
         t.wMonth, t.wDay, t.wHour, t.wMinute);
    // BattlEye allows no unknown DLL in the game: with it the mod stays off (DirectInput forwarded only)
    if (protected_client) { wlog("BattlEye is loaded: the mod stays off (start the game without BattlEye to use it)"); log_flush();return TRUE; }
    int packaged=exists(L"FrameBridge\\helper64.exe");
#ifdef FGB_DEV
    packaged|=exists(L"bridgeprobe.txt");
#endif
    if(packaged){g_log_tick=log_tick;install_bridgeprobe(GetModuleHandleW(NULL),g_dir,wlog);}
    else wlog("FrameBridge\\helper64.exe missing, DirectInput forwarding only");
    log_flush();
    return TRUE;
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if(reason==DLL_PROCESS_DETACH){log_finish();return TRUE;}
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(self);
    wchar_t exe[MAX_PATH];
    if (!BRIDGE_MODULE(self,g_dir) || !BRIDGE_MODULE(NULL,exe)) return TRUE;
    return activate_proxy(exe,GetModuleHandleW(L"BEClient_x64.dll")!=NULL);
}
