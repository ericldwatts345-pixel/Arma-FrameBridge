// Test for armarender.c on a fake arma3_x64.exe image: the method's bytes at its RVA, its address in the vtable slot, the
// global holding an engine object (vtable, requested and actual render size). Checks: ar_init accepts it and refuses a
// changed method or slot; ar_set calls the method with the asked size, only when the engine's actual size is the one the
// bridge sees, and puts the requested size (what Arma3.cfg saves) back afterwards.
// usage: armarender_test.exe
#define FGB_TEST_LAYOUT
#include "../armarender.c"
#include <stdio.h>
#include <stdarg.h>

static int logged;
static void tlog(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vprintf(fmt, a);
    va_end(a);
    putchar('\n');
    logged++;
}
static int calls, got_w, got_h;
// like Arma's: the request goes in as the requested size, snapped to 2/3 or 1/1 as the actual one
static void fake_set(void *engine, const int *wh) {
    unsigned char *e = engine;
    calls++;
    got_w = wh[0]; got_h = wh[1];
    ((UINT *)(e + AR_REQ))[0] = (UINT)wh[0];
    ((UINT *)(e + AR_REQ))[1] = (UINT)wh[1];
    ((UINT *)(e + AR_CUR))[0] = (UINT)wh[0];
    ((UINT *)(e + AR_CUR))[1] = (UINT)wh[1];
}
static int want;   // the panel wants 2560x1440 (Quality at 4K) when set
static int want_panel(UINT *w, UINT *h) { *w = 2560; *h = 1440; return want; }
#define CHECK(c, ...) do { if (!(c)) { printf("FAILED: " __VA_ARGS__); putchar('\n'); return 1; } } while (0)

int main(void) {
    unsigned size = AR_GLOBAL + 0x1000;
    unsigned char *img = VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    CHECK(img, "image");
    IMAGE_DOS_HEADER *dos=(void*)img;
    dos->e_magic=IMAGE_DOS_SIGNATURE;dos->e_lfanew=256;
    IMAGE_NT_HEADERS64 *nt=(void*)(img+256);
    nt->Signature=IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine=IMAGE_FILE_MACHINE_AMD64;
    nt->FileHeader.TimeDateStamp=0x6B23F301;
    memcpy(img + AR_FN, ar_head, sizeof ar_head);
    *(void **)(img + AR_SLOT) = img + AR_FN;
    static unsigned char engine[0x1100];
    *(void **)engine = img + AR_SLOT - 0x7B8;   // the engine's vtable (the slot inside it)
    ((UINT *)(engine + AR_REQ))[0] = 2560; ((UINT *)(engine + AR_REQ))[1] = 1440;   // the player's Sampling: 67%
    ((UINT *)(engine + AR_CUR))[0] = 2560; ((UINT *)(engine + AR_CUR))[1] = 1440;
    *(void **)(img + AR_GLOBAL) = engine;

    CHECK(!ar_init(img,size,tlog) && logged==1,"unvalidated game build accepted");
    logged=0;
    nt->FileHeader.TimeDateStamp=0x6ABB7A6F;
    // ar_init: a changed method or slot is refused
    img[AR_FN + 5] ^= 1;
    CHECK(!ar_init(img, size, tlog) && logged == 1, "changed method accepted");
    img[AR_FN + 5] ^= 1;
    *(void **)(img + AR_SLOT) = img + AR_FN + 16;
    CHECK(!ar_init(img, size, tlog) && logged == 2, "changed vtable slot accepted");
    *(void **)(img + AR_SLOT) = img + AR_FN;
    CHECK(ar_init(img, size, tlog), "the fake image was refused");
    ar_test_fn((void *)fake_set);

    // the bridge sees another size than the engine's: not called
    CHECK(!ar_set(3840, 2160, 3840, 2160) && calls == 0, "called although the engine's size is not the one seen");
    // DLAA (100%) from 67%: called with the size, the requested size put back
    CHECK(ar_set(3840, 2160, 2560, 1440) && calls == 1 && got_w == 3840 && got_h == 2160, "set render size not called right");
    CHECK(((UINT *)(engine + AR_CUR))[0] == 3840 && ((UINT *)(engine + AR_REQ))[0] == 2560 && ((UINT *)(engine + AR_REQ))[1] == 1440,
          "requested size not put back (Arma3.cfg would save the preset)");
    UINT w, h;
    ar_current(&w, &h);
    CHECK(w == 3840 && h == 2160, "current size %ux%u", w, h);
    // an object whose vtable does not hold the method: not called
    *(void **)engine = img + 16;
    CHECK(!ar_set(1920, 1080, 3840, 2160) && calls == 1, "called on an object of another class");
    // no engine yet
    *(void **)(img + AR_GLOBAL) = NULL;
    CHECK(!ar_set(1920, 1080, 3840, 2160) && calls == 1, "called without an engine");
    *(void **)engine=img+AR_SLOT-0x7B8;
    *(void **)(img+AR_GLOBAL)=engine;
    // the set-settings hook on a hand-made function with Arma's first 16 bytes; its body applies the request like Arma:
    // engine +0xFF4 / +0xFF8 (actual) and +0xFEC / +0xFF0 (stored request) = settings +0x14 / +0x18
    static const unsigned char body[] = {
        0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x55,   // Arma's prologue
        0x5D,                                       // pop rbp
        0x8B, 0x42, 0x14,                           // mov eax, [rdx+14h]
        0x89, 0x81, 0xF4, 0x0F, 0x00, 0x00,         // mov [rcx+0FF4h], eax
        0x89, 0x81, 0xEC, 0x0F, 0x00, 0x00,         // mov [rcx+0FECh], eax
        0x8B, 0x42, 0x18,                           // mov eax, [rdx+18h]
        0x89, 0x81, 0xF8, 0x0F, 0x00, 0x00,         // mov [rcx+0FF8h], eax
        0x89, 0x81, 0xF0, 0x0F, 0x00, 0x00,         // mov [rcx+0FF0h], eax
        0xC3};                                      // ret
    unsigned char *fn = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    CHECK(fn, "code page");
    memcpy(fn, body, sizeof body);
    fn[3] ^= 1;   // a changed prologue is refused
    CHECK(!ar_hook_settings(fn, want_panel, tlog), "changed set-settings prologue accepted");
    fn[3] ^= 1;
    CHECK(ar_hook_settings(fn, want_panel, tlog), "set-settings hook not installed");
    typedef UINT_PTR (*settings_fn)(void *, const void *);
    unsigned char settings[0x98] = {0};
    ((UINT *)(settings + 0x14))[0] = 3840; ((UINT *)(settings + 0x14))[1] = 2160;   // Arma's own request: the stored 100%
    memset(engine + AR_REQ, 0, 16);
    want = 1;
    ((settings_fn)(void *)fn)(engine, settings);
    UINT *cur = (UINT *)(engine + AR_CUR), *req = (UINT *)(engine + AR_REQ);
    CHECK(cur[0] == 2560 && cur[1] == 1440, "Arma applied %ux%u, not the panel's 2560x1440", cur[0], cur[1]);
    CHECK(req[0] == 3840 && req[1] == 2160, "the stored request is %ux%u, not the caller's 3840x2160 (Arma3.cfg)", req[0], req[1]);
    CHECK(ar_settings_overrides() == 1 && ((UINT *)(settings + 0x14))[0] == 3840, "override count / the caller's struct changed");
    req[0]=1920;req[1]=1080;
    ((settings_fn)(void*)fn)(engine,engine+AR_REQ-0x14);
    CHECK(ar_settings_overrides()==2 && req[0]==1920 && req[1]==1080 && cur[0]==2560 && cur[1]==1440,"aliased Sampling pair was not restored");
    ((UINT *)(settings + 0x14))[0] = 2560; ((UINT *)(settings + 0x14))[1] = 1440;   // a request of the panel's size: as it is
    ((settings_fn)(void *)fn)(engine, settings);
    CHECK(ar_settings_overrides() == 2 && req[0] == 2560, "a request of the panel's size was changed");
    want = 0;   // no panel size (bridge not running / no presets): as it is
    ((UINT *)(settings + 0x14))[0] = 1920; ((UINT *)(settings + 0x14))[1] = 1080;
    ((settings_fn)(void *)fn)(engine, settings);
    CHECK(cur[0] == 1920 && ar_settings_overrides() == 2, "changed although the panel wants no size");
    printf("armarender test passed\n");
    return 0;
}
