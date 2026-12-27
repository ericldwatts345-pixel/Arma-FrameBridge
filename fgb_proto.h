/* Frame bridge protocol (DLSS_PLAN plan B): the 32-bit game side (heapfix/fgbridge.c) shares textures and three fences
   with the 64-bit helper (helper64.exe bridge ...), by name, plus this small block of shared memory.
   Names (pid = the game's process id): Local\fgb_<pid>_map (this block), _wake (event), fences _fence / _fsr / _fdone,
   textures _final, _hudless, _depth, _mvec, _srout0, _srout1. One fence per signaller, so each value only grows:
     _fence  game:   2n+1 = frame n's HUD-less colour, depth, motion vectors written; 2n+2 = its final colour (with UI)
     _fsr    helper SR queue: n+1 = DLSS SR output of frame n written to _srout<n % 2> (the game's GPU waits for it,
             copies it into the back buffer, and the UI draws on top)
     _fdone  helper present queue: n+1 = frame n read; the game's GPU waits for it before writing frame n+1
   A frame without a HUD-less point (menus) has no SR: 2n+2 covers everything and the frame has reset set.
   The helper runs SR on its own thread and queue so a blocking Present never delays the next frame's SR. */
#pragma once
#include <stdint.h>

#include "protocol_version.h"
#define FGB_QUIT 0xFFFFFFFFu
#define FGB_CAP_PRESET 1u   /* sr_preset is applied (Rome 2 add-on version 2, Attila add-on version 5) */
#define FGB_CAP_HUD_POST 2u /* hud_post is applied (Rome 2 add-on version 4, Attila add-on version 6) */
#define FGB_CAP_FSR 4u      /* tech is applied: AMD FSR upscaling / frame generation where NVIDIA's are missing or not wanted (Attila add-on version 8) */
#define FGB_CAP_VSYNC 8u    /* vsync_off is applied (Rome 2 add-on version 5, Attila add-on version 7) */
#define FGB_CAP_RESTART 16u /* the helper starts at frame done (not 0): the game may stop it and start another (F11 switch) */

/* A reset is published with the SR input, before Present. Retain older
   slots while the helper is submitting the preceding frame. Bit 31 marks
   the ring format so either side can still use the old scalar protocol. */
#define FGB_CAP_RESET_RING 32u
#define FGB_RING_FORMAT 0x80000000u
static inline uint32_t fgb_reset_put(uint32_t bits, uint32_t n, int reset) {
    uint32_t bit=1u<<(n%31u);
    return FGB_RING_FORMAT | (reset ? bits|bit : bits&~bit);
}
static inline int fgb_reset_get(uint32_t bits,uint32_t n,int sr) {
    return bits&FGB_RING_FORMAT ? (int)((bits>>(n%31u))&1u) : (!sr && bits!=0);
}

typedef struct {
    uint32_t proto, width, height, format, hwnd, luid_lo;
    int32_t luid_hi;
    volatile uint32_t frames;      /* game: frames published (frame n is ready when frames == n + 1); FGB_QUIT ends */
    volatile uint32_t fg_frames;   /* game: frame generation 0 off, 1 = 2x, 3 = 4x */
    volatile uint32_t reset;       /* game: fgb_reset_put when supported, otherwise legacy flag */
    volatile uint32_t sr_frames;   /* game: SR inputs of frame n published (sr_frames == n + 1) */
    volatile uint32_t sr_on;       /* game: DLSS SR on (render_w x render_h in the top-left of the shared inputs) */
    volatile uint32_t render_w, render_h;
    volatile float jitter_x, jitter_y;   /* game: frame n's sub-pixel offset (pixels, x right, y down) */
    volatile uint32_t done;        /* helper: frames presented */
    volatile uint32_t helper_ok;   /* helper: Streamline and the shared objects are up */
    volatile uint32_t error;       /* helper: failed (message in its log) */
    volatile uint32_t sr_done;     /* helper: SR of frame n taken (sr_done == n + 1; _fsr n+1 follows on the GPU) */
    volatile uint32_t shown;       /* helper: frames shown so far (generated ones included; the F12 panel's readout) */
    volatile uint32_t fg_max;      /* helper, before helper_ok: generated frames this GPU allows (NVIDIA's rules, from
                                      Streamline: 0 = no frame generation (RTX 20 / 30), 1 = 2x (RTX 40), 3 = up to 4x) */
    uint32_t fg_test_limit;        /* game, dev test only: 0 = none, else the GPU is treated as allowing limit - 1 */
    volatile uint32_t frame_limit_us;   /* game: NVIDIA Reflex frame limit in microseconds per frame as Reflex counts
                                           them (shown frames, generated ones included); 0 = none. Was padding: a game
                                           side that does not know it leaves it 0 */
    volatile uint32_t sr_preset;   /* game: DLSS preset for every mode, NVIDIA's number (10..13 = J..M); 0 = NVIDIA's
                                      default per mode. Was padding: an older game side leaves it 0, an older helper
                                      ignores it (same place as in Rome 2's block) */
    volatile uint32_t helper_caps; /* helper, before helper_ok: what it supports (FGB_CAP_*). Was padding: an older helper
                                      leaves it 0, so the game can tell the player to update the add-on */
    volatile uint32_t hud_post;    /* game: bit n % 32 set = frame n's HUD-less colour after DLSS SR is the full-size
                                      _hudless (ReShade's effects on it, Rome 2), not the SR output. Was padding */
    uint32_t tech;                 /* game: 0 = NVIDIA only (an older game side), 1 = auto (DLSS / DLSS-G where the GPU has
                                      them, AMD FSR for the rest), 2 = AMD FSR for both, 3 = DLSS upscaling + AMD FSR frame generation. Was padding: an older helper
                                      ignores it, so the game checks FGB_CAP_FSR */
    volatile uint32_t sr_backend, fg_backend;   /* helper, before helper_ok: 0 none, 1 NVIDIA (DLSS / DLSS-G), 2 AMD FSR.
                                                   Was padding: an older helper leaves 0 (read as NVIDIA when helper_ok) */
    volatile uint32_t vsync_off;   /* game: 1 = the helper presents without V-Sync (the player's choice: no cap at the screen's
                                      refresh rate, frames may tear). Was padding: an older game side leaves 0 (V-Sync on),
                                      an older helper ignores it */
    volatile uint32_t driver_vsync; /* helper, before helper_ok: NVIDIA's driver Vertical sync for the helper, which overrides
                                      vsync_off (AGENT_LOG 157): 1 the application decides, 2 forced on, 3 forced off, 4 Fast
                                      Sync; 0 unknown. Was padding: an older helper leaves 0 */
    float vp[16], prev_vp[16];     /* game: view-projection of frame n and n-1 (row-major, clip = M x [x y z 1]) */
} FgbShared;
_Static_assert(sizeof(FgbShared) == 256, "bridge block layout");

// Optional suffix. Legacy helpers map just the original prefix. Frame n is
// released through sr_frames or frames and retired through done.
#define FGB_CAP_SNAPSHOT 64u
#define FGB_SNAPSHOT_MAGIC 0x534e5031u
typedef struct {
    float vp[16],prev_vp[16],jx,jy;
    uint32_t rw,rh,on,preset,reset,scene;
    uint32_t failed;
} FgbSnapshot;
typedef struct {
    FgbShared base;
    uint32_t magic;
    FgbSnapshot frame[4];
} FgbExtended;
// Keep both earlier layouts byte-for-byte. New endpoints opt in only
// when the larger mapping and its separate signature are present.
#define FGB_CAP_DISPLAY 128u
// A covered frame still renders SR. Only an opted-in helper interprets
// scene=2 as a temporary FG pause. Legacy endpoints keep 0/1 semantics.
#define FGB_CAP_OVERLAY 256u
#define FGB_CAP_ACK 512u
/* 1024 is FGB_CAP_PROFILE. The following describe the adapter query,
   including a deliberate choice of AMD FG on an NVIDIA device. */
#define FGB_CAP_NV_QUERIED 2048u
#define FGB_CAP_NV_SR 4096u
#define FGB_CAP_NV_FG 8192u
// After acquiring sr_done the game may mark a late native frame before
// releasing frames. The present thread consumes this only after BOTH
// releases. The SR thread never touches failed again after sr_done.
#define FGB_CAP_LATE_NATIVE 16384u
#define FGB_LATE_NATIVE 2u
// Both vendors accept a shown-frame interval. Auto is off during
// suspension. Keep the original real-frame target for a fixed limit.
static inline uint32_t fgb_paused_limit(uint32_t limit,uint32_t fg,int automatic){
    if(automatic)return 0;
    if(fg>3 || limit>UINT32_MAX/(fg+1))return 0;
    return limit*(fg+1);
}
enum { FGB_NO_SCENE=0, FGB_SCENE=1, FGB_COVERED=2 };
#define FGB_DISPLAY_MAGIC 0x44535031u
typedef struct { uint32_t fg,vsync_off,limit_us; } FgbDisplay;
typedef struct {
    FgbExtended ext;
    uint32_t display_magic;
    FgbDisplay display[4];
} FgbDisplayMap;

static inline FgbDisplay fgb_current_display(const FgbShared *base){
    return (FgbDisplay){base->fg_frames,base->vsync_off,base->frame_limit_us};
}
static inline FgbDisplay fgb_display(const FgbShared *base,uint32_t n){
    if(base->helper_caps & FGB_CAP_DISPLAY)return ((const FgbDisplayMap*)base)->display[n%4];
    return fgb_current_display(base);
}
static inline void fgb_snapshot(FgbShared *base,uint32_t n,int scene,int reset){
    if(!(base->helper_caps & FGB_CAP_SNAPSHOT))return;
    FgbSnapshot *s=&((FgbExtended*)base)->frame[n%4];
    for(int i=0;i<16;i++){s->vp[i]=base->vp[i];s->prev_vp[i]=base->prev_vp[i];}
    s->jx=base->jitter_x;s->jy=base->jitter_y;
    s->on=base->sr_on;s->rw=base->render_w;s->rh=base->render_h;
    s->preset=base->sr_preset;s->reset=reset;s->scene=scene;s->failed=0;
    if(base->helper_caps & FGB_CAP_DISPLAY)((FgbDisplayMap*)base)->display[n%4]=fgb_current_display(base);
}
