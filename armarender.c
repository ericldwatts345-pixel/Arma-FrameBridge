#include "build_mode.h"
// Arma 3's own render size (the video option Sampling) set from the DLSS panel (DLSS_LOG 13). arma3_x64.exe (timestamp
// 6ABB7A6F) has an engine method "set render size" at RVA 0x16F19D0: it takes {width, height}, copies the engine's video
// settings (engine +0xFD8, 0x98 bytes), puts the size in as the requested render size (+0x14 / +0x18 = engine +0xFEC /
// +0xFF0, what Arma3.cfg saves as renderWidth / renderHeight) and applies them: Arma snaps the request to its allowed
// ratios (1/2, 2/3, 3/4, 4/5, 5/6, 7/8, 1/1 and above), writes the actual render size (engine +0xFF4 / +0xFF8) and rebuilds
// its render targets when that changes - what its own Sampling menu does. The engine object is in the global at RVA
// 0x21DC138 (dozens of virtual calls load it from there); the method is in its vtable (slot at RVA 0x1D081D0).
// Each fact is checked before use: the method's first 28 bytes, the global's object having that method in its vtable, and
// its actual render size being the one the bridge sees. Anything off: no presets, one log line.
// The requested size is put back right after the call, so Arma3.cfg keeps the player's own Sampling (the game saves the
// requested size on exit): the preset changes only the actual render size, for this session.
#include "armarender.h"
#include <string.h>

#define AR_FN 0x16F19D0u       // set render size (engine *, const int wh[2])
#define AR_GLOBAL 0x21DC138u   // the engine object
#define AR_SLOT 0x1D081D0u     // the method's vtable slot
#define AR_REQ 0xFECu          // requested render size (width, height)
#define AR_CUR 0xFF4u          // actual render size (width, height)

typedef void (*ar_set_fn)(void *engine, const int *wh);
static ar_set_fn ar_fn;
static void **ar_global;
static int ar_ok;
static unsigned char *ar_base;

// the method's start as built (no relocations in these bytes): mov r11, rsp; sub rsp, 0xC8; mov eax, [rdx];
// mov r8d, [rdx+4]; mov edx, 4; movups xmm0, [rcx+0xFD8]
static const unsigned char ar_head[28] = {0x4C, 0x8B, 0xDC, 0x48, 0x81, 0xEC, 0xC8, 0x00, 0x00, 0x00, 0x8B, 0x02, 0x44, 0x8B,
                                          0x42, 0x04, 0xBA, 0x04, 0x00, 0x00, 0x00, 0x0F, 0x10, 0x81, 0xD8, 0x0F, 0x00, 0x00};

// base: arma3_x64.exe's load address. 1 when the method and the global fit this build.
int ar_init(const unsigned char *base, unsigned size, void (*log)(const char *fmt, ...)) {
    ar_ok = 0;
#if defined(FGB_RELEASE) || defined(FGB_TEST_LAYOUT)
    // The method, field offsets and calling convention form one validated
    // layout. A matching short prologue on another build is insufficient.
    const IMAGE_DOS_HEADER *dos=(const void*)base;
    if(!base || size<sizeof *dos || dos->e_magic!=IMAGE_DOS_SIGNATURE || dos->e_lfanew<0 ||
       (size_t)dos->e_lfanew+sizeof(IMAGE_NT_HEADERS64)>size)return 0;
    const IMAGE_NT_HEADERS64 *nt=(const void*)(base+dos->e_lfanew);
    static const DWORD layouts[]={0x6ABB7A6Fu};
    unsigned found=0;
    if(nt->Signature==IMAGE_NT_SIGNATURE && nt->FileHeader.Machine==IMAGE_FILE_MACHINE_AMD64)
        for(unsigned i=0;i<_countof(layouts);i++)found+=nt->FileHeader.TimeDateStamp==layouts[i];
    if(found!=1){
        log("Automatic Sampling unavailable for this game build (%08lx). Use Arma's Sampling setting.",nt->FileHeader.TimeDateStamp);
        return 0;
    }
#endif
    if (size < AR_GLOBAL + 8 || memcmp(base + AR_FN, ar_head, sizeof ar_head)) {
        log("presets: Arma's set-render-size method not found in this game version - DLSS presets off (Sampling by hand)");
        return 0;
    }
    if (*(void *const *)(base + AR_SLOT) != (void *)(base + AR_FN)) {
        log("presets: the engine's vtable slot does not hold the method in this game version - DLSS presets off");
        return 0;
    }
    ar_fn = (ar_set_fn)(void *)(base + AR_FN);
    ar_global = (void **)(base + AR_GLOBAL);
    ar_base = (unsigned char *)base;
    ar_ok = 1;
    return 1;
}

static int readable(const void *p, size_t n) {
    MEMORY_BASIC_INFORMATION m;
    return p && VirtualQuery(p, &m, sizeof m) && m.State == MEM_COMMIT && !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
           (const char *)p + n <= (const char *)m.BaseAddress + m.RegionSize;
}

static int same_engine(const unsigned char *e){
    if(!ar_ok || !ar_global || *ar_global!=e || !readable(e,AR_CUR+8) || !readable(*(void*const*)e,8))return 0;
    uintptr_t vt=(uintptr_t)*(void*const*)e,slot=(uintptr_t)ar_base+AR_SLOT;
    return vt<=slot && slot-vt<0x1000 && *(void*const*)slot==ar_base+AR_FN;
}

// Asks Arma for render size w x h. cur_w / cur_h: the size the bridge sees Arma render now (the engine's actual size must
// match it, or the object is not the one expected). Returns 1 when called (Arma snaps w x h to its ratios; the bridge sees
// the new size from the next frame), 0 when not (logged by the caller).
int ar_set(UINT w, UINT h, UINT cur_w, UINT cur_h) {
    if (!ar_ok) return 0;
    unsigned char *e = (unsigned char *)*ar_global;
    if(!same_engine(e))return 0;
    const UINT *cur = (const UINT *)(e + AR_CUR);
    if (cur[0] != cur_w || cur[1] != cur_h) return 0;   // not the engine (or not its current state)
    UINT *req = (UINT *)(e + AR_REQ), keep[2] = {req[0], req[1]};
    const int wh[2] = {(int)w, (int)h};
    ar_fn(e, wh);
    if(!same_engine(e))return 0;
    req[0] = keep[0];   // Arma3.cfg keeps the player's own Sampling
    req[1] = keep[1];
    return 1;
}

// the size Arma renders now (0 if unknown)
void ar_current(UINT *w, UINT *h) {
    *w = *h = 0;
    if (!ar_ok) return;
    unsigned char *e = (unsigned char *)*ar_global;
    if (same_engine(e)) { *w = ((const UINT *)(e + AR_CUR))[0]; *h = ((const UINT *)(e + AR_CUR))[1]; }
}

// ---- Arma applying video settings of its own (a mission load put the render size back to the stored Sampling, in game:
// a second rebuild to apply the panel's mode again was a visible freeze). "Set settings" (RVA 0x16A9DD0: engine, 0x98-byte
// settings; every settings change goes through it, ours too) gets a jump to ar_settings_hook: the render size the panel
// wants goes into the request before Arma applies it, so its own rebuild already has the mode's size. Afterwards the
// requested size (what Arma3.cfg saves) is the caller's again. The jump is written from DllMain, before any game code runs.
#define AR_SETTINGS 0x16A9DD0u
typedef UINT_PTR (*ar_settings_fn)(void *engine, const void *settings);
static ar_settings_fn ar_settings_orig;   // the trampoline: the 16 moved bytes, then a jump back
static int (*ar_want)(UINT *w, UINT *h);  // the size the panel wants (0: none)
static unsigned ar_overrides;
// mov [rsp+10h], rbx; mov [rsp+18h], rsi; mov [rsp+20h], rdi; push rbp: no RIP-relative operand, moved as they are
static const unsigned char ar_settings_head[16] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18,
                                                   0x48, 0x89, 0x7C, 0x24, 0x20, 0x55};
static UINT_PTR ar_settings_hook(void *engine, const void *settings) {
    UINT w, h;
    const UINT *req = (const UINT *)((const unsigned char *)settings + 0x14);
    if (!settings || !same_engine(engine) || !ar_want || !ar_want(&w, &h) || (req[0] == w && req[1] == h)) return ar_settings_orig(engine, settings);
    const UINT old_w=req[0],old_h=req[1];
    unsigned char s[0x98];
    memcpy(s, settings, sizeof s);
    ((UINT *)(s + 0x14))[0] = w;
    ((UINT *)(s + 0x14))[1] = h;
    ar_overrides++;
    UINT_PTR r = ar_settings_orig(engine, s);
    UINT *stored = (UINT *)((unsigned char *)engine + AR_REQ);   // what Arma3.cfg saves: the caller's request
    if(same_engine(engine)){stored[0]=old_w;stored[1]=old_h;}
    return r;
}
static void write_jump(unsigned char *at, const void *to) {   // jmp [rip+0] + address: 14 bytes
    at[0] = 0xFF; at[1] = 0x25;
    memset(at + 2, 0, 4);
    memcpy(at + 6, &to, 8);
}
// after ar_init: the method in arma3_x64.exe (fn NULL; the test passes its own). want: the size the panel wants. 1 when hooked.
int ar_hook_settings(unsigned char *fn, int (*want)(UINT *w, UINT *h), void (*log)(const char *fmt, ...)) {
    if (!fn) fn = ar_base ? ar_base + AR_SETTINGS : NULL;
    if (!fn || memcmp(fn, ar_settings_head, sizeof ar_settings_head)) {
        log("presets: Arma's set-settings method not as expected - its own resets of the render size are not prevented");
        return 0;
    }
    unsigned char *t = VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    DWORD old;
    if (!t || !VirtualProtect(fn, 16, PAGE_EXECUTE_READWRITE, &old)) return 0;
    memcpy(t, fn, 16);
    write_jump(t + 16, fn + 16);
    ar_settings_orig = (ar_settings_fn)(void *)t;
    ar_want = want;
    write_jump(fn, (const void *)ar_settings_hook);
    fn[14] = fn[15] = 0x90;   // nop nop (never reached)
    VirtualProtect(fn, 16, old, &old);
    FlushInstructionCache(GetCurrentProcess(), fn, 16);
    FlushInstructionCache(GetCurrentProcess(), t, 32);
    return 1;
}
unsigned ar_settings_overrides(void) { return ar_overrides; }

#ifdef FGB_DEV
// test (tests/armarender_test.c): after ar_init on a fake image, the method called is the test's own
void ar_test_fn(void *fn) { ar_fn = (ar_set_fn)fn; }
#endif
