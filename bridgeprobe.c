// Arma 3 (arma3_x64.exe, 64-bit D3D11) DLSS bridge capture probe, ported from the Rome 2 one (Rome 2 dlss/DLSS_LOG.md 2,
// Attila DLSS_BRIDGE_GUIDE.md section 6). Switch: bridgeprobe.txt in the game folder. Looking only: nothing drawn changes.
//  1. arma3_x64.exe imports D3D11CreateDevice, D3D11CreateDeviceAndSwapChain and CreateDXGIFactory: those import-table
//     entries are wrapped; the swapchain's Present is wrapped. Device, swapchain and Present callers go to the log.
//  2./3. bridge_go.txt in the game folder captures the next frame (Present to Present) into bridge_capture_<n>.txt: every
//     render-target change, clear, VS constant-buffer bind (all slots: Arma's camera slot is unknown), ExecuteCommandList,
//     draw counts and the game's return addresses; half-size back-buffer dumps when the game leaves a back-buffer target
//     set it drew into, and at Present -> where the UI starts and which depth buffer is the main one.
//  4. Arma's camera constant buffer layout is unknown, so for that frame and 3 more every constant-buffer write of up to
//     4096 bytes goes to bridge_camera_<n>.bin (record "CAM2": frame, buffer, size, 3 game callers, data) to be searched
//     offline for the view-projection matrix.
// Live frame bridge (fgbridge_on.txt next to bridgeprobe.txt: helper64.exe path, Streamline dir, frames to generate 0..3,
// options; DLSS_LOG.md 2/3): the game's Present is replaced by the helper's (fgbridge.c, Attila's / Rome 2's), with the
// HUD-less point, depth and camera found from D3D11 calls:
//  - depth: the swapchain-sized single-sample R24G8 depth target (with the game's 4x MSAA: the resolve at change #30);
//  - camera: while a swapchain-sized depth is bound, the last projection write (112-byte VS cb2, perspective) and view
//    write (240-byte VS cb4: object-to-view x inverse(object-to-world));
//  - HUD-less point: right after the first draw into the back buffer once that depth was drawn this frame (the scene
//    copy; the UI follows in the same target set).
#define COBJMACROS
#include <windows.h>
#include "motion_mode.h"
#include <d3d11_1.h>
#include <dxgi.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include <stdlib.h>
#include <math.h>
#include <stdint.h>

static wchar_t g_dir[MAX_PATH];
static void (*g_log)(const char *fmt, ...);
static UINT_PTR g_base, g_size;   // arma3_x64.exe
static ID3D11Device *g_dev;
static ID3D11DeviceContext *g_ctx;
static IDXGISwapChain *g_sc;
static int g_creates;

static unsigned g_frame, g_presents, g_present_other_thread, g_sync[5], g_main_tid, g_nested, g_ecl;
static struct { UINT_PTR ret; unsigned game_ret, n; } g_callers[8];
static int g_armed, g_capturing, g_captures, g_camera_left;
static unsigned g_dumps, g_sets, g_draws, g_set_draws, g_set_bb, g_cam_writes, g_cam_bytes;
static FILE *g_cap, *g_cam;
static ID3D11Texture2D *g_staging;

static const GUID iid_resource = {0xdc8e63f3, 0xd12b, 0x4952, {0xb4, 0x7b, 0x5e, 0x45, 0x02, 0x6a, 0x86, 0x2d}};
static const GUID iid_device = {0xdb6f6ddb, 0xac77, 0x4e88, {0x82, 0x53, 0x81, 0x9d, 0xf9, 0xbb, 0xf1, 0x40}};

// fgbridge.c (Attila's / Rome 2's, 64-bit port)
int fgb_start(ID3D11Device *, ID3D11DeviceContext *, HWND, UINT, UINT, DXGI_FORMAT, const wchar_t *, const wchar_t *, const wchar_t *,
              unsigned, void (*)(const char *, ...));
void fgb_hudless(ID3D11Resource *backbuffer, ID3D11Resource *depth, const float vp[16]);
#include "world_depth.h"
#include "history_callback.h"
void fgb_set_eye_near(float value);
void fgb_set_world_range(float lo,float hi);
void fgb_set_vpd(const double vp[16]);   // this frame's vp in double (the helper's matrices are made about the eye from it)
void fgb_present(ID3D11Resource *backbuffer);
int fgb_active(void);
unsigned fgb_frames(void), fgb_pace_timeouts(void), fgb_fg_max(void);
void fgb_stop(void);
IDXGISwapChain *fgb_fallback_frame(ID3D11Resource *src, HRESULT(STDMETHODCALLTYPE *create)(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **));
void fgb_fallback_close(void);
void *fgb_vt_original(void **vt, size_t slot);
void *fgb_unhooked(void *fn);
void fgb_set_test_not_nvidia(int on);
// the shared helper's options (Attila / Rome 2): DLSS preset, sharpening, V-Sync, technology (NVIDIA DLSS / AMD FSR) and a
// helper switch while the game runs
void fgb_set_preset(unsigned preset);
void fgb_set_sharpness(float con);
void fgb_world_filter(int on);
ID3D11RenderTargetView *fgb_rotation_target(void);
void fgb_history_callback(HistoryPack pack);
unsigned fgb_filtered_frames(void);
void fgb_fill_begin(void);
unsigned fgb_fill_frames(void);
unsigned fgb_sky_passes(void);
void fgb_motion_cost(double *gpu_ms, unsigned *gpu_n, double *cpu_ms, unsigned *cpu_n);
static double g_recent_p99;
void fgb_set_vsync(int on);
int fgb_helper_has_presets(void), fgb_helper_has_vsync(void), fgb_driver_vsync(void);
unsigned fgb_sr_backend(void), fgb_fg_backend(void);
void fgb_set_tech(unsigned tech);
int fgb_can_restart(void), fgb_fences_lost(void), fgb_restart(unsigned tech);
static int g_switch;   // a new helper after this frame's Present: a panel pick of DLSS / FSR, or recovery
static void switch_now(void);
// live bridge state: 0 not started, 1 running, 2 off for the session (the game presents through the fallback)
static int g_live, g_live_state;
static wchar_t g_helper[MAX_PATH], g_sl[MAX_PATH], g_set_path[MAX_PATH];   // g_set_path: where the panel's choices are kept
static unsigned g_fg;
static UINT g_live_w, g_live_h;
static IDXGISwapChain *g_hid_sc;   // the game's swapchain on the hidden window
static HWND g_out_hwnd;             // the game's window (the helper presents into it)
// the main view's perspective projections this frame (cb2, as stored), one per near plane / FOV, with how often each was
// written and the last cb4 (object-to-world + object-to-view) written while it was current. Arma draws the world with
// one (near ~0.8), the first-person weapon and hands with near 0.01, scope optics with a zoomed one, far things with near
// 10 (capture step2b): the world's is the most-written one, not the last one (in-game: textures swam).
typedef struct { float near_, fx; unsigned n, vframe; float proj[16], view[28]; } ProjKey;
static ProjKey g_pk[8];
static int g_motion_mode = MOTION_FULL;
typedef struct { unsigned writes, count; float prior[4][28]; } ViewSamples;
static ViewSamples g_views[8];
static unsigned g_camera_outliers;
static int scene_camera(const ProjKey *k, float vp[16]);
static int g_npk, g_pk_cur = -1, g_cam_locked, g_pk_over;
static unsigned g_pk_frame = ~0u;
static float g_world_near;   // the world projection's near plane at the last HUD-less point
static float g_frame_near;   // this frame's (its first projection's, live_cb): what camera-locked is measured against
static unsigned g_scene_frame = ~0u, g_hud_frame = ~0u;
// fgbridge.c's motion hook: the camera-locked mask below is applied there
void fgb_set_motion(int (*pass)(ID3D11Resource *depth, float jx, float jy));
void fgb_set_sr(int on, UINT render_w, UINT render_h);
void fgb_set_fill_mode(int m);   // the reticle fill's outline (scope_fill.txt, read each second: 0 2 px, 1 1 px + halo, 2 none - the default)
void fgb_set_scoped(int on);   // aiming through a scope (scope_tick): the lens's own motion pass runs
static void scope_tick(float fx);
void fgb_jitter(float *jx, float *jy);
// DLAA (DLSS SR at native size; "dlaa" on fgbridge_on.txt's options line): every perspective projection the game writes
// for the main view gets this frame's sub-pixel offset (x right, y down, render pixels; the helper tells DLSS the same).
// The unjittered projection is what the camera motion uses.
static int g_dlaa, g_sr_on;
// DLSS below native size (DLSS_LOG 12): Arma's own Sampling option renders the 3D scene and its post-processing into
// render-sized targets (67% at 4K: 2560x1440) and scales the result up in its first draw into the back buffer. The render
// size is learned each frame (the largest depth target with the screen's aspect ratio) and used from the next frame on.
// Below native, that upscale draw is drawn again into a render-sized image of ours (the HUD-less input; the game's own
// colour processing stays), DLSS upscales it into the back buffer, and the UI follows. DLSS is on whenever Arma renders
// below native (the game's upscaled image cannot be used for frame generation); at 100% the panel switches it (DLAA).
static UINT g_rw, g_rh;                   // the game's render size (= the back buffer's at 100% Sampling)
static UINT g_fmax_w, g_fmax_h;           // this frame's largest depth target with the screen's aspect ratio
static int g_sr_want = 1;                 // the panel / settings choice
static ID3D11Texture2D *g_lr;             // the render-sized HUD-less input (the upscale draw drawn again)
static ID3D11RenderTargetView *g_lr_rtv;
static UINT g_lr_w, g_lr_h;
static unsigned g_lr_frame = ~0u, g_lr_draws;
void fgb_hudless_in(ID3D11Resource *input, ID3D11Resource *backbuffer, ID3D11Resource *depth, const float vp[16]);
// the F11 panel (fgpanel.c, Rome 2's with keyboard control for Arma) and the choices it changes
typedef struct { void (*sr)(int mode); void (*fg)(int frames); void (*motion)(int mode); void (*cap)(int choice); void (*preset)(int choice); void (*sharp)(int choice); void (*view)(int choice); void (*vsync)(int on); void (*fps)(int on); void (*tech)(int sr, int fg); void (*jtest)(int mode); } FgpApply;
int fgp_init(ID3D11Device *, ID3D11DeviceContext *, UINT, UINT, DXGI_FORMAT, int sr, int fg, int motion, FgpApply apply);
void fgp_frame(ID3D11Resource *backbuffer, HWND hwnd);
void fgp_set_fps(double game, double shown, double p99_ms);
void fgp_set_msaa(unsigned samples);
void fgp_set_sr_choices(int n);
void fgp_set_cap(int choice, unsigned fps);
void fgp_set_note(const wchar_t *note);
void fgp_set_sr_mask(unsigned mask);
void fgp_set_sr(int mode);
void fgp_set_preset(int choice), fgp_set_presets_available(int on), fgp_set_sharp(int choice), fgp_set_vsync(int on);
void fgp_set_vsync_available(int on), fgp_set_vsync_driver(int v), fgp_set_fps_counter(int corner), fgp_set_tech(int sr, int fg);
void fgp_set_key(int vk, const wchar_t *name), fgp_set_fg(int fg);
// armarender.c: Arma's own render size (Sampling) set from the panel's DLSS modes
int ar_init(const unsigned char *base, unsigned size, void (*log)(const char *fmt, ...));
int ar_set(UINT w, UINT h, UINT cur_w, UINT cur_h);
int ar_hook_settings(unsigned char *fn, int (*want)(UINT *w, UINT *h), void (*log)(const char *fmt, ...));
unsigned ar_settings_overrides(void);
static int panel_want(UINT *w, UINT *h);
static int g_ar_ok;                 // the method and the engine object fit this game version
static int g_sr_mode;               // 0 off, 1 DLAA, 2 Quality, 3 Balanced, 4 Performance, 5 Ultra Performance
// A render size asked of Arma. Carried out on Arma's main thread (the one that loaded this DLL; its main loop and video
// menu run there) from its message pump (PeekMessageA), never inside Present: Present runs on the main thread too, and a
// size change from inside it waited for room in the render-command ring that another thread drains (0x169B3EB) while
// that thread waited for the main thread to leave Present (in-game freeze, DLSS_LOG 16 / 17).
static UINT g_req_w, g_req_h;
static volatile LONG g_req_on;      // set (release) after w / h by the panel's thread, taken by the main thread
static unsigned g_req_tries, g_req_age;
static DWORD g_load_tid, g_poll_tid;   // the thread that loaded this DLL; the last thread seen pumping messages
static __thread int g_present_depth;   // inside the game's Present on this thread (also the nested-Present guard)
void fgp_raw_input(RAWINPUT *ri);      // fgpanel.c: the panel takes the mouse / its keys from Arma's Raw Input
void fgp_di8_created(void *di);
void fgb_set_fg(uint32_t frames_to_generate);
void fgb_set_frame_limit(uint32_t us);
unsigned fgb_shown(void);
void (*g_dev_di8_created)(void *di);   // proxy.c calls it with the game's DirectInput: the panel hides its keys / clicks
static char g_on_lines[2][MAX_PATH], g_on_test[64];   // fgbridge_on.txt's helper / Streamline lines and test words, kept on save
static int g_fcap = 1;   // the frame cap choice: 0 off, 1 auto, 2.. 60 / 90 / 120
static void panel_frame(ID3D11Resource *bb);
static void render_size_frame(void);
static void render_request(void);
static void render_request_age(void);
static float g_jx, g_jy;
static unsigned g_jit_writes, g_msaa_seen, g_ui_unjittered, g_frame_msaa;
ID3D11Texture2D *fgb_mv_texture(void);
ID3D11UnorderedAccessView *fgb_depth_uav(void);
ID3D11Texture2D *fgb_depth_tex(void);   // the depth DLSS / FSR get (R32F, render size)
ID3D11RenderTargetView *fgb_ui_rtv(void);
// the gun layer (DLSS_LOG 63): the gun redrawn at render size (as the game, jittered) and at the output size (unjittered),
// HDR colour and depth each - fgbridge.c lays it over DLSS's output and into the UI layer: DLSS and frame generation
// leave the gun alone
void fgb_gun_layer(ID3D11ShaderResourceView *cr, ID3D11ShaderResourceView *dr, ID3D11ShaderResourceView *co, ID3D11ShaderResourceView *dout);
// the scope lens drawn over white and over black (DLSS_LOG 64), render size and output size: how much of the world shows
// through each pixel - a reticle drawn in the lens is where little does
void fgb_lens_layer(ID3D11ShaderResourceView *w1r, ID3D11ShaderResourceView *w0r, ID3D11ShaderResourceView *w1o, ID3D11ShaderResourceView *w0o);
unsigned fgb_gun_layer_frames(void);
ID3D11Texture2D *fgb_ui_tex(void);
ID3D11Texture2D *fgb_final_tex(void);
ID3D11Texture2D *fgb_dlss_in(void);   // the picture DLSS / FSR got this frame (the glass filled out)
ID3D11Texture2D *fgb_react_tex(void);   // AMD FSR's reactive mask
static ID3D11Texture2D *g_glc[2], *g_gld[2], *g_wm;   // the gun layer, the camera-locked mask (defined with their passes below)
static ID3D11Texture2D *g_wdp; static unsigned g_wdp_frame;   // the world's depth before the gun (lm_keep_depth, below)
static unsigned g_wm_draws;
ID3D11Texture2D *fgb_sr_out(void);   // DLSS / FSR's output this frame, before the gun layer's composite
static unsigned g_gl_frame;
static unsigned target_serial, scene_samples, world_drawn = ~0u;
static int g_lv_bb, g_lv_main;      // the bound target set: back buffer as target 0 / a swapchain-sized depth
static unsigned g_lv_draws;         // draws since the last target change
static ID3D11Resource *g_scene_depth;   // one reference held
static unsigned g_br_hud, g_br_novp, g_fb_frames;

static int in_game(UINT_PTR a) { return a >= g_base + 0x1000 && a < g_base + g_size; }

// up to n return-address-looking values inside arma3_x64.exe on the stack above sp (the first is the real caller;
// later ones may be stale values, they only help to find the calling function in Ghidra)
static int game_callers(const UINT_PTR *sp, unsigned *out, int n) {
    int k = 0;
    for (int i = 0; i < 512 && k < n; i++) {
        MEMORY_BASIC_INFORMATION m;
        if (i % 64 == 0 && (!VirtualQuery(sp + i, &m, sizeof m) || m.State != MEM_COMMIT)) break;
        if (in_game(sp[i])) out[k++] = (unsigned)(sp[i] - g_base);
    }
    return k;
}
#define CALLERS(buf)                                                                                         \
    unsigned cs_[3] = {0};                                                                                   \
    int ncs_ = game_callers((const UINT_PTR *)__builtin_frame_address(0), cs_, 3);                          \
    char buf[64];                                                                                            \
    snprintf(buf, sizeof buf, "+0x%X +0x%X +0x%X", ncs_ > 0 ? cs_[0] : 0, ncs_ > 1 ? cs_[1] : 0, ncs_ > 2 ? cs_[2] : 0)

static ID3D11Resource *backbuffer(void) {
    ID3D11Resource *bb = NULL;
    if (g_sc) IDXGISwapChain_GetBuffer(g_sc, 0, &iid_resource, (void **)&bb);
    return bb;
}

static void desc_of(ID3D11View *v, char *out, size_t len, ID3D11Resource *bb) {
    if (!v) { snprintf(out, len, "-"); return; }
    ID3D11Resource *r;
    ID3D11View_GetResource(v, &r);
    D3D11_RESOURCE_DIMENSION dim;
    ID3D11Resource_GetType(r, &dim);
    if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r, &d);
        snprintf(out, len, "%s%ux%u f%u b%x a%u m%u s%u @%p", r == bb ? "BACKBUFFER " : "", d.Width, d.Height, d.Format, d.BindFlags,
                 d.ArraySize, d.MipLevels, d.SampleDesc.Count, (void *)r);
    } else snprintf(out, len, "dim%d @%p", dim, (void *)r);
    ID3D11Resource_Release(r);
}

// the targets bound right now; returns 1 if the back buffer is render target 0
static int targets(char *out, size_t len) {
    ID3D11RenderTargetView *rtv[2] = {0};
    ID3D11DepthStencilView *dsv = NULL;
    ID3D11DeviceContext_OMGetRenderTargets(g_ctx, 2, rtv, &dsv);
    ID3D11Resource *bb = backbuffer(), *r0 = NULL;
    char a[160], b[160], c[160];
    desc_of((ID3D11View *)rtv[0], a, sizeof a, bb);
    desc_of((ID3D11View *)rtv[1], b, sizeof b, bb);
    desc_of((ID3D11View *)dsv, c, sizeof c, bb);
    snprintf(out, len, "rt0 [%s] rt1 [%s] depth [%s]", a, b, c);
    if (rtv[0]) ID3D11RenderTargetView_GetResource(rtv[0], &r0);
    int is_bb = r0 && r0 == bb;
    if (r0) ID3D11Resource_Release(r0);
    for (int i = 0; i < 2; i++) if (rtv[i]) ID3D11RenderTargetView_Release(rtv[i]);
    if (dsv) ID3D11DepthStencilView_Release(dsv);
    if (bb) ID3D11Resource_Release(bb);
    return is_bb;
}

// half-size dump of the back buffer: bridge_bb_<capture>_<k>.raw (header: w, h, format; then 32-bit pixels)
static void dump_bb(const char *where) {
    if (g_dumps >= 40) return;
    ID3D11Resource *bb = backbuffer();
    if (!bb) { fprintf(g_cap, "    -> no back buffer to dump\n"); return; }
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)bb, &d);
    HRESULT hr;
    if (!g_staging) {
        D3D11_TEXTURE2D_DESC s = d;
        s.Usage = D3D11_USAGE_STAGING; s.BindFlags = 0; s.CPUAccessFlags = D3D11_CPU_ACCESS_READ; s.MiscFlags = 0;
        s.SampleDesc.Count = 1; s.SampleDesc.Quality = 0; s.MipLevels = 1; s.ArraySize = 1;
        if (FAILED(hr = ID3D11Device_CreateTexture2D(g_dev, &s, NULL, &g_staging))) {
            fprintf(g_cap, "    -> dump: staging texture failed 0x%08lx\n", hr);
            ID3D11Resource_Release(bb);
            return;
        }
    }
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_staging, bb);
    ID3D11Resource_Release(bb);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(hr = ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_staging, 0, D3D11_MAP_READ, 0, &m))) {
        fprintf(g_cap, "    -> dump: map failed 0x%08lx\n", hr);
        return;
    }
    wchar_t p[MAX_PATH];
    _snwprintf(p, MAX_PATH, L"%ls\\bridge_bb_%d_%02u.raw", g_dir, g_captures, g_dumps);
    FILE *f = _wfopen(p, L"wb");
    if (f) {
        unsigned hw = d.Width / 2, hh = d.Height / 2, hdr[3] = {hw, hh, d.Format};
        fwrite(hdr, 4, 3, f);
        static unsigned row[4096];
        for (unsigned y = 0; y < hh && hw <= 4096; y++) {
            const unsigned *src = (const unsigned *)((const unsigned char *)m.pData + (size_t)y * 2 * m.RowPitch);
            for (unsigned x = 0; x < hw; x++) row[x] = src[x * 2];
            fwrite(row, 4, hw, f);
        }
        fclose(f);
    }
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_staging, 0);
    fprintf(g_cap, "    -> back buffer dump %02u (%s)\n", g_dumps, where);
    g_dumps++;
}

// ---- context hooks (vtable slots). d3d11.dll switches the immediate context between several vtables (offline test: Draw and
// Clear were not seen after the first frames) and can put its own entries back (Attila), so every table seen is patched
// and the original function is looked up by the table the call came through.
typedef void(STDMETHODCALLTYPE *omrt_fn)(ID3D11DeviceContext *, UINT, ID3D11RenderTargetView *const *, ID3D11DepthStencilView *);
typedef void(STDMETHODCALLTYPE *omrtuav_fn)(ID3D11DeviceContext *, UINT, ID3D11RenderTargetView *const *, ID3D11DepthStencilView *, UINT,
                                           UINT, ID3D11UnorderedAccessView *const *, const UINT *);
typedef void(STDMETHODCALLTYPE *cbs_fn)(ID3D11DeviceContext *, UINT, UINT, ID3D11Buffer *const *);
typedef void(STDMETHODCALLTYPE *crtv_fn)(ID3D11DeviceContext *, ID3D11RenderTargetView *, const FLOAT[4]);
typedef void(STDMETHODCALLTYPE *cdsv_fn)(ID3D11DeviceContext *, ID3D11DepthStencilView *, UINT, FLOAT, UINT8);
typedef HRESULT(STDMETHODCALLTYPE *map_fn)(ID3D11DeviceContext *, ID3D11Resource *, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE *);
typedef void(STDMETHODCALLTYPE *unmap_fn)(ID3D11DeviceContext *, ID3D11Resource *, UINT);
typedef void(STDMETHODCALLTYPE *upd_fn)(ID3D11DeviceContext *, ID3D11Resource *, UINT, const D3D11_BOX *, const void *, UINT, UINT);
typedef void(STDMETHODCALLTYPE *dip_fn)(ID3D11DeviceContext *, UINT, UINT, INT);           // DrawIndexed
typedef void(STDMETHODCALLTYPE *d_fn)(ID3D11DeviceContext *, UINT, UINT);                  // Draw
typedef void(STDMETHODCALLTYPE *dii_fn)(ID3D11DeviceContext *, UINT, UINT, UINT, INT, UINT); // DrawIndexedInstanced
typedef void(STDMETHODCALLTYPE *di_fn)(ID3D11DeviceContext *, UINT, UINT, UINT, UINT);      // DrawInstanced
typedef void(STDMETHODCALLTYPE *ecl_fn)(ID3D11DeviceContext *, ID3D11CommandList *, BOOL);   // ExecuteCommandList
enum { S_OMRT, S_OMRTUAV, S_VSCB, S_CRTV, S_CDSV, S_MAP, S_UNMAP, S_UPD, S_DIP, S_D, S_DII, S_DI, S_ECL, S_VSSET, S_PSSMP, S_RSVP, S_PSSRV, S_PSSET, S_PSCB, NSLOT };
static struct { void **vt; void *orig[NSLOT]; } g_vts[16];
static int g_nvt;
static void *orig_of(const void *obj, int s) {
    void **vt = *(void ***)obj;
    for (int i = 0; i < g_nvt; i++)
        if (g_vts[i].vt == vt && g_vts[i].orig[s]) return g_vts[i].orig[s];
    for (int i = 0; i < g_nvt; i++)   // a table that copied our entry from another one: that table's original
        if (g_vts[i].orig[s]) return g_vts[i].orig[s];
    return NULL;
}
#define ORIG(type, s, c) ((type)orig_of((c), (s)))
static void hook_context(void);
static unsigned g_rehooks;   // times the draw slots were found swapped back by d3d11 (draw_done)
static void set_begin(int is_bb) { g_set_bb = is_bb; g_set_draws = 0; }
// after every draw into the back buffer (Arma: the last 7 draws of the frame hold the scene copy and the UI; which draw
// starts the UI is the HUD-less point)
static double g_vpd[16];   // arma_vp's last vp in double
static int arma_vp(const float *proj, const float *v28, float vp[16]);
static void mc_hudless(ID3D11Resource *out, const ProjKey *k, const float vp[16]);
static void mc_input(ID3D11Resource *input);
static int g_shot_armed;
static void shot_take(ID3D11Resource *bb);
static void sweep_step(void);
static void om_vp_note(const double vp[16]);
// A busy weapon can win the raw write count during a sky sweep. Prefer
// the current main projection only with independent world draw evidence.
static unsigned world_votes[8], camera_swaps;
static RangeVotes depth_votes[8];
static WorldRange scene_range={0,1};
static void world_viewport(const ProjKey *k){
    static unsigned frames,adjusted;
    scene_range=(WorldRange){0,1};
    if(g_motion_mode==MOTION_WORLD && k && k->vframe==g_frame){
        const RangeVotes *votes=&depth_votes[k-g_pk];
        scene_range=range_pick(votes);
        adjusted+=scene_range.lo!=0 || scene_range.hi!=1;
        ++frames;
        if(g_log && (frames<=4 || frames%2048==0 || (adjusted==1 && (scene_range.lo!=0 || scene_range.hi!=1))))
            g_log("World 23 depth viewport %.7g..%.7g, %u samples, adjusted %u/%u frames",
                  scene_range.lo,scene_range.hi,votes->total,adjusted,frames);
    }
    fgb_set_world_range(scene_range.lo,scene_range.hi);
}
static const ProjKey *world_key(const ProjKey *popular) {
    if (g_motion_mode!=MOTION_WORLD || !popular || !(popular->near_ < .5f*g_frame_near)) return popular;
    const ProjKey *best=NULL;
    unsigned votes=3;
    for (int i=0;i<g_npk;i++) {
        const ProjKey *p=&g_pk[i];
        if (p->vframe==g_frame && world_votes[i]>votes && p->near_>=.5f*g_frame_near &&
            p->near_<=2.f*g_frame_near && p->fx>0) { best=p; votes=world_votes[i]; }
    }
    if (!best) return popular;
    if (g_log && !(camera_swaps++ % 2048)) g_log("World camera: near %.4g from %u main draws over near %.4g (%u switches)",
        best->near_,votes,popular->near_,camera_swaps);
    return best;
}
static void live_hudless(void) {
    g_hud_frame = g_frame;
    float vp[16];
    const ProjKey *k = NULL;   // the most-written projection is the world's, with or without a view this frame (taking the
                               // next one that has a view could be the weapon's: a wrong camera, worse than none)
    for (int i = 0; g_pk_frame == g_frame && i < g_npk; i++)
        if (!k || g_pk[i].n > k->n) k = &g_pk[i];
    k=world_key(k);
    world_viewport(k);
    if(k)fgb_set_eye_near(k->near_);
    ID3D11Resource *bb = backbuffer();
    if (!k || k->vframe != g_frame || !scene_camera(k, vp)) {   // no main camera seen
        if (g_br_novp++ < 10) {   // what the frame had (DLSS_LOG 9: ~5% of frames in game, cause unknown)
            char t[400];
            int len = snprintf(t, sizeof t, "frame bridge: no camera in frame %u (%s): %d projections%s", g_frame,
                               g_pk_frame == g_frame ? "perspective writes seen" : "no perspective write in the main view", g_pk_frame == g_frame ? g_npk : 0,
                               g_pk_over ? " (more than 8 this frame)" : "");
            for (int i = 0; g_pk_frame == g_frame && i < g_npk && len < (int)sizeof t - 60; i++)
                len += snprintf(t + len, sizeof t - len, "; near %.3f fx %.3f x%u%s", g_pk[i].near_, g_pk[i].fx, g_pk[i].n,
                                g_pk[i].vframe == g_frame ? "" : " no view");
            g_log("%s", t);
        }
    }
    else if (bb && g_scene_depth && g_rw == g_live_w && g_rh == g_live_h) { g_world_near = k->near_; scope_tick(k->proj[0]); mc_input(bb); om_vp_note(g_vpd); fgb_set_vpd(g_vpd); fgb_hudless(bb, g_scene_depth, vp); g_br_hud++; mc_hudless(bb, k, vp); if (g_shot_armed) shot_take(bb); }
    else if (bb && g_scene_depth && g_lr_frame == g_frame) {   // below native: the upscale draw's render-sized image
        g_world_near = k->near_;
        scope_tick(k->proj[0]);
        mc_input((ID3D11Resource *)g_lr);
        om_vp_note(g_vpd);
        fgb_set_vpd(g_vpd);
        fgb_hudless_in((ID3D11Resource *)g_lr, bb, g_scene_depth, vp);
        g_br_hud++;
        mc_hudless(bb, k, vp);
        if (g_shot_armed) shot_take(bb);   // the upscaled picture, before Arma's UI
    }
    if (bb) ID3D11Resource_Release(bb);
}
static void STDMETHODCALLTYPE w_dip(ID3D11DeviceContext *c, UINT a, UINT b, INT d);
static void STDMETHODCALLTYPE w_d(ID3D11DeviceContext *c, UINT a, UINT b);
static void STDMETHODCALLTYPE w_dii(ID3D11DeviceContext *c, UINT a, UINT b, UINT d, INT e, UINT f);
static void STDMETHODCALLTYPE w_di(ID3D11DeviceContext *c, UINT a, UINT b, UINT d, UINT e);
// d3d11 swaps its own draw functions into the context's table after some state changes (the per-object pass's stream
// output and geometry shader), at a draw or a state call: the following draws went unhooked until the next target change -
// objects without motion, the weapon without its mask (DLSS_LOG 39). Four compares; re-hooked when swapped. After every
// draw and at the vertex shader / constant buffer sets (which come right before the game's draws).
static void rehook_check(ID3D11DeviceContext *c) {
    void **vt = *(void ***)c;
    if (vt[offsetof(ID3D11DeviceContextVtbl, Draw) / sizeof(void *)] != (void *)w_d ||
        vt[offsetof(ID3D11DeviceContextVtbl, DrawIndexed) / sizeof(void *)] != (void *)w_dip ||
        vt[offsetof(ID3D11DeviceContextVtbl, DrawIndexedInstanced) / sizeof(void *)] != (void *)w_dii ||
        vt[offsetof(ID3D11DeviceContextVtbl, DrawInstanced) / sizeof(void *)] != (void *)w_di) { g_rehooks++; hook_context(); }
}
static void draw_done(ID3D11DeviceContext *c) {
    if (c != g_ctx) return;
    g_draws++, g_set_draws++;
    rehook_check(c);
    // the scene copy is the first draw into the back buffer after the scene depth; the frame-start draws come before it
    if (g_live_state == 1 && g_lv_bb && !g_lv_draws++ && g_scene_frame == g_frame && g_hud_frame != g_frame) live_hudless();
    if (g_capturing && g_set_bb) {
        char w[80];
        snprintf(w, sizeof w, "after draw %u into the back buffer, draws so far %u", g_set_draws, g_draws);
        dump_bb(w);
    }
}

static void log_targets(const char *what, const char *callers) {
    char t[600];
    int bb = targets(t, sizeof t);
    fprintf(g_cap, "#%u %s (game %s), draws so far %u: %s\n", g_sets++, what, callers, g_draws, t);
    set_begin(bb);
}

// the textures the game rendered into this frame (pointers only, compared within the frame: the scope lens reads one)
static const void *g_frt[32];
static unsigned g_frt_n, g_frt_frame = ~0u;
static void frt_note(const void *r) {
    if (g_frt_frame != g_frame) { g_frt_n = 0; g_frt_frame = g_frame; }
    for (unsigned i = 0; i < g_frt_n; i++) if (g_frt[i] == r) return;
    if (g_frt_n < 32) g_frt[g_frt_n++] = r;
}
// live bridge, at every target change of the game's context
static void live_targets(ID3D11RenderTargetView *rtv0, ID3D11DepthStencilView *dsv) {
    ID3D11Resource *r = NULL, *bb = backbuffer();
    if (rtv0) ID3D11RenderTargetView_GetResource(rtv0, &r);
    if (r) frt_note(r);
    g_lv_bb = r && r == bb;
    if (r) ID3D11Resource_Release(r);
    if (bb) ID3D11Resource_Release(bb);
    g_lv_draws = 0;
    target_serial++;
    g_lv_main = 0; scene_samples = 0;
    g_cam_locked = 0;   // a camera-locked projection holds only for its own target set (bridgelive_test: the resolve after it)
    if (!dsv) return;
    ID3D11Resource *d = NULL;
    D3D11_RESOURCE_DIMENSION dim;
    ID3D11DepthStencilView_GetResource(dsv, &d);
    ID3D11Resource_GetType(d, &dim);
    D3D11_TEXTURE2D_DESC td = {0};
    if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) ID3D11Texture2D_GetDesc((ID3D11Texture2D *)d, &td);
    // the screen's aspect ratio (within a pixel): the main view and its half-size copies, not shadows (square) or scopes
    if (td.Width && (td.Width * g_live_h + g_live_w >= td.Height * g_live_w && td.Width * g_live_h <= td.Height * g_live_w + g_live_w) &&
        td.Width > g_fmax_w) { g_fmax_w = td.Width; g_fmax_h = td.Height; }
    if (td.Width == g_rw && td.Height == g_rh) {
        g_lv_main = 1;   // the main view (prepass, MSAA scene, resolve); shadows / scopes use other sizes
        if (td.Format == DXGI_FORMAT_R24G8_TYPELESS && td.ArraySize == 1) scene_samples = td.SampleDesc.Count;
        if (td.SampleDesc.Count > g_frame_msaa) g_frame_msaa = td.SampleDesc.Count;
        if (td.SampleDesc.Count > 1 && g_sr_on && !g_msaa_seen++)
            g_log("frame bridge: the game renders with %ux MSAA - DLSS replaces it: set Antialiasing (FSAA) and PPAA off in Arma's "
                  "video options (MSAA costs GPU time and blurs what DLSS gets)", td.SampleDesc.Count);
        // the depth the bridge reads: single-sample R24G8 (with MSAA on, Arma's resolve; prepass depth is D24S8 with no
        // shader view)
        if (td.SampleDesc.Count == 1 && td.Format == DXGI_FORMAT_R24G8_TYPELESS) {
            g_scene_frame = g_frame;
            if (d != g_scene_depth) {
                if (g_scene_depth) ID3D11Resource_Release(g_scene_depth);
                g_scene_depth = d;
                d = NULL;   // the reference is kept
            }
        }
    }
    if (d) ID3D11Resource_Release(d);
}
// vp (row-major, clip = vp x [x y z 1], world space) from the stored projection (row-vector: clip = [x y z 1] x P) and
// cb4's object-to-world / object-to-view 3x4 rows (column-vector, translation in column 3). 0 if singular. In double
// (g_vpd keeps it for the helper's matrices, fgb_set_vpd): the world-to-object inverse at Arma's ~6,500 units in float
// lost the small frame-to-frame camera change (frame generation's clipToPrevClip, DLSS_LOG 70)
static int arma_vp(const float *proj, const float *v28, float vp[16]) {
    const float *w = v28, *o = v28 + 16;
    double a[9] = {w[0], w[1], w[2], w[4], w[5], w[6], w[8], w[9], w[10]};
    double det = a[0] * (a[4] * a[8] - a[5] * a[7]) - a[1] * (a[3] * a[8] - a[5] * a[6]) + a[2] * (a[3] * a[7] - a[4] * a[6]);
    if (det > -1e-12 && det < 1e-12) return 0;
    double ia[9] = {(a[4] * a[8] - a[5] * a[7]) / det, (a[2] * a[7] - a[1] * a[8]) / det, (a[1] * a[5] - a[2] * a[4]) / det,
                    (a[5] * a[6] - a[3] * a[8]) / det, (a[0] * a[8] - a[2] * a[6]) / det, (a[2] * a[3] - a[0] * a[5]) / det,
                    (a[3] * a[7] - a[4] * a[6]) / det, (a[1] * a[6] - a[0] * a[7]) / det, (a[0] * a[4] - a[1] * a[3]) / det};
    double iw[16], view[16] = {0};
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) iw[i * 4 + j] = ia[i * 3 + j];
        iw[i * 4 + 3] = -(ia[i * 3] * w[3] + ia[i * 3 + 1] * w[7] + ia[i * 3 + 2] * w[11]);
    }
    iw[12] = iw[13] = iw[14] = 0; iw[15] = 1;
    for (int i = 0; i < 3; i++)   // view = object-to-view x world-to-object
        for (int j = 0; j < 4; j++)
            view[i * 4 + j] = o[i * 4] * iw[j] + o[i * 4 + 1] * iw[4 + j] + o[i * 4 + 2] * iw[8 + j] + (j == 3 ? o[i * 4 + 3] : 0);
    view[15] = 1;
    for (int i = 0; i < 4; i++)   // vp = transpose(P) x view
        for (int j = 0; j < 4; j++) {
            g_vpd[i * 4 + j] = (double)proj[i] * view[j] + (double)proj[4 + i] * view[4 + j] + (double)proj[8 + i] * view[8 + j] + (double)proj[12 + i] * view[12 + j];
            vp[i * 4 + j] = (float)g_vpd[i * 4 + j];
        }
    return 1;
}
static void STDMETHODCALLTYPE w_omrt(ID3D11DeviceContext *c, UINT n, ID3D11RenderTargetView *const *rtv, ID3D11DepthStencilView *dsv) {
    ORIG(omrt_fn, S_OMRT, c)(c, n, rtv, dsv);
    if (g_live_state == 1 && c == g_ctx) live_targets(n && rtv ? rtv[0] : NULL, dsv);
    // d3d11 puts its own Draw entries back into the table during a frame (Rome 2 with the real bridge): hooked again at
    // each target change
    if ((g_capturing || g_camera_left || g_live_state == 1) && c == g_ctx) hook_context();
    if (g_capturing && c == g_ctx) { CALLERS(cs); log_targets("OMSetRenderTargets", cs); }
}
static void STDMETHODCALLTYPE w_omrtuav(ID3D11DeviceContext *c, UINT n, ID3D11RenderTargetView *const *rtv, ID3D11DepthStencilView *dsv,
                                        UINT us, UINT un, ID3D11UnorderedAccessView *const *uav, const UINT *ic) {
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, n, rtv, dsv, us, un, uav, ic);
    if (g_live_state == 1 && c == g_ctx && n != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL) live_targets(n && rtv ? rtv[0] : NULL, dsv);
    if (g_live_state == 1 && c == g_ctx) hook_context();
    if (g_capturing && c == g_ctx && n != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL) { CALLERS(cs); log_targets("OMSetRenderTargetsAndUAVs", cs); }
}
static const void *g_om_b2, *g_om_b4;   // the game's VS constant buffers in slots 2 / 4 (per-object motion; no reference kept)
static int g_om_vi = -1;                // its vertex shader's entry (om_vs_find), -1 none
static int om_vs_find(const void *vs);
typedef void(STDMETHODCALLTYPE *vsset_fn)(ID3D11DeviceContext *, ID3D11VertexShader *, ID3D11ClassInstance *const *, UINT);
// Texture mip bias below native size (Rome 2's DLSS_LOG 45 / 46, NVIDIA's DLSS guide 3.5): the scene's textures are
// sampled with log2(render width / output width) more bias (Quality -0.58, Performance -1; none at DLAA, as Rome 2 settled
// on: NVIDIA's extra -1 changed the game's look), else they come out one mip too blurry for the upscaled picture. Only
// while the main view draws (scene-sized depth bound); shadow-comparison samplers and samplers with no mips as they are.
// The game's samplers are kept referenced (a freed one's address must not come back as another sampler).
typedef void(STDMETHODCALLTYPE *smp_fn)(ID3D11DeviceContext *, UINT, UINT, ID3D11SamplerState *const *);
typedef void(STDMETHODCALLTYPE *rsvp_fn)(ID3D11DeviceContext *, UINT, const D3D11_VIEWPORT *);
typedef void(STDMETHODCALLTYPE *pssrv_fn)(ID3D11DeviceContext *, UINT, UINT, ID3D11ShaderResourceView *const *);
static struct { ID3D11SamplerState *game, *ours; float bias; } g_mip[512];
static unsigned g_nmip;
static ID3D11SamplerState *mip_biased(ID3D11SamplerState *s, float bias) {
    for (unsigned i = 0; i < g_nmip; i++) if (g_mip[i].game == s && g_mip[i].bias == bias) return g_mip[i].ours;
    if (g_nmip == 512) return s;   // shortcut: 512 sampler / bias pairs a session, the rest unbiased
    D3D11_SAMPLER_DESC d;
    ID3D11SamplerState_GetDesc(s, &d);
    ID3D11SamplerState *o = NULL;
    if (!(d.Filter & 0x80) && d.MaxLOD > 0) {   // not a comparison filter (0x80: D3D11_FILTER_COMPARISON_*), mips used
        d.MipLODBias = d.MipLODBias + bias < -16 ? -16 : d.MipLODBias + bias;
        if (FAILED(ID3D11Device_CreateSamplerState(g_dev, &d, &o))) o = NULL;
    }
    if (!o) { o = s; ID3D11SamplerState_AddRef(o); }
    ID3D11SamplerState_AddRef(s);
    g_mip[g_nmip].game = s; g_mip[g_nmip].ours = o; g_mip[g_nmip].bias = bias;
    g_nmip++;
    return o;
}
static void STDMETHODCALLTYPE w_pssmp(ID3D11DeviceContext *c, UINT start, UINT n, ID3D11SamplerState *const *s) {
    if (c == g_ctx && g_live_state == 1 && g_lv_main && g_sr_on && g_rw < g_live_w && s && n && n <= 16) {
        ID3D11SamplerState *b[16];
        float bias = log2f((float)g_rw / (float)g_live_w);
        for (UINT i = 0; i < n; i++) b[i] = s[i] ? mip_biased(s[i], bias) : NULL;
        ORIG(smp_fn, S_PSSMP, c)(c, start, n, b);
        return;
    }
    ORIG(smp_fn, S_PSSMP, c)(c, start, n, s);
}
// viewport and pixel-shader-resource sets: only the re-hook check - d3d11 swapped its draws back at these too (DLSS_LOG
// 62: bridgelive_test's scope lens and glass, drawn after only these, went unhooked once a redraw of the glass was added)
static void STDMETHODCALLTYPE w_rsvp(ID3D11DeviceContext *c, UINT n, const D3D11_VIEWPORT *vp) {
    ORIG(rsvp_fn, S_RSVP, c)(c, n, vp);
    if (c == g_ctx && g_live_state == 1) rehook_check(c);
}
// A glass draw can switch pixel shaders immediately before Draw, after
// the last vertex/texture state change. Check the context at that point too.
typedef void(STDMETHODCALLTYPE *psset_fn)(ID3D11DeviceContext *,ID3D11PixelShader *,ID3D11ClassInstance *const *,UINT);
static void STDMETHODCALLTYPE w_psset(ID3D11DeviceContext *c, ID3D11PixelShader *ps, ID3D11ClassInstance *const *ci, UINT n) {
    ORIG(psset_fn,S_PSSET,c)(c,ps,ci,n);
    if (c==g_ctx && g_live_state==1 && ((g_cam_locked && g_lv_main) || g_lv_bb)) rehook_check(c);
}
// The post-process shader can bind its last constants immediately before
// the scene copy. Missing that draw includes the first HUD draw in SR.
static void STDMETHODCALLTYPE w_pscb(ID3D11DeviceContext *c,UINT start,UINT n,ID3D11Buffer *const *b){
    ORIG(cbs_fn,S_PSCB,c)(c,start,n,b);
    if(c==g_ctx && g_live_state==1 && g_lv_bb && !g_lv_draws && g_hud_frame!=g_frame)rehook_check(c);
}
static void STDMETHODCALLTYPE w_pssrv(ID3D11DeviceContext *c, UINT start, UINT n, ID3D11ShaderResourceView *const *v) {
    ORIG(pssrv_fn, S_PSSRV, c)(c, start, n, v);
    if (c == g_ctx && g_live_state == 1) rehook_check(c);
}
static void STDMETHODCALLTYPE w_vsset(ID3D11DeviceContext *c, ID3D11VertexShader *vs, ID3D11ClassInstance *const *ci, UINT n) {
    ORIG(vsset_fn, S_VSSET, c)(c, vs, ci, n);
    if (c == g_ctx) g_om_vi = om_vs_find(vs);
    if (c == g_ctx && g_live_state == 1) rehook_check(c);
}
static void STDMETHODCALLTYPE w_vscb(ID3D11DeviceContext *c, UINT start, UINT n, ID3D11Buffer *const *b) {
    ORIG(cbs_fn, S_VSCB, c)(c, start, n, b);
    if (c == g_ctx && g_live_state == 1) rehook_check(c);
    if (c == g_ctx)
        for (UINT i = 0; i < n; i++) {
            if (start + i == 2) g_om_b2 = b ? b[i] : NULL;
            if (start + i == 4) g_om_b4 = b ? b[i] : NULL;
        }
    if ((g_capturing || g_camera_left) && c == g_ctx) hook_context();
    if (g_capturing && c == g_ctx && b) {
        CALLERS(cs);
        for (UINT i = 0; i < n; i++) {
            D3D11_BUFFER_DESC d = {0};
            if (b[i]) ID3D11Buffer_GetDesc(b[i], &d);
            fprintf(g_cap, "    VS cb%u = @%p (%u bytes) (game %s), draws so far %u\n", start + i, (void *)b[i], d.ByteWidth, cs, g_draws);
        }
    }
}
static void STDMETHODCALLTYPE w_crtv(ID3D11DeviceContext *c, ID3D11RenderTargetView *v, const FLOAT col[4]) {
    ORIG(crtv_fn, S_CRTV, c)(c, v, col);
    if (g_capturing && c == g_ctx) {
        char t[160];
        ID3D11Resource *bb = backbuffer();
        desc_of((ID3D11View *)v, t, sizeof t, bb);
        if (bb) ID3D11Resource_Release(bb);
        CALLERS(cs);
        fprintf(g_cap, "    clear colour [%s] (game %s)\n", t, cs);
    }
}
static void STDMETHODCALLTYPE w_cdsv(ID3D11DeviceContext *c, ID3D11DepthStencilView *v, UINT fl, FLOAT depth, UINT8 st) {
    ORIG(cdsv_fn, S_CDSV, c)(c, v, fl, depth, st);
    if (g_capturing && c == g_ctx) {
        char t[160];
        desc_of((ID3D11View *)v, t, sizeof t, NULL);
        CALLERS(cs);
        fprintf(g_cap, "    clear depth [%s] flags %u to %g stencil %u (game %s)\n", t, fl, depth, st, cs);
    }
}

// ---- Motion capture for per-object motion vectors (benchmark runs; fgbridge_on.txt line 4 word "motioncap", bridge on).
// While motioncap_run.txt exists in the game folder, every 2 s (60 at most a session) three consecutive frames go to
// mvcap\cap_<k>_f<0..2>.bin, chunks (u32 tag, u32 size, payload; tools/mvcap.py reads them):
//   FRAM  frame, render w / h, screen w / h, jitter x / y (render pixels)
//   CBUF  every constant-buffer write (Map / Unmap, UpdateSubresource): u64 buffer, size, the bytes
//   DRAW  every draw of the game's context: kind (0 DrawIndexed, 1 Draw, 2 DrawIndexedInstanced, 3 DrawInstanced), the
//         arguments, main view (scene-sized depth bound), camera-locked, VS checksum, input layout, 4 vertex buffers (id,
//         stride, offset), index buffer (id, format, offset), VS constant buffers 0..13, VS resources 0..15, RT0, DSV
//   INST  a main-view draw's per-instance vertex range (GPU copy): u64 buffer, offset, D3D11_BUFFER_DESC (6 u32), bytes
//   VSRB  a buffer resource a main-view draw's VS reads, once per frame: same layout as INST
//   VSTX  a 2D texture a main-view draw's VS reads (Arma's bones: t15), at its first draw in the frame; VSTE the same
//         texture again at the frame's end (bones written during the frame show as a difference): u64 id,
//         D3D11_TEXTURE2D_DESC, u32 row pitch, then mip 0's rows (block-compressed and textures over 16 MB left out)
//   LAYT  an input layout, once per file: u64 id, n, n x (semantic[24], index, format, slot, offset, class, step)
//   CAMB  at the HUD-less point: near, the world projection (16), its view block (28), the vp handed to DLSS (16)
// Every frame's HUD-less input goes to mvcap\cap_<k>_colour_f<i>.raw; the middle frame's depth and motion vectors to
// mvcap\cap_<k>_{depth,mv}.raw (u32 width, height, DXGI
// format, then the rows): the scene depth, the bridge's camera motion vectors, the HUD-less picture. Static meshes of
// main-view draws go to mvcap\mesh.bin once a session (MESH: as INST, whole buffer) and every vertex shader's bytecode to
// mvcap\vs_<checksum>.bin. Capture frames are slow (GPU copies): the game time between them is not a normal frame's.
static int g_mc;                       // the word is set
static FILE *g_mcf, *g_mcmesh;
static int g_mc_probe;   // the scope probe (motioncap_run.txt "probe": pictures cropped and written after the capture, no per-draw records)
static FILE *g_mcd;   // the capture frame's draw list (cap_<k>_draws_f<i>.txt)
static unsigned g_dl_n; static int g_dl_wm;   // its draw count; wm_begin's verdict on the draw (1 camera-locked, 2 lens, 4 gun layer)
static int g_mc_k, g_mc_left, g_mc_fi; // capture number, frames left, frame index in it
static DWORD g_mc_last;
static int g_mc_force;                 // a capture asked for now (the sweep's "cap")
static int g_mc_frames = 3;            // frames per capture (the sweep's capn=, 2..24)
static unsigned long long g_mc_mesh_bytes;
static ID3D11Resource *g_mc_res;       // the constant buffer mapped for writing
static void *g_mc_ptr;
static UINT g_mc_size;
typedef HRESULT(STDMETHODCALLTYPE *cvs_fn)(ID3D11Device *, const void *, SIZE_T, ID3D11ClassLinkage *, ID3D11VertexShader **);
typedef HRESULT(STDMETHODCALLTYPE *cil_fn)(ID3D11Device *, const D3D11_INPUT_ELEMENT_DESC *, UINT, const void *, SIZE_T, ID3D11InputLayout **);
static cvs_fn r_cvs;
static cil_fn r_cil;
static struct { const void *volatile vs; unsigned long long sum; } g_mcvs[8192];   // shader -> DXBC checksum (open addressing)
typedef struct { const void *il; UINT n; D3D11_INPUT_ELEMENT_DESC e[16]; char name[16][24]; } McIl;
static McIl g_mcil[2048];
static volatile LONG g_nmcil;
static struct { const void *il; int slot; } g_om_ilc[1024];   // a layout's per-instance slot, cached by address (om_draw_)
static const void *g_mc_wf[4096];      // written in this file already (layouts, VS buffers)
static unsigned g_mc_nwf;
static struct { const void *b; UINT size; } g_mc_ws[16384];   // meshes written this session (buffer and its size)
static unsigned g_mc_nws;
static void patch_slot(void **slot, void *to);
static void mc_chunk(FILE *f, const char *tag, const void *a, unsigned na, const void *b, unsigned nb) {
    unsigned h[2];
    memcpy(&h[0], tag, 4);
    h[1] = na + nb;
    fwrite(h, 4, 2, f);
    if (na) fwrite(a, 1, na, f);
    if (nb) fwrite(b, 1, nb, f);
}
static unsigned long long mc_sum(const void *bc, SIZE_T len) {   // the DXBC checksum (bytes 4..11), else FNV-1a
    if (len >= 20 && !memcmp(bc, "DXBC", 4)) { unsigned long long s; memcpy(&s, (const char *)bc + 4, 8); return s; }
    unsigned long long h = 1469598103934665603ull;
    for (SIZE_T i = 0; i < len; i++) h = (h ^ ((const unsigned char *)bc)[i]) * 1099511628211ull;
    return h;
}
static unsigned long long mc_vs_sum(const void *vs) {
    for (unsigned h = ((unsigned)(UINT_PTR)vs >> 4) & 8191, k = 0; vs && k < 8192 && g_mcvs[h].vs; h = (h + 1) & 8191, k++)
        if (g_mcvs[h].vs == vs) return g_mcvs[h].sum;
    return 0;
}
static void om_vs_add(const void *vs, const void *bc, SIZE_T len);
static HRESULT STDMETHODCALLTYPE w_cvs(ID3D11Device *d, const void *bc, SIZE_T len, ID3D11ClassLinkage *cl, ID3D11VertexShader **out) {
    HRESULT hr = r_cvs(d, bc, len, cl, out);
    if (SUCCEEDED(hr) && out && *out && bc) {   // loader threads too
        unsigned long long sum = mc_sum(bc, len);
        for (unsigned h = ((unsigned)(UINT_PTR)*out >> 4) & 8191, k = 0; k < 8192; h = (h + 1) & 8191, k++) {
            if (g_mcvs[h].vs == *out || !InterlockedCompareExchangePointer((void *volatile *)&g_mcvs[h].vs, *out, NULL)) {
                g_mcvs[h].sum = sum;   // shortcut: 8192 shaders at most, a freed shader's address keeps its slot
                break;
            }
        }
        om_vs_add(*out, bc, len);
        wchar_t p[MAX_PATH];
        _snwprintf(p, MAX_PATH, L"%ls\\mvcap\\vs_%016llx.bin", g_dir, sum);
        if (g_mc && GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES) {
            FILE *f = _wfopen(p, L"wb");
            if (f) { fwrite(bc, 1, len, f); fclose(f); }
        }
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE w_cil(ID3D11Device *d, const D3D11_INPUT_ELEMENT_DESC *e, UINT n, const void *bc, SIZE_T len, ID3D11InputLayout **out) {
    HRESULT hr = r_cil(d, e, n, bc, len, out);
    if (SUCCEEDED(hr) && out && *out && e && n <= 16) {
        LONG i = InterlockedIncrement(&g_nmcil) - 1;
        if (i < 2048) {   // shortcut: 2048 layouts at most a session
            McIl *l = &g_mcil[i];
            l->n = n;
            memcpy(l->e, e, n * sizeof *e);
            for (UINT k = 0; k < n; k++) {
                snprintf(l->name[k], 24, "%s", e[k].SemanticName ? e[k].SemanticName : "");
                l->e[k].SemanticName = NULL;
            }
            l->il = *out;
            g_om_ilc[((UINT_PTR)*out >> 4) & 1023].il = NULL;   // a reused address: its cached slot is not this layout's
        }
    }
    return hr;
}
// shortcut: hooked on the first device's table only (devices of one driver share it); hook each table if a capture shows no shaders
static void mc_device_hooks(ID3D11Device *dev) {   // the game's device, before it makes its shaders
    if (!(g_mc || g_live) || !dev || r_cvs) return;   // the per-object motion needs the shaders' bytecode too
    wchar_t p[MAX_PATH];
    _snwprintf(p, MAX_PATH, L"%ls\\mvcap", g_dir);
    if (g_mc) CreateDirectoryW(p, NULL);
    void **vt = *(void ***)dev;
    void **s = &vt[offsetof(ID3D11DeviceVtbl, CreateVertexShader) / sizeof(void *)];
    r_cvs = (cvs_fn)*s;
    patch_slot(s, (void *)w_cvs);
    s = &vt[offsetof(ID3D11DeviceVtbl, CreateInputLayout) / sizeof(void *)];
    r_cil = (cil_fn)*s;
    patch_slot(s, (void *)w_cil);
    if (g_mc) g_log("motion capture on: vertex shaders to mvcap\\, frames captured while motioncap_run.txt exists in the game folder");
}
static int mc_seen(const void *p) {   // written in this file already? (marks it written)
    for (unsigned i = 0; i < g_mc_nwf; i++) if (g_mc_wf[i] == p) return 1;
    if (g_mc_nwf < 4096) g_mc_wf[g_mc_nwf++] = p;
    return 0;
}
// a buffer's bytes [off, off + n) through a staging copy (n 0 = all) as a chunk: u64 id, offset, D3D11_BUFFER_DESC, data
static void mc_buffer(FILE *f, const char *tag, ID3D11Buffer *b, UINT off, UINT n) {
    D3D11_BUFFER_DESC d;
    ID3D11Buffer_GetDesc(b, &d);
    if (!n) { off = 0; n = d.ByteWidth; }
    if (off >= d.ByteWidth) return;
    if (off + n > d.ByteWidth) n = d.ByteWidth - off;
    D3D11_BUFFER_DESC s = {n, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
    ID3D11Buffer *st = NULL;
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &s, NULL, &st))) return;
    D3D11_BOX box = {off, 0, 0, off + n, 1, 1};
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)st, 0, 0, 0, 0, (ID3D11Resource *)b, 0, &box);
    if (SUCCEEDED(ORIG(map_fn, S_MAP, g_ctx)(g_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        unsigned long long id = (UINT_PTR)b;
        unsigned hdr[2 + 6] = {(unsigned)id, (unsigned)(id >> 32), off, d.ByteWidth, d.Usage, d.BindFlags, d.CPUAccessFlags, d.StructureByteStride};
        mc_chunk(f, tag, hdr, sizeof hdr, m.pData, n);
        if (f == g_mcmesh) g_mc_mesh_bytes += n;
        ORIG(unmap_fn, S_UNMAP, g_ctx)(g_ctx, (ID3D11Resource *)st, 0);
    }
    ID3D11Buffer_Release(st);
}
static void mc_mesh(ID3D11Buffer *b) {   // a static mesh buffer, once a session (3 GB at most)
    D3D11_BUFFER_DESC d;
    ID3D11Buffer_GetDesc(b, &d);
    if (d.Usage == D3D11_USAGE_DYNAMIC || !g_mcmesh || g_mc_mesh_bytes > (3ull << 30)) return;
    for (unsigned i = 0; i < g_mc_nws; i++) if (g_mc_ws[i].b == b && g_mc_ws[i].size == d.ByteWidth) return;
    if (g_mc_nws == 16384) return;   // shortcut: a buffer freed and made again at the same address with the same size is not written again
    g_mc_ws[g_mc_nws].b = b; g_mc_ws[g_mc_nws].size = d.ByteWidth; g_mc_nws++;
    mc_buffer(g_mcmesh, "MESH", b, 0, 0);
}
static void mc_cb_write(ID3D11Resource *r, const void *data, UINT size) {
    unsigned long long id = (UINT_PTR)r;
    unsigned h[3] = {(unsigned)id, (unsigned)(id >> 32), size};
    mc_chunk(g_mcf, "CBUF", h, sizeof h, data, size);
}
static UINT mc_cbuffer_size(ID3D11Resource *r) {
    D3D11_RESOURCE_DIMENSION dim;
    ID3D11Resource_GetType(r, &dim);
    if (dim != D3D11_RESOURCE_DIMENSION_BUFFER) return 0;
    D3D11_BUFFER_DESC d;
    ID3D11Buffer_GetDesc((ID3D11Buffer *)r, &d);
    return d.BindFlags & D3D11_BIND_CONSTANT_BUFFER ? d.ByteWidth : 0;
}
// a VS texture's mip 0 as a chunk (VSTX / VSTE); 0 when left out
static ID3D11Resource *g_mc_tex[16];   // this frame's VS textures, dumped again at its end
static unsigned g_mc_ntex;
static int mc_vstex(ID3D11Resource *r, const char *tag) {
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r, &d);
    if ((d.Format >= DXGI_FORMAT_BC1_TYPELESS && d.Format <= DXGI_FORMAT_BC5_SNORM) || (d.Format >= DXGI_FORMAT_BC6H_TYPELESS && d.Format <= DXGI_FORMAT_BC7_UNORM_SRGB) ||
        d.SampleDesc.Count != 1 || (unsigned long long)d.Width * d.Height > (1u << 20))
        return 0;
    D3D11_TEXTURE2D_DESC s = d;
    s.Usage = D3D11_USAGE_STAGING; s.BindFlags = 0; s.CPUAccessFlags = D3D11_CPU_ACCESS_READ; s.MiscFlags = 0; s.MipLevels = 1; s.ArraySize = 1;
    ID3D11Texture2D *st = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &s, NULL, &st))) return 0;
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)st, 0, 0, 0, 0, r, 0, NULL);
    D3D11_MAPPED_SUBRESOURCE m;
    int ok = 0;
    if (SUCCEEDED(ORIG(map_fn, S_MAP, g_ctx)(g_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        unsigned long long id = (UINT_PTR)r;
        unsigned char h[8 + sizeof d + 4];
        unsigned u[2] = {(unsigned)id, (unsigned)(id >> 32)};
        memcpy(h, u, 8);
        memcpy(h + 8, &d, sizeof d);
        memcpy(h + 8 + sizeof d, &m.RowPitch, 4);
        mc_chunk(g_mcf, tag, h, sizeof h, m.pData, m.RowPitch * d.Height);
        ORIG(unmap_fn, S_UNMAP, g_ctx)(g_ctx, (ID3D11Resource *)st, 0);
        ok = 1;
    }
    ID3D11Texture2D_Release(st);
    return ok;
}
// at every draw of the game's context while a capture frame runs, before the draw
static void mc_draw(ID3D11DeviceContext *c, unsigned kind, UINT count, UINT inst, UINT start, INT base, UINT sinst) {
    if (!g_mcf || c != g_ctx || g_mc_probe) return;   // the probe: pictures and the draw list only
    ID3D11VertexShader *vs = NULL;
    ID3D11InputLayout *il = NULL;
    ID3D11Buffer *vb[4] = {0}, *ib = NULL, *cb[14] = {0};
    ID3D11ShaderResourceView *sr[16] = {0};
    ID3D11RenderTargetView *rt = NULL;
    ID3D11DepthStencilView *ds = NULL;
    UINT str[4] = {0}, off[4] = {0}, ioff = 0;
    DXGI_FORMAT ifmt = DXGI_FORMAT_UNKNOWN;
    ID3D11DeviceContext_VSGetShader(c, &vs, NULL, NULL);
    ID3D11DeviceContext_IAGetInputLayout(c, &il);
    ID3D11DeviceContext_IAGetVertexBuffers(c, 0, 4, vb, str, off);
    ID3D11DeviceContext_IAGetIndexBuffer(c, &ib, &ifmt, &ioff);
    ID3D11DeviceContext_VSGetConstantBuffers(c, 0, 14, cb);
    ID3D11DeviceContext_VSGetShaderResources(c, 0, 16, sr);
    ID3D11DeviceContext_OMGetRenderTargets(c, 1, &rt, &ds);
    unsigned long long vss = mc_vs_sum(vs);
    unsigned d[8 + 2 + 2 + 16 + 4 + 28 + 32 + 4] = {kind, count, inst, start, (unsigned)base, sinst, (unsigned)g_lv_main, (unsigned)g_cam_locked,
                                                    (unsigned)vss, (unsigned)(vss >> 32)};
    unsigned *p = d + 10;
#define ID(x) do { unsigned long long id_ = (UINT_PTR)(x); *p++ = (unsigned)id_; *p++ = (unsigned)(id_ >> 32); } while (0)
    ID(il);
    for (int s = 0; s < 4; s++) { ID(vb[s]); *p++ = str[s]; *p++ = off[s]; }
    ID(ib); *p++ = ifmt; *p++ = ioff;
    for (int s = 0; s < 14; s++) ID(cb[s]);
    ID3D11Resource *srr[16] = {0};
    for (int s = 0; s < 16; s++) { if (sr[s]) ID3D11ShaderResourceView_GetResource(sr[s], &srr[s]); ID(srr[s]); }
    ID3D11Resource *rtr = NULL, *dsr = NULL;
    if (rt) ID3D11RenderTargetView_GetResource(rt, &rtr);
    if (ds) ID3D11DepthStencilView_GetResource(ds, &dsr);
    ID(rtr); ID(dsr);
#undef ID
    mc_chunk(g_mcf, "DRAW", d, (unsigned)((char *)p - (char *)d), NULL, 0);
    McIl *l = NULL;
    for (LONG i = g_nmcil < 2048 ? g_nmcil : 2048; il && i-- > 0 && !l;) if (g_mcil[i].il == il) l = &g_mcil[i];
    if (g_lv_main) {   // the main view's: layouts, instance ranges, meshes, buffers its VS reads
        if (l && !mc_seen(il)) {   // LAYT
            unsigned char b[12 + 16 * 48];
            unsigned long long id = (UINT_PTR)il;
            unsigned *u = (unsigned *)b;
            u[0] = (unsigned)id; u[1] = (unsigned)(id >> 32); u[2] = l->n;
            for (UINT k = 0; k < l->n; k++) {
                unsigned char *e = b + 12 + k * 48;
                memcpy(e, l->name[k], 24);
                unsigned x[6] = {l->e[k].SemanticIndex, l->e[k].Format, l->e[k].InputSlot, l->e[k].AlignedByteOffset, l->e[k].InputSlotClass,
                                 l->e[k].InstanceDataStepRate};
                memcpy(e + 24, x, 24);
            }
            mc_chunk(g_mcf, "LAYT", b, 12 + l->n * 48, NULL, 0);
        }
        for (int s = 0; s < 4; s++) {
            if (!vb[s]) continue;
            int per_inst = 0;
            for (UINT k = 0; l && k < l->n; k++) per_inst |= l->e[k].InputSlot == (UINT)s && l->e[k].InputSlotClass == D3D11_INPUT_PER_INSTANCE_DATA;
            if (per_inst) mc_buffer(g_mcf, "INST", vb[s], off[s] + sinst * str[s], (kind >= 2 ? inst : 1) * str[s]);
            else mc_mesh(vb[s]);
        }
        if (ib) mc_mesh(ib);
        for (int s = 0; s < 16; s++) {
            D3D11_RESOURCE_DIMENSION dim;
            if (!srr[s]) continue;
            ID3D11Resource_GetType(srr[s], &dim);
            if (dim == D3D11_RESOURCE_DIMENSION_BUFFER && !mc_seen(srr[s])) mc_buffer(g_mcf, "VSRB", (ID3D11Buffer *)srr[s], 0, 0);
            if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D && !mc_seen(srr[s]) && mc_vstex(srr[s], "VSTX") && g_mc_ntex < 16) {
                ID3D11Resource_AddRef(srr[s]);   // dumped again at the frame's end
                g_mc_tex[g_mc_ntex++] = srr[s];
            }
        }
    }
    for (int s = 0; s < 16; s++) { if (sr[s]) ID3D11ShaderResourceView_Release(sr[s]); if (srr[s]) ID3D11Resource_Release(srr[s]); }
    for (int s = 0; s < 4; s++) if (vb[s]) ID3D11Buffer_Release(vb[s]);
    for (int s = 0; s < 14; s++) if (cb[s]) ID3D11Buffer_Release(cb[s]);
    if (ib) ID3D11Buffer_Release(ib);
    if (il) ID3D11InputLayout_Release(il);
    if (vs) ID3D11VertexShader_Release(vs);
    if (rt) ID3D11RenderTargetView_Release(rt);
    if (ds) ID3D11DepthStencilView_Release(ds);
    if (rtr) ID3D11Resource_Release(rtr);
    if (dsr) ID3D11Resource_Release(dsr);
}
// a 2D texture's mip 0 to mvcap\cap_<k>_<name>.raw (u32 width, height, DXGI format, then the rows; 4, 8 (RGBA16F) or
// 16 (RGBA32F) bytes a pixel)
// The probe (motioncap_run.txt with the word "probe"): no per-draw records, every picture cropped to the screen's middle
// (1600 output px square, the same part of a render-size one) and only copied on the GPU during the capture - written
// after its last frame. Read back each frame, a captured frame took 100-440 ms and the helper started DLSS without its
// history every time: the captures showed history-less DLSS, not what is seen in game.
typedef struct { ID3D11Texture2D *st; wchar_t path[MAX_PATH]; unsigned w, h, fmt; } McPend;
static McPend g_mc_pend[512]; static int g_mc_npend;
static int mc_write(ID3D11Texture2D *st, const wchar_t *p, unsigned w, unsigned h, unsigned fmt);
static int mc_flush(void) {
    int saved=0;   // the probe's pictures, after its last frame
    for (int i = 0; i < g_mc_npend; i++) {
        saved+=mc_write(g_mc_pend[i].st, g_mc_pend[i].path, g_mc_pend[i].w, g_mc_pend[i].h, g_mc_pend[i].fmt);
        ID3D11Texture2D_Release(g_mc_pend[i].st);
    }
    if (g_mc_npend) g_log("probe: %d of %d pictures written",saved,g_mc_npend);
    g_mc_npend = 0;
    return saved;
}
// A short, opt-in capture of the center of the game scene. Independent of
// the developer sweep, which also records meshes and shader inputs.
void fgp_capture_note(int number, int status, int limit);
static float g_om_reproj[16];
static int quick_left, quick_count, quick_frames;
#include "scene_history.h"
static wchar_t quick_dir[MAX_PATH];
static void quick_begin(void) {
    if (g_mc || quick_left || g_live_state!=1) return;
    if (quick_count>=6) { fgp_capture_note(0,-1,6); return; }
    if (wcslen(g_dir)+72>=MAX_PATH) { fgp_capture_note(0,0,6); return; }
    swprintf(quick_dir, MAX_PATH, L"%ls\\World23-detail-%lu-%lu", g_dir, GetCurrentProcessId(), GetTickCount());
    if (!CreateDirectoryW(quick_dir,NULL)) { g_log("World 23 detail capture unavailable (%lu)", GetLastError()); fgp_capture_note(0,0,6); return; }
    quick_frames=0; quick_left=3; quick_count++;
    g_log("World 23 detail capture %ls starting frame %u, FG %u",quick_dir,g_frame,g_fg);
}
static void quick_frame(void) {
    static int down;
    if (g_mc) return;
    if (quick_left && !--quick_left) {
        int queued=g_mc_npend, saved=mc_flush();
        fgp_capture_note(quick_count,!saved ? 0 : saved==queued && quick_frames==3 ? 1 : 2,6);
    }
    int key=g_out_hwnd && GetForegroundWindow()==g_out_hwnd &&
        (GetAsyncKeyState(VK_CONTROL)&GetAsyncKeyState(VK_SHIFT)&GetAsyncKeyState(VK_F9)&0x8000);
    if (key && !down && !hist.before) quick_begin();
    down=key;
}
static void quick_scene(ID3D11Resource *out);
static void mc_tex(ID3D11Resource *r, const wchar_t *name) {
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r, &d);
    if (d.SampleDesc.Count != 1) return;
    D3D11_BOX box = {0, 0, 0, d.Width, d.Height, 1};
    if ((g_mc_probe || quick_left) && g_live_w) {   // the middle, 1600 output px (a render-size picture: the same part of the screen)
        // the gun layer at the render size, its depth, the camera-locked mask, Arma's depth and the motion vectors hold the
        // render-size picture in their top-left corner (screen-sized textures below 100 % Sampling)
        int top_left = !wcsncmp(name, L"glr", 3) || !wcsncmp(name, L"gldr", 4) || !wcsncmp(name, L"wm", 2) ||
                       !wcsncmp(name, L"depth", 5) || !wcsncmp(name, L"mv", 2) || !wcsncmp(name, L"din", 3) || !wcsncmp(name, L"react", 5) || !wcsncmp(name, L"wdp", 3) || !wcsncmp(name, L"dz", 2);   // (mv: mvcam, mvwm, mvom too)   // din: the bridge's screen-sized copy
        UINT rw = top_left && g_rw && g_rw < d.Width ? g_rw : d.Width, rh = top_left && g_rh && g_rh < d.Height ? g_rh : d.Height;
        UINT s = (quick_left ? 512 : 1600) * rw / g_live_w;
        if (!s) return;
        if (s > rw) s = rw;
        if (s > rh) s = rh;
        box.left = (rw - s) / 2; box.right = box.left + s; box.top = (rh - s) / 2; box.bottom = box.top + s;
        d.Width = d.Height = s;
    }
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0; d.MipLevels = 1; d.ArraySize = 1;
    ID3D11Texture2D *st = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &st))) return;
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)st, 0, 0, 0, 0, r, 0, &box);
    wchar_t p[MAX_PATH];
    if (quick_left) swprintf(p,MAX_PATH,L"%ls\\%d_%ls.raw",quick_dir,3-quick_left,name);
    else _snwprintf(p, MAX_PATH, L"%ls\\mvcap\\cap_%d_%ls.raw", g_dir, g_mc_k, name);
    if ((quick_left || g_mc_probe) && g_mc_npend < 512) {
        McPend *q = &g_mc_pend[g_mc_npend++];
        q->st = st; wcscpy(q->path, p); q->w = d.Width; q->h = d.Height; q->fmt = d.Format;
        return;
    }
    mc_write(st, p, d.Width, d.Height, d.Format);
    ID3D11Texture2D_Release(st);
}
static int mc_write(ID3D11Texture2D *st, const wchar_t *p, unsigned w, unsigned h, unsigned fmt) {
    int ok=0;
    D3D11_TEXTURE2D_DESC d = {.Width = w, .Height = h, .MipLevels = 1, .ArraySize = 1, .Format = (DXGI_FORMAT)fmt};
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ORIG(map_fn, S_MAP, g_ctx)(g_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        FILE *f = _wfopen(p, L"wb");
        if (f) {
            unsigned hdr[3] = {d.Width, d.Height, d.Format};
            ok=fwrite(hdr,4,3,f)==3;
            size_t bpp = (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || d.Format == DXGI_FORMAT_R16G16B16A16_UNORM || d.Format == DXGI_FORMAT_R32G8X24_TYPELESS) ? 8 : d.Format == DXGI_FORMAT_R32G32B32A32_FLOAT ? 16 : d.Format == DXGI_FORMAT_R8_UNORM ? 1 : 4;
            for (UINT y=0; ok && y<d.Height; y++)
                ok=fwrite((const unsigned char *)m.pData+(size_t)y*m.RowPitch,bpp,d.Width,f)==d.Width;
            if (fclose(f)) ok=0;
        }
        ORIG(unmap_fn, S_UNMAP, g_ctx)(g_ctx, (ID3D11Resource *)st, 0);
    }
    return ok;
}
// at the HUD-less point of a capture frame, after the bridge took it (input: the HUD-less picture)
static void mc_input(ID3D11Resource *input) {   // every capture frame's HUD-less input (its jitter is in FRAM)
    if (quick_left && input) {
        mc_tex(input,L"colour");
        if (g_scene_depth) mc_tex(g_scene_depth,L"depth");
    }
    if (!g_mcf || !input) return;
    wchar_t cn[16];
    _snwprintf(cn, 16, L"colour_f%d", g_mc_fi);
    mc_tex(input, cn);
}
static void mc_hudless(ID3D11Resource *out, const ProjKey *k, const float vp[16]) {   // out: the back buffer, DLSS's output in it
    history_scene(out,k);
    if (quick_left) {
        quick_frames++;
        g_log("  capture frame %u: near %.5g, focal %.5g, jitter %.4g %.4g, %u projections",
            g_frame,k->near_,k->fx,g_jx,g_jy,g_npk);
        g_log("  camera reprojection %.9g %.9g %.9g %.9g / %.9g %.9g %.9g %.9g / %.9g %.9g %.9g %.9g / %.9g %.9g %.9g %.9g",
            g_om_reproj[0],g_om_reproj[1],g_om_reproj[2],g_om_reproj[3],
            g_om_reproj[4],g_om_reproj[5],g_om_reproj[6],g_om_reproj[7],
            g_om_reproj[8],g_om_reproj[9],g_om_reproj[10],g_om_reproj[11],
            g_om_reproj[12],g_om_reproj[13],g_om_reproj[14],g_om_reproj[15]);
        quick_scene(out);
    }
    if (!g_mcf) return;
    float cam[1 + 16 + 28 + 16];
    cam[0] = k->near_;
    memcpy(cam + 1, k->proj, 64);
    memcpy(cam + 17, k->view, 112);
    memcpy(cam + 45, vp, 64);
    mc_chunk(g_mcf, "CAMB", cam, sizeof cam, NULL, 0);
    wchar_t on[16];   // the upscaled picture of every frame, before Arma's UI
    _snwprintf(on, 16, L"out_f%d", g_mc_fi);
    if (out) mc_tex(out, on);
    ID3D11Texture2D *mv = fgb_mv_texture();
    { wchar_t dn[16], vn[16]; _snwprintf(dn, 16, L"depth_f%d", g_mc_fi); _snwprintf(vn, 16, L"mv_f%d", g_mc_fi);
      if (g_scene_depth) mc_tex(g_scene_depth, dn);
      if (mv) mc_tex((ID3D11Resource *)mv, vn); }
    if (g_mc_fi != 1) return;
    if (g_scene_depth) mc_tex(g_scene_depth, L"depth");
    if (mv) mc_tex((ID3D11Resource *)mv, L"mv");
}
// once per Present: ends a capture frame, starts the next one
static void pr_dump(int k, int fi);
static int g_omdbg;
static void fill_poll(void) {   // scope_fill.txt in the game folder (read each second): the reticle fill's outline
    DWORD now = GetTickCount();
    {   static DWORD fill_t; if (now - fill_t >= 1000) { fill_t = now; wchar_t fp[MAX_PATH]; int fm = 2;
        _snwprintf(fp, MAX_PATH, L"%ls\\scope_fill.txt", g_dir); FILE *ff = _wfopen(fp, L"r");
        if (ff) { if (fscanf(ff, "%d", &fm) != 1) fm = 2; fclose(ff); }
        static int fill_last = -1; if (fm != fill_last) { fill_last = fm; fgb_set_fill_mode(fm); g_log("reticle fill outline: mode %d", fm); } } }
}
static void mc_frame(void) {
    if (!g_mc) return;
    if (g_mcf) {
        // the final picture at Present (with Arma's UI): what frame generation gets next to the HUD-less one (out_f<i>) -
        // anything but the UI that differs between them is laid over its in-between frames unmoved (DLSS_LOG 53)
        ID3D11Resource *bb = backbuffer();
        if (bb) { wchar_t fn[16]; _snwprintf(fn, 16, L"final_f%d", g_mc_fi); mc_tex(bb, fn); ID3D11Resource_Release(bb); }
        {   // the gun layer at the render and output sizes (colour, alpha = coverage) and what DLSS got (the glass filled)
            static const wchar_t *gn[2] = {L"glr", L"glo"};
            for (int i = 0; i < 2; i++) if (g_glc[i] && g_gl_frame + 1 == g_frame) { wchar_t gf[16]; _snwprintf(gf, 16, L"%ls_f%d", gn[i], g_mc_fi); mc_tex((ID3D11Resource *)g_glc[i], gf); }
            static const wchar_t *dn2[2] = {L"gldr", L"gldo"};
            for (int i = 0; i < 2; i++) if (g_gld[i] && g_gl_frame + 1 == g_frame) { wchar_t gf[16]; _snwprintf(gf, 16, L"%ls_f%d", dn2[i], g_mc_fi); mc_tex((ID3D11Resource *)g_gld[i], gf); }
            if (g_wm && g_wm_draws) { wchar_t wf[16]; _snwprintf(wf, 16, L"wm_f%d", g_mc_fi); mc_tex((ID3D11Resource *)g_wm, wf); }
            // the world's depth before the gun (behind a scope's glass: the world it shows - RHS 3D moves the camera onto the scope)
            if (g_wdp && g_wdp_frame + 1 == g_frame) { wchar_t df[16]; _snwprintf(df, 16, L"wdp_f%d", g_mc_fi); mc_tex((ID3D11Resource *)g_wdp, df); }
            ID3D11Texture2D *so = fgb_sr_out();
            if (so) { wchar_t sf[16]; _snwprintf(sf, 16, L"sr_f%d", g_mc_fi); mc_tex((ID3D11Resource *)so, sf); }
            ID3D11Texture2D *dzt = fgb_depth_tex();   // the depth DLSS got (behind a scope glass: the world's)
            if (dzt) { wchar_t zf[16]; _snwprintf(zf, 16, L"dz_f%d", g_mc_fi); mc_tex((ID3D11Resource *)dzt, zf); }
            ID3D11Texture2D *rx = fgb_react_tex();   // FSR's reactive mask (the scope glass at 0.9 under FSR)
            if (rx) { wchar_t rf[16]; _snwprintf(rf, 16, L"react_f%d", g_mc_fi); mc_tex((ID3D11Resource *)rx, rf); }
            ID3D11Texture2D *di = fgb_dlss_in();
            if (di) { wchar_t dn[16]; _snwprintf(dn, 16, L"din_f%d", g_mc_fi); mc_tex((ID3D11Resource *)di, dn); }
        }
        ID3D11Texture2D *ut = fgb_ui_tex();   // frame generation's UI layer (DLSS_LOG 60)
        if (ut) { wchar_t un[16]; _snwprintf(un, 16, L"ui_f%d", g_mc_fi); mc_tex((ID3D11Resource *)ut, un); }
        if (g_omdbg == 3) pr_dump(g_mc_k, g_mc_fi);
        for (unsigned i = 0; i < g_mc_ntex; i++) { mc_vstex(g_mc_tex[i], "VSTE"); ID3D11Resource_Release(g_mc_tex[i]); }
        g_mc_ntex = 0;
        fclose(g_mcf);
        g_mcf = NULL;
        if (g_mcd) { fclose(g_mcd); g_mcd = NULL; }
        if (!--g_mc_left) {
            mc_flush();
            g_log("motion capture %d written (%d frames%s; meshes %.0f MB so far)", g_mc_k, g_mc_frames, g_mc_probe ? ", probe" : "", g_mc_mesh_bytes / 1048576.0);
            if (g_mcmesh) fflush(g_mcmesh);
        }
    }
    DWORD now = GetTickCount();
    if (!g_mc_left && g_live_state == 1 && g_mc_k < 60 && (g_mc_force || (now - g_mc_last >= 2000 && (g_frame & 15) == 0))) {
        wchar_t p[MAX_PATH];
        _snwprintf(p, MAX_PATH, L"%ls\\motioncap_run.txt", g_dir);
        if (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES || g_mc_force) {
            if (!g_mc_force) {   // its first number: frames per capture (2..24; none: 3)
                FILE *nf = _wfopen(p, L"r"); int nfr = 0;
                if (nf) { if (fscanf(nf, "%d", &nfr) != 1) nfr = 0; fclose(nf); }
                g_mc_frames = nfr >= 2 ? (nfr > 24 ? 24 : nfr) : 3;
                char pw[64] = {0}; nf = _wfopen(p, L"r"); if (nf) { if (!fgets(pw, sizeof pw, nf)) pw[0] = 0; fclose(nf); }
                g_mc_probe = strstr(pw, "probe") != NULL;
            }
            g_mc_force = 0;
            g_mc_last = now;
            g_mc_k++;
            g_mc_left = g_mc_frames;
            g_mc_fi = -1;
            if (!g_mcmesh) {
                _snwprintf(p, MAX_PATH, L"%ls\\mvcap\\mesh.bin", g_dir);
                g_mcmesh = _wfopen(p, L"wb");
            }
        }
    }
    if (g_mc_left) {
        wchar_t p[MAX_PATH];
        _snwprintf(p, MAX_PATH, L"%ls\\mvcap\\cap_%d_f%d.bin", g_dir, g_mc_k, ++g_mc_fi);
        g_mcf = _wfopen(p, L"wb");
        g_mc_nwf = 0;
        _snwprintf(p, MAX_PATH, L"%ls\\mvcap\\cap_%d_draws_f%d.txt", g_dir, g_mc_k, g_mc_fi);
        if (g_mcd) fclose(g_mcd);
        g_mcd = g_mcf ? _wfopen(p, L"w") : NULL;
        g_dl_n = 0;
        if (g_mcd) fprintf(g_mcd, "frame %u render %ux%u output %ux%u jitter %+.4f %+.4f\n", g_frame, g_rw, g_rh, g_live_w, g_live_h, g_jx, g_jy);
        if (g_mcf) {
            float f[7];
            unsigned u[5] = {g_frame, g_rw, g_rh, g_live_w, g_live_h};
            memcpy(f, u, sizeof u);
            f[5] = g_jx; f[6] = g_jy;
            mc_chunk(g_mcf, "FRAM", f, sizeof f, NULL, 0);
        } else g_mc_left = 0;
    }
}

// candidate camera buffers: every constant buffer up to 4096 bytes (Arma's layout is unknown); returns its size
static ID3D11Resource *g_cam_res;
static void *g_cam_ptr;
static int g_cam_size;
static int is_cam_buffer(ID3D11Resource *r) {
    D3D11_RESOURCE_DIMENSION dim;
    ID3D11Resource_GetType(r, &dim);
    if (dim != D3D11_RESOURCE_DIMENSION_BUFFER) return 0;
    D3D11_BUFFER_DESC d;
    ID3D11Buffer_GetDesc((ID3D11Buffer *)r, &d);
    return (d.BindFlags & D3D11_BIND_CONSTANT_BUFFER) && d.ByteWidth <= 4096 ? (int)d.ByteWidth : 0;
}
static void cam_record(ID3D11Resource *r, const void *data, unsigned size, const char *how) {
    if (g_cam_bytes > (256u << 20)) return;   // shortcut: 256 MB per capture at most; raise if the camera is missed
    unsigned cs[3] = {0};
    game_callers((const UINT_PTR *)__builtin_frame_address(0), cs, 3);
    unsigned long long a = (UINT_PTR)r;
    unsigned rec[8] = {0x43414D32u /* "CAM2" */, g_frame, (unsigned)a, (unsigned)(a >> 32), size, cs[0], cs[1], cs[2]};
    fwrite(rec, 4, 8, g_cam);
    fwrite(data, 1, size, g_cam);
    g_cam_writes++;
    g_cam_bytes += 32 + size;
    if (g_capturing)
        fprintf(g_cap, "    cb write %s @%p %u bytes (game +0x%X +0x%X), draws so far %u\n", how, (void *)r, size, cs[0], cs[1], g_draws);
}
// live: a projection / view write while the main view's depth is bound (the shadow cascades use 1024 depths)
static void live_cb(const void *data, int size) {
    const float *f = data;
    if (g_pk_frame != g_frame) { g_pk_frame = g_frame; g_npk = 0; g_pk_cur = -1; g_pk_over = 0; }
    if (size == 112) {
        g_pk_cur = -1;
        g_cam_locked = 0;
        if (f[11] != 1.0f || f[15] != 0.0f || f[10] == 0.0f) return;   // not a perspective projection
        float near_ = -f[14] / f[10];
        int i = 0;
        while (i < g_npk && !(fabsf(g_pk[i].near_ - near_) <= 1e-3f * near_ && fabsf(g_pk[i].fx - f[0]) <= 1e-4f * f[0])) i++;
        if (i == g_npk) {
            if (g_npk == 8) { g_pk_over = 1; return; }   // shortcut: 8 projections per frame at most (5 seen in game)
            world_votes[i]=0;depth_votes[i]=(RangeVotes){0};
            g_views[i].writes = g_views[i].count = 0;
            g_pk[g_npk++] = (ProjKey){near_, f[0], 0, ~0u, {0}, {0}};
        }
        g_pk[i].n++;
        memcpy(g_pk[i].proj, f, 64);
        g_pk_cur = i;
        // this frame's world near plane: the frame's first projection (Arma writes the world's first - every frame logged,
        // zoomed or not). Last frame's was used: zoomed in (RHS 3D, 5x) Arma moves the world's near plane every frame
        // (2.1 -> 4.7 -> 2.1), and each halving counted the whole world camera-locked - zero motion through the scope
        // (DLSS_LOG 56). A first projection as near as the weapon's (under 0.02) keeps last frame's.
        if (i == 0 && g_pk[0].n == 1) g_frame_near = near_ >= 0.02f || g_world_near <= 0 ? near_ : g_world_near;
        // nearer than half the world's near plane: drawn attached to the camera (weapon, hands, optics)
        g_cam_locked = g_frame_near > 0 && near_ < 0.5f * g_frame_near;
    } else if (size == 240 && g_pk_cur >= 0 &&
               fabsf(f[0] * (f[5] * f[10] - f[6] * f[9]) - f[1] * (f[4] * f[10] - f[6] * f[8]) + f[2] * (f[4] * f[9] - f[5] * f[8])) > 1e-9f) {
        if (g_motion_mode == MOTION_WORLD) {
            // Sample at powers of two across this projection's draws, excluding the final draw.
            ViewSamples *v = &g_views[g_pk_cur];
            unsigned n = v->writes++;
            if (n && !(n & (n - 1))) memcpy(v->prior[v->count++ % 4], g_pk[g_pk_cur].view, 112);
        }
        memcpy(g_pk[g_pk_cur].view, f, 112);
        g_pk[g_pk_cur].vframe = g_frame;
    }
}

// adds this frame's jitter to a perspective projection as stored (row-vector: clip = [x y z 1] x P, w = z): row 2's x and
// y shift the image by (jx, jy) pixels after the divide by w
static int ui_projection(void) { return g_lv_bb || g_hud_frame == g_frame; }
static int jit_patch(float *f) {
    if (!g_sr_on || g_live_state != 1 || (g_jx == 0 && g_jy == 0) || f[11] != 1.0f || f[15] != 0.0f) return 0;
    // The map can draw perspective UI models. The back buffer and all
    // passes after the scene copy are outside temporal reconstruction.
    if (ui_projection()) { g_ui_unjittered++; return 0; }
    f[8] += 2.0f * g_jx / (float)g_rw;
    f[9] -= 2.0f * g_jy / (float)g_rh;
    g_jit_writes++;
    return 1;
}

// ---- Camera-locked draws (first-person weapon, hands, scope optics; in-game: ghosting around the scope). Their depth uses
// another near plane and they move with the camera, so the camera motion vectors are wrong for them. Each such draw in the
// main view is drawn again into a mask (the game's geometry and vertex shader, our pixel shader writing 1, no depth); at
// the HUD-less point the motion vectors under the mask are set to 0.
static ID3D11Texture2D *g_wm;
static ID3D11RenderTargetView *g_wm_rtv;
static ID3D11ShaderResourceView *g_wm_srv;
static ID3D11UnorderedAccessView *g_wm_mv_uav;
static ID3D11PixelShader *g_wm_ps, *g_wm_lps;   // lps: the lens's (DLSS_LOG 56)
static ID3D11Buffer *g_wm_cb;   // the apply's: the camera's reprojection, render size, jitter
static ID3D11ComputeShader *g_wm_cs;
static ID3D11DepthStencilState *g_wm_dss;
static ID3D11BlendState *g_wm_bs;   // MIN: the nearest camera-locked depth per pixel
static int g_wm_ok;
static unsigned g_wm_draws, g_wm_frames;
static int om_depth(void);
static ID3D11ShaderResourceView *g_om_dep_srv;
static float g_om_reproj[16];   // the camera's reprojection (om_vp_note, below)
// the gun layer (DLSS_LOG 63): every camera-locked draw of the main view but the scope's lens (it shows the world) and the
// blended ones (glass) drawn twice more with the game's own shaders and states - [0] at the render size into the top left
// (the game's viewport and jitter), [1] at the output size without the jitter - into our HDR colour and depth, cleared at
// the frame's first such draw
static ID3D11Texture2D *g_glc[2], *g_gld[2]; static ID3D11RenderTargetView *g_glc_rtv[2]; static ID3D11DepthStencilView *g_gld_dsv[2];
static ID3D11ShaderResourceView *g_glc_srv[2], *g_gld_srv[2];
static int g_gl_ok, g_gl_now; static unsigned g_gl_frame = ~0u, g_gl_draws, g_gl_handed;
// The lens's exact motion (DLSS_LOG 64): a lens shows the scene through its own mapping (magnified, bent near the rim);
// the camera's far motion everywhere in it smeared the rim into a swirl while panning. Each lens draw (camera-locked,
// reading the scene; RHS draws its reticle in it too) is drawn more with the scene swapped for coordinate textures - u,
// v, 1 and 0 in every channel - into our targets ([0..3] render size, [4] 1 and [5] 0 at the output size, unjittered):
// per lens pixel the scene pixel it shows ((u - 0) / (1 - 0) cancels what the lens multiplies and adds: its tint, its
// reticle), and how much of the world shows through (1 - 0: little where its reticle is). The world's depth is kept from
// before the frame's first camera-locked draw (the gun covers the world behind the scope). The apply pass gives each lens
// pixel the world's motion there through the mapping's local derivative; fgbridge.c lays the reticle over DLSS's output.
// Cleared to alpha -1: not drawn.
static ID3D11Texture2D *g_lm[6], *g_lmc[4], *g_wdp; static ID3D11RenderTargetView *g_lm_rtv[6];
static ID3D11ShaderResourceView *g_lm_srv[6], *g_lmc_srv[4], *g_wdp_srv, *g_lm_saved;
static D3D11_VIEWPORT g_lm_vp[16]; static UINT g_lm_nvp; static D3D11_RECT g_lm_sc[16]; static UINT g_lm_nsc;
static UINT g_lmc_w, g_lmc_h; static int g_lm_ok, g_lm_now; static unsigned g_lm_frame = ~0u, g_wdp_frame = ~0u, g_lm_draws;
static void lm_coords(void) {   // the coordinate textures at the render size (made again when it changes)
    if (g_lmc_w == g_rw && g_lmc_h == g_rh) return;
    for (int i = 0; i < 4; i++) {
        if (g_lmc_srv[i]) ID3D11ShaderResourceView_Release(g_lmc_srv[i]);
        if (g_lmc[i]) ID3D11Texture2D_Release(g_lmc[i]);
        g_lmc_srv[i] = NULL; g_lmc[i] = NULL;
    }
    g_lmc_w = g_rw; g_lmc_h = g_rh;
    float *d = malloc((size_t)g_rw * g_rh * 16);
    if (!d) { g_lmc_w = 0; return; }
    for (int i = 0; i < 4; i++) {
        for (UINT y = 0; y < g_rh; y++) for (UINT x = 0; x < g_rw; x++) {
            float v = i == 0 ? (x + 0.5f) / g_rw : i == 1 ? (y + 0.5f) / g_rh : i == 2 ? 1.0f : 0.0f, *o = d + ((size_t)y * g_rw + x) * 4;
            o[0] = o[1] = o[2] = v; o[3] = 1;
        }
        D3D11_TEXTURE2D_DESC td = {g_rw, g_rh, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        D3D11_SUBRESOURCE_DATA sd = {d, g_rw * 16, 0};
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, &sd, &g_lmc[i])) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_lmc[i], NULL, &g_lmc_srv[i]))) g_lmc_w = 0;
    }
    free(d);
}
// MSAA weapons can precede the game's depth resolve. Copy the currently bound
// depth and take its nearest sample, without changing the game's OM state.
static ID3D11Texture2D *ms_copy;
static ID3D11ShaderResourceView *ms_view;
static ID3D11UnorderedAccessView *ms_out;
static ID3D11ComputeShader *ms_cs;
static int depth_resources(D3D11_TEXTURE2D_DESC d) {
    static UINT w,h,n,quality;
    if (w==d.Width && h==d.Height && n==d.SampleDesc.Count && quality==d.SampleDesc.Quality)
        return g_wdp_srv && (n==1 || (ms_cs && ms_view && ms_out));
    w=d.Width; h=d.Height; n=d.SampleDesc.Count; quality=d.SampleDesc.Quality;
    if (ms_out) { ID3D11UnorderedAccessView_Release(ms_out); ms_out=NULL; }
    if (ms_view) { ID3D11ShaderResourceView_Release(ms_view); ms_view=NULL; }
    if (ms_copy) { ID3D11Texture2D_Release(ms_copy); ms_copy=NULL; }
    if (g_wdp_srv) { ID3D11ShaderResourceView_Release(g_wdp_srv); g_wdp_srv=NULL; }
    if (g_wdp) { ID3D11Texture2D_Release(g_wdp); g_wdp=NULL; }
    d.BindFlags=D3D11_BIND_SHADER_RESOURCE; d.CPUAccessFlags=d.MiscFlags=0; d.Usage=D3D11_USAGE_DEFAULT;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv={DXGI_FORMAT_R24_UNORM_X8_TYPELESS,D3D11_SRV_DIMENSION_TEXTURE2D,.Texture2D={0,1}};
    if (n>1) {
        if (!ms_cs) {
            static const char src[]="Texture2DMS<float> Z; RWTexture2D<float> O;"
                "[numthreads(8,8,1)] void cs(uint3 p:SV_DispatchThreadID){uint w,h,n;Z.GetDimensions(w,h,n);"
                "if(p.x>=w||p.y>=h)return;float z=1;for(uint i=0;i<n;i++)z=min(z,Z.Load(p.xy,i));O[p.xy]=z;}";
            HMODULE lib=GetModuleHandleW(L"d3dcompiler_47.dll");
            ID3DBlob *b=NULL;
            typedef HRESULT(WINAPI *Compile)(LPCVOID,SIZE_T,LPCSTR,const void *,void *,LPCSTR,LPCSTR,UINT,UINT,ID3DBlob **,ID3DBlob **);
            Compile compile=lib ? (Compile)(void *)GetProcAddress(lib,"D3DCompile") : NULL;
            if (!compile || FAILED(compile(src,sizeof src-1,"msDepth",NULL,NULL,"cs","cs_5_0",0,0,&b,NULL))) return 0;
            ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(b),ID3D10Blob_GetBufferSize(b),NULL,&ms_cs);
            ID3D10Blob_Release(b);
            if (!ms_cs) return 0;
        }
        sv.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DMS;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&ms_copy)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource *)ms_copy,&sv,&ms_view))) return 0;
        d.SampleDesc.Count=1; d.SampleDesc.Quality=0; d.Format=DXGI_FORMAT_R32_FLOAT;
        d.BindFlags|=D3D11_BIND_UNORDERED_ACCESS;
    }
    return SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&g_wdp)) &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource *)g_wdp,n==1 ? &sv : NULL,&g_wdp_srv)) &&
        (n==1 || SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource *)g_wdp,NULL,&ms_out)));
}
static void lm_keep_depth(ID3D11DeviceContext *c, ID3D11Resource *bound) {
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)bound,&d);
    if (d.Format!=DXGI_FORMAT_R24G8_TYPELESS || d.SampleDesc.Count!=scene_samples ||
        d.Width!=g_rw || d.Height!=g_rh || d.ArraySize!=1 || !depth_resources(d)) return;
    ID3D11DeviceContext_CopyResource(c,(ID3D11Resource *)(scene_samples>1 ? ms_copy : g_wdp),bound);
    if (scene_samples>1) {
        ID3D11ComputeShader *cs=NULL; ID3D11ClassInstance *ci[D3D11_SHADER_MAX_INTERFACES]; UINT count=_countof(ci);
        ID3D11ShaderResourceView *srv=NULL; ID3D11UnorderedAccessView *uav=NULL;
        ID3D11DeviceContext_CSGetShader(c,&cs,ci,&count);
        ID3D11DeviceContext_CSGetShaderResources(c,0,1,&srv);
        ID3D11DeviceContext_CSGetUnorderedAccessViews(c,0,1,&uav);
        ID3D11DeviceContext_CSSetShader(c,ms_cs,NULL,0);
        ID3D11DeviceContext_CSSetShaderResources(c,0,1,&ms_view);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(c,0,1,&ms_out,NULL);
        ID3D11DeviceContext_Dispatch(c,(d.Width+7)/8,(d.Height+7)/8,1);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(c,0,1,&uav,NULL);
        ID3D11DeviceContext_CSSetShaderResources(c,0,1,&srv);
        ID3D11DeviceContext_CSSetShader(c,cs,count ? ci : NULL,count);
        if (cs) ID3D11ComputeShader_Release(cs);
        for (UINT i=0;i<count;i++) ID3D11ClassInstance_Release(ci[i]);
        if (srv) ID3D11ShaderResourceView_Release(srv);
        if (uav) ID3D11UnorderedAccessView_Release(uav);
    }
    g_wdp_frame=g_frame;
}
// Preserve the actual world before the first camera-locked draw. Never
// sample a stale frame, a depth-only target or a different-sized view.
static ID3D11Texture2D *early_color;
static ID3D11ShaderResourceView *early_srv;
static unsigned early_frame = ~0u, early_count, early_attempt = ~0u;
static void quick_scene(ID3D11Resource *out) {
    ID3D11Texture2D *tex[]={early_frame==g_frame ? early_color : NULL,
        g_wdp_frame==g_frame ? g_wdp : NULL, fgb_dlss_in(), fgb_depth_tex(), fgb_mv_texture(),
        g_sr_on ? fgb_sr_out() : NULL, (ID3D11Texture2D *)out,
        g_gl_frame==g_frame ? g_glc[0] : NULL, g_gl_frame==g_frame ? g_glc[1] : NULL,
        g_gl_frame==g_frame ? g_gld[0] : NULL,g_gl_frame==g_frame ? g_gld[1] : NULL};
    static const wchar_t *names[]={L"early",L"wdp",L"din",L"dz",L"mv",L"sr",L"out",L"glr",L"glo",L"gldr",L"gldo"};
    for (unsigned i=0;i<_countof(tex);i++) if (tex[i]) mc_tex((ID3D11Resource *)tex[i],names[i]);
}
void fgb_background(ID3D11ShaderResourceView *, ID3D11ShaderResourceView *);
static void keep_world(ID3D11DeviceContext *c) {
    static unsigned attempted_target, missing_rt, unsupported;
    if (!scene_samples || c!=g_ctx || !g_wm_ok || g_live_state!=1 || g_pk_frame!=g_frame ||
        g_pk_cur<0 || ui_projection()) return;
    if (!g_cam_locked) {
        world_drawn=g_frame;
        unsigned draw=world_votes[g_pk_cur]++;
        // Sample actual bound state, including calls made through cached
        // context methods. Do not vote with scope or partial viewports.
        if(g_motion_mode==MOTION_WORLD && (draw<4 || !(draw%64))){
            D3D11_VIEWPORT vp={0};UINT n=1;
            ID3D11DeviceContext_RSGetViewports(c,&n,&vp);
            if(n==1 && vp.Width==g_rw && vp.Height==g_rh &&
               fabsf(vp.TopLeftX)<1 && fabsf(vp.TopLeftY)<1)
                range_vote(&depth_votes[g_pk_cur],vp.MinDepth,vp.MaxDepth);
        }
        return;
    }
    if (world_drawn!=g_frame || early_frame==g_frame) return;
    // Keep the first depth, then retry color once per new target set.
    if (early_attempt==g_frame && attempted_target==target_serial) return;
    if (g_wdp_frame==g_frame && (g_motion_mode!=MOTION_WORLD || !g_sr_on ||
        g_rw!=g_live_w || g_rh!=g_live_h)) return;
    early_attempt=g_frame; attempted_target=target_serial;
    ID3D11RenderTargetView *rt=NULL;
    ID3D11DepthStencilView *ds=NULL;
    ID3D11Resource *bound=NULL;
    ID3D11DeviceContext_OMGetRenderTargets(c,1,&rt,&ds);
    if (ds) {
        ID3D11DepthStencilView_GetResource(ds,&bound);
        ID3D11DepthStencilView_Release(ds);
        if (bound) {
            if (g_wdp_frame!=g_frame) lm_keep_depth(c,bound);
            ID3D11Resource_Release(bound);
        }
    }
    if (!rt || g_wdp_frame!=g_frame || g_motion_mode!=MOTION_WORLD || !g_sr_on ||
        g_rw!=g_live_w || g_rh!=g_live_h) {
        if (!rt && missing_rt++<2) g_log("World prepass: depth only, waiting for color");
        if (rt) ID3D11RenderTargetView_Release(rt);
        rehook_check(c);
        return;
    }
    D3D11_RENDER_TARGET_VIEW_DESC rv;
    ID3D11RenderTargetView_GetDesc(rt,&rv);
    ID3D11Resource *src = NULL;
    ID3D11RenderTargetView_GetResource(rt,&src);
    ID3D11RenderTargetView_Release(rt);
    if ((rv.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2DMS && (rv.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || rv.Texture2D.MipSlice)) ||
        !(rv.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || rv.Format == DXGI_FORMAT_R11G11B10_FLOAT ||
          rv.Format == DXGI_FORMAT_R32G32B32A32_FLOAT || rv.Format == DXGI_FORMAT_R16G16B16A16_UNORM ||
          rv.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || rv.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
          rv.Format == DXGI_FORMAT_R8G8B8A8_UNORM || rv.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
          rv.Format == DXGI_FORMAT_R10G10B10A2_UNORM)) goto done;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src,&d);
    if (d.Width != g_rw || d.Height != g_rh || d.ArraySize != 1 || d.SampleDesc.Count != scene_samples) goto done;
    d.SampleDesc.Count=1; d.SampleDesc.Quality=0;
    if (early_color) {
        D3D11_TEXTURE2D_DESC old;
        ID3D11Texture2D_GetDesc(early_color,&old);
        if (old.Width != d.Width || old.Height != d.Height || old.Format != rv.Format) {
            ID3D11ShaderResourceView_Release(early_srv);
            ID3D11Texture2D_Release(early_color);
            early_color = NULL; early_srv = NULL;
        }
    }
    if (!early_color) {
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.Usage = D3D11_USAGE_DEFAULT;
        d.MipLevels = 1; d.Format = rv.Format; d.CPUAccessFlags = d.MiscFlags = 0;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&early_color))) goto done;
        if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource *)early_color,NULL,&early_srv))) {
            ID3D11Texture2D_Release(early_color); early_color = NULL; goto done;
        }
        g_log("  pre-weapon scene %ux%u format %u",d.Width,d.Height,d.Format);
    }
    if (scene_samples>1) ID3D11DeviceContext_ResolveSubresource(c,(ID3D11Resource *)early_color,0,src,0,rv.Format);
    else ID3D11DeviceContext_CopySubresourceRegion(c,(ID3D11Resource *)early_color,0,0,0,0,src,0,NULL);
    early_frame = g_frame; early_count++;
done:
    if (early_frame!=g_frame && unsupported++<4) g_log("World skipped scene target format %u view %u",rv.Format,rv.ViewDimension);
    ID3D11Resource_Release(src);
    rehook_check(c);
}
static int wm_apply(ID3D11Resource *depth, float jx, float jy) {
    (void)depth;
    if (!g_wm_draws || !om_depth()) return 0;   // nothing camera-locked this frame (or no depth to test it against)
    g_wm_frames++;
    float k[24] = {0};
    memcpy(k, g_om_reproj, 64);
    k[16] = (float)g_rw; k[17] = (float)g_rh; k[18] = jx; k[19] = jy;
    k[22]=scene_range.lo; k[23]=scene_range.hi;
    k[20] = 0;   // the lens's exact motion off: its edge left to the camera's far motion as before (DLSS_LOG 64)
    k[21] = g_gl_frame == g_frame && g_wdp_frame == g_frame && g_wdp_srv;   // the gun layer's coverage and the world's depth: glass shows the world
    if (g_lm_frame == g_frame) fgb_lens_layer(g_lm_srv[2], g_lm_srv[3], g_lm_srv[4], g_lm_srv[5]);
    ORIG(upd_fn, S_UPD, g_ctx)(g_ctx, (ID3D11Resource *)g_wm_cb, 0, NULL, k, 0, 0);
    ID3D11Buffer *ocb = NULL;
    ID3D11DeviceContext_CSGetConstantBuffers(g_ctx, 0, 1, &ocb);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &g_wm_cb);
    // the game's compute bindings in the slots we use, put back afterwards (as fgbridge.c's camera pass)
    ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
    ID3D11ShaderResourceView *osrv[8] = {0}; ID3D11UnorderedAccessView *ouav[2] = {0};
    ID3D11DeviceContext_CSGetShader(g_ctx, &ocs, oci, &onci);
    ID3D11DeviceContext_CSGetShaderResources(g_ctx, 0, 8, osrv);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(g_ctx, 0, 2, ouav);
    ID3D11DeviceContext_CSSetShader(g_ctx, g_wm_cs, NULL, 0);
    ID3D11ShaderResourceView *msrv[8] = {g_wm_srv, g_om_dep_srv, g_lm_srv[0], g_lm_srv[1], g_lm_srv[2], g_lm_srv[3], g_wdp_srv, k[21] > 0 ? g_glc_srv[0] : NULL};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 8, msrv);
    ID3D11UnorderedAccessView *wuv[2] = {g_wm_mv_uav, k[21] > 0 ? fgb_depth_uav() : NULL};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, wuv, NULL);
    ID3D11DeviceContext_Dispatch(g_ctx, (g_live_w + 7) / 8, (g_live_h + 7) / 8, 1);
    if (k[21] > 0) fgb_background(early_frame==g_frame ? early_srv : NULL,g_wdp_srv);
    if (g_gl_frame == g_frame) { fgb_gun_layer(g_glc_srv[0], g_gld_srv[0], g_glc_srv[1], g_gld_srv[1]); g_gl_handed++; }
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 8, osrv);
    ID3D11DeviceContext_CSSetShader(g_ctx, ocs, onci ? oci : NULL, onci);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, ouav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &ocb);
    if (ocb) ID3D11Buffer_Release(ocb);
    if (ocs) ID3D11ComputeShader_Release(ocs);
    for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
    for (int i = 0; i < 8; i++) if (osrv[i]) ID3D11ShaderResourceView_Release(osrv[i]);
    for (int i = 0; i < 2; i++) if (ouav[i]) ID3D11UnorderedAccessView_Release(ouav[i]);
    return 0;   // no per-object vectors drawn: fgbridge.c fills no holes
}
// ---- Per-object motion vectors (DLSS_LOG 22 / 23). What moves on its own - soldiers and every skinned model, vehicles
// and objects whose object-to-world (cb4 rows 0-2) changed, the first-person weapon and hands (camera-locked) - gets its
// own motion: at its main-view draw the game's own vertex shader runs twice more with stream output (no rasterizing):
// once as the game set it up (this frame, jittered as the GPU got it), once with that object's previous-frame cb2 / cb4
// (projection, object-to-view: they hold the previous camera; cb4 row 13 the previous bone offset) and the previous
// frame's copy of the bone texture (t15). For nearby animated draws in World, a matching previous stream instead
// supplies the old clip positions, including animation inputs that aren't in cb2, cb4 or the bone texture.
// At the motion pass (after the camera's vectors) those triangles are drawn into the motion vectors: current clip
// position as SV_Position, previous one interpolated; kept where the pixel's scene depth is the triangle's (the visible
// surface, camera-locked ones too, drawn last). Objects are paired with last frame's by vertex shader,
// index / vertex buffer and draw arguments, the nearest object-to-world position (20 units at most). New objects keep
// the camera's vectors.
#define OM_MAX_BYTES (128u << 20)
static UINT g_so_bytes = OM_MAX_BYTES;
static unsigned long long g_rejected_bytes;
static unsigned g_total_full, g_instance_full, g_segments_full, g_records_full, g_rotation_draws;
// Pairing records include static and unmatched draws. They can run out
// even when the GPU replay queue has ample room. Keep its ABI unchanged.
#define OM_RECORDS 16384
#include "instance_motion.h"
#include "pose_stream.h"
typedef struct { const void *vs, *ib, *vb; UINT args[5]; float t[3], jx, jy; float cb2[28], cb4[60]; int next, used;
                 unsigned kind, stride, offset, indexOffset; int islot; UINT ioff, istride, ibytes; unsigned id; float mv, pending[3]; unsigned bone; PoseKey pose; } OmObj;   // mv: how far it moved from its pair (0: new)   // id: the same draw frame after frame (carried by pairing)   // jx / jy: the jitter in its cb2; i*: its instance records' copy
// Instanced skinned draws (Arma's grass and bushes: 80-byte instance records with the plant's transform and its bone
// offset into the bone texture, the wind bending it through the bones): their instance records are copied by the GPU at
// the draw into g_om_inst[frame & 1], so last frame's pass reads last frame's records - this frame's offsets point at
// other bones in last frame's bone texture (the pool is filled anew each frame: random vectors on every blade).
#define OM_INST_BYTES (16u << 20)
static ID3D11Buffer *g_om_inst[2];
static UINT g_om_iused[2];
static unsigned g_om_icopies, g_om_ifull;
// Arma's instance records come from a ring it fills with NO_OVERWRITE and wraps with DISCARD 1-2 times a frame. A GPU
// copy per instanced draw cost ~2.5 ms a frame once every draw was hooked (DLSS_LOG 40: hundreds of copies out of a
// CPU-written buffer); now each ring's generation (one DISCARD to the next) is copied once - right before the DISCARD
// (w_map) and at the motion pass - into g_om_inst[frame & 1] at a base it got at its first draw this frame. A draw's
// records sit at base + its offset in the ring.
typedef struct { ID3D11Resource *r; UINT size, base, end; unsigned frame; int dirty; } OmRing;
static OmRing g_om_ring[16];
static int g_om_nring;
static OmRing *om_ring_of(ID3D11Resource *r) {
    for (int i = 0; i < g_om_nring; i++) if (g_om_ring[i].r == r) return &g_om_ring[i];
    if (g_om_nring == 16) return NULL;   // shortcut: 16 instance buffers a session (Arma: 1 ring); more keep the camera's motion
    D3D11_BUFFER_DESC bd;
    ID3D11Buffer_GetDesc((ID3D11Buffer *)r, &bd);
    OmRing *g = &g_om_ring[g_om_nring++];
    memset(g, 0, sizeof *g);
    g->r = r; g->size = bd.ByteWidth; g->frame = ~0u;
    return g;
}
static void om_ring_flush(OmRing *g) {   // this generation's written range into this frame's records
    if (!g->dirty || g->frame != g_frame || !g->end) return;
    D3D11_BOX box = {0, 0, 0, g->end, 1, 1};
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)g_om_inst[g_frame & 1], 0, g->base, 0, 0, g->r, 0, &box);
    g->dirty = 0;
    g_om_icopies++;
}
static void om_ring_discard(ID3D11Resource *r) {   // the game is about to DISCARD a buffer: a ring's generation ends
    for (int i = 0; i < g_om_nring; i++)
        if (g_om_ring[i].r == r) { om_ring_flush(&g_om_ring[i]); g_om_ring[i].frame = ~0u; return; }
}
static OmObj g_om_obj[2][OM_RECORDS];  // [frame & 1]: this frame's objects; the other: last frame's
// chains per hash bucket in draw order (head = earliest, tail = latest); cur: the bucket's first object not paired yet
#define OM_HASH 8192
static int g_om_n[2], g_om_head[2][OM_HASH], g_om_tail[2][OM_HASH], g_om_cur[2][OM_HASH];
static int g_om_ok;
// g_omdbg: dev (the sweep's omdbg=): 1 the motion vectors hold each object's VS checksum bits (depth-tested), 2 the same untested
static int g_jtest;   // dev: what DLSS is told of the jitter (JTEST_KEYS; 0: the default, the applied jitter reversed)
static int g_jsx = 1, g_jsy = 1, g_joff;   // what DLSS is told: the applied jitter's sign per axis, of the frame + g_joff (dev)
void fgb_set_jitter(float jx, float jy);
void fgb_jitter_at(int d, float *jx, float *jy);
static ID3D11Buffer *g_om_so[2];   // stream output: this frame's clip positions, the previous frame's
static UINT g_om_used;             // bytes of each used this frame
// Instanced draws (grass, rocks, bushes) come first in Arma's frame and are big: they filled the space by mid-frame and
// the soldiers, their weapons and the player's own weapon and hands drawn later kept the camera's motion - ghosting
// (DLSS_LOG 48). World can adjust this split after measuring single draws.
static UINT g_om_used_inst;        // bytes of g_om_used taken by instanced draws
static unsigned g_om_full_inst;    // passes left out for space: instanced ones (of g_om_full)
// Keep the original split until instances hit pressure. Borrow up to one quarter
// from unused space only when recent single-draw demand leaves headroom.
static UINT g_single_reserve = OM_MAX_BYTES / 2, g_inst_limit = OM_MAX_BYTES / 2;
static unsigned g_pressure, g_borrowed_frames, g_budget_frames, g_reacquired, g_rechecking;
static void om_budget(void) {
    UINT single = g_om_used - g_om_used_inst;
    if (g_om_used_inst > g_so_bytes / 2) g_borrowed_frames++;
    if (g_om_used) {
        UINT need = single + (8u << 20);
        if (need < g_so_bytes / 4) need = g_so_bytes / 4;
        if (need > g_so_bytes / 2) need = g_so_bytes / 2;
        if (need >= g_single_reserve) g_single_reserve = need;
        else g_single_reserve -= (g_single_reserve - need + 15) / 16;
    }
    if (g_pressure) g_pressure--;
    g_inst_limit = g_pressure ? g_so_bytes - g_single_reserve : g_so_bytes / 2;
}
static int om_space(int instanced, UINT bytes) {
    UINT limit = g_motion_mode == MOTION_WORLD ? g_inst_limit : g_so_bytes / 2;
    return bytes <= g_so_bytes - g_om_used && (!instanced ||
        (g_om_used_inst <= limit && bytes <= limit - g_om_used_inst));
}
// A foliage batch can reach the instance limit early. Let a small,
// matched animated group use up to 1/16 of the existing stream above
// that limit. Keep at least 3/16 of a stream reserved for single draws
// even under pressure. pose_plan still enforces both physical limits.
static int om_pose_space(int eligible,UINT bytes){
    if(!eligible || g_motion_mode!=MOTION_WORLD || !bytes || bytes>g_so_bytes/16 ||
       g_om_used>g_so_bytes || bytes>g_so_bytes-g_om_used)return 0;
    UINT limit=g_inst_limit+g_so_bytes/16;
    return g_om_used_inst<=limit && bytes<=limit-g_om_used_inst;
}
typedef struct { UINT start, n, oldPose, poseHit; int locked, rotation; UINT vertices_per_instance; float jx, jy, pjx, pjy; D3D11_VIEWPORT vp; unsigned long long ck; int job; unsigned id; unsigned long long vsum; int skinned, inst; float pd, bo, pbo; int cands; float pt[3]; unsigned h; int oi, taken; } OmSeg;   // pt / h / oi: last frame's place it took, its bucket, its object (om_taken)   // vsum / skinned / inst: for the capture dump (om_so_dump)   // id: its draw's (own-motion verdicts)   // job: its g_om_job (records compared this frame), -1 none   // ck: its VS checksum (omdbg)   // vp: the game's at the draw
static OmSeg g_om_seg[OM_MAX];
static int g_om_nseg;
static unsigned g_om_draws, g_om_frames, g_om_nomatch, g_om_full, g_om_far;
static ID3D11Buffer *g_om_cb2, *g_om_cb4, *g_om_pcb;   // the previous constants (our copies), the pass's own constants
// The game can rotate animation textures or use separate pools for different
// draws. A pair needs the exact previous draw's pool, even if t15 changed.
typedef struct {
    ID3D11ShaderResourceView *source, *view;
    ID3D11Texture2D *copy;
    unsigned seen, copied;
} BonePool;
static BonePool g_pools[4];
static unsigned g_pool_miss, g_pool_switch, g_pool_peak, g_pool_copies;
static unsigned om_pool(ID3D11ShaderResourceView *srv) {
    if (!srv) return 0;
    BonePool *slot = NULL;
    for (unsigned i=0; i<_countof(g_pools); i++) {
        BonePool *b = g_pools+i;
        if (b->source == srv) { b->seen = g_frame; return i+1; }
        if (!b->source && !slot) slot = b;
    }
    if (!slot) return 0;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd;
    ID3D11ShaderResourceView_GetDesc(srv,&sd);
    if (sd.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) return 0;
    ID3D11Resource *src = NULL;
    ID3D11ShaderResourceView_GetResource(srv,&src);
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src,&td);
    ID3D11Resource_Release(src);
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = td.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev,&td,NULL,&slot->copy))) return 0;
    if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource *)slot->copy,&sd,&slot->view))) {
        ID3D11Texture2D_Release(slot->copy);
        slot->copy = NULL;
        return 0;
    }
    ID3D11ShaderResourceView_AddRef(srv);
    slot->source = srv;
    slot->seen = g_frame;
    slot->copied = ~0u;
    return (unsigned)(slot-g_pools)+1;
}
static void om_save_pools(void) {
    unsigned active = 0;
    for (unsigned i=0; i<_countof(g_pools); i++) {
        BonePool *b = g_pools+i;
        if (!b->source) continue;
        if (b->seen + 1 == g_frame) {
            ID3D11Resource *src = NULL;
            ID3D11ShaderResourceView_GetResource(b->source,&src);
            ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource *)b->copy,src);
            ID3D11Resource_Release(src);
            b->copied = g_frame;
            g_pool_copies++;
            active++;
        } else if (g_frame - b->seen > 2) {
            ID3D11ShaderResourceView_Release(b->source);
            ID3D11ShaderResourceView_Release(b->view);
            ID3D11Texture2D_Release(b->copy);
            *b = (BonePool){0};
        }
    }
    if (active > g_pool_peak) g_pool_peak = active;
}
// Which rigid instanced shaders sway (DLSS_LOG 36). Arma's instance records hold each instance's rotation and its place
// relative to the camera: a still rock's record moves by exactly minus the camera's move and never rotates; the field
// grass and bushes rotate / move beyond it (the wind); a few shaders' instances come in another order each frame (big
// jumps: pairing them by index would give wrong vectors). Each frame a compute pass compares every paired rigid instanced
// draw's records with last frame's and ORs a flag per shader (1 sways, 2 jumps); read back two frames later. Only shaders
// that swayed and did not jump in the last 240 frames get the stream-output passes - not every building.
static UINT g_om_mapped, g_om_map_full, g_om_repaired, g_om_occupants;
static OmJob g_om_job[OM_MAX];
static int g_om_njob;
// A swaying chunk far away moves a few hundredths of a pixel: no use to DLSS, and Arma's grass reaches far (DLAA: 485
// draws, 5.6 M vertices a frame). The compute pass also gives each job its largest sway on screen (rotation change x 1 m
// + place change beyond the camera's, over the distance, in render pixels); a draw whose last verdict (under 120 frames
// old) is under OM_SUBPX keeps the camera's motion - its job still runs, so the verdict follows the wind.
static float g_om_subpx_th = 0.03f;   // the threshold (the sweep's omsubpx= for a line)
#define OM_SUBPX g_om_subpx_th
static unsigned g_om_taken;   // draws left out for a place another of their kind has (om_taken)
static unsigned g_om_jid[OM_MAX], g_om_nextid;   // this frame's jobs' draw ids
static unsigned g_reject_id[65536], g_reject_frame[65536];
static unsigned g_om_pxid[65536], g_om_pxf[65536];   // by draw id: the id, the frame of its verdict
static float g_om_px[65536];
static unsigned g_om_subpx;   // draws left out as under OM_SUBPX
// Own motion of every drawn object (DLSS_LOG 39): after the pass, a compute step compares each segment's previous clip
// positions with where the camera alone would have put its current ones (the camera pass's reprojection, rebuilt here
// from the vp handed over: last frame's x inverse(this frame's)) and gives its largest difference in render pixels.
// A draw measured under OM_SUBPX keeps the camera's motion for OM_OWN_FRAMES frames, then is drawn and measured again
// (a soldier who starts walking is picked up within ~0.1 s).
#define OM_OWN_FRAMES 15
static int g_om_own_ok;
static unsigned g_om_ownskip;   // draws skipped as still
static float g_om_reproj[16];   // row-major: prev clip = reproj x (ndc, z, 1)
static double g_om_vp_prev[16];
static unsigned g_om_vp_frame = ~0u;
static ID3D11ComputeShader *g_om_own_cs;
static ID3D11Buffer *g_om_own_sb, *g_om_own_buf, *g_om_own_cb, *g_om_own_st[8];
static ID3D11ShaderResourceView *g_om_own_ssrv, *g_om_so_srv[2];
static ID3D11UnorderedAccessView *g_om_own_uav;
static unsigned g_om_own_frame[8], g_om_own_n[8], g_om_own_id[8][OM_MAX];
static unsigned g_om_sway[8192], g_om_jump[8192];
static float g_om_rmax[8192], g_om_mmax[8192];
static unsigned g_om_badjobs, g_om_jobs, g_om_swayjobs, g_om_jumpjobs;   // jobs made; of them seen swaying / jumping (GPU counts)
static float g_om_dcam_max;   // the largest camera move given to a job (the sweep line)   // draws left out because their records did not pair (another order: compared on the GPU)
static ID3D11ShaderResourceView *g_om_fsrv;   // the flags for the final pass (per job: 1 = left out)   // the largest rotation / place change seen per shader (the sweep log)   // frame until which the shader counts as swaying / jumping
static ID3D11ComputeShader *g_om_cs;
#define OM_FLST 8

static ID3D11Buffer *g_om_jb, *g_om_flag, *g_om_flst[OM_FLST];
static ID3D11ShaderResourceView *g_om_jsrv, *g_om_isrv[2];
static ID3D11UnorderedAccessView *g_om_fuav;
static unsigned g_om_flst_frame[OM_FLST], g_om_reads, g_om_read_waits;
static unsigned g_om_records[OM_FLST][OM_MAX], g_partial_jobs;
static unsigned g_om_flst_jid[OM_FLST][OM_MAX], g_om_flst_njob[OM_FLST];   // per readback buffer: its frame's job draw ids   // readbacks done, of them waited for (over 30 frames old)
static int g_om_cls_ok;
static ID3D11VertexShader *g_om_vs;
static ID3D11PixelShader *g_om_ps;
static ID3D11InputLayout *g_om_il;
static ID3D11RasterizerState *g_om_rs;
static ID3D11DepthStencilState *g_om_dss;
static ID3D11BlendState *g_om_bs;
static ID3D11RenderTargetView *g_om_rtv;
static ID3D11Texture2D *g_om_dep;  // this frame's scene depth, copied (the game's has no shader view)
static ID3D11ShaderResourceView *g_om_dep_srv;
// the constant buffers' bytes as the GPU got them (the projection with its jitter): main-view 112 / 240-byte writes
static struct { const void *b; UINT size; float f[60], jx, jy; } g_om_cbs[32];   // f: the game's bytes (no jitter); jx / jy: the jitter jit_patch put in on the GPU
static unsigned g_om_ncbs;
static float g_om_njx, g_om_njy;   // the jitter of the note being taken
static void om_cb_note(const void *b, const void *data, UINT size) {
    unsigned i = 0;
    while (i < g_om_ncbs && g_om_cbs[i].b != b) i++;
    if (i == g_om_ncbs) { if (g_om_ncbs == 32) i = (unsigned)(UINT_PTR)b >> 4 & 31; else g_om_ncbs++; }   // shortcut: 32 buffers
    g_om_cbs[i].b = b; g_om_cbs[i].size = size;
    memcpy(g_om_cbs[i].f, data, size);
    g_om_cbs[i].jx = g_om_njx; g_om_cbs[i].jy = g_om_njy;
}
static int om_cb_find(const void *b, UINT size) {
    for (unsigned i = 0; b && i < g_om_ncbs; i++) if (g_om_cbs[i].b == b) return g_om_cbs[i].size == size ? (int)i : -1;
    return -1;
}
// the game's vertex shaders' bytecode (w_cvs) and their stream-output versions (made at first need)
// canon: the first slot with the same bytecode (Arma makes several copies of the field grass's shader, DLSS_LOG 37: the
// sway flags are kept per canon, so what one copy's draws show counts for all)
static struct { const void *volatile vs; void *bc; SIZE_T len; int skinned, failed, canon; unsigned long long sum; ID3D11GeometryShader *gs; } g_omvs[8192];
static void om_vs_add(const void *vs, const void *bc, SIZE_T len) {   // loader threads too
    for (unsigned h = ((unsigned)(UINT_PTR)vs >> 4) & 8191, k = 0; k < 8192; h = (h + 1) & 8191, k++) {
        if (g_omvs[h].vs == vs || !InterlockedCompareExchangePointer((void *volatile *)&g_omvs[h].vs, (void *)vs, NULL)) {
            void *c = malloc(len);   // shortcut: kept for the session (Arma made ~100; a freed shader's copy stays)
            if (c) memcpy(c, bc, len);
            g_omvs[h].len = len; g_omvs[h].skinned = 0; g_omvs[h].failed = !c;
            for (SIZE_T i = 0; c && i + 12 <= len; i++) if (!memcmp((const char *)bc + i, "BLENDINDICES", 12)) { g_omvs[h].skinned = 1; break; }
            g_omvs[h].gs = NULL;
            g_omvs[h].sum = mc_sum(bc, len);
            g_omvs[h].canon = (int)h;
            for (int i = 0; i < 8192; i++)   // shortcut: a scan per shader made (~100 a session); a race only splits a canon
                if (i != (int)h && g_omvs[i].bc && g_omvs[i].sum == g_omvs[h].sum && g_omvs[i].len == len) { g_omvs[h].canon = g_omvs[i].canon; break; }
            g_omvs[h].bc = c;
            return;
        }
    }
}
static int om_vs_find(const void *vs) {
    for (unsigned h = ((unsigned)(UINT_PTR)vs >> 4) & 8191, k = 0; vs && k < 8192 && g_omvs[h].vs; h = (h + 1) & 8191, k++)
        if (g_omvs[h].vs == vs) return (int)h;
    return -1;
}
static ID3D11GeometryShader *om_gs(int i) {
    if (!g_omvs[i].gs && !g_omvs[i].failed) {
        D3D11_SO_DECLARATION_ENTRY e = {0, "SV_Position", 0, 0, 4, 0};
        UINT stride = 16;
        if (FAILED(ID3D11Device_CreateGeometryShaderWithStreamOutput(g_dev, g_omvs[i].bc, g_omvs[i].len, &e, 1, &stride, 1,
                                                                      D3D11_SO_NO_RASTERIZED_STREAM, NULL, &g_omvs[i].gs))) {
            g_omvs[i].failed = 1;
            g_log("per-object motion: stream output not made for a vertex shader (its objects keep the camera's motion)");
        }
    }
    return g_omvs[i].gs;
}
static unsigned om_hash(const void *vs, const void *ib, const void *vb, const UINT *a) {
    UINT_PTR h = (UINT_PTR)vs * 31 + (UINT_PTR)ib * 17 + (UINT_PTR)vb * 7;
    for (int i = 0; i < 5; i++) h = h * 131 + a[i];
    return (unsigned)(h ^ h >> 13 ^ h >> 29) & (OM_HASH - 1);
}
// why skinned draws (plants, soldiers) got their own motion or not, per vertex shader: logged with the totals
static const char *const OMR_WHY[9] = {"drawn", "no pair", "still", "far", "no records", "GS / topology", "bones", "full", "no constants"};
static struct { const void *vs; unsigned n[9]; } g_omr[48];
static void om_reason(const void *vs, int skinned, int why) {
    if (!skinned) return;
    for (int i = 0; i < 48; i++)
        if (g_omr[i].vs == vs || !g_omr[i].vs) { g_omr[i].vs = vs; g_omr[i].n[why]++; return; }   // shortcut: 48 shaders, the rest not counted
}
// the game's draw again (kind as mc_draw's), through the original function
static void om_redraw(ID3D11DeviceContext *c, unsigned kind, const UINT *a) {
    switch (kind) {
    case 0: ORIG(dip_fn, S_DIP, c)(c, a[0], a[2], (INT)a[3]); break;
    case 1: ORIG(d_fn, S_D, c)(c, a[0], a[2]); break;
    case 2: ORIG(dii_fn, S_DII, c)(c, a[0], a[1], a[2], (INT)a[3], a[4]); break;
    default: ORIG(di_fn, S_DI, c)(c, a[0], a[1], a[2], a[4]); break;
    }
}
// at every draw of the game's context, before it. The shader and constant buffers are the tracked ones (w_vsset /
// w_vscb): asking d3d11 at each of ~1,500 draws a frame cost Rome 2 0.5 ms (its AGENT_LOG); only an object that gets its
// own motion asks for more.
// dev (omdbg=3, the one-run probe): every main-view draw as the game has it bound (its jittered projection, no pairing)
// streamed out into g_pr_so; the pass then writes each pixel's vertex shader checksum bits (which draw painted it), and
// during a motion capture every frame's positions go to mvcap\probe_<k>_f<i>.bin (tools/probe.py: which draws move on
// their own, by how much, and which of their inputs changed)
#define PR_SO_BYTES (256u << 20)
static ID3D11Buffer *g_pr_so, *g_pr_st;
typedef struct { unsigned long long ck, vb0, vb1; unsigned kind, args[5], locked, start, n; float vp[4]; } PrSeg;
static PrSeg g_pr_seg[OM_MAX];
static void om_dbg_all(ID3D11DeviceContext *c, unsigned kind, const UINT *a, int vi) {
    D3D11_PRIMITIVE_TOPOLOGY topo;
    ID3D11DeviceContext_IAGetPrimitiveTopology(c, &topo);
    ID3D11GeometryShader *ggs = NULL;
    ID3D11DeviceContext_GSGetShader(c, &ggs, NULL, NULL);
    if (ggs) { ID3D11GeometryShader_Release(ggs); return; }
    if (topo != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && topo != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) return;
    UINT verts = (topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST ? a[0] : a[0] >= 3 ? (a[0] - 2) * 3 : 0) * a[1];
    ID3D11GeometryShader *gs = om_gs(vi);
    if (!g_pr_so) {
        D3D11_BUFFER_DESC bd = {PR_SO_BYTES, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
        if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_pr_so))) { g_pr_so = NULL; g_omdbg = 0; g_log("probe: stream-output buffer not made"); return; }
    }
    // shortcut: 16 M vertices a frame, a draw over 1 M left out (none seen in Arma's main view)
    if (!verts || verts > (1u << 20) || !gs || g_om_used + verts * 16 > PR_SO_BYTES || g_om_nseg == OM_MAX) return;
    UINT so_off = g_om_used;
    ID3D11DeviceContext_GSSetShader(c, gs, NULL, 0);
    ID3D11DeviceContext_SOSetTargets(c, 1, &g_pr_so, &so_off);
    om_redraw(c, kind, a);
    ID3D11Buffer *none = NULL;
    ID3D11DeviceContext_SOSetTargets(c, 1, &none, &so_off);
    ID3D11DeviceContext_GSSetShader(c, NULL, NULL, 0);
    hook_context();
    OmSeg *sg = &g_om_seg[g_om_nseg++];
    memset(sg, 0, sizeof *sg);
    sg->job = -1;
    sg->start = so_off / 16; sg->n = verts; sg->locked = g_cam_locked;
    UINT nv = 1;
    D3D11_VIEWPORT gv = {0, 0, (FLOAT)g_rw, (FLOAT)g_rh, 0, 1};
    ID3D11DeviceContext_RSGetViewports(c, &nv, &gv);
    sg->vp = gv;
    sg->ck = mc_sum(g_omvs[vi].bc, g_omvs[vi].len);
    PrSeg *ps = &g_pr_seg[g_om_nseg - 1];
    ID3D11Buffer *vbs[2] = {0}; UINT vst[2], vof[2];
    ID3D11DeviceContext_IAGetVertexBuffers(c, 0, 2, vbs, vst, vof);
    ps->ck = sg->ck; ps->vb0 = (UINT_PTR)vbs[0]; ps->vb1 = (UINT_PTR)vbs[1]; ps->kind = kind; memcpy(ps->args, a, 20);
    ps->locked = (unsigned)sg->locked; ps->start = sg->start; ps->n = verts;
    ps->vp[0] = gv.TopLeftX; ps->vp[1] = gv.TopLeftY; ps->vp[2] = gv.Width; ps->vp[3] = gv.Height;
    for (int i = 0; i < 2; i++) if (vbs[i]) ID3D11Buffer_Release(vbs[i]);
    g_om_used += verts * 16;
}
// the probe's frame: its draws' clip positions (u32 'PRB1', frame, render w, h, segments, bytes; the PrSeg table; the
// positions as float4)
static void pr_dump(int k, int fi) {
    if (!g_pr_so || !g_om_nseg || !g_om_used) return;
    if (!g_pr_st) {
        D3D11_BUFFER_DESC bd = {PR_SO_BYTES, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
        if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_pr_st))) { g_pr_st = NULL; g_log("probe: readback buffer not made"); return; }
    }
    D3D11_BOX box = {0, 0, 0, g_om_used, 1, 1};
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)g_pr_st, 0, 0, 0, 0, (ID3D11Resource *)g_pr_so, 0, &box);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_pr_st, 0, D3D11_MAP_READ, 0, &m))) return;
    wchar_t p[MAX_PATH];
    _snwprintf(p, MAX_PATH, L"%ls\\mvcap\\probe_%d_f%d.bin", g_dir, k, fi);
    FILE *f = _wfopen(p, L"wb");
    if (f) {
        unsigned h[6] = {0x31425250u, g_frame, g_rw, g_rh, (unsigned)g_om_nseg, g_om_used};
        fwrite(h, sizeof h, 1, f);
        fwrite(g_pr_seg, sizeof(PrSeg), (size_t)g_om_nseg, f);
        fwrite(m.pData, 1, g_om_used, f);
        fclose(f);
    }
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_pr_st, 0);
    g_log("probe: frame %u, %d draws, %.1f M vertices -> probe_%d_f%d.bin", g_frame, g_om_nseg, g_om_used / 16e6, k, fi);
}
// dev (the sweep's omcost=, a sum): 1 no stream-output passes, 2 no swaying instanced plants, 4 no skinned models, 8 no
// instance record copies - what each part of the pass costs (fps and the times in the sweep log)
static int g_omcost;
static float g_om_far_px = 6;   // a model under this many pixels for 2 units keeps the camera's motion (the sweep's omfar= for a line)
static double g_om_cpu;  // ms in om_draw on the game's thread while a sweep times it (g_om_timing)
static int g_om_timing;
// while timing: [0] ms in draws that got no passes, [1] the bookkeeping before the passes of those that did, [2] the
// passes (state, uploads, the two stream-out draws, putting the game's state back), [3] the draws that got passes
static double g_om_tsec[4];
// while timing: om_draw_ calls, and ms in its parts on every draw (unseen check, instanced record lookup, pairing)
static unsigned g_om_calls;
static double g_om_tpart[3];
static double om_now(void) { LARGE_INTEGER q; QueryPerformanceCounter(&q); static double ms; if (!ms) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); ms = 1000.0 / f.QuadPart; } return q.QuadPart * ms; }
#define OM_T0 double om_t0_ = g_om_timing ? om_now() : 0
#define OM_T1(k) do { if (g_om_timing) g_om_tpart[k] += om_now() - om_t0_; } while (0)
static LARGE_INTEGER g_om_tmid;   // set where the passes start
static double g_om_sov;   // stream-output vertices made (both passes), summed per frame
static void om_draw_(ID3D11DeviceContext *c, unsigned kind, UINT count, UINT inst, UINT start, INT base, UINT sinst);
static void om_draw(ID3D11DeviceContext *c, unsigned kind, UINT count, UINT inst, UINT start, INT base, UINT sinst) {
    if (!g_om_ok || g_motion_mode == MOTION_FAST || c != g_ctx || g_live_state != 1 || !g_lv_main || g_om_vi < 0 || ui_projection()) return;
    // World keeps wm_apply's camera-locked mask and lens reprojection. Skip
    // first-person draws before pairing or allocating stream-output space.
    if (g_motion_mode == MOTION_WORLD && g_cam_locked) return;
    if (!g_om_timing) { om_draw_(c, kind, count, inst, start, base, sinst); return; }
    LARGE_INTEGER q0, q1;
    static double ms;   // per tick (the frequency is fixed at boot)
    if (!ms) { LARGE_INTEGER qf; QueryPerformanceFrequency(&qf); ms = 1000.0 / qf.QuadPart; }
    QueryPerformanceCounter(&q0);
    g_om_tmid.QuadPart = 0;
    om_draw_(c, kind, count, inst, start, base, sinst);
    QueryPerformanceCounter(&q1);
    g_om_cpu += (q1.QuadPart - q0.QuadPart) * ms;
    if (g_om_tmid.QuadPart) { g_om_tsec[1] += (g_om_tmid.QuadPart - q0.QuadPart) * ms; g_om_tsec[2] += (q1.QuadPart - g_om_tmid.QuadPart) * ms; g_om_tsec[3]++; }
    else g_om_tsec[0] += (q1.QuadPart - q0.QuadPart) * ms;
}
// Last frame's object for o (prev: last frame's slot, h: o's bucket): the nearest of the same kind; on a tie the earliest
// drawn - Arma's grass chunks share shader, mesh and counts and all sit at the camera (their places are in the records):
// the n-th pairs with last frame's n-th (the newest won before: chunks paired crosswise, records compared garbage).
// Usually the first unpaired one of its kind in the bucket (draw order holds) at (almost) the same place: taken at once;
// else the whole chain for the nearest - scanning it for every draw was quadratic in the draws sharing a model (600
// soldiers: 0.45 ms a frame, DLSS_LOG 43). "Almost the same place" is 20 cm: with 1 m, a soldier standing in a row of
// the same model took his neighbour's last place when the draw order changed (the player walking) - frame generation
// moved helmets and belts between soldiers (DLSS_LOG 51).
static int om_same_mesh(const OmObj *a,const OmObj *b){
    return a->vs==b->vs && a->vb==b->vb && a->ib==b->ib && a->kind==b->kind &&
           a->offset==b->offset && a->stride==b->stride && a->indexOffset==b->indexOffset &&
           !memcmp(a->args,b->args,sizeof a->args);
}
// Require a rigid basis, stable pivot and actual rotation. A changed scale,
// reflection or unrelated translation must keep the normal outlier guard.
static int om_rotation(const OmObj *a,const OmObj *b){
    float delta=0,det[2];
    for(int k=0;k<2;k++){
        const float *m=k?a->cb4:b->cb4;
        for(int i=0;i<3;i++)for(int j=i;j<3;j++){
            float dot=0;
            for(int t=0;t<3;t++)dot+=m[4*i+t]*m[4*j+t];
            if(!(fabsf(dot-(i==j))<.015f))return 0;
        }
        det[k]=m[0]*(m[5]*m[10]-m[6]*m[9])-m[1]*(m[4]*m[10]-m[6]*m[8])+m[2]*(m[4]*m[9]-m[5]*m[8]);
    }
    for(int i=0;i<12;i++)if(i%4!=3){
        float d=a->cb4[i]-b->cb4[i];delta+=d*d;
    }
    return det[0]*det[1]>.95f && delta>1e-6f;
}
#define OM_PAIR_NEAR 0.04f   // squared: 20 cm
static OmObj *om_pair(const OmObj *o, int prev, unsigned h) {
    OmObj *p = NULL;
    float best = 400;   // 20 units, squared
    int *cur = &g_om_cur[prev][h];
    while (*cur >= 0 && g_om_obj[prev][*cur].used) *cur = g_om_obj[prev][*cur].next;
    // The first match within 20 cm is ambiguous around touching animated
    // subjects. Resolve the near cases by geometry and distance, including
    // re-ordered draws. A newly allocated stream can still use normal replay.
    if(o->pose.mesh && o->islot<0){
        float distance=OM_PAIR_NEAR;
        for(int i=*cur;i>=0;i=g_om_obj[prev][i].next){
            OmObj *q=&g_om_obj[prev][i];
            if(q->used || q->islot>=0 || !om_same_mesh(q,o) || !pose_same(&o->pose,&q->pose))continue;
            float x=q->t[0]-o->t[0],y=q->t[1]-o->t[1],z=q->t[2]-o->t[2];
            float d=x*x+y*y+z*z;
            if(d<distance){p=q;distance=d;if(d<1.e-8f)break;}
        }
        if(p)return p;
    }
    for (int i = *cur, k = 0; i >= 0 && k < 8; i = g_om_obj[prev][i].next, k++) {   // the first unpaired of its kind, a few steps on
        OmObj *q = &g_om_obj[prev][i];
        if (q->used || !om_same_mesh(q,o)) continue;
        float dx = q->t[0] - o->t[0], dy = q->t[1] - o->t[1], dz = q->t[2] - o->t[2];
        if (dx * dx + dy * dy + dz * dz < OM_PAIR_NEAR) return q;
        break;
    }
    for (int i = *cur; i >= 0; i = g_om_obj[prev][i].next) {   // the nearest; the chain's earliest wins a tie
        OmObj *q = &g_om_obj[prev][i];
        if (q->used || !om_same_mesh(q,o)) continue;
        float dx = q->t[0] - o->t[0], dy = q->t[1] - o->t[1], dz = q->t[2] - o->t[2], d = dx * dx + dy * dy + dz * dz;
        // over 20 cm only from what was moving: at most twice its last move and 20 cm - a crate still last frame took
        // one 2.1-2.4 m away (its own left out of the frame, the other one too: om_taken saw no owner), DLSS_LOG 54
        float lim = 2 * q->mv + 0.2f;
        if (d < best && d < lim * lim) { best = d; p = q; }
    }
    return p;
}
// A fast vehicle first seen in motion can move farther than the still-object
// limit every frame. Record one tentative displacement without using it.
// Require a unique candidate and two consistent displacements before reuse.
static OmObj *om_reacquire(OmObj *o, int prev, unsigned h) {
    OmObj *q = NULL;
    for (int i = g_om_head[prev][h]; i >= 0; i = g_om_obj[prev][i].next) {
        OmObj *v = &g_om_obj[prev][i];
        if (!om_same_mesh(v,o)) continue;
        if (q || v->used || v->islot >= 0) return NULL;
        q = v;
    }
    if (!q) return NULL;
    float d2=0, last2=0, err=0;
    for (int k=0;k<3;k++) {
        float d=o->t[k]-q->t[k], e=d-q->pending[k];
        d2+=d*d; last2+=q->pending[k]*q->pending[k]; err+=e*e;
    }
    if (!(d2 >= OM_PAIR_NEAR && d2 <= 64)) return NULL;
    if (last2 >= OM_PAIR_NEAR && err <= .16f*last2) return q;
    for (int k=0;k<3;k++) o->pending[k]=o->t[k]-q->t[k];
    return NULL;
}
// A draw that writes neither colour nor depth is never what is seen: Arma's stencil shadow volumes (the first-person
// weapon's, VS 0c02ecb0: the mesh pushed away from the light by cb1[6].x) lie on the surface where they start, passed the
// pass's depth test there and, swinging with the light as the player turned, put 100-530 px on the suppressor (DLSS_LOG 55)
// The scope's lens (DLSS_LOG 49, 56): Arma (RHS's 3D and PiP optics) draws it with the weapon - camera-locked - and its pixel
// shader reads the scene rendered this frame: the lens is a window onto the world behind it (the picture in it moves
// with the world's: 0.8-1.0 of the corner's shift in 24 captures), not part of the gun. It got the gun's zero motion: 5-32 %
// of the screen's blocks wrong in the scope. Such a draw - camera-locked, main view, reading a render-size colour target
// rendered into this frame - goes into the camera-locked mask as a lens (the camera's motion of far scenery there, as
// through a scope one looks far) and out of the per-object pass.
static unsigned g_lens_draws;
static int g_lens_slot;   // the lens draw's pixel-shader slot holding the scene (lens_hit)
static int lens_hit(ID3D11DeviceContext *c) {
    if (!g_cam_locked || !g_lv_main || g_frt_frame != g_frame) return 0;
    ID3D11ShaderResourceView *sv[8] = {0};
    ID3D11DeviceContext_PSGetShaderResources(c, 0, 8, sv);
    int hit = 0;
    for (int i = 0; i < 8; i++) {
        if (!sv[i]) continue;
        ID3D11Resource *r = NULL;
        ID3D11ShaderResourceView_GetResource(sv[i], &r);
        for (unsigned k = 0; r && !hit && k < g_frt_n; k++)
            if (g_frt[k] == r) {
                D3D11_RESOURCE_DIMENSION dim;
                ID3D11Resource_GetType(r, &dim);
                if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
                    D3D11_TEXTURE2D_DESC td;
                    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r, &td);
                    // the scene's colour at render size - not the shadow mask (R8), ambient occlusion or half-size copies
                    int colour = td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || td.Format == DXGI_FORMAT_R11G11B10_FLOAT ||
                                 td.Format == DXGI_FORMAT_R32G32B32A32_FLOAT || td.Format == DXGI_FORMAT_R10G10B10A2_UNORM ||
                                 td.Format == DXGI_FORMAT_R8G8B8A8_UNORM || td.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                                 td.Format == DXGI_FORMAT_B8G8R8A8_UNORM;
                    hit = colour && td.Width == g_rw && td.Height == g_rh;
                    if (hit) g_lens_slot = i;
                }
            }
        if (r) ID3D11Resource_Release(r);
        ID3D11ShaderResourceView_Release(sv[i]);
    }
    return hit;
}
static unsigned g_om_unseen;
static int om_unseen(ID3D11DeviceContext *c) {
    static ID3D11DepthStencilState *lds; static ID3D11BlendState *lbs; static int ldw, lcw;   // the last states' verdicts
    // shortcut: a state freed and another made at its address keeps the old verdict; D3D11 shares state objects, Arma keeps its
    ID3D11DepthStencilState *ds = NULL; UINT ref; ID3D11BlendState *bs = NULL; FLOAT bf[4]; UINT bm;
    ID3D11DeviceContext_OMGetDepthStencilState(c, &ds, &ref);
    ID3D11DeviceContext_OMGetBlendState(c, &bs, bf, &bm);
    if (ds != lds || !lds) {
        D3D11_DEPTH_STENCIL_DESC d = {.DepthEnable = TRUE, .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL};   // NULL: the default, depth written
        if (ds) ID3D11DepthStencilState_GetDesc(ds, &d);
        lds = ds; ldw = d.DepthEnable && d.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO;
    }
    if (bs != lbs || !lbs) {
        D3D11_BLEND_DESC d = {0};
        d.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (bs) ID3D11BlendState_GetDesc(bs, &d);
        lbs = bs; lcw = d.RenderTarget[0].RenderTargetWriteMask != 0;
    }
    if (ds) ID3D11DepthStencilState_Release(ds);
    if (bs) ID3D11BlendState_Release(bs);
    if (ldw) return 0;
    if (!lcw) return 1;
    ID3D11RenderTargetView *rt = NULL;
    ID3D11DeviceContext_OMGetRenderTargets(c, 1, &rt, NULL);
    if (rt) ID3D11RenderTargetView_Release(rt);
    return !rt;
}
static void om_draw_(ID3D11DeviceContext *c, unsigned kind, UINT count, UINT inst, UINT start, INT base, UINT sinst) {
    if (g_omdbg == 3) { UINT da[5] = {count, kind >= 2 ? inst : 1, start, (UINT)base, sinst}; om_dbg_all(c, kind, da, g_om_vi); return; }
    g_om_calls += g_om_timing;
    int unseen;
    { OM_T0; unseen = om_unseen(c); OM_T1(0); }
    if (unseen) { g_om_unseen++; return; }
    if (g_cam_locked && lens_hit(c)) return;   // the lens: the world's motion (wm_apply), not the gun's
    int i2 = om_cb_find(g_om_b2, 112), i4 = om_cb_find(g_om_b4, 240), vi = g_om_vi;
    int me = g_frame & 1;
    if (i2 < 0 || i4 < 0 || g_om_n[me] == OM_RECORDS) { if(g_om_n[me]==OM_RECORDS)g_records_full++; om_reason(g_omvs[vi].vs, g_omvs[vi].skinned, 8); return; }
    const float *f2 = g_om_cbs[i2].f, *f4 = g_om_cbs[i4].f;
    UINT a[5] = {count, kind >= 2 ? inst : 1, start, (UINT)base, sinst};
    // this frame's record
    OmObj *o = &g_om_obj[me][g_om_n[me]];
    o->vs = g_omvs[vi].vs; o->ib = o->vb = NULL;
    o->kind=kind;o->stride=o->offset=o->indexOffset=0;
    // Match ordinary rigid draws by geometry as well as argument counts.
    // Borrow pointer values only as keys. Animated streams may be renamed.
    if(kind<2 && !g_omvs[vi].skinned && g_motion_mode==MOTION_WORLD){
        ID3D11Buffer *mesh=NULL,*indices=NULL;
        ID3D11DeviceContext_IAGetVertexBuffers(c,0,1,&mesh,&o->stride,&o->offset);
        if(mesh){o->vb=mesh;ID3D11Buffer_Release(mesh);}
        if(kind==0){
            DXGI_FORMAT fmt;
            ID3D11DeviceContext_IAGetIndexBuffer(c,&indices,&fmt,&o->indexOffset);
            if(indices){o->ib=indices;o->kind|=(UINT)fmt<<8;ID3D11Buffer_Release(indices);}
        }
    }
    memcpy(o->args, a, sizeof a);
    o->t[0] = f4[3]; o->t[1] = f4[7]; o->t[2] = f4[11];
    o->jx = g_om_cbs[i2].jx; o->jy = g_om_cbs[i2].jy;
    memcpy(o->cb2, f2, 112);
    memcpy(o->cb4, f4, 240);
    o->used = 0;
    o->pose.saved=0;o->pose.mesh=NULL;
    o->id = 0;
    o->mv = 0;
    memset(o->pending, 0, sizeof o->pending);
    o->islot = -1; o->ibytes = 0;
    OM_T0;
    if (kind >= 2 && inst && !(g_omcost & 8)) {   // an instanced draw: its instance records, copied (the field grass is rigid: its wind tilt is in them)
        ID3D11InputLayout *il = NULL;
        ID3D11DeviceContext_IAGetInputLayout(c, &il);
        // the layout's per-instance slot, cached by layout (the list of Arma's layouts was scanned for every instanced draw)
        unsigned ih = (unsigned)((UINT_PTR)il >> 4) & 1023;
        if (il && g_om_ilc[ih].il == il) o->islot = g_om_ilc[ih].slot;
        else if (il) {
            const McIl *l = NULL;
            for (LONG i = g_nmcil < 2048 ? g_nmcil : 2048; i-- > 0 && !l;) if (g_mcil[i].il == il) l = &g_mcil[i];
            for (UINT k = 0; l && k < l->n && o->islot < 0; k++)
                if (l->e[k].InputSlotClass == D3D11_INPUT_PER_INSTANCE_DATA) o->islot = (int)l->e[k].InputSlot;
            if (l) { g_om_ilc[ih].il = il; g_om_ilc[ih].slot = o->islot; }
        }
        if (il) ID3D11InputLayout_Release(il);
        if (o->islot >= 0) {
            ID3D11Buffer *ivb = NULL, *mvb = NULL;
            UINT st = 0, of = 0;
            ID3D11DeviceContext_IAGetVertexBuffers(c, o->islot ? 0 : 1, 1, &mvb, &st, &of);   // the mesh: what pairs it with last frame's
            o->vb = mvb;
            if (mvb) ID3D11Buffer_Release(mvb);
            ID3D11DeviceContext_IAGetVertexBuffers(c, (UINT)o->islot, 1, &ivb, &st, &of);
            UINT bytes = st * inst, from = of + sinst * st;
            OmRing *g = ivb && st ? om_ring_of((ID3D11Resource *)ivb) : NULL;
            if (g && g->frame != g_frame) {   // this generation's first draw this frame: its place in this frame's copy
                UINT need = (g->size + 15) & ~15u;
                if (g_om_iused[me] + need <= OM_INST_BYTES) { g->base = g_om_iused[me]; g_om_iused[me] += need; g->frame = g_frame; g->end = 0; }
                else { g_om_ifull++; g = NULL; }
            }
            if (g && from + bytes <= g->size) {
                o->ioff = g->base + from; o->istride = st; o->ibytes = bytes;
                if (from + bytes > g->end) g->end = from + bytes;
                g->dirty = 1;
            }
            if (ivb) ID3D11Buffer_Release(ivb);
        }
    }
    OM_T1(1);
    // Arma's grass comes from a ring of instance records: its start instance moves every frame (11854, 23399, 2550 in
    // three frames), so instanced draws pair by mesh and the other arguments
    // shortcut: two draws of one mesh with the same counts in a frame may pair crosswise; pair by order if that shows up
    if (o->islot >= 0) o->args[4] = 0;
    unsigned h = om_hash(o->vs, o->ib, o->vb, o->args);
    o->next = -1;   // appended: the chain keeps the draw order
    if (g_om_tail[me][h] >= 0) g_om_obj[me][g_om_tail[me][h]].next = g_om_n[me]; else g_om_head[me][h] = g_om_n[me];
    g_om_tail[me][h] = g_om_n[me]++;
    int skinned = g_omvs[vi].skinned, locked = g_cam_locked;
    if (skinned && (g_omcost & 4)) return;
    o->bone = 0;
    if (skinned) {
        ID3D11ShaderResourceView *srv = NULL;
        ID3D11DeviceContext_VSGetShaderResources(c,15,1,&srv);
        o->bone = om_pool(srv);
        if (srv) ID3D11ShaderResourceView_Release(srv);
        if (!o->bone) g_pool_miss++;
    }
    int closePose=skinned && kind<2 && !locked && g_motion_mode==MOTION_WORLD && !g_omdbg && !g_mcf &&
        f4[27]>-.5f && f4[27]<18.f && pose_key(c,&o->pose,-1,kind==0);
    OmObj *p;
    { OM_T0; p = om_pair(o, !me, h); OM_T1(2); }
    if (!p && g_motion_mode == MOTION_WORLD && !locked && o->islot < 0) {
        p = om_reacquire(o,!me,h);
        if (p) g_reacquired++;
    }
    int dv_cands = 0;
    if (p && g_omdbg == 4)   // dev: last frame's objects of its kind within 20 cm of it (more than 1: pairing had to guess)
        for (int i = g_om_head[!me][h]; i >= 0; i = g_om_obj[!me][i].next) {
            const OmObj *q = &g_om_obj[!me][i];
            if ((q->used && q != p) || !om_same_mesh(q,o)) continue;
            float dx = q->t[0] - o->t[0], dy = q->t[1] - o->t[1], dz = q->t[2] - o->t[2];
            dv_cands += dx * dx + dy * dy + dz * dz < OM_PAIR_NEAR;
        }
    if (!p) { o->id = ++g_om_nextid; g_om_nomatch += skinned || locked; om_reason(o->vs, skinned, 1); return; }
    p->used = 1;
    o->id = p->id ? p->id : ++g_om_nextid;
    { float dx = p->t[0] - o->t[0], dy = p->t[1] - o->t[1], dz = p->t[2] - o->t[2]; o->mv = sqrtf(dx * dx + dy * dy + dz * dz); }
    // still: the camera's vectors are right (an instanced draw's place and sway are in its records, not b4)
    if (!skinned && !locked && o->islot < 0 && !memcmp(p->cb4, f4, 48)) return;
    // a far model (under ~6 px for 2 units: a soldier) keeps the camera's motion: its own is under a pixel and not worth
    // two more passes of its vertex shader (Rome 2's skip of far models)
    float z = f4[27], pxu = z > 0.01f ? f2[5] / z * 0.5f * (float)g_rh : 1e9f;
    int instanced = o->islot >= 0;
    if (instanced && (!o->ibytes || p->ibytes != o->ibytes || p->islot != o->islot || p->istride!=o->istride)) { om_reason(o->vs, skinned, 4); return; }   // no records to go back to
    // Rigid objects can start moving while their old subpixel result is cached.
    // Translation in projected pixels is a cheap reason to remeasure immediately.
    int rotation=g_motion_mode==MOTION_WORLD && !instanced && !locked && !skinned &&
                 o->vb && o->mv<.2f && om_rotation(o,p);
    if(rotation){
        // Repeated meshes at a shared pivot are ambiguous.
        for(int i=g_om_head[!me][h];i>=0;i=g_om_obj[!me][i].next){
            const OmObj *q=&g_om_obj[!me][i];
            if(q==p || !om_same_mesh(q,o))continue;
            float x=q->t[0]-o->t[0],y=q->t[1]-o->t[1],z=q->t[2]-o->t[2];
            if(x*x+y*y+z*z<OM_PAIR_NEAR){rotation=0;break;}
        }
    }
    if(rotation)g_rotation_draws++;
    int moving = rotation || (g_motion_mode == MOTION_WORLD && !instanced && o->mv * pxu >= .15f);
    if (!moving && !locked && !instanced && pxu * 2 < g_om_far_px) { g_om_far++; om_reason(o->vs, skinned, 3); return; }
    int job = -1;
    // Prior instance transforms and skinning must both be available.
    int animatedGroup=skinned && instanced && !locked && g_motion_mode==MOTION_WORLD &&
        !g_omdbg && a[1]<=16 && o->bone && p->bone && g_pools[p->bone-1].copied==g_frame;
    if (instanced && !skinned && !locked && (g_omcost & 2)) return;
    // instanced: each record compared with last frame's on the GPU (om_classify); instances that came in another
    // order (a record's place jumped) are left out in the pass (the camera's motion) - rigid ones (grass chunks) and skinned
    // ones too: Arma draws its soldiers' heads, caps and belt rigs as skinned instanced draws, re-sorted as the player moves,
    // and they took another soldier's last place (400-2,300 px, DLSS_LOG 52)
    if (instanced && !locked && g_om_cls_ok && g_om_njob < OM_MAX && o->istride >= 48 && !(o->ioff & 3) && !(p->ioff & 3) && !(o->istride & 3)) {
        {
            job = g_om_njob;
            OmJob *j = &g_om_job[g_om_njob++];
            j->cur = o->ioff / 4; j->prev = p->ioff / 4; j->n = a[1]; j->stride = o->istride / 4; j->slot = (UINT)g_omvs[vi].canon;
            for (int i = 0; i < 3; i++) j->dcam[i] = f4[56 + i] - p->cb4[56 + i];
            j->base=0;
            j->resolve=animatedGroup?2u:
                (g_motion_mode==MOTION_WORLD && !skinned && !g_omdbg && j->n>1 && j->n<=64);
            j->fpx = f2[0] * 0.5f * (float)g_rw;
            g_om_jid[job] = skinned ? 0 : o->id;   // a skinned draw moves by its bones, not its records: no sway verdict from them
            g_om_jobs++;
            float dc = fabsf(j->dcam[0]) + fabsf(j->dcam[1]) + fabsf(j->dcam[2]);
            if (dc > g_om_dcam_max) g_om_dcam_max = dc;
        }
    }
    // Still enqueue classification. Skip expensive replay briefly for a
    // reordered batch whose vectors the GPU would discard anyway.
    if (job >= 0 && !skinned && !locked && g_motion_mode == MOTION_WORLD) {
        unsigned ix = o->id & 65535;
        if (g_reject_id[ix] == o->id && g_frame - g_reject_frame[ix] < 2) {
            g_rechecking++;
            return;
        }
    }
    if (instanced && !skinned && !locked) {   // rigid instanced: drawn only if its shader sways
        if (!(g_om_sway[g_omvs[vi].canon] > g_frame) || job < 0) { om_reason(o->vs, 1, 2); return; }
        unsigned ix = o->id & 65535;
        if (g_om_pxid[ix] == o->id && g_om_pxf[ix] + 120 > g_frame && g_om_px[ix] < OM_SUBPX) { g_om_subpx++; om_reason(o->vs, 1, 3); return; }
    }
    D3D11_PRIMITIVE_TOPOLOGY topo;
    ID3D11DeviceContext_IAGetPrimitiveTopology(c, &topo);
    ID3D11GeometryShader *ggs = NULL;
    ID3D11DeviceContext_GSGetShader(c, &ggs, NULL, NULL);
    if (ggs) { ID3D11GeometryShader_Release(ggs); om_reason(o->vs, skinned, 5); return; }
    if (topo != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && topo != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) { om_reason(o->vs, skinned, 5); return; }
    ID3D11ShaderResourceView *bsrv = NULL;
    if (skinned) {
        if (!o->bone || !p->bone || g_pools[p->bone-1].copied != g_frame) {
            om_reason(o->vs, skinned, 6);
            return;
        }
        bsrv = g_pools[o->bone-1].source;
        ID3D11ShaderResourceView_AddRef(bsrv);
    }
    if (g_omcost & 1) { if (bsrv) ID3D11ShaderResourceView_Release(bsrv); return; }
    // its own motion, measured when last drawn (om_own), under OM_SUBPX: skipped - not a skinned single draw (a soldier):
    // it can start walking in any frame, and soldiers of one model swap their ids in pairing (DLSS_LOG 50: a soldier
    // setting off kept the camera's motion for up to 15 frames, his head and helmet smeared)
    if (!moving && !locked && o->id && g_om_own_ok && !(skinned && !instanced)) {
        unsigned ix = o->id & 65535;
        // An escort can start moving as soon as a hold animation starts.
        // Refresh small animated batches promptly after a stationary pose.
        unsigned hold=animatedGroup?2:OM_OWN_FRAMES;
        if (g_om_pxid[ix] == o->id && g_om_pxf[ix] + hold > g_frame && g_om_px[ix] < OM_SUBPX) {
            g_om_ownskip++; om_reason(o->vs, skinned, 3);
            if (bsrv) ID3D11ShaderResourceView_Release(bsrv);
            return;
        }
    }
    uint64_t per = topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST ? count : count >= 3 ? (uint64_t)(count - 2) * 3 : 0;
    UINT verts = per && a[1] > g_so_bytes / 16 / per ? g_so_bytes / 16 + 1 : (UINT)(per * a[1]);
    ID3D11GeometryShader *gs = om_gs(vi);
    PoseRange pose;
    // Retain visible animated triangles for one frame. Avoid strips (restart
    // indices), debug captures and large vegetation batches. Leave at least
    // half the pose budget available to individual animated subjects.
    int keep=skinned && !locked && g_motion_mode==MOTION_WORLD && !g_omdbg && !g_mcf &&
        topo==D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && !(count%3) &&
        (instanced?(animatedGroup && job>=0 && pose_group_fits(&poses,g_so_bytes,verts*16) &&
                    pose_key(c,&o->pose,o->islot,kind==2)):closePose);
    UINT saved=keep?pose_match(&o->pose,&p->pose):0;
    int full=!om_space(instanced,verts*16);
    int relief=full && om_pose_space(keep && instanced,verts*16);
    if (!verts || !gs || (full && !relief) || g_om_nseg == OM_MAX ||
        !pose_plan(&poses,g_so_bytes,g_om_used,verts*16,keep,saved,&pose)) {
        if (gs && verts && instanced && g_motion_mode == MOTION_WORLD && g_om_nseg < OM_MAX) {
            if (g_pressure != 121) g_budget_frames++;
            g_pressure = 121;
        }
        if(gs && verts){
            g_rejected_bytes+=per*(uint64_t)a[1]*16;
            if(g_om_nseg==OM_MAX)g_segments_full++;
            else if(verts*16>g_so_bytes-g_om_used || !full || relief)g_total_full++;
            else g_instance_full++;
        }
        g_om_full += gs && verts;
        g_om_full_inst += gs && verts && instanced;
        if (bsrv) ID3D11ShaderResourceView_Release(bsrv);
        om_reason(o->vs, skinned, 7);
        return;
    }
    ID3D11Buffer *b2 = (ID3D11Buffer *)g_om_b2, *b4 = (ID3D11Buffer *)g_om_b4;
    if(relief)poseRelief++;
    if(pose.keep){
        o->pose.saved=pose.now;
        if(instanced)poses.groups+=verts*16;
        if(poses.current>g_so_bytes/8)poseExtra++;
        if(pose.hit && pose.old<g_so_bytes-g_so_bytes/8)poseExtraHits++;
        if(pose.hit){
            poseHits++;poseGroups+=instanced;poseVertices+=verts;poseBypassed+=verts;
        }else poseSeeds++;
        if(poses.current>posePeak)posePeak=poses.current;
    }else if(keep)poseFallback++;
    UINT so_off = pose.now;
    if (g_om_timing) QueryPerformanceCounter(&g_om_tmid);
    ID3D11DeviceContext_GSSetShader(c, gs, NULL, 0);
    ORIG(upd_fn, S_UPD, c)(c, (ID3D11Resource *)g_om_cb2, 0, NULL, f2, 0, 0);   // this frame: the game's projection, no jitter
    ORIG(cbs_fn, S_VSCB, c)(c, 2, 1, &g_om_cb2);
    ID3D11DeviceContext_SOSetTargets(c, 1, &g_om_so[0], &so_off);
    om_redraw(c, kind, a);
    if(!pose.hit){
        ORIG(upd_fn, S_UPD, c)(c, (ID3D11Resource *)g_om_cb2, 0, NULL, p->cb2, 0, 0);   // last frame's, no jitter
        ORIG(upd_fn, S_UPD, c)(c, (ID3D11Resource *)g_om_cb4, 0, NULL, p->cb4, 0, 0);
        ORIG(cbs_fn, S_VSCB, c)(c, 2, 1, &g_om_cb2);
        ORIG(cbs_fn, S_VSCB, c)(c, 4, 1, &g_om_cb4);
        if (skinned) {
            if (o->bone != p->bone) g_pool_switch++;
            ID3D11DeviceContext_VSSetShaderResources(c,15,1,&g_pools[p->bone-1].view);
        }
        ID3D11DeviceContext_SOSetTargets(c, 1, &g_om_so[1], &pose.old);
        ID3D11Buffer *givb = NULL;
        UINT gst = 0, gof = 0;
        if (instanced) {
            ID3D11DeviceContext_IAGetVertexBuffers(c, (UINT)o->islot, 1, &givb, &gst, &gof);
            ID3D11DeviceContext_IASetVertexBuffers(c, (UINT)o->islot, 1, &g_om_inst[!me], &p->istride, &p->ioff);
            UINT pa[5] = {a[0], a[1], a[2], a[3], 0};   // the copy starts at the draw's first instance
            om_redraw(c, kind, pa);
            ID3D11DeviceContext_IASetVertexBuffers(c, (UINT)o->islot, 1, &givb, &gst, &gof);
            if (givb) ID3D11Buffer_Release(givb);
        } else
            om_redraw(c, kind, a);   // last frame's
    }
    ID3D11Buffer *none = NULL;
    ID3D11DeviceContext_SOSetTargets(c, 1, &none, &so_off);
    ID3D11DeviceContext_GSSetShader(c, NULL, NULL, 0);
    hook_context();   // d3d11 put its own draw functions back in the table with the stream output (DLSS_LOG 39)
    ORIG(cbs_fn, S_VSCB, c)(c, 2, 1, &b2);
    ORIG(cbs_fn, S_VSCB, c)(c, 4, 1, &b4);
    if (skinned) ID3D11DeviceContext_VSSetShaderResources(c, 15, 1, &bsrv);
    if (bsrv) ID3D11ShaderResourceView_Release(bsrv);
    OmSeg *sg = &g_om_seg[g_om_nseg];
    sg->oldPose=pose.keep?pose.old/16:0;
    sg->poseHit=pose.hit;
    sg->start = so_off / 16; sg->n = verts; sg->locked = locked; sg->jx = o->jx; sg->jy = o->jy; sg->pjx = p->jx; sg->pjy = p->jy;
    sg->ck = g_omdbg ? mc_sum(g_omvs[vi].bc, g_omvs[vi].len) : 0;
    sg->vsum = g_omvs[vi].sum; sg->skinned = skinned; sg->inst = instanced;
    sg->job = job; sg->rotation=rotation;
    sg->vertices_per_instance=job>=0 && !g_omdbg && g_motion_mode==MOTION_WORLD &&
        topo==D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && count%3==0 ? count : 0;
    if(sg->vertices_per_instance){
        OmJob *j=&g_om_job[job];
        j->base=om_map_allocate(&g_om_mapped,j->n);
        if(!j->base){sg->vertices_per_instance=0;g_om_map_full++;j->resolve=0;}
    } else if(job>=0)g_om_job[job].resolve=0;
    sg->id = o->id;
    {   float dx = p->t[0] - o->t[0], dy = p->t[1] - o->t[1], dz = p->t[2] - o->t[2];
        sg->pd = sqrtf(dx * dx + dy * dy + dz * dz); sg->bo = f4[53] * 255; sg->pbo = p->cb4[53] * 255; sg->cands = dv_cands; }
    memcpy(sg->pt, p->t, sizeof sg->pt); sg->h = h; sg->oi = (int)(o - g_om_obj[me]); sg->taken = 0;
    {   // drawn back through the game's own viewport: its depth range decides the depth the test compares (a weapon drawn
        // with a narrow range in front would otherwise never match)
        UINT nv = 1;
        D3D11_VIEWPORT gv = {0, 0, (FLOAT)g_rw, (FLOAT)g_rh, 0, 1};
        ID3D11DeviceContext_RSGetViewports(c, &nv, &gv);
        sg->vp = gv;
    }
    g_om_nseg++;
    g_om_used += verts * 16;
    if (instanced) g_om_used_inst += verts * 16;
    g_om_draws++;
    om_reason(o->vs, skinned, 0);
}
// Allocate current and prior positions as one unit. A partially created
// large pair must not consume the memory needed for a smaller retry.
static int om_streams(D3D11_BUFFER_DESC *d) {
    wchar_t path[MAX_PATH];
    int base=swprintf(path,MAX_PATH,L"%ls\\World23-motion64.txt",g_dir);
    int limited=base>0 && GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES;
    if(!limited){
        base=swprintf(path,MAX_PATH,L"%ls\\World22-motion64.txt",g_dir);
        limited=base>0 && GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES;
    }
    if(!limited){
        base=swprintf(path,MAX_PATH,L"%ls\\World21-motion64.txt",g_dir);
        limited=base>0 && GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES;
    }
    if(!limited){
        base=swprintf(path,MAX_PATH,L"%ls\\World20-motion64.txt",g_dir);
        limited=base>0 && GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES;
    }
    UINT first=limited?64:128;
    for(UINT mb=first;mb>=64;mb-=32){
        d->ByteWidth=mb<<20;
        D3D11_SHADER_RESOURCE_VIEW_DESC tv={DXGI_FORMAT_R32G32B32A32_FLOAT,D3D11_SRV_DIMENSION_BUFFER,{{0}}};
        tv.Buffer.NumElements=d->ByteWidth/16;
        HRESULT hr=S_OK;
        for(int i=0;i<2 && SUCCEEDED(hr);i++){
            hr=ID3D11Device_CreateBuffer(g_dev,d,NULL,&g_om_so[i]);
            if(SUCCEEDED(hr))hr=ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)g_om_so[i],&tv,&g_om_so_srv[i]);
        }
        if(SUCCEEDED(hr)){
            g_so_bytes=d->ByteWidth;
            g_single_reserve=g_inst_limit=g_so_bytes/2;
            g_log("World 23 motion buffers: 2 x %u MiB",mb);
            return 1;
        }
        g_log("World 23 motion allocation %u MiB failed: %08lx",mb,hr);
        for(int i=0;i<2;i++){
            if(g_om_so_srv[i])ID3D11ShaderResourceView_Release(g_om_so_srv[i]);
            if(g_om_so[i])ID3D11Buffer_Release(g_om_so[i]);
            g_om_so_srv[i]=NULL;g_om_so[i]=NULL;
        }
    }
    return 0;
}
static int om_init(void) {
    static const char hlsl[] =
        "cbuffer B : register(b0) { float2 jit, dbg; float locked, tol, w_, h_; float4 vpr; float4 jb; row_major float4x4 rp; float4 worldMode; };\n"   // jb.x: the draw's job, -1 none; rp: the camera's reprojection (om_vp_note)
        "ByteAddressBuffer fl : register(t1);\n"
        OM_RECORD_VS
        OM_REPLAY_HLSL
        "RWByteAddressBuffer dv : register(u2);\n"   // omdbg 4: per segment (jb.y) pixels off the camera; their summed px, x, y   // dbg: omdbg mode, the checksum's bits   // vpr: the viewport (x, y, w, h)
        "Texture2D<float> dep : register(t0);\n"
        "Texture2D<float4> glc : register(t2);\n"   // the gun layer (render size): alpha 2 opaque, up to 1 see-through glass (jb.w: this frame's)
        // c / p: this and last frame's clip positions from the game's own (unjittered) projections; the pixel it lands on is
        // the game's: c with the jitter the glue gave its projection (jit_patch: clip.xy += (2 jx / w, -2 jy / h) clip.w)
        "void vs(float4 c : POSITION0, float4 p : POSITION1, uint vertex : SV_VertexID, out float4 o : SV_Position, out float4 cc : CUR, out float4 q : PREV) {\n"
        "  if(!selectRecord(vertex,c,p)){o=float4(0,0,0,-1);cc=q=0;return;}\n"
        "  o = c; o.xy += float2(2 * jit.x / w_, -2 * jit.y / h_) * c.w; cc = c; q = p;\n"
        // a previous place far beyond where the camera alone takes this one (over 6 % of the width in a frame) is a wrong
        // pairing, not motion - Arma's soldiers' caps, holsters and belts got 466-1096 px (DLSS_LOG 52): the camera's then
        "  float4 r = mul(rp, float4(c.xyz / c.w, 1));\n"
        "  if (worldMode.z==0 && locked == 0 && jb.y>=0 && c.w > 1e-4 && p.w > 1e-4 && r.w > 1e-6 && length((p.xy / p.w - r.xy / r.w) * float2(w_, h_) * 0.5) > 0.06 * w_) q = r * c.w;\n"
        "}\n"
        "float2 px(float4 v) { return vpr.xy + float2(v.x / v.w * 0.5 + 0.5, 0.5 - v.y / v.w * 0.5) * vpr.zw; }\n"
        "float2 ps(float4 o : SV_Position, float4 cc : CUR, float4 q : PREV, out float rigid : SV_Target1) : SV_Target0 { rigid=jb.y<0?1:0;\n"
        // not the visible surface: depth equal within 2 steps of 24 bits - camera-locked draws too (the weapon and hands
        // write their depth; untested, Arma's sky dome counted as camera-locked and painted the whole screen)
        "  if (dbg.x != 2 && abs(dep[uint2(o.xy)] - o.z) > tol) discard;\n"
        "  if (worldMode.z>0 && dep[uint2(o.xy)]>=worldMode.y-2./16777215.) discard;\n"
        // the weapon's see-through glass (RHS 3D's eyepiece: the gun's depth over the whole lens) keeps the world's motion
        // the camera pass gave it - the weapon's own painted over it: walking, the world in the scope slid 10-16 px a frame
        // while DLSS was told the gun's 1-5 (the probe): the whole picture in the scope swam
        "  if (locked != 0 && jb.w > 0) { float ga = glc[uint2(o.xy)].a; if (ga > 0.004 && ga <= 1) discard; }\n"
        "  if (dbg.x > 0 && dbg.x < 4) return float2(fmod(dbg.y, 2048), floor(dbg.y / 2048));\n"
        // Keep the camera or mask vector when a surface crosses the eye plane.
        "  if (!(q.w > 1e-5 && cc.w > 1e-5)) discard;\n"
        "  float2 v = px(q) - px(cc), measured=v;\n"
        "  if(worldMode.z>0 && locked==0 && jb.y>=0){\n"
        "    float3 n=cc.xyz/cc.w; float4 r=mul(rp,float4(n,1)),a=mul(rp,float4(n.xy,1,1));\n"
        "    if(r.w>1e-5 && a.w>.5 && a.w<2)v=validateReplay(v,px(r)-px(cc),px(a)-px(cc),w_);\n"
        "  }\n"
        "  if(worldMode.x>0 && all(v==measured) && q.z>0 && q.z<q.w)rigid=q.z/q.w-1;\n"
        "  if (!all(abs(v) <= float2(w_,h_))) discard;\n"
        // against the camera's motion; camera-locked (the weapon, hands): against none, as it moves with the camera
        "  if (dbg.x == 4) { float4 r = mul(rp, float4(cc.xyz / cc.w, 1)); float d = locked != 0 ? length(v) : r.w > 1e-6 ? length(v - (px(r) - px(cc))) : 0;\n"
        "    if (d > jb.z) { uint s = (uint)jb.y * 16; dv.InterlockedAdd(s, 1); dv.InterlockedAdd(s + 4, (uint)(min(d, 1000) * 16));\n"
        "      dv.InterlockedAdd(s + 8, (uint)o.x); dv.InterlockedAdd(s + 12, (uint)o.y); } }\n"
        "  return v; }\n";   // render pixels, previous minus current, no jitter in either (fgbridge.c's convention)
    typedef HRESULT(WINAPI * comp_fn)(LPCVOID, SIZE_T, LPCSTR, const void *, void *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
    comp_fn comp = (comp_fn)(void *)GetProcAddress(LoadLibraryExA("d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32), "D3DCompile");
    ID3DBlob *vb = NULL, *pb = NULL;
    D3D11_INPUT_ELEMENT_DESC ie[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                      {"POSITION", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    D3D11_BUFFER_DESC sod = {g_so_bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_SHADER_RESOURCE, 0, 0, 0};
    D3D11_BUFFER_DESC cd = {128, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, FALSE, FALSE, FALSE, FALSE};
    D3D11_DEPTH_STENCIL_DESC dd = {0};
    D3D11_BLEND_DESC bd = {0};
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN;
    ID3D11Texture2D *mv = fgb_mv_texture();
    g_om_ok = comp && mv && SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "om", NULL, NULL, "vs", "vs_5_0", 0, 0, &vb, NULL)) &&
              SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "om", NULL, NULL, "ps", "ps_5_0", 0, 0, &pb, NULL)) &&
              SUCCEEDED(ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &g_om_vs)) &&
              SUCCEEDED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_om_ps)) &&
              SUCCEEDED(ID3D11Device_CreateInputLayout(g_dev, ie, 2, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), &g_om_il)) &&
              om_streams(&sod) &&
              (sod.ByteWidth = OM_INST_BYTES, sod.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_SHADER_RESOURCE,
               sod.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS,
               SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &sod, NULL, &g_om_inst[0])) && SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &sod, NULL, &g_om_inst[1]))) &&
              SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &cd, NULL, &g_om_cb2)) &&
              (cd.ByteWidth = 240, SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &cd, NULL, &g_om_cb4))) &&
              // B includes 64 bytes of reprojection followed by the World viewport and mode.
              (cd.ByteWidth = 144, SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &cd, NULL, &g_om_pcb))) &&
              SUCCEEDED(ID3D11Device_CreateRasterizerState(g_dev, &rd, &g_om_rs)) &&
              SUCCEEDED(ID3D11Device_CreateDepthStencilState(g_dev, &dd, &g_om_dss)) &&
              SUCCEEDED(ID3D11Device_CreateBlendState(g_dev, &bd, &g_om_bs)) &&
              SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)mv, NULL, &g_om_rtv));
    if (vb) ID3D10Blob_Release(vb);
    if (pb) ID3D10Blob_Release(pb);
    memset(g_om_head, 0xFF, sizeof g_om_head);
    memset(g_om_tail, 0xFF, sizeof g_om_tail);
    memset(g_om_cur, 0xFF, sizeof g_om_cur);
    g_log("per-object motion (soldiers, vehicles, first-person weapon and hands: the game's vertex shaders through stream output) %s",
          g_om_ok ? "on" : "NOT available");
    return g_om_ok;
}
// the motion pass, after the camera's vectors (and the camera-locked mask)
static int om_depth(void) {   // the scene depth copied (shader-readable) once a frame: g_om_dep_srv
    static unsigned done = ~0u;
    if (!g_scene_depth) return 0;
    if (done == g_frame) return g_om_dep_srv != NULL;
    done = g_frame;
    ID3D11DeviceContext *c = g_ctx;
    {
        D3D11_TEXTURE2D_DESC td, od;
        ID3D11Texture2D_GetDesc((ID3D11Texture2D *)g_scene_depth, &td);
        if (g_om_dep) { ID3D11Texture2D_GetDesc(g_om_dep, &od); if (od.Width != td.Width || od.Height != td.Height || od.Format != td.Format) {
            ID3D11ShaderResourceView_Release(g_om_dep_srv); ID3D11Texture2D_Release(g_om_dep); g_om_dep = NULL; g_om_dep_srv = NULL; } }
        if (!g_om_dep) {
            td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.CPUAccessFlags = 0; td.MiscFlags = 0;
            D3D11_SHADER_RESOURCE_VIEW_DESC sd = {DXGI_FORMAT_R24_UNORM_X8_TYPELESS, D3D11_SRV_DIMENSION_TEXTURE2D, {{0}}};
            sd.Texture2D.MipLevels = 1;
            if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_om_dep)) ||
                FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_om_dep, &sd, &g_om_dep_srv))) {
                if (g_om_dep) ID3D11Texture2D_Release(g_om_dep);
                g_om_dep = NULL;
                g_log("per-object motion: depth copy (format %u) not made - off", td.Format);
                g_om_ok = 0;
                return 0;
            }
        }
        ID3D11DeviceContext_CopyResource(c, (ID3D11Resource *)g_om_dep, g_scene_depth);
    }
    return 1;
}
// dev (omdbg=4): per segment, its visible pixels whose vector is over 8 px off the camera's there (static things: wrong),
// read back 3 frames later (no stall: a capture's stall hid the crates' bad frames, DLSS_LOG 53) into omdev.csv with
// how its pairing went: distance to last frame's object, last frame's look-alikes within 20 cm, bone offsets
#define DV_RING 4
static ID3D11Buffer *g_dv_buf, *g_dv_st[DV_RING];
static ID3D11UnorderedAccessView *g_dv_uav;
static OmSeg g_dv_seg[DV_RING][OM_MAX];
static int g_dv_n[DV_RING];
static unsigned g_dv_fr[DV_RING], g_dv_pending, g_dv_rows;
static FILE *g_dv_csv;
static float g_dv_px = 8;   // px off the camera's vector counted (the test: 0.02)
// shortcut: the summed offset (1/16 px, under 1,000 px each) wraps past ~270k such pixels in one segment; fine for a probe
static int dv_ready(void) {
    if (g_dv_uav) return 1;
    static int failed;
    if (failed) return 0;
    D3D11_BUFFER_DESC bd = {OM_MAX * 16, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {DXGI_FORMAT_R32_TYPELESS, D3D11_UAV_DIMENSION_BUFFER, {{0}}};
    ud.Buffer.NumElements = OM_MAX * 4; ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    int ok = SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_dv_buf)) &&
             SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev, (ID3D11Resource *)g_dv_buf, &ud, &g_dv_uav));
    bd.Usage = D3D11_USAGE_STAGING; bd.BindFlags = 0; bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; bd.MiscFlags = 0;
    for (int i = 0; ok && i < DV_RING; i++) ok = SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_dv_st[i]));
    if (!ok) { failed = 1; g_log("omdbg 4: counter buffers not made"); return 0; }
    return 1;
}
static void dv_read(ID3D11DeviceContext *c, int w, int wait) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(c, (ID3D11Resource *)g_dv_st[w], 0, D3D11_MAP_READ, wait ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) return;
    g_dv_pending &= ~(1u << w);
    if (!g_dv_csv) {
        wchar_t p[MAX_PATH];
        _snwprintf(p, MAX_PATH, L"%ls\\omdev.csv", g_dir);
        if ((g_dv_csv = _wfopen(p, L"w")))
            fprintf(g_dv_csv, "frame,seg,vs,locked,skinned,inst,id,verts,off_px,mean_off,cx,cy,pair_dist,lookalikes,bone,prev_bone,segments\n");
    }
    const UINT *d = m.pData;
    for (int i = 0; g_dv_csv && i < g_dv_n[w] && g_dv_rows < 200000; i++) {
        const UINT *e = d + i * 4;
        if (e[0] < 50 * g_rw * g_rh / 3686400 + 4) continue;   // ~50 px at 2560 x 1440
        const OmSeg *sg = &g_dv_seg[w][i];
        fprintf(g_dv_csv, "%u,%d,%016llx,%d,%d,%d,%u,%u,%u,%.1f,%u,%u,%.3f,%d,%.0f,%.0f,%d\n", g_dv_fr[w], i, sg->vsum, sg->locked,
                sg->skinned, sg->inst, sg->id, sg->n, e[0], (double)e[1] / 16 / e[0], e[2] / e[0], e[3] / e[0], sg->pd, sg->cands, sg->bo, sg->pbo, g_dv_n[w]);
        g_dv_rows++;
    }
    if (g_dv_csv) fflush(g_dv_csv);
    ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)g_dv_st[w], 0);
}
static void dv_frame_end(ID3D11DeviceContext *c) {
    int w = g_frame % DV_RING;
    if (g_dv_pending & 1u << w) dv_read(c, w, 1);   // its slot's last frame not read yet (the GPU 4 frames behind): wait
    ID3D11DeviceContext_CopyResource(c, (ID3D11Resource *)g_dv_st[w], (ID3D11Resource *)g_dv_buf);
    memcpy(g_dv_seg[w], g_om_seg, g_om_nseg * sizeof *g_om_seg);
    g_dv_n[w] = g_om_nseg; g_dv_fr[w] = g_frame; g_dv_pending |= 1u << w;
    int r = (g_frame + 1) % DV_RING;   // 3 frames old
    if (g_dv_pending & 1u << r) dv_read(c, r, 0);
}
static void om_apply(void) {
    if (!g_om_ok || !g_om_nseg || !om_depth()) return;
    ID3D11DeviceContext *c = g_ctx;
    // the game's state in what the pass uses, put back afterwards
    ID3D11RenderTargetView *rtv[8] = {0}; ID3D11DepthStencilView *dsv = NULL;
    ID3D11BlendState *bs = NULL; FLOAT bf[4]; UINT bm;
    D3D11_VIEWPORT vp[16]; UINT nvp = 16;
    ID3D11RasterizerState *rs = NULL; ID3D11DepthStencilState *dss = NULL; UINT sref = 0;
    ID3D11VertexShader *vs = NULL; ID3D11PixelShader *ps = NULL; ID3D11GeometryShader *gs = NULL; ID3D11HullShader *hs = NULL; ID3D11DomainShader *ds = NULL;
    ID3D11InputLayout *il = NULL; D3D11_PRIMITIVE_TOPOLOGY topo; ID3D11ShaderResourceView *srv = NULL; ID3D11Buffer *pcb = NULL;
    ID3D11Buffer *ovb[2] = {0}; UINT ostr[2], ooff[2];
    ID3D11Buffer *vcb = NULL;
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, rtv, &dsv);
    ID3D11DeviceContext_OMGetBlendState(c, &bs, bf, &bm);
    ID3D11DeviceContext_RSGetViewports(c, &nvp, vp);
    ID3D11DeviceContext_RSGetState(c, &rs);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &dss, &sref);
    ID3D11DeviceContext_VSGetShader(c, &vs, NULL, NULL);
    ID3D11DeviceContext_PSGetShader(c, &ps, NULL, NULL);
    ID3D11DeviceContext_GSGetShader(c, &gs, NULL, NULL);
    ID3D11DeviceContext_HSGetShader(c, &hs, NULL, NULL);
    ID3D11DeviceContext_DSGetShader(c, &ds, NULL, NULL);
    ID3D11DeviceContext_IAGetInputLayout(c, &il);
    ID3D11DeviceContext_IAGetPrimitiveTopology(c, &topo);
    ID3D11DeviceContext_IAGetVertexBuffers(c, 0, 2, ovb, ostr, ooff);
    ID3D11DeviceContext_PSGetShaderResources(c, 0, 1, &srv);
    ID3D11DeviceContext_PSGetConstantBuffers(c, 0, 1, &pcb);
    ID3D11DeviceContext_VSGetConstantBuffers(c, 0, 1, &vcb);
    ID3D11ShaderResourceView *vsrv = NULL;
    ID3D11DeviceContext_VSGetShaderResources(c, 1, 1, &vsrv);
    ID3D11ShaderResourceView *fsrv = g_om_cls_ok ? g_om_fsrv : NULL;
    ID3D11DeviceContext_VSSetShaderResources(c, 1, 1, &fsrv);
    ID3D11ShaderResourceView *oldStreams[2]={0};
    int mapped=(g_om_mapped || poses.current) && !g_omdbg;
    if(mapped){
        ID3D11DeviceContext_VSGetShaderResources(c,3,2,oldStreams);
        ID3D11DeviceContext_VSSetShaderResources(c,3,2,g_om_so_srv);
    }

    D3D11_VIEWPORT v = {0, 0, (FLOAT)g_rw, (FLOAT)g_rh, 0, 1};
    UINT strides[2] = {16, 16}, offs[2] = {0, 0};
    int dv = g_omdbg == 4 && dv_ready();
    if (dv) {
        static const UINT z[4] = {0};
        ID3D11DeviceContext_ClearUnorderedAccessViewUint(c, g_dv_uav, z);
        ORIG(omrtuav_fn, S_OMRTUAV, c)(c, 1, &g_om_rtv, NULL, 2, 1, &g_dv_uav, NULL);
    } else {
        ID3D11RenderTargetView *targets[2]={g_om_rtv,NULL};
        if(!g_omdbg && g_motion_mode==MOTION_WORLD)
            for(int i=0;i<g_om_nseg;i++)if((g_om_seg[i].rotation || g_om_seg[i].poseHit) && !g_om_seg[i].taken){
                targets[1]=fgb_rotation_target();break;
            }
        ORIG(omrtuav_fn, S_OMRTUAV, c)(c, targets[1]?2:1, targets, NULL, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
    }
    ID3D11DeviceContext_OMSetBlendState(c, g_om_bs, NULL, 0xffffffff);
    ID3D11DeviceContext_RSSetViewports(c, 1, &v);
    ID3D11DeviceContext_RSSetState(c, g_om_rs);
    ID3D11DeviceContext_OMSetDepthStencilState(c, g_om_dss, 0);
    ID3D11DeviceContext_VSSetShader(c, g_om_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, g_om_ps, NULL, 0);
    ID3D11DeviceContext_GSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_HSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(c, g_om_il);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11Buffer *sob[2] = {g_omdbg == 3 && g_pr_so ? g_pr_so : g_om_so[0], g_omdbg == 3 && g_pr_so ? g_pr_so : g_om_so[1]};
    ID3D11DeviceContext_IASetVertexBuffers(c, 0, 2, sob, strides, offs);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &g_om_dep_srv);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 1, &g_om_pcb);
    ORIG(cbs_fn, S_VSCB, c)(c, 0, 1, &g_om_pcb);   // the VS places the current position with the jitter and size
    float k[36] = {0, 0, 0, 0, -1, 2.0f / 16777215, (float)g_rw, (float)g_rh, -1, -1, -1, -1, -2, 0, 0, 0};
    k[15] = g_gl_frame == g_frame && g_glc_srv[0];   // the gun layer this frame (its glass keeps the world's motion)
    ID3D11ShaderResourceView *ogl = NULL, *ngl = k[15] > 0 ? g_glc_srv[0] : NULL;
    ID3D11DeviceContext_PSGetShaderResources(c, 2, 1, &ogl);
    ID3D11DeviceContext_PSSetShaderResources(c, 2, 1, &ngl);
    memcpy(k + 16, g_om_reproj, 64);
    k[32]=0; // set per draw for an actual previous pose
    k[33]=scene_range.hi>scene_range.lo?scene_range.hi:1;
    k[34]=g_motion_mode==MOTION_WORLD && !g_omdbg;
    D3D11_VIEWPORT curvp = v;   // set above
    for (int lk = 0; lk < 2; lk++)   // the world's objects, then the camera-locked ones over them
        for (int i = 0; i < g_om_nseg; i++) {
            const OmSeg *sg = &g_om_seg[i];
            if (sg->locked != lk || (lk && g_omdbg == 2) || sg->taken) continue;   // omdbg 2 (untested): the first-person body would cover all
            float lockMode=lk && scene_range.lo>0 && !g_omdbg ? 2.f : (float)lk;
            if (k[0] != sg->jx || k[1] != sg->jy || k[4] != lockMode || k[8] != sg->vp.TopLeftX || k[9] != sg->vp.TopLeftY ||
                k[10] != sg->vp.Width || k[11] != sg->vp.Height || k[12] != (float)sg->job || (k[13]<0)!=sg->rotation || sg->oldPose || k[35]!=0 || g_omdbg) {   // the jitter its projection had on the GPU, its viewport, its job
                k[0] = sg->jx; k[1] = sg->jy; k[4] = lockMode;
                k[2] = (float)g_omdbg; k[3] = (float)(sg->ck & 0x3FFFFF);   // 22 bits: two exact 11-bit halves in R16G16F
                k[8] = sg->vp.TopLeftX; k[9] = sg->vp.TopLeftY; k[10] = sg->vp.Width; k[11] = sg->vp.Height; k[12] = (float)sg->job;
                k[13] = !g_omdbg && sg->rotation ? -1.f : (float)i; k[14] = g_dv_px;   // omdbg 4: the segment's counter, the px off the camera counted
                if(!g_omdbg && sg->job>=0){
                    k[14]=(float)sg->vertices_per_instance;
                    if(sg->vertices_per_instance){
                        k[3]=(float)g_om_job[sg->job].base;
                        k[13]=(float)sg->start;
                    }
                }
                k[32]=(float)sg->poseHit;
                k[35]=(float)sg->oldPose;
                if(sg->oldPose)k[13]=(float)sg->start;
                ORIG(upd_fn, S_UPD, c)(c, (ID3D11Resource *)g_om_pcb, 0, NULL, k, 0, 0);
            }
            if (memcmp(&curvp, &sg->vp, sizeof curvp)) { curvp = sg->vp; ID3D11DeviceContext_RSSetViewports(c, 1, &curvp); }
            ORIG(d_fn, S_D, c)(c, sg->n, mapped && (sg->vertices_per_instance || sg->oldPose) ? 0 : sg->start);
        }

    UINT nrt = 0;
    for (UINT i = 0; i < 8; i++) if (rtv[i]) nrt = i + 1;
    if (dv) {   // the counter unbound (the game's draws here bind no UAVs), then copied for the readback
        ID3D11UnorderedAccessView *nu = NULL;
        ORIG(omrtuav_fn, S_OMRTUAV, c)(c, 0, NULL, NULL, 2, 1, &nu, NULL);
        dv_frame_end(c);
    }
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, nrt, rtv, dsv, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetBlendState(c, bs, bf, bm);
    ID3D11DeviceContext_RSSetViewports(c, nvp, vp);
    ID3D11DeviceContext_RSSetState(c, rs);
    ID3D11DeviceContext_OMSetDepthStencilState(c, dss, sref);
    ID3D11DeviceContext_VSSetShader(c, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, ps, NULL, 0);
    ID3D11DeviceContext_GSSetShader(c, gs, NULL, 0);
    ID3D11DeviceContext_HSSetShader(c, hs, NULL, 0);
    ID3D11DeviceContext_DSSetShader(c, ds, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(c, il);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, topo);
    ID3D11DeviceContext_IASetVertexBuffers(c, 0, 2, ovb, ostr, ooff);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &srv);
    ID3D11DeviceContext_PSSetShaderResources(c, 2, 1, &ogl);
    if (ogl) ID3D11ShaderResourceView_Release(ogl);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 1, &pcb);
    ORIG(cbs_fn, S_VSCB, c)(c, 0, 1, &vcb);
    if(mapped){
        ID3D11DeviceContext_VSSetShaderResources(c,3,2,oldStreams);
        for(int i=0;i<2;i++)if(oldStreams[i])ID3D11ShaderResourceView_Release(oldStreams[i]);
    }
    ID3D11DeviceContext_VSSetShaderResources(c, 1, 1, &vsrv);
    if (vsrv) ID3D11ShaderResourceView_Release(vsrv);
    for (int i = 0; i < 8; i++) if (rtv[i]) ID3D11RenderTargetView_Release(rtv[i]);
#define REL(x) if (x) (x)->lpVtbl->Release(x)
    REL(dsv); REL(bs); REL(rs); REL(dss); REL(vs); REL(ps); REL(gs); REL(hs); REL(ds); REL(il); REL(srv); REL(pcb); REL(vcb); REL(ovb[0]); REL(ovb[1]);
#undef REL
    g_om_frames++;
}
// once per Present: this frame's objects become last frame's, the bones are kept for the next frame
static void om_frame(void) {
    if (!g_om_ok) return;
    om_save_pools();
    if ((g_frame & 4095) == 0 && g_frame)
        g_log("  animation pools: peak %u, %u copies, %u cross-pool draws, %u unavailable", g_pool_peak, g_pool_copies, g_pool_switch, g_pool_miss);
    int next = g_frame & 1;   // bp_frame has counted the next frame already
    static UINT lw, lh;
    if ((lw && lw != g_rw) || (lh && lh != g_rh)) {   // a new render size: last frame's positions are in other pixels - the camera's motion once
        g_om_n[!next] = 0;
        memset(g_om_head[!next], 0xFF, sizeof g_om_head[!next]);
        memset(g_om_tail[!next], 0xFF, sizeof g_om_tail[!next]);
        memset(g_om_cur[!next], 0xFF, sizeof g_om_cur[!next]);
    }
    lw = g_rw; lh = g_rh;
    g_om_n[next] = 0;
    g_om_iused[next] = 0;
    memset(g_om_head[next], 0xFF, sizeof g_om_head[next]);
    memset(g_om_tail[next], 0xFF, sizeof g_om_tail[next]);
    memcpy(g_om_cur[!next], g_om_head[!next], sizeof g_om_head[!next]);   // last frame's chains, scanned from their start
    g_om_sov += g_om_used / 16.0 * 2 - poseBypassed;
    poseBypassed=0;
    // The GPU sees ordered draws and no readback or inter-frame memcpy.
    if(poses.current){
        ID3D11Buffer *tmp=g_om_so[0];g_om_so[0]=g_om_so[1];g_om_so[1]=tmp;
        ID3D11ShaderResourceView *srv=g_om_so_srv[0];g_om_so_srv[0]=g_om_so_srv[1];g_om_so_srv[1]=srv;
    }
    poses=pose_next(&poses,g_so_bytes,g_om_used);
    if(g_frame && !(g_frame&4095))
        g_log("World 23 pose history: %u reused draws (%u instanced), %u seeded, %u ordinary fallbacks, %llu vertices reused, peak %u KiB, %u saved at instance limit, %u extended poses, %u extended hits",
            poseHits,poseGroups,poseSeeds,poseFallback,poseVertices,posePeak>>10,poseRelief,poseExtra,poseExtraHits);
    g_om_nseg = 0;
    g_om_mapped=0;
    g_om_njob = 0;   // a frame without the motion pass: its jobs point at records the next frame overwrites
    om_budget();
    g_om_used = g_om_used_inst = 0;
    if ((g_frame & 4095) == 0 && g_frame)
        g_log("per-object motion: %u object draws in %u frames (%.1f a frame), %u animated / first-person ones new (camera motion), %u far "
              "(camera motion), %u over the space (%u of them instanced: instance or total limit); instance records copied %u (%u over the space); %u left out for a place another of their kind has; %u unseen (no colour or depth: shadow volumes); %u scope lens draws (the world's motion)", g_om_draws, g_om_frames,
              g_om_frames ? (double)g_om_draws / g_om_frames : 0, g_om_nomatch, g_om_far, g_om_full, g_om_full_inst, g_om_icopies, g_om_ifull, g_om_taken, g_om_unseen, g_lens_draws);
    if ((g_frame & 4095) == 0 && g_frame)
        g_log("  World motion: %u frames at instance limit, %u using borrowed space, %u reordered replays deferred, %u fast matches recovered",
              g_budget_frames, g_borrowed_frames, g_rechecking, g_reacquired);
    if ((g_frame & 4095) == 0 && g_frame)
        g_log("World 23 replay totals: full %u, instance cap %u, segments %u, records %u, rejected %llu MiB per stream, rotation candidates %u, partial instance masks %u, re-paired records %u, nearby animated %u, table fallbacks %u",
            g_total_full,g_instance_full,g_segments_full,g_records_full,g_rejected_bytes>>20,g_rotation_draws,g_partial_jobs,g_om_repaired,g_om_occupants,g_om_map_full);
    if ((g_frame & 4095) == 0 && g_frame && g_om_cls_ok) {
        int ns = 0, nj = 0;
        for (int i = 0; i < 8192; i++) { ns += g_om_sway[i] > g_frame; nj += g_om_jump[i] > g_frame; }
        g_log("  swaying instanced shaders: %d swaying, %d jumping (left out); flag readbacks %u (%u waited for)", ns, nj, g_om_reads, g_om_read_waits);
    }
    if ((g_frame & 4095) == 0 && g_frame)
        for (int i = 0; i < 48 && g_omr[i].vs; i++) {
            char t[300] = "";
            int len = 0;
            for (int r = 0; r < 9; r++) if (g_omr[i].n[r]) len += snprintf(t + len, sizeof t - len, ", %s %u", OMR_WHY[r], g_omr[i].n[r]);
            int vi = om_vs_find(g_omr[i].vs);   // named by its checksum, as the capture's vs_<checksum> files
            g_log("  skinned VS %016llx%s", vi >= 0 && g_omvs[vi].bc ? mc_sum(g_omvs[vi].bc, g_omvs[vi].len) : 0ull, t);
        }
}
// fgbridge.c's motion pass: the camera-locked mask, then the objects' own motion
static int wm_apply(ID3D11Resource *depth, float jx, float jy);
static void om_classify(void) {
    if (!g_om_cls_ok) return;
    ID3D11DeviceContext *c = g_ctx;
    int me = g_frame & 1;
    if (g_om_njob) {
        UINT zero[4] = {0};
        ID3D11DeviceContext_ClearUnorderedAccessViewUint(c, g_om_fuav, zero);
        D3D11_BOX box = {0, 0, 0, (UINT)(g_om_njob * sizeof(OmJob)), 1, 1};
        ORIG(upd_fn, S_UPD, c)(c, (ID3D11Resource *)g_om_jb, 0, &box, g_om_job, 0, 0);
        ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
        ID3D11ShaderResourceView *osrv[3] = {0};
        ID3D11UnorderedAccessView *ouav = NULL;
        ID3D11DeviceContext_CSGetShader(c, &ocs, oci, &onci);
        ID3D11DeviceContext_CSGetShaderResources(c, 0, 3, osrv);
        ID3D11DeviceContext_CSGetUnorderedAccessViews(c, 0, 1, &ouav);
        ID3D11ShaderResourceView *srv[3] = {g_om_jsrv, g_om_isrv[me], g_om_isrv[!me]};
        ID3D11DeviceContext_CSSetShader(c, g_om_cs, NULL, 0);
        ID3D11DeviceContext_CSSetShaderResources(c, 0, 3, srv);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(c, 0, 1, &g_om_fuav, NULL);
        ID3D11DeviceContext_Dispatch(c, (UINT)g_om_njob, 1, 1);
        ID3D11ShaderResourceView *nsrv[3] = {0};
        ID3D11UnorderedAccessView *nuav = NULL;
        ID3D11DeviceContext_CSSetShaderResources(c, 0, 3, nsrv);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(c, 0, 1, &nuav, NULL);
        ID3D11DeviceContext_CSSetShader(c, ocs, onci ? oci : NULL, onci);
        ID3D11DeviceContext_CSSetShaderResources(c, 0, 3, osrv);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(c, 0, 1, &ouav, NULL);
        if (ocs) ID3D11ComputeShader_Release(ocs);
        for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
        for (int i = 0; i < 3; i++) if (osrv[i]) ID3D11ShaderResourceView_Release(osrv[i]);
        if (ouav) ID3D11UnorderedAccessView_Release(ouav);
        int w = (int)(g_frame % OM_FLST);
        D3D11_BOX prefix={0,0,0,OM_FLN*4,1,1};
        ID3D11DeviceContext_CopySubresourceRegion(c,(ID3D11Resource*)g_om_flst[w],0,0,0,0,(ID3D11Resource*)g_om_flag,0,&prefix);
        g_om_flst_frame[w] = g_frame;
        for(int i=0;i<g_om_njob;i++){
            UINT n=g_om_job[i].n;
            g_om_records[w][i]=n;
        }
        memcpy(g_om_flst_jid[w], g_om_jid, (size_t)g_om_njob * sizeof(unsigned));
        g_om_flst_njob[w] = (unsigned)g_om_njob;
        g_om_njob = 0;
    }
    for (int age = OM_FLST-1; age >= 0; age--) {
        int k=(int)((g_frame-(unsigned)age)%OM_FLST);   // Earlier frames' flags, without waiting for the GPU (waited for once 30 frames old)
        if (!g_om_flst_frame[k] || g_frame - g_om_flst_frame[k] < 2) continue;
        D3D11_MAPPED_SUBRESOURCE m;
        int old = g_frame - g_om_flst_frame[k] > 30;
        if (FAILED(ID3D11DeviceContext_Map(c, (ID3D11Resource *)g_om_flst[k], 0, D3D11_MAP_READ, old ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) continue;
        g_om_reads++; g_om_read_waits += old;
        const UINT *f = (const UINT *)m.pData;
        for (int i = 0; i < 8192; i++) {
            if (f[i] & 1) g_om_sway[i] = g_frame + 240;
            if (f[i] & 2) g_om_jump[i] = g_frame + 240;
            float r, mm;
            memcpy(&r, &f[8192 + i], 4); memcpy(&mm, &f[16384 + i], 4);
            if (r > g_om_rmax[i]) g_om_rmax[i] = r;
            if (mm > g_om_mmax[i]) g_om_mmax[i] = mm;
        }
        g_om_repaired+=f[OM_RECOVERED];
        g_om_occupants+=f[OM_NEAR_RECOVERED];
        for(unsigned i=0;i<g_om_flst_njob[k];i++)g_om_badjobs+=f[OM_BAD+i]!=0;
        for (unsigned i = 0; i < g_om_flst_njob[k]; i++) {   // each job's draw: its sway on screen
            unsigned id = g_om_flst_jid[k][i], ix = id & 65535;
            if (!id) continue;   // a skinned draw's job (only the left-out check)
            unsigned bad=f[OM_BAD+i],n=g_om_records[k][i];
            if(bad && bad<n)g_partial_jobs++;
            g_reject_id[ix] = bad && bad==n ? id : 0;
            g_reject_frame[ix] = g_frame;
            float px;
            memcpy(&px, &f[OM_PIX+i], 4);
            g_om_pxid[ix] = id; g_om_px[ix] = px; g_om_pxf[ix] = g_frame;
        }
        g_om_swayjobs += f[OM_STATS]; g_om_jumpjobs += f[OM_STATS+1];
        ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)g_om_flst[k], 0);
        g_om_flst_frame[k] = 0;
    }
}
static int om_cls_init(void) {   // the compute pass of om_classify (off if anything fails: rigid instanced draws keep the camera's vectors)
    typedef HRESULT(WINAPI * comp_fn)(LPCVOID, SIZE_T, LPCSTR, const void *, void *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
    comp_fn comp = (comp_fn)(void *)GetProcAddress(LoadLibraryExA("d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32), "D3DCompile");
    ID3DBlob *cb = NULL;
    D3D11_BUFFER_DESC jd = {OM_MAX * sizeof(OmJob), D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(OmJob)};
    D3D11_BUFFER_DESC fd = {OM_GPU_WORDS * 4, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
    D3D11_BUFFER_DESC sd = {OM_FLN * 4, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
    D3D11_SHADER_RESOURCE_VIEW_DESC jv = {DXGI_FORMAT_UNKNOWN, D3D11_SRV_DIMENSION_BUFFER, {{0}}};
    jv.Buffer.FirstElement = 0; jv.Buffer.NumElements = OM_MAX;
    D3D11_SHADER_RESOURCE_VIEW_DESC rv = {DXGI_FORMAT_R32_TYPELESS, D3D11_SRV_DIMENSION_BUFFEREX, {{0}}};
    rv.BufferEx.FirstElement = 0; rv.BufferEx.NumElements = OM_INST_BYTES / 4; rv.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uv = {DXGI_FORMAT_R32_TYPELESS, D3D11_UAV_DIMENSION_BUFFER, {{0}}};
    uv.Buffer.FirstElement = 0; uv.Buffer.NumElements = OM_GPU_WORDS; uv.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    D3D11_SHADER_RESOURCE_VIEW_DESC fv = {DXGI_FORMAT_R32_TYPELESS, D3D11_SRV_DIMENSION_BUFFEREX, {{0}}};
    fv.BufferEx.FirstElement = 0; fv.BufferEx.NumElements = OM_GPU_WORDS; fv.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    int ok = comp && SUCCEEDED(comp(om_record_cs, sizeof om_record_cs - 1, "omcls", NULL, NULL, "cs", "cs_5_0", 0, 0, &cb, NULL)) &&
             SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev, ID3D10Blob_GetBufferPointer(cb), ID3D10Blob_GetBufferSize(cb), NULL, &g_om_cs)) &&
             SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &jd, NULL, &g_om_jb)) &&
             SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_om_jb, &jv, &g_om_jsrv)) &&
             SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_om_inst[0], &rv, &g_om_isrv[0])) &&
             SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_om_inst[1], &rv, &g_om_isrv[1])) &&
             SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &fd, NULL, &g_om_flag)) &&
             SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev, (ID3D11Resource *)g_om_flag, &uv, &g_om_fuav)) &&
             SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_om_flag, &fv, &g_om_fsrv)) &&
             SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &sd, NULL, &g_om_flst[0]));
    for (int i = 1; ok && i < OM_FLST; i++) ok = SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &sd, NULL, &g_om_flst[i]));
    if (cb) ID3D10Blob_Release(cb);
    if (ok) { UINT zero[4] = {0}; ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_ctx, g_om_fuav, zero); }
    g_log("per-object motion: swaying instanced plants %s", ok ? "found on the GPU (grass, bushes)" : "NOT tracked (compute pass not made): they keep the camera's motion");
    return ok;
}
// the camera's reprojection for om_own, as fgbridge.c's camera pass builds it from the vp handed over
static int inv4d(const double m[16], double o[16]) {
    double a[4][8];
    for (int i = 0; i < 4; i++) for (int j = 0; j < 8; j++) a[i][j] = j < 4 ? m[i * 4 + j] : (j - 4 == i);
    for (int c = 0; c < 4; c++) {
        int r = c;
        for (int i = c + 1; i < 4; i++) if (fabs(a[i][c]) > fabs(a[r][c])) r = i;
        if (fabs(a[r][c]) < 1e-30) return 0;
        for (int j = 0; j < 8; j++) { double t = a[c][j]; a[c][j] = a[r][j]; a[r][j] = t; }
        double d = a[c][c];
        for (int j = 0; j < 8; j++) a[c][j] /= d;
        for (int i = 0; i < 4; i++) if (i != c) { double f = a[i][c]; for (int j = 0; j < 8; j++) a[i][j] -= f * a[c][j]; }
    }
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) o[i * 4 + j] = a[i][j + 4];
    return 1;
}
// Reproject three near-plane points to catch translation along the view axis as well as sideways drift.
static double camera_error(const double inv[16], const double vp[16]) {
    double worst = 0;
    for (int i = 0; i < 3; i++) {
        double x = i == 1 ? .5 : 0, y = i == 2 ? .5 : 0, clip[4] = {0};
        for (int j = 0; j < 4; j++) {
            double t = inv[4*j] * x + inv[4*j+1] * y + inv[4*j+3];
            for (int r = 0; r < 4; r++) clip[r] += vp[4*r+j] * t;
        }
        if (!(clip[3] > 1e-8) || !isfinite(clip[0]) || !isfinite(clip[1]) || !isfinite(clip[3])) return HUGE_VAL;
        worst = fmax(worst, fmax(fabs(clip[0]/clip[3]-x), fabs(clip[1]/clip[3]-y)));
    }
    return worst;
}
static int scene_camera(const ProjKey *k, float vp[16]) {
    const ViewSamples *v = &g_views[k - g_pk];
    if (g_motion_mode == MOTION_WORLD && v->count >= 4) {
        // Require all four earlier samples to agree with the newest of them.
        // Never average cameras or use last frame's view across a cut.
        unsigned newest = (v->count - 1) % 4;
        double inv[16];
        if (arma_vp(k->proj, v->prior[newest], vp) && inv4d(g_vpd, inv)) {
            int agree = 1;
            for (unsigned i = 0; i < 4; i++) if (i != newest &&
                (!arma_vp(k->proj, v->prior[i], vp) || camera_error(inv, g_vpd) > .004)) { agree = 0; break; }
            if (agree && (!arma_vp(k->proj, k->view, vp) || camera_error(inv, g_vpd) > .02)) {
                g_camera_outliers++;
                return arma_vp(k->proj, v->prior[newest], vp);
            }
        }
    }
    return arma_vp(k->proj, k->view, vp);
}
// vp: arma_vp's double one - rounded to float at Arma's ~6,500 units it put a still object 0.3-0.5 px off the camera's
// motion, over OM_SUBPX: nothing was ever skipped as still and ~1,000 passes ran a frame (DLSS_LOG 72)
static void om_vp_note(const double vp[16]) {
    double inv[16];
    int have = g_om_vp_frame == g_frame - 1 && inv4d(vp, inv);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double t = 0;
            for (int k = 0; k < 4; k++) t += (have ? g_om_vp_prev[i * 4 + k] : vp[i * 4 + k]) * (have ? inv[k * 4 + j] : 0);
            g_om_reproj[i * 4 + j] = have ? (float)t : (float)(i == j);
        }
    memcpy(g_om_vp_prev, vp, sizeof g_om_vp_prev);
    g_om_vp_frame = g_frame;
}
static void om_own(void) {   // after om_apply: each segment's own motion, read back later into the verdict table
    if (!g_om_own_ok || !g_om_nseg) return;
    ID3D11DeviceContext *c = g_ctx;
    static struct { UINT start, n, locked, pad; } sg[OM_MAX];
    for (int i = 0; i < g_om_nseg; i++) { sg[i].start = g_om_seg[i].start; sg[i].n = g_om_seg[i].n; sg[i].locked = g_om_seg[i].locked || !g_om_seg[i].id || (g_omdbg && g_omdbg != 4); sg[i].pad = g_om_seg[i].oldPose ? g_om_seg[i].oldPose : sg[i].start; }
    D3D11_BOX box = {0, 0, 0, (UINT)(g_om_nseg * 16), 1, 1};
    ORIG(upd_fn, S_UPD, c)(c, (ID3D11Resource *)g_om_own_sb, 0, &box, sg, 0, 0);
    float k[20];
    memcpy(k, g_om_reproj, 64);
    k[16] = (float)g_rw; k[17] = (float)g_rh; k[18] = (float)g_om_nseg; k[19] = 0;
    ORIG(upd_fn, S_UPD, c)(c, (ID3D11Resource *)g_om_own_cb, 0, NULL, k, 0, 0);
    UINT zero[4] = {0};
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(c, g_om_own_uav, zero);
    ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
    ID3D11ShaderResourceView *osrv[3] = {0}; ID3D11UnorderedAccessView *ouav = NULL; ID3D11Buffer *ocb = NULL;
    ID3D11DeviceContext_CSGetShader(c, &ocs, oci, &onci);
    ID3D11DeviceContext_CSGetShaderResources(c, 0, 3, osrv);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(c, 0, 1, &ouav);
    ID3D11DeviceContext_CSGetConstantBuffers(c, 0, 1, &ocb);
    ID3D11ShaderResourceView *srv[3] = {g_om_own_ssrv, g_om_so_srv[0], g_om_so_srv[1]};
    ID3D11DeviceContext_CSSetShader(c, g_om_own_cs, NULL, 0);
    ID3D11DeviceContext_CSSetShaderResources(c, 0, 3, srv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c, 0, 1, &g_om_own_uav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(c, 0, 1, &g_om_own_cb);
    ID3D11DeviceContext_Dispatch(c, (UINT)g_om_nseg, 1, 1);
    ID3D11ShaderResourceView *nsrv[3] = {0};
    ID3D11UnorderedAccessView *nuav = NULL;
    ID3D11DeviceContext_CSSetShaderResources(c, 0, 3, nsrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c, 0, 1, &nuav, NULL);
    ID3D11DeviceContext_CSSetShader(c, ocs, onci ? oci : NULL, onci);
    ID3D11DeviceContext_CSSetShaderResources(c, 0, 3, osrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c, 0, 1, &ouav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(c, 0, 1, &ocb);
    if (ocs) ID3D11ComputeShader_Release(ocs);
    for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
    for (int i = 0; i < 3; i++) if (osrv[i]) ID3D11ShaderResourceView_Release(osrv[i]);
    if (ouav) ID3D11UnorderedAccessView_Release(ouav);
    if (ocb) ID3D11Buffer_Release(ocb);
    int w = (int)(g_frame % 8);
    ID3D11DeviceContext_CopyResource(c, (ID3D11Resource *)g_om_own_st[w], (ID3D11Resource *)g_om_own_buf);
    for (int i = 0; i < g_om_nseg; i++) g_om_own_id[w][i] = sg[i].locked ? 0 : g_om_seg[i].id;
    g_om_own_n[w] = (unsigned)g_om_nseg;
    g_om_own_frame[w] = g_frame;
}
static void om_own_read(void) {   // earlier frames' measures (2+ frames old) into the verdict table, without waiting
    if (!g_om_own_ok) return;
    for (int k = 0; k < 8; k++) {
        if (!g_om_own_frame[k] || g_frame - g_om_own_frame[k] < 2) continue;
        D3D11_MAPPED_SUBRESOURCE m;
        int old = g_frame - g_om_own_frame[k] > 30;
        if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_om_own_st[k], 0, D3D11_MAP_READ, old ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) continue;
        const UINT *f = (const UINT *)m.pData;
        for (unsigned i = 0; i < g_om_own_n[k]; i++) {
            unsigned id = g_om_own_id[k][i], ix = id & 65535;
            if (!id) continue;
            float px;
            memcpy(&px, &f[i], 4);
            // a draw seen in several segments: the largest
            if (g_om_pxid[ix] == id && g_om_pxf[ix] == g_frame && g_om_px[ix] > px) continue;
            g_om_pxid[ix] = id; g_om_px[ix] = px; g_om_pxf[ix] = g_frame;
        }
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_om_own_st[k], 0);
        g_om_own_frame[k] = 0;
    }
}
static int om_own_init(void) {
    static const char hlsl[] =
        "struct S { uint start, n, skip, pad_; };\n"
        "StructuredBuffer<S> segs : register(t0);\n"
        "Buffer<float4> cur : register(t1);\n"
        "Buffer<float4> prev : register(t2);\n"
        "cbuffer B : register(b0) { row_major float4x4 reproj; float2 size; float nseg, pad_; };\n"
        "RWByteAddressBuffer own : register(u0);\n"
        // a vertex's own motion: where it was minus where the camera alone would have taken its current place (render px)
        "[numthreads(64, 1, 1)] void cs(uint3 g : SV_GroupID, uint t : SV_GroupIndex) {\n"
        "  S sg = segs[g.x]; if (sg.skip) return; float mx = 0;\n"
        "  for (uint i = t; i < sg.n; i += 64) {\n"
        "    float4 c = cur[sg.start + i], q = prev[sg.pad_ + i];\n"
        "    if (c.w <= 1e-4 || q.w <= 1e-4) continue;\n"
        "    float4 p = mul(reproj, float4(c.xyz / c.w, 1)); if (p.w <= 1e-6) continue;\n"
        "    float2 d = (q.xy / q.w - p.xy / p.w) * size * 0.5; mx = max(mx, length(d)); }\n"
        "  uint o; own.InterlockedMax(g.x * 4, asuint(mx), o); }\n";
    typedef HRESULT(WINAPI * comp_fn)(LPCVOID, SIZE_T, LPCSTR, const void *, void *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
    comp_fn comp = (comp_fn)(void *)GetProcAddress(LoadLibraryExA("d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32), "D3DCompile");
    ID3DBlob *cb = NULL;
    D3D11_BUFFER_DESC sd = {OM_MAX * 16, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16};
    D3D11_BUFFER_DESC ob = {OM_MAX * 4, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
    D3D11_BUFFER_DESC st = {OM_MAX * 4, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
    D3D11_BUFFER_DESC kd = {80, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    D3D11_SHADER_RESOURCE_VIEW_DESC sv = {DXGI_FORMAT_UNKNOWN, D3D11_SRV_DIMENSION_BUFFER, {{0}}};
    sv.Buffer.FirstElement = 0; sv.Buffer.NumElements = OM_MAX;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uv = {DXGI_FORMAT_R32_TYPELESS, D3D11_UAV_DIMENSION_BUFFER, {{0}}};
    uv.Buffer.FirstElement = 0; uv.Buffer.NumElements = OM_MAX; uv.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    int ok = comp && SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "omown", NULL, NULL, "cs", "cs_5_0", 0, 0, &cb, NULL)) &&
             SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev, ID3D10Blob_GetBufferPointer(cb), ID3D10Blob_GetBufferSize(cb), NULL, &g_om_own_cs)) &&
             SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &sd, NULL, &g_om_own_sb)) &&
             SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_om_own_sb, &sv, &g_om_own_ssrv)) &&
             SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &ob, NULL, &g_om_own_buf)) &&
             SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev, (ID3D11Resource *)g_om_own_buf, &uv, &g_om_own_uav)) &&
             SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &kd, NULL, &g_om_own_cb));
    for (int i = 0; ok && i < 8; i++) ok = SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &st, NULL, &g_om_own_st[i]));
    if (cb) ID3D10Blob_Release(cb);
    g_log("per-object motion: still objects (own motion under %.2f px) %s", OM_SUBPX, ok ? "skipped, measured again every 15 frames" : "NOT measured: always drawn");
    return ok;
}
// Capture frames (motioncap): every segment's stream-out positions, this frame's and last frame's, for tools/socheck.py
// (DLSS_LOG 52): a draw's "last frame" positions must equal what its paired draw got as "this frame" one frame before -
// same vertices, constants and bones. mvcap\so_<k>_f<i>.bin: u32 'SOD1', frame, segments, bytes used, render w, h; per
// segment u32 id, start, n, locked, skinned, instanced, u64 VS checksum; then the current positions, then the previous
// (float4 clip each, bytes used each).
static ID3D11Buffer *g_so_st[2];
static void om_so_dump(void) {
    if (!g_mcf || !g_om_nseg || !g_om_used) return;
    if (!g_so_st[0]) {
        D3D11_BUFFER_DESC d = {g_so_bytes, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
        for (int i = 0; i < 2; i++) if (FAILED(ID3D11Device_CreateBuffer(g_dev, &d, NULL, &g_so_st[i]))) { g_so_st[i] = NULL; return; }
    }
    D3D11_BOX box = {0, 0, 0, g_om_used, 1, 1};
    for (int i = 0; i < 2; i++) ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)g_so_st[i], 0, 0, 0, 0, (ID3D11Resource *)g_om_so[i], 0, &box);
    D3D11_MAPPED_SUBRESOURCE m[2];
    if (FAILED(ORIG(map_fn, S_MAP, g_ctx)(g_ctx, (ID3D11Resource *)g_so_st[0], 0, D3D11_MAP_READ, 0, &m[0]))) return;
    if (FAILED(ORIG(map_fn, S_MAP, g_ctx)(g_ctx, (ID3D11Resource *)g_so_st[1], 0, D3D11_MAP_READ, 0, &m[1]))) {
        ORIG(unmap_fn, S_UNMAP, g_ctx)(g_ctx, (ID3D11Resource *)g_so_st[0], 0); return;
    }
    wchar_t p[MAX_PATH];
    _snwprintf(p, MAX_PATH, L"%ls\\mvcap\\so_%d_f%d.bin", g_dir, g_mc_k, g_mc_fi);
    FILE *f = _wfopen(p, L"wb");
    if (f) {
        unsigned h[6] = {0x31444F53u /* "SOD1" */, g_frame, (unsigned)g_om_nseg, g_om_used, g_rw, g_rh};
        fwrite(h, 4, 6, f);
        for (int i = 0; i < g_om_nseg; i++) {
            const OmSeg *sg = &g_om_seg[i];
            unsigned r[6] = {sg->id, sg->start, sg->n, (unsigned)sg->locked, (unsigned)sg->skinned, (unsigned)sg->inst};
            fwrite(r, 4, 6, f);
            fwrite(&sg->vsum, 8, 1, f);
        }
        fwrite(m[0].pData, 1, g_om_used, f);
        fwrite(m[1].pData, 1, g_om_used, f);
        fclose(f);
    }
    for (int i = 0; i < 2; i++) ORIG(unmap_fn, S_UNMAP, g_ctx)(g_ctx, (ID3D11Resource *)g_so_st[i], 0);
}
// A draw paired far (no last-frame object of its kind within 20 cm) whose taken place has another object of its kind this
// frame (within 20 cm): that place was the other one's - this draw's own was missing last frame (Arma leaves an object out
// of a frame now and then). Crates 0.97 m apart took each other's place once a second: 115 px vectors, frame generation
// drew a second crate (DLSS_LOG 54). Left out (the camera's motion), with a new id.
static void om_taken(void) {
    int me = g_frame & 1;
    for (int i = 0; i < g_om_nseg; i++) {
        OmSeg *sg = &g_om_seg[i];
        if (sg->locked || sg->pd * sg->pd < OM_PAIR_NEAR) continue;
        const OmObj *o = &g_om_obj[me][sg->oi];
        for (int k = g_om_head[me][sg->h]; k >= 0; k = g_om_obj[me][k].next) {
            const OmObj *q = &g_om_obj[me][k];
            if (k == sg->oi || !om_same_mesh(q,o)) continue;
            float dx = q->t[0] - sg->pt[0], dy = q->t[1] - sg->pt[1], dz = q->t[2] - sg->pt[2];
            if (dx * dx + dy * dy + dz * dz < OM_PAIR_NEAR) {
                sg->taken = 1; sg->id = 0;   // id 0: no own-motion verdict from it
                g_om_obj[me][sg->oi].id = ++g_om_nextid;
                g_om_taken++;
                break;
            }
        }
    }
}
static int motion_pass(ID3D11Resource *depth, float jx, float jy) {
    for (int i = 0; i < g_om_nring; i++) om_ring_flush(&g_om_ring[i]);   // this frame's records, before they are compared
    om_taken();
    om_classify();
    om_own_read();
    // the probe: the motion vectors after each stage - the camera's (fgbridge.c), the camera-locked mask's, the objects'
    ID3D11Texture2D *pmv = g_mcf && g_mc_probe ? fgb_mv_texture() : NULL;
    wchar_t pn[16];
    if (pmv) { _snwprintf(pn, 16, L"mvcam_f%d", g_mc_fi); mc_tex((ID3D11Resource *)pmv, pn); }
    if (g_wm_ok) wm_apply(depth, jx, jy);
    if (pmv) { _snwprintf(pn, 16, L"mvwm_f%d", g_mc_fi); mc_tex((ID3D11Resource *)pmv, pn); }
    // Snapshot after the optic/weapon mask, so its motion is never a donor.
    int repair = g_motion_mode == MOTION_WORLD && g_om_ok && g_om_nseg && !g_omdbg;
    if (repair) fgb_fill_begin();
    om_apply();
    if (quick_left && fgb_mv_texture()) mc_tex((ID3D11Resource *)fgb_mv_texture(),L"mvBeforeFill");
    if (pmv) { _snwprintf(pn, 16, L"mvom_f%d", g_mc_fi); mc_tex((ID3D11Resource *)pmv, pn); }
    om_so_dump();
    om_own();
    return repair;
}
static int wm_init(void) {
    static const char hlsl[] =
        "float mask(float4 p : SV_Position) : SV_Target { return p.z; }\n"   // only the position: links with any game vertex shader
        "float lensmask(float4 p : SV_Position) : SV_Target { return -p.z; }\n"   // the lens: its depth negated (MIN: it wins)
        WORLD_DEPTH_HLSL
        "cbuffer L : register(b0) { row_major float4x4 rp; float2 size; float2 jit; float4 lmo; };\n"
        "Texture2D<float> m : register(t0);\n"
        "Texture2D<float> dep : register(t1);\n"
        "Texture2D<float4> lu : register(t2);\n"   // the lens map: u, v, 1 through the lens (DLSS_LOG 64)
        "Texture2D<float4> lv : register(t3);\n"
        "Texture2D<float4> l1 : register(t4);\n"
        "Texture2D<float4> l0 : register(t5);\n"
        "Texture2D<float> wdp : register(t6);\n"   // the world's depth before the gun
        "Texture2D<float4> gla : register(t7);\n"   // the gun layer (render size): its alpha the coverage - 2 opaque, up to 1 glass
        // the scene pixel this lens pixel shows (render px, its centre), 0: none (not the lens, or its reticle there)
        "float2 lsrc(int2 q) { float4 a = l1.Load(int3(q, 0)); float z = l0.Load(int3(q, 0)).g, o = a.g - z; if (a.a <= 0.01 || o < 0.02) return 0;\n"
        "  return float2(lu.Load(int3(q, 0)).g - z, lv.Load(int3(q, 0)).g - z) / o * size; }\n"
        "RWTexture2D<float2> mv : register(u0);\n"
        "RWTexture2D<float> dz : register(u1);\n"   // the depth DLSS gets: behind a scope's glass the world's (DLSS_LOG 66)
        // the camera-locked draw is the visible surface: its depth is the scene's within 2 steps of 24 bits (a hidden
        // one - Arma's sky dome under a near-plane projection, behind everything - zeroed the whole screen's camera motion)
        "[numthreads(8, 8, 1)] void apply(uint3 id : SV_DispatchThreadID) {\n"
        "  float z = m.Load(int3(id.xy, 0)), d = dep.Load(int3(id.xy, 0));\n"
        // a see-through glass the visible surface (the gun layer's alpha up to 1: RHS 3D's eyepiece, the gun's depth over
        // the whole lens): RHS 3D moves Arma's main camera onto the scope (useModelOptics 0, memoryPointCamera
        // "opticview_3d"), so the lens is the world through it - the camera's motion at the world's depth behind the glass
        // (the depth before the gun). The camera pass took the glass's depth (0.0095): 10-184 px a frame walking where the
        // lens moved 0-2; at the world's depth within ~1 px in 35 frames (the probe, DLSS_LOG 66). Whether or not the
        // camera-locked mask matched there (in game it did not: the rule under it never ran). Its rim (the vignette, fixed
        // to the scope and so to the camera): toward 0 as the glass turns solid
        // shortcut: things moving on their own behind the glass get the camera's motion only (the per-object pass tests the glass's depth)
        // Only the lens's window: glass 6 px all round (thin rings of the scope's rim - its body, not a window - gave DLSS the
        // world there: a red rim lower right, a black patch on the left, in game) and short of solid (alpha 0.8: the dark
        // vignette fixed to the scope); the rest as before (camera-locked: 0, its own depth)
        "  if (lmo.y > 0 && id.x < (uint)size.x && id.y < (uint)size.y) { float ga = gla.Load(int3(id.xy, 0)).a;\n"
        "    bool win = ga > 0.004 && ga <= 0.8;\n"
        "    for (int e = 0; e < 4 && win; e++) { int2 o = int2(e == 0 ? 6 : e == 1 ? -6 : 0, e == 2 ? 6 : e == 3 ? -6 : 0); float gn = gla.Load(int3(int2(id.xy) + o, 0)).a; win = gn > 0.004 && gn <= 1; }\n"
        "    if (win) {\n"
        "    float2 c = float2(id.xy) + 0.5 - jit, n = float2(c.x / size.x * 2 - 1, 1 - c.y / size.y * 2);\n"
        "    float worldRaw=wdp.Load(int3(id.xy,0)); if(inHand(worldRaw,lmo.zw)){mv[id.xy]=0;return;} float wz = clipDepth(worldRaw,lmo.zw); float4 w = mul(rp, float4(n, wz, 1)); w.xy = w.w > 1e-6 ? w.xy / w.w : n;\n"
        "    dz[id.xy] = wz;\n"
        "    mv[id.xy] = (float2((w.x * 0.5 + 0.5) * size.x, (0.5 - w.y * 0.5) * size.y) - c) * saturate((1 - ga) * 2); return; }\n"
        // the rest of the glass (its rim rings, the dark vignette): the gun's, still - the camera-locked rule below never
        // matches under the glass in game, so they fell to the camera's motion: 2-10 px a frame on a rim standing still,
        // DLSS dragging it (the rim flickered 5-11 against native's 1-3, the probe)
        "    if (ga > 0.004 && ga <= 1) { mv[id.xy] = 0; return; } }\n"
        // A camera-locked sky dome writes the far clear value. It follows
        // eye rotation. The camera pass has also already separated the
        // hand projection and matched its motion where possible.
        "  if (z >= 0) { if (lmo.z>0 && (d>=lmo.w-2./16777215. || inHand(d,lmo.zw))) return; if (z < 1.5 && abs(d - z) <= 2.0 / 16777215) mv[id.xy] = 0; return; }\n"
        "  if (abs(d + z) > 2.0 / 16777215 || id.x >= (uint)size.x || id.y >= (uint)size.y) return;\n"
        "  float2 cur = float2(id.xy) + 0.5 - jit, ndc = float2(cur.x / size.x * 2 - 1, 1 - cur.y / size.y * 2);\n"
        "  float4 q = mul(rp, float4(ndc, 0.9999, 1)); q.xy = q.w > 1e-6 ? q.xy / q.w : ndc;\n"
        "  float2 mvl = float2((q.x * 0.5 + 0.5) * size.x, (0.5 - q.y * 0.5) * size.y) - cur;\n"   // without a map: far scenery
        "  float2 s0 = lmo.x > 0 ? lsrc(int2(id.xy)) : 0;\n"
        "  if (s0.x > 0 && s0.y > 0 && s0.x < size.x && s0.y < size.y) {\n"
        // the mapping's derivative from the neighbours (forward, or backward at the lens's edge)
        "    float2 sx = lsrc(int2(id.xy) + int2(1, 0)), sy = lsrc(int2(id.xy) + int2(0, 1)); float fx = 1, fy = 1;\n"
        "    if (sx.x <= 0) { sx = lsrc(int2(id.xy) - int2(1, 0)); fx = -1; }\n"
        "    if (sy.x <= 0) { sy = lsrc(int2(id.xy) - int2(0, 1)); fy = -1; }\n"
        "    float2 jx = (sx - s0) * fx, jy = (sy - s0) * fy; float det = jx.x * jy.y - jy.x * jx.y;\n"
        "    if (sx.x > 0 && sy.x > 0 && abs(det) > 1e-6) {\n"
        // the world there: its depth before the gun, the camera's motion (the scene's centre convention: minus the jitter)
        "      float2 sc = s0 - jit, sn = float2(sc.x / size.x * 2 - 1, 1 - sc.y / size.y * 2);\n"
        "      float4 w = mul(rp, float4(sn, clipDepth(wdp.Load(int3(int2(s0), 0)),lmo.zw), 1)); w.xy = w.w > 1e-6 ? w.xy / w.w : sn;\n"
        "      float2 mw = float2((w.x * 0.5 + 0.5) * size.x, (0.5 - w.y * 0.5) * size.y) - sc;\n"
        "      mvl = float2(jy.y * mw.x - jy.x * mw.y, -jx.y * mw.x + jx.x * mw.y) / det; } }\n"
        "  mv[id.xy] = all(abs(mvl) <= size) ? mvl : 0; }\n";
    typedef HRESULT(WINAPI * comp_fn)(LPCVOID, SIZE_T, LPCSTR, const void *, void *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
    comp_fn comp = (comp_fn)(void *)GetProcAddress(LoadLibraryExA("d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32), "D3DCompile");
    ID3DBlob *pb = NULL, *cb = NULL;
    D3D11_TEXTURE2D_DESC td = {g_live_w, g_live_h, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                               D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_DEPTH_STENCIL_DESC dsd = {0};   // depth and stencil off
    D3D11_BUFFER_DESC wcb = {96, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ID3D11Texture2D *mv = fgb_mv_texture();
    g_wm_ok = comp && mv && SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "wm", NULL, NULL, "mask", "ps_5_0", 0, 0, &pb, NULL)) &&
              SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "wm", NULL, NULL, "apply", "cs_5_0", 0, 0, &cb, NULL)) &&
              SUCCEEDED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_wm_ps)) &&
              (ID3D10Blob_Release(pb), pb = NULL, SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "wm", NULL, NULL, "lensmask", "ps_5_0", 0, 0, &pb, NULL))) &&
              SUCCEEDED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_wm_lps)) &&
              SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &wcb, NULL, &g_wm_cb)) &&
              SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev, ID3D10Blob_GetBufferPointer(cb), ID3D10Blob_GetBufferSize(cb), NULL, &g_wm_cs)) &&
              SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_wm)) &&
              SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_wm, NULL, &g_wm_rtv)) &&
              SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_wm, NULL, &g_wm_srv)) &&
              SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev, (ID3D11Resource *)mv, NULL, &g_wm_mv_uav)) &&
              SUCCEEDED(ID3D11Device_CreateDepthStencilState(g_dev, &dsd, &g_wm_dss));
    if (g_wm_ok) {   // the nearest camera-locked surface per pixel; cleared to 2 (none)
        D3D11_BLEND_DESC bd = {0};
        bd.RenderTarget[0].BlendEnable = TRUE;
        bd.RenderTarget[0].SrcBlend = bd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE; bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_MIN;
        bd.RenderTarget[0].SrcBlendAlpha = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_MIN;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        g_wm_ok = SUCCEEDED(ID3D11Device_CreateBlendState(g_dev, &bd, &g_wm_bs));
        static const FLOAT none[4] = {2, 2, 2, 2};
        if (g_wm_ok) ID3D11DeviceContext_ClearRenderTargetView(g_ctx, g_wm_rtv, none);
    }
    if (g_wm_ok) {   // the gun layer's targets: HDR colour, depth (+ stencil: the game's depth states may use it), output size
        D3D11_TEXTURE2D_DESC cd = td, dd = td;
        cd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; cd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        dd.Format = DXGI_FORMAT_R24G8_TYPELESS; dd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DEPTH_STENCIL;
        D3D11_DEPTH_STENCIL_VIEW_DESC dv = {DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_DSV_DIMENSION_TEXTURE2D, 0, {{0}}};
        D3D11_SHADER_RESOURCE_VIEW_DESC sv = {DXGI_FORMAT_R24_UNORM_X8_TYPELESS, D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {0, 1}};
        g_gl_ok = 1;
        for (int i = 0; i < 2 && g_gl_ok; i++)
            g_gl_ok = SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &cd, NULL, &g_glc[i])) &&
                      SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_glc[i], NULL, &g_glc_rtv[i])) &&
                      SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_glc[i], NULL, &g_glc_srv[i])) &&
                      SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &dd, NULL, &g_gld[i])) &&
                      SUCCEEDED(ID3D11Device_CreateDepthStencilView(g_dev, (ID3D11Resource *)g_gld[i], &dv, &g_gld_dsv[i])) &&
                      SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_gld[i], &sv, &g_gld_srv[i]));
        g_log("frame bridge: gun layer (the gun drawn at the output size over DLSS, kept out of frame generation) %s", g_gl_ok ? "on" : "NOT available");
        D3D11_TEXTURE2D_DESC ld = td;   // the lens map: u, v, 1 through the lens (RGBA32F: a render pixel's position)
        ld.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; ld.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        g_lm_ok = 1;
        for (int i = 0; i < 6 && g_lm_ok; i++)
            g_lm_ok = SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &ld, NULL, &g_lm[i])) &&
                      SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_lm[i], NULL, &g_lm_rtv[i])) &&
                      SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_lm[i], NULL, &g_lm_srv[i]));
        g_log("frame bridge: the scope lens's exact motion (its mapping drawn) %s", g_lm_ok ? "on" : "NOT available");
    }
    if (pb) ID3D10Blob_Release(pb);
    if (cb) ID3D10Blob_Release(cb);
    om_init();
    if (g_om_ok) g_om_cls_ok = om_cls_init();
    if (g_om_ok) g_om_own_ok = om_own_init();
    if (g_wm_ok || g_om_ok) fgb_set_motion(motion_pass);
    g_log("frame bridge: camera-locked mask (weapon, hands, optics: no camera motion) %s", g_wm_ok ? "on" : "NOT available");
    return g_wm_ok;
}
// a camera-locked draw in the main view: the game's targets, pixel shader and depth state swapped for the mask's (the
// draw is then repeated by the caller), and put back in wm_end
typedef struct { ID3D11RenderTargetView *rtv[8]; ID3D11DepthStencilView *dsv; ID3D11PixelShader *ps; ID3D11ClassInstance *ci[D3D11_SHADER_MAX_INTERFACES];
                 UINT nci, sref; ID3D11DepthStencilState *dss; ID3D11BlendState *bs; FLOAT bf[4]; UINT bm; } WmSaved;
static int wm_begin(ID3D11DeviceContext *c, WmSaved *s) {
    if (c != g_ctx || !g_wm_ok || !g_lv_main || !g_cam_locked || g_live_state != 1 || ui_projection()) return 0;
    // The sky dome also uses a near projection. Do not put its opaque
    // coverage or its motion in the weapon layer before the world draws.
    if (scene_samples && world_drawn != g_frame) return 0;
    s->nci = _countof(s->ci);
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, s->rtv, &s->dsv);
    ID3D11DeviceContext_PSGetShader(c, &s->ps, s->ci, &s->nci);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &s->dss, &s->sref);
    ID3D11DeviceContext_OMGetBlendState(c, &s->bs, s->bf, &s->bm);

    // the original OM call, not ours: our target change must not count as the game's (live_targets)
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, 1, &g_wm_rtv, NULL, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
    int lens = lens_hit(c);
    g_lens_draws += lens;
    {   // the gun layer: everything camera-locked but the lens's opaque view of the world. A blended draw that reads the scene
        // too is glass (RHS draws its reticle so: left out, DLSS lost the reticle again)
        D3D11_BLEND_DESC bd = {0};
        if (s->bs) ID3D11BlendState_GetDesc(s->bs, &bd);
        (void)bd;
        g_gl_now = g_gl_ok && !lens;   // the lens (reading the scene, blended or not: RHS's) is mapped instead
        g_lm_now = g_lm_ok && lens;
    }
    ID3D11DeviceContext_PSSetShader(c, lens ? g_wm_lps : g_wm_ps, NULL, 0);
    ID3D11DeviceContext_OMSetDepthStencilState(c, g_wm_dss, 0);
    ID3D11DeviceContext_OMSetBlendState(c, g_wm_bs, NULL, 0xFFFFFFFF);
    g_wm_draws++;
    g_dl_wm = 1 | (lens ? 2 : 0) | (g_gl_now ? 4 : 0);
    return 1;
}
static void wm_end(ID3D11DeviceContext *c, WmSaved *s) {
    UINT n = 8;
    while (n && !s->rtv[n - 1]) n--;
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, n, s->rtv, s->dsv, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
    ID3D11DeviceContext_PSSetShader(c, s->ps, s->nci ? s->ci : NULL, s->nci);
    ID3D11DeviceContext_OMSetDepthStencilState(c, s->dss, s->sref);
    ID3D11DeviceContext_OMSetBlendState(c, s->bs, s->bf, s->bm);
    for (int i = 0; i < 8; i++) if (s->rtv[i]) ID3D11RenderTargetView_Release(s->rtv[i]);
    if (s->dsv) ID3D11DepthStencilView_Release(s->dsv);
    if (s->ps) ID3D11PixelShader_Release(s->ps);
    for (UINT i = 0; i < s->nci; i++) if (s->ci[i]) ID3D11ClassInstance_Release(s->ci[i]);
    if (s->dss) ID3D11DepthStencilState_Release(s->dss);
    if (s->bs) ID3D11BlendState_Release(s->bs);
}
// The game's UI (DLSS_LOG 60): each draw into the back buffer after this frame's HUD-less point is drawn again into
// fgbridge.c's UI layer with the game's own pixel shader - its colour blend as the game has it (over a cleared layer:
// premultiplied colour), its alpha accumulated as coverage (a + d x (1 - a)); an opaque draw: alpha 1, an additive one
// (onto the screen, no coverage): alpha kept. The derived blend state cached by the game's.
static struct { ID3D11BlendState *game, *ui; int opaque; } g_uib[32];
static int g_nuib;
static int ui_begin(ID3D11DeviceContext *c, WmSaved *s) {
    if (c != g_ctx || g_live_state != 1 || g_hud_frame != g_frame || !g_lv_bb) return 0;
    ID3D11RenderTargetView *ur = fgb_ui_rtv();
    if (!ur) return 0;
    s->nci = _countof(s->ci);
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, s->rtv, &s->dsv);
    ID3D11DeviceContext_PSGetShader(c, &s->ps, s->ci, &s->nci);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &s->dss, &s->sref);
    ID3D11DeviceContext_OMGetBlendState(c, &s->bs, s->bf, &s->bm);
    int k = 0;
    while (k < g_nuib && g_uib[k].game != s->bs) k++;
    if (k == g_nuib) {
        D3D11_BLEND_DESC d = {0};
        d.RenderTarget[0].SrcBlend = d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        d.RenderTarget[0].DestBlend = d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        d.RenderTarget[0].BlendOp = d.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        d.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (s->bs) ID3D11BlendState_GetDesc(s->bs, &d);
        D3D11_RENDER_TARGET_BLEND_DESC *b = &d.RenderTarget[0];
        int opaque = !b->BlendEnable;
        d.AlphaToCoverageEnable = FALSE; d.IndependentBlendEnable = FALSE;
        if (opaque) { b->SrcBlend = D3D11_BLEND_ONE; b->DestBlend = D3D11_BLEND_ZERO; b->BlendOp = D3D11_BLEND_OP_ADD; }
        b->BlendEnable = TRUE;
        if (opaque) { b->SrcBlendAlpha = D3D11_BLEND_BLEND_FACTOR; b->DestBlendAlpha = D3D11_BLEND_ZERO; }   // factor 1: covered
        else if (b->DestBlend == D3D11_BLEND_ONE) { b->SrcBlendAlpha = D3D11_BLEND_ZERO; b->DestBlendAlpha = D3D11_BLEND_ONE; }   // additive
        else { b->SrcBlendAlpha = D3D11_BLEND_ONE; b->DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA; }
        b->BlendOpAlpha = D3D11_BLEND_OP_ADD;
        b->RenderTargetWriteMask |= D3D11_COLOR_WRITE_ENABLE_ALPHA;
        ID3D11BlendState *ub = NULL;
        if (k == 32 || FAILED(ID3D11Device_CreateBlendState(g_dev, &d, &ub))) { wm_end(c, s); return 0; }   // shortcut: 32 UI blend states
        g_uib[k].game = s->bs; g_uib[k].ui = ub; g_uib[k].opaque = opaque; g_nuib++;
        if (s->bs) ID3D11BlendState_AddRef(s->bs);   // held: the cache key must not be freed and reused
    }
    static const FLOAT one[4] = {1, 1, 1, 1};
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, 1, &ur, s->dsv, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetBlendState(c, g_uib[k].ui, g_uib[k].opaque ? one : s->bf, s->bm);
    return 1;
}
static void om_ring_discard(ID3D11Resource *r);
static HRESULT STDMETHODCALLTYPE w_map(ID3D11DeviceContext *c, ID3D11Resource *r, UINT sub, D3D11_MAP t, UINT fl, D3D11_MAPPED_SUBRESOURCE *m) {
    if (t == D3D11_MAP_WRITE_DISCARD && c == g_ctx) om_ring_discard(r);   // copied before the DISCARD hands out new memory
    HRESULT hr = ORIG(map_fn, S_MAP, c)(c, r, sub, t, fl, m);
    int size = 0;   // a Map of anything else between a buffer's Map and Unmap must not change its size (0-byte records in game)
    if (((g_camera_left && g_cam) || g_lv_main) && c == g_ctx && SUCCEEDED(hr) && m && (t == D3D11_MAP_WRITE_DISCARD || t == D3D11_MAP_WRITE || t == D3D11_MAP_WRITE_NO_OVERWRITE) && (size = is_cam_buffer(r)) &&
        (g_cam || size == 112 || size == 240)) {
        g_cam_size = size;
        g_cam_res = r;
        g_cam_ptr = m->pData;
    }
    UINT mcs;
    if (g_mcf && !g_mc_probe && c == g_ctx && SUCCEEDED(hr) && m && t != D3D11_MAP_READ && (mcs = mc_cbuffer_size(r))) { g_mc_res = r; g_mc_ptr = m->pData; g_mc_size = mcs; }
    return hr;
}
static void STDMETHODCALLTYPE w_unmap(ID3D11DeviceContext *c, ID3D11Resource *r, UINT sub) {
    if (g_mc_res == r && g_mc_ptr && c == g_ctx) {   // the game's bytes, before the jitter goes in
        if (g_mcf) mc_cb_write(r, g_mc_ptr, g_mc_size);
        g_mc_res = NULL; g_mc_ptr = NULL;
    }
    if (g_cam_res == r && g_cam_ptr && c == g_ctx) {
        if (g_cam) cam_record(r, g_cam_ptr, (unsigned)g_cam_size, "map");
        if (g_lv_main) {
            live_cb(g_cam_ptr, g_cam_size);   // the unjittered projection first
            float raw[60];   // the game's bytes, before the jitter goes in
            if (g_cam_size == 112 || g_cam_size == 240) memcpy(raw, g_cam_ptr, (size_t)g_cam_size);
            int jd = g_cam_size == 112 && jit_patch(g_cam_ptr);
            g_om_njx = jd ? g_jx : 0; g_om_njy = jd ? g_jy : 0;
            if (g_cam_size == 112 || g_cam_size == 240) om_cb_note(r, raw, (UINT)g_cam_size);
        }
        g_cam_res = NULL;
        g_cam_ptr = NULL;
    }
    ORIG(unmap_fn, S_UNMAP, c)(c, r, sub);
    // A buffer upload can reset Draw just before the scope pass.
    if (c == g_ctx && g_live_state == 1) rehook_check(c);
}
static void STDMETHODCALLTYPE w_upd(ID3D11DeviceContext *c, ID3D11Resource *r, UINT sub, const D3D11_BOX *box, const void *data, UINT rp, UINT dp) {
    int size;
    UINT mcs;
    if (g_mcf && !g_mc_probe && c == g_ctx && !box && data && (mcs = mc_cbuffer_size(r))) mc_cb_write(r, data, mcs);   // shortcut: boxed updates not recorded
    if (((g_camera_left && g_cam) || g_lv_main) && c == g_ctx && !box && data && (size = is_cam_buffer(r))) {
        if (g_camera_left && g_cam) cam_record(r, data, (unsigned)size, "update");
        if (g_lv_main) live_cb(data, size);
    }
    float jit[28];
    const void *raw = data;   // the game's bytes (the per-object motion keeps them unjittered)
    g_om_njx = g_om_njy = 0;
    if (g_lv_main && c == g_ctx && !box && data && g_sr_on && is_cam_buffer(r) == 112) {   // the game's data is const: a copy
        memcpy(jit, data, 112);
        if (jit_patch(jit)) { data = jit; g_om_njx = g_jx; g_om_njy = g_jy; }
    }
    if (g_lv_main && c == g_ctx && !box && raw && ((size = is_cam_buffer(r)) == 112 || size == 240)) om_cb_note(r, raw, (UINT)size);
    ORIG(upd_fn, S_UPD, c)(c, r, sub, box, data, rp, dp);
    // A buffer upload can reset Draw just before the scope pass.
    if (c == g_ctx && g_live_state == 1) rehook_check(c);
}
// Below native: the game's first draw into the back buffer after the scene (its upscale) is drawn again into g_lr with a
// render-sized viewport, which gives the finished picture at render size. The game's targets and viewports are put back.
typedef struct { ID3D11RenderTargetView *rtv[8]; ID3D11DepthStencilView *dsv; D3D11_VIEWPORT vp[16]; UINT nvp; ID3D11SamplerState *sm[4]; UINT nsm; } LrSaved;
// The upscale draw's own source, when it is Arma's finished render-sized picture in a format the HUD-less image can take:
// copied as it is (no resampling). Measured (DLSS_LOG 31): the redraw of the upscale - a filtered resample even at 1:1 -
// moved the picture only 65-70 % of the jitter at Quality (90-100 % at DLAA, no redraw) and softened it before DLSS.
// Otherwise (Arma's: R16G16B16A16_FLOAT) the source's texels are loaded 1:1 by our own shader, clamped to 0..1. Measured in
// game (DLSS_LOG 33, Quality, still): input detail 7.7 redrawn / 16.3 redrawn with point sampling / 22.1 loaded, DLSS
// output 21 / 42 / 57 % of native's, mean colour the same to 0.1 (the upscale's 128x1 second texture changes no colour
// here). No render-sized source: the redraw with point sampling. g_lr_mode (the sweep's lr=): 0 that (default), 1 the
// redraw as it was, 2 the redraw with point sampling, 3 load only.
static int g_lr_mode, g_lr_logged;
static ID3D11SamplerState *g_lr_point;
static int fmt_family(DXGI_FORMAT f) {   // CopySubresourceRegion's rule: the same typeless family
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return 1;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return 2;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: case DXGI_FORMAT_R10G10B10A2_UNORM: return 3;
    default: return 0;
    }
}
static ID3D11VertexShader *g_lrl_vs;
static ID3D11PixelShader *g_lrl_ps;
static void lr_load(ID3D11DeviceContext *c, ID3D11ShaderResourceView *src) {   // src's texels into g_lr, 1:1
    if (!g_lrl_vs) {
        static const char hlsl[] =
            "float4 vs(uint i : SV_VertexID) : SV_Position { float2 t = float2((i << 1) & 2, i & 2); return float4(t * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
            "Texture2D<float4> t0 : register(t0);\n"
            "float4 ps(float4 p : SV_Position) : SV_Target { return saturate(t0.Load(int3(p.xy, 0))); }\n";
        typedef HRESULT(WINAPI * comp_fn)(LPCVOID, SIZE_T, LPCSTR, const void *, void *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
        comp_fn comp = (comp_fn)(void *)GetProcAddress(LoadLibraryExA("d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32), "D3DCompile");
        ID3DBlob *vb = NULL, *pb = NULL;
        if (comp && SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "lr", NULL, NULL, "vs", "vs_5_0", 0, 0, &vb, NULL)) &&
            SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "lr", NULL, NULL, "ps", "ps_5_0", 0, 0, &pb, NULL))) {
            ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &g_lrl_vs);
            ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_lrl_ps);
        }
        if (vb) ID3D10Blob_Release(vb);
        if (pb) ID3D10Blob_Release(pb);
        if (!g_lrl_vs || !g_lrl_ps) return;
    }
    ID3D11RenderTargetView *rtv[8] = {0}; ID3D11DepthStencilView *dsv = NULL;
    D3D11_VIEWPORT vp[16]; UINT nvp = 16;
    ID3D11VertexShader *vs = NULL; ID3D11PixelShader *ps = NULL; ID3D11InputLayout *il = NULL; D3D11_PRIMITIVE_TOPOLOGY topo;
    ID3D11ShaderResourceView *sv0 = NULL; ID3D11BlendState *bs = NULL; FLOAT bf[4]; UINT bm; ID3D11DepthStencilState *dss = NULL; UINT sref;
    ID3D11RasterizerState *rs = NULL; ID3D11GeometryShader *gs = NULL;
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, rtv, &dsv);
    ID3D11DeviceContext_RSGetViewports(c, &nvp, vp);
    ID3D11DeviceContext_VSGetShader(c, &vs, NULL, NULL);
    ID3D11DeviceContext_PSGetShader(c, &ps, NULL, NULL);
    ID3D11DeviceContext_GSGetShader(c, &gs, NULL, NULL);
    ID3D11DeviceContext_IAGetInputLayout(c, &il);
    ID3D11DeviceContext_IAGetPrimitiveTopology(c, &topo);
    ID3D11DeviceContext_PSGetShaderResources(c, 0, 1, &sv0);
    ID3D11DeviceContext_OMGetBlendState(c, &bs, bf, &bm);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &dss, &sref);
    ID3D11DeviceContext_RSGetState(c, &rs);
    D3D11_VIEWPORT v = {0, 0, (FLOAT)g_rw, (FLOAT)g_rh, 0, 1};
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, 1, &g_lr_rtv, NULL, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
    ID3D11DeviceContext_RSSetViewports(c, 1, &v);
    ORIG(vsset_fn, S_VSSET, c)(c, g_lrl_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, g_lrl_ps, NULL, 0);
    ID3D11DeviceContext_GSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(c, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &src);
    ID3D11DeviceContext_OMSetBlendState(c, NULL, NULL, 0xffffffff);
    ID3D11DeviceContext_OMSetDepthStencilState(c, NULL, 0);
    ID3D11DeviceContext_RSSetState(c, NULL);
    ORIG(d_fn, S_D, c)(c, 3, 0);
    UINT n = 8;
    while (n && !rtv[n - 1]) n--;
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, n, rtv, dsv, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
    ID3D11DeviceContext_RSSetViewports(c, nvp, vp);
    ORIG(vsset_fn, S_VSSET, c)(c, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, ps, NULL, 0);
    ID3D11DeviceContext_GSSetShader(c, gs, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(c, il);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, topo);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &sv0);
    ID3D11DeviceContext_OMSetBlendState(c, bs, bf, bm);
    ID3D11DeviceContext_OMSetDepthStencilState(c, dss, sref);
    ID3D11DeviceContext_RSSetState(c, rs);
    for (int i = 0; i < 8; i++) if (rtv[i]) ID3D11RenderTargetView_Release(rtv[i]);
#define REL(x) if (x) (x)->lpVtbl->Release(x)
    REL(dsv); REL(vs); REL(ps); REL(gs); REL(il); REL(sv0); REL(bs); REL(dss); REL(rs);
#undef REL
}
static int lr_copy_source(ID3D11DeviceContext *c) {   // 1: g_lr filled from the upscale draw's source
    ID3D11ShaderResourceView *sv[8] = {0};
    ID3D11DeviceContext_PSGetShaderResources(c, 0, 8, sv);
    D3D11_TEXTURE2D_DESC ld;
    ID3D11Texture2D_GetDesc(g_lr, &ld);
    int done = 0;
    char seen[400] = "";
    for (int i = 0; i < 8; i++) {
        if (!sv[i]) continue;
        ID3D11Resource *r = NULL;
        D3D11_RESOURCE_DIMENSION dim;
        ID3D11ShaderResourceView_GetResource(sv[i], &r);
        ID3D11Resource_GetType(r, &dim);
        if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
            D3D11_TEXTURE2D_DESC d;
            ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r, &d);
            snprintf(seen + strlen(seen), sizeof seen - strlen(seen), " t%d %ux%u f%u", i, d.Width, d.Height, d.Format);
            if (!done && g_lr_mode == 0 && d.Width == g_rw && d.Height == g_rh && d.SampleDesc.Count == 1 && d.ArraySize == 1 &&
                fmt_family(d.Format) && fmt_family(d.Format) == fmt_family(ld.Format)) {
                ID3D11DeviceContext_CopySubresourceRegion(c, (ID3D11Resource *)g_lr, 0, 0, 0, 0, r, 0, NULL);
                done = 1;
                snprintf(seen + strlen(seen), sizeof seen - strlen(seen), " (copied)");
            } else if (!done && (g_lr_mode == 0 || g_lr_mode == 3) && d.Width == g_rw && d.Height == g_rh && d.SampleDesc.Count == 1) {
                lr_load(c, sv[i]);
                done = 1;
                snprintf(seen + strlen(seen), sizeof seen - strlen(seen), " (loaded)");
            }
        }
        ID3D11Resource_Release(r);
        ID3D11ShaderResourceView_Release(sv[i]);
    }
    if (g_lr_logged != g_lr_mode + 1 + 4 * done) {
        g_lr_logged = g_lr_mode + 1 + 4 * done;
        g_log("frame bridge: below native, the upscale draw reads%s - the HUD-less input %s", seen[0] ? seen : " nothing",
              done ? (strstr(seen, "(loaded)") ? "loaded 1:1 from its source" : "copied from its source") : g_lr_mode == 1 ? "drawn again (as before)"
              : "drawn again with point sampling");
    }
    return done;
}
static int lr_begin(ID3D11DeviceContext *c, LrSaved *s) {
    if (c != g_ctx || g_live_state != 1 || !g_lv_bb || g_lv_draws || g_scene_frame != g_frame || g_hud_frame == g_frame ||
        g_rw >= g_live_w || !g_sr_on)
        return 0;
    if (!g_lr || g_lr_w != g_rw || g_lr_h != g_rh) {   // (re)made at the render size
        if (g_lr_rtv) ID3D11RenderTargetView_Release(g_lr_rtv);
        if (g_lr) ID3D11Texture2D_Release(g_lr);
        g_lr = NULL; g_lr_rtv = NULL;
        D3D11_TEXTURE2D_DESC td = {g_rw, g_rh, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
        ID3D11Resource *bb = backbuffer();
        if (bb) { D3D11_TEXTURE2D_DESC bd; ID3D11Texture2D_GetDesc((ID3D11Texture2D *)bb, &bd); td.Format = bd.Format; ID3D11Resource_Release(bb); }
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_lr)) ||
            FAILED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_lr, NULL, &g_lr_rtv))) {
            g_log("frame bridge: render-sized HUD-less image (%ux%u) not made - no DLSS below native", g_rw, g_rh);
            if (g_lr) ID3D11Texture2D_Release(g_lr);
            g_lr = NULL;
            return 0;
        }
        g_lr_w = g_rw; g_lr_h = g_rh;
    }
    if (lr_copy_source(c)) { g_lr_frame = g_frame; g_lr_draws++; return 0; }   // no redraw
    s->nsm = 0;
    if (g_lr_mode != 1) {   // the redraw samples texel for texel
        if (!g_lr_point) {
            D3D11_SAMPLER_DESC sd = {D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
                                     0, 1, D3D11_COMPARISON_NEVER, {0, 0, 0, 0}, 0, D3D11_FLOAT32_MAX};
            ID3D11Device_CreateSamplerState(g_dev, &sd, &g_lr_point);
        }
        if (g_lr_point) {
            ID3D11DeviceContext_PSGetSamplers(c, 0, 4, s->sm);
            s->nsm = 4;
            ID3D11SamplerState *pt[4] = {g_lr_point, g_lr_point, g_lr_point, g_lr_point};
            ORIG(smp_fn, S_PSSMP, c)(c, 0, 4, pt);
        }
    }
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, s->rtv, &s->dsv);
    s->nvp = 16;
    ID3D11DeviceContext_RSGetViewports(c, &s->nvp, s->vp);
    D3D11_VIEWPORT v = {0, 0, (FLOAT)g_rw, (FLOAT)g_rh, 0, 1};
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, 1, &g_lr_rtv, NULL, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
    ID3D11DeviceContext_RSSetViewports(c, 1, &v);
    return 1;
}
static void lr_end(ID3D11DeviceContext *c, LrSaved *s) {
    UINT n = 8;
    while (n && !s->rtv[n - 1]) n--;
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, n, s->rtv, s->dsv, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
    ID3D11DeviceContext_RSSetViewports(c, s->nvp, s->vp);
    if (s->nsm) {
        ORIG(smp_fn, S_PSSMP, c)(c, 0, s->nsm, s->sm);
        for (UINT i = 0; i < s->nsm; i++) if (s->sm[i]) ID3D11SamplerState_Release(s->sm[i]);
    }
    for (int i = 0; i < 8; i++) if (s->rtv[i]) ID3D11RenderTargetView_Release(s->rtv[i]);
    if (s->dsv) ID3D11DepthStencilView_Release(s->dsv);
    g_lr_frame = g_frame;
    g_lr_draws++;
}

// the gun layer's viewport (DLSS_LOG 63): the game's moved back by the jitter the projection got (a surface shows at its
// place + (jx, jy) render px) and scaled render -> output
void fgb_gun_vp(const D3D11_VIEWPORT *in, float jx, float jy, float sx, float sy, D3D11_VIEWPORT *out) {
    *out = *in;
    out->TopLeftX = (in->TopLeftX - jx) * sx; out->TopLeftY = (in->TopLeftY - jy) * sy;
    out->Width = in->Width * sx; out->Height = in->Height * sy;
}
// the gun layer's redraws: which 0 at the render size, 1 at the output size (viewport and scissor scaled, unjittered); the
// game's shaders and depth states, our targets; the caller draws, then gl_end. Its alpha is the coverage: an opaque draw
// (the gun) writes 2 - above any glass -, a blended one (a scope's glass: its reticle lines opaque, the rest clear) lays
// its alpha over (a + d x (1 - a)), an additive one (a holo sight's light) adds none; the colour blends as the game's.
// The derived blend state is cached by the game's.
static struct { ID3D11BlendState *game, *gl; int opaque; } g_glb[32];
static int g_nglb;
static D3D11_VIEWPORT g_gl_vp[16]; static UINT g_gl_nvp; static D3D11_RECT g_gl_sc[16]; static UINT g_gl_nsc;
// the game's blend state (saved in s) derived for our layers: the colour blended as the game's, the alpha the coverage -
// an opaque draw 2, a blended one laid over (a + d x (1 - a)), an additive one none; 0: none (the cache full)
static int gl_blend(ID3D11DeviceContext *c, WmSaved *s) {
    int k = 0;
    while (k < g_nglb && g_glb[k].game != s->bs) k++;
    if (k == g_nglb) {
        D3D11_BLEND_DESC d = {0};
        d.RenderTarget[0].SrcBlend = d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        d.RenderTarget[0].DestBlend = d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        d.RenderTarget[0].BlendOp = d.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        d.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (s->bs) ID3D11BlendState_GetDesc(s->bs, &d);
        D3D11_RENDER_TARGET_BLEND_DESC *b = &d.RenderTarget[0];
        int opaque = !b->BlendEnable;
        d.AlphaToCoverageEnable = FALSE; d.IndependentBlendEnable = FALSE;
        if (opaque) { b->SrcBlend = D3D11_BLEND_ONE; b->DestBlend = D3D11_BLEND_ZERO; b->BlendOp = D3D11_BLEND_OP_ADD; }
        b->BlendEnable = TRUE;
        if (opaque) { b->SrcBlendAlpha = D3D11_BLEND_BLEND_FACTOR; b->DestBlendAlpha = D3D11_BLEND_ZERO; }   // factor 2: the gun
        else if (b->DestBlend == D3D11_BLEND_ONE) { b->SrcBlendAlpha = D3D11_BLEND_ZERO; b->DestBlendAlpha = D3D11_BLEND_ONE; }   // additive
        else { b->SrcBlendAlpha = D3D11_BLEND_ONE; b->DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA; }
        b->BlendOpAlpha = D3D11_BLEND_OP_ADD;
        b->RenderTargetWriteMask |= D3D11_COLOR_WRITE_ENABLE_ALPHA;
        ID3D11BlendState *gb = NULL;
        if (k == 32 || FAILED(ID3D11Device_CreateBlendState(g_dev, &d, &gb))) return 0;   // shortcut: 32 blend states
        g_glb[k].game = s->bs; g_glb[k].gl = gb; g_glb[k].opaque = opaque; g_nglb++;
        if (s->bs) ID3D11BlendState_AddRef(s->bs);   // held: the cache key must not be freed and reused
    }
    static const FLOAT two[4] = {2, 2, 2, 2};
    ID3D11DeviceContext_OMSetBlendState(c, g_glb[k].gl, g_glb[k].opaque ? two : s->bf, s->bm);
    return 1;
}
static int gl_begin(ID3D11DeviceContext *c, WmSaved *s, int which) {
    if (!g_gl_now) return 0;
    if (which) g_gl_now = 0;
    if (g_gl_frame != g_frame) {   // the frame's first: both cleared (no gun: depth 1)
        static const FLOAT zero[4] = {0};
        for (int i = 0; i < 2; i++) {
            ID3D11DeviceContext_ClearRenderTargetView(c, g_glc_rtv[i], zero);
            ID3D11DeviceContext_ClearDepthStencilView(c, g_gld_dsv[i], D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
        }
        g_gl_frame = g_frame;
    }
    s->nci = _countof(s->ci);
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, s->rtv, &s->dsv);
    ID3D11DeviceContext_PSGetShader(c, &s->ps, s->ci, &s->nci);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &s->dss, &s->sref);
    ID3D11DeviceContext_OMGetBlendState(c, &s->bs, s->bf, &s->bm);
    if (!gl_blend(c, s)) { wm_end(c, s); return 0; }
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, 1, &g_glc_rtv[which], g_gld_dsv[which], D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
    g_gl_nvp = 0;
    if (which) {
        g_gl_nvp = 16; g_gl_nsc = 16;
        ID3D11DeviceContext_RSGetViewports(c, &g_gl_nvp, g_gl_vp);
        ID3D11DeviceContext_RSGetScissorRects(c, &g_gl_nsc, g_gl_sc);
        if (!g_gl_nvp || !g_rw || !g_rh) { wm_end(c, s); return 0; }
        float sx = (float)g_live_w / g_rw, sy = (float)g_live_h / g_rh;
        D3D11_VIEWPORT u;
        fgb_gun_vp(&g_gl_vp[0], g_sr_on ? g_jx : 0, g_sr_on ? g_jy : 0, sx, sy, &u);
        ID3D11DeviceContext_RSSetViewports(c, 1, &u);
        if (g_gl_nsc) {   // used only with the rasterizer's scissor on: scaled as the viewport (whole pixels)
            D3D11_RECT r = {(LONG)(g_gl_sc[0].left * sx), (LONG)(g_gl_sc[0].top * sy), (LONG)(g_gl_sc[0].right * sx + 0.999f), (LONG)(g_gl_sc[0].bottom * sy + 0.999f)};
            ID3D11DeviceContext_RSSetScissorRects(c, 1, &r);
        }
    }
    g_gl_draws++;
    return 1;
}
static void gl_end(ID3D11DeviceContext *c, WmSaved *s) {
    if (g_gl_nvp) { ID3D11DeviceContext_RSSetViewports(c, g_gl_nvp, g_gl_vp); if (g_gl_nsc) ID3D11DeviceContext_RSSetScissorRects(c, g_gl_nsc, g_gl_sc); }
    wm_end(c, s);
}
// the lens's mapping (DLSS_LOG 64): which 0..2 = u, v, 1; the scene's slot swapped for the coordinate texture, our target,
// no depth, no blend; then lm_end
static void lm_end(ID3D11DeviceContext *c, WmSaved *s);
static int lm_begin(ID3D11DeviceContext *c, WmSaved *s, int which) {
    if (!g_lm_now) return 0;
    if (which == 5) g_lm_now = 0;
    if (!which) lm_coords();
    if (g_lmc_w != g_rw || g_lmc_h != g_rh) { g_lm_now = 0; return 0; }
    if (g_lm_frame != g_frame) {   // the frame's first: cleared (alpha 0: not drawn)
        static const FLOAT none[4] = {0};
        for (int i = 0; i < 6; i++) ID3D11DeviceContext_ClearRenderTargetView(c, g_lm_rtv[i], none);
        g_lm_frame = g_frame;
    }
    s->nci = _countof(s->ci);
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, s->rtv, &s->dsv);
    ID3D11DeviceContext_PSGetShader(c, &s->ps, s->ci, &s->nci);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &s->dss, &s->sref);
    ID3D11DeviceContext_OMGetBlendState(c, &s->bs, s->bf, &s->bm);
    ID3D11DeviceContext_PSGetShaderResources(c, (UINT)g_lens_slot, 1, &g_lm_saved);
    ID3D11DeviceContext_PSSetShaderResources(c, (UINT)g_lens_slot, 1, &g_lmc_srv[which < 4 ? which : which - 2]);
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, 1, &g_lm_rtv[which], NULL, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetDepthStencilState(c, g_wm_dss, 0);
    // blended as the game blends (the reticle glass over the lens view: through white and black it leaves the world's
    // share; drawn unblended it overwrote the view - the reticle lost, the lens map wrong)
    g_lm_nvp = 0;
    if (!gl_blend(c, s)) { lm_end(c, s); return 0; }
    if (which >= 4) {   // the output size, unjittered (as the gun layer's)
        g_lm_nvp = 16; g_lm_nsc = 16;
        ID3D11DeviceContext_RSGetViewports(c, &g_lm_nvp, g_lm_vp);
        ID3D11DeviceContext_RSGetScissorRects(c, &g_lm_nsc, g_lm_sc);
        if (g_lm_nvp && g_rw && g_rh) {
            float sx = (float)g_live_w / g_rw, sy = (float)g_live_h / g_rh;
            D3D11_VIEWPORT u;
            fgb_gun_vp(&g_lm_vp[0], g_sr_on ? g_jx : 0, g_sr_on ? g_jy : 0, sx, sy, &u);
            ID3D11DeviceContext_RSSetViewports(c, 1, &u);
            if (g_lm_nsc) {
                D3D11_RECT r = {(LONG)(g_lm_sc[0].left * sx), (LONG)(g_lm_sc[0].top * sy), (LONG)(g_lm_sc[0].right * sx + 0.999f), (LONG)(g_lm_sc[0].bottom * sy + 0.999f)};
                ID3D11DeviceContext_RSSetScissorRects(c, 1, &r);
            }
        }
    }
    g_lm_draws++;
    return 1;
}
static void lm_end(ID3D11DeviceContext *c, WmSaved *s) {
    if (g_lm_nvp) { ID3D11DeviceContext_RSSetViewports(c, g_lm_nvp, g_lm_vp); if (g_lm_nsc) ID3D11DeviceContext_RSSetScissorRects(c, g_lm_nsc, g_lm_sc); }
    ID3D11DeviceContext_PSSetShaderResources(c, (UINT)g_lens_slot, 1, &g_lm_saved);
    if (g_lm_saved) { ID3D11ShaderResourceView_Release(g_lm_saved); g_lm_saved = NULL; }
    wm_end(c, s);
}
// each draw: the game's, then (camera-locked in the main view) the same draw into the mask
// a capture frame's draw list (motioncap): every draw of the main view or camera-locked - its targets, blend, depth,
// pixel shader, viewport and the textures its pixel shader reads (size, format, rendered this frame), and what the bridge
// made of it (camera-locked, lens, gun layer)
static void mc_drawlog(ID3D11DeviceContext *c) {
    if (!g_mcd || c != g_ctx) return;
    unsigned n = g_dl_n++;
    if (!g_lv_main && !g_cam_locked && !g_dl_wm) return;
    ID3D11RenderTargetView *rt = NULL; ID3D11DepthStencilView *dv = NULL;
    ID3D11DeviceContext_OMGetRenderTargets(c, 1, &rt, &dv);
    D3D11_TEXTURE2D_DESC td = {0};
    if (rt) { ID3D11Resource *r = NULL; ID3D11RenderTargetView_GetResource(rt, &r); if (r) { ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r, &td); ID3D11Resource_Release(r); } ID3D11RenderTargetView_Release(rt); }
    if (dv) ID3D11DepthStencilView_Release(dv);
    ID3D11BlendState *bs = NULL; FLOAT bf[4]; UINT bm;
    ID3D11DeviceContext_OMGetBlendState(c, &bs, bf, &bm);
    D3D11_BLEND_DESC bd = {0}; bd.RenderTarget[0].RenderTargetWriteMask = 15;
    if (bs) { ID3D11BlendState_GetDesc(bs, &bd); ID3D11BlendState_Release(bs); }
    ID3D11DepthStencilState *ds = NULL; UINT sr;
    ID3D11DeviceContext_OMGetDepthStencilState(c, &ds, &sr);
    D3D11_DEPTH_STENCIL_DESC dd = {.DepthEnable = TRUE, .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL, .DepthFunc = D3D11_COMPARISON_LESS};
    if (ds) { ID3D11DepthStencilState_GetDesc(ds, &dd); ID3D11DepthStencilState_Release(ds); }
    ID3D11PixelShader *ps = NULL; ID3D11DeviceContext_PSGetShader(c, &ps, NULL, NULL);
    D3D11_VIEWPORT vp = {0}; UINT nv = 1; ID3D11DeviceContext_RSGetViewports(c, &nv, &vp);
    const D3D11_RENDER_TARGET_BLEND_DESC *b = &bd.RenderTarget[0];
    fprintf(g_mcd, "d%u locked %d main %d bridge %s%s%s rt %ux%u fmt %u | blend %d %d/%d/%d a %d/%d/%d mask %x | depth %d write %d func %d stencil %d | ps %p | vp %.1f %.1f %.1fx%.1f | t",
            n, g_cam_locked, g_lv_main, g_dl_wm & 1 ? "camlocked" : "-", g_dl_wm & 2 ? "+lens" : "", g_dl_wm & 4 ? "+gunlayer" : "",
            td.Width, td.Height, td.Format, b->BlendEnable, b->SrcBlend, b->DestBlend, b->BlendOp, b->SrcBlendAlpha, b->DestBlendAlpha,
            b->BlendOpAlpha, b->RenderTargetWriteMask, dd.DepthEnable, dd.DepthWriteMask != 0, dd.DepthFunc, dd.StencilEnable, (void *)ps, vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height);
    if (ps) ID3D11PixelShader_Release(ps);
    ID3D11ShaderResourceView *sv[16] = {0};
    ID3D11DeviceContext_PSGetShaderResources(c, 0, 16, sv);
    for (int i = 0; i < 16; i++) {
        if (!sv[i]) continue;
        ID3D11Resource *r = NULL; ID3D11ShaderResourceView_GetResource(sv[i], &r);
        D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        if (r) ID3D11Resource_GetType(r, &dim);
        if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
            D3D11_TEXTURE2D_DESC sd; ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r, &sd);
            int fr = 0; for (unsigned k = 0; k < g_frt_n && g_frt_frame == g_frame; k++) fr |= g_frt[k] == r;
            fprintf(g_mcd, " %d:%ux%u/%u%s%s", i, sd.Width, sd.Height, sd.Format, fr ? "/thisframe" : "", sd.SampleDesc.Count > 1 ? "/msaa" : "");
        } else fprintf(g_mcd, " %d:dim%d", i, dim);
        if (r) ID3D11Resource_Release(r);
        ID3D11ShaderResourceView_Release(sv[i]);
    }
    fprintf(g_mcd, "\n");
}
#define DRAW_HOOK(call)                         \
    WmSaved s_;                                 \
    g_dl_wm = 0;                                \
    keep_world(c);                              \
    call;                                       \
    LrSaved l_;                                 \
    if (wm_begin(c, &s_)) { call; wm_end(c, &s_); } \
    if (lm_begin(c, &s_, 0)) { call; lm_end(c, &s_); } \
    if (lm_begin(c, &s_, 1)) { call; lm_end(c, &s_); } \
    if (lm_begin(c, &s_, 2)) { call; lm_end(c, &s_); } \
    if (lm_begin(c, &s_, 3)) { call; lm_end(c, &s_); } \
    if (lm_begin(c, &s_, 4)) { call; lm_end(c, &s_); } \
    if (lm_begin(c, &s_, 5)) { call; lm_end(c, &s_); } \
    if (gl_begin(c, &s_, 0)) { call; gl_end(c, &s_); } \
    if (gl_begin(c, &s_, 1)) { call; gl_end(c, &s_); } \
    if (ui_begin(c, &s_)) { call; wm_end(c, &s_); } \
    if (lr_begin(c, &l_)) { call; lr_end(c, &l_); } \
    mc_drawlog(c);                              \
    draw_done(c)
static void STDMETHODCALLTYPE w_dip(ID3D11DeviceContext *c, UINT a, UINT b, INT d) { mc_draw(c, 0, a, 1, b, d, 0); om_draw(c, 0, a, 1, b, d, 0); DRAW_HOOK(ORIG(dip_fn, S_DIP, c)(c, a, b, d)); }
static void STDMETHODCALLTYPE w_d(ID3D11DeviceContext *c, UINT a, UINT b) { mc_draw(c, 1, a, 1, b, 0, 0); om_draw(c, 1, a, 1, b, 0, 0); DRAW_HOOK(ORIG(d_fn, S_D, c)(c, a, b)); }
static void STDMETHODCALLTYPE w_dii(ID3D11DeviceContext *c, UINT a, UINT b, UINT d, INT e, UINT f) { mc_draw(c, 2, a, b, d, e, f); om_draw(c, 2, a, b, d, e, f); DRAW_HOOK(ORIG(dii_fn, S_DII, c)(c, a, b, d, e, f)); }
static void STDMETHODCALLTYPE w_di(ID3D11DeviceContext *c, UINT a, UINT b, UINT d, UINT e) { mc_draw(c, 3, a, b, d, 0, e); om_draw(c, 3, a, b, d, 0, e); DRAW_HOOK(ORIG(di_fn, S_DI, c)(c, a, b, d, e)); }
// deferred contexts: if Arma records on worker threads, the HUD-less point may sit inside a command list
static void STDMETHODCALLTYPE w_ecl(ID3D11DeviceContext *c, ID3D11CommandList *l, BOOL keep) {
    ORIG(ecl_fn, S_ECL, c)(c, l, keep);
    if (c != g_ctx) return;
    g_ecl++;
    if (g_capturing) { CALLERS(cs); fprintf(g_cap, "    ExecuteCommandList (game %s), draws so far %u\n", cs, g_draws); }
}

// d3d11 writes its own context table (other draw functions for other pipeline states): its page is writable then, and
// a slot is stored without the two protection calls (once per object after the per-object pass: see om_rehook)
static void patch_slot(void **slot, void *to) {
    static void *page;
    static int writable;
    void *pg = (void *)((UINT_PTR)slot & ~(UINT_PTR)4095);
    if (pg != page) {
        MEMORY_BASIC_INFORMATION mi;
        writable = VirtualQuery(slot, &mi, sizeof mi) && (mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(mi.Protect & PAGE_GUARD);
        page = pg;
    }
    if (writable) { *slot = to; return; }
    DWORD prot;
    if (!VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &prot)) return;
    *slot = to;
    VirtualProtect(slot, sizeof *slot, prot, &prot);
}
#define SLOT(name) (offsetof(ID3D11DeviceContextVtbl, name) / sizeof(void *))
static void hook_context(void) {
    if (!g_ctx) return;
    static const unsigned idx[NSLOT] = {SLOT(OMSetRenderTargets), SLOT(OMSetRenderTargetsAndUnorderedAccessViews), SLOT(VSSetConstantBuffers),
                                        SLOT(ClearRenderTargetView), SLOT(ClearDepthStencilView), SLOT(Map), SLOT(Unmap),
                                        SLOT(UpdateSubresource), SLOT(DrawIndexed), SLOT(Draw), SLOT(DrawIndexedInstanced), SLOT(DrawInstanced), SLOT(ExecuteCommandList), SLOT(VSSetShader), SLOT(PSSetSamplers),
                                        SLOT(RSSetViewports), SLOT(PSSetShaderResources), SLOT(PSSetShader), SLOT(PSSetConstantBuffers)};
    void *const fn[NSLOT] = {(void *)w_omrt, (void *)w_omrtuav, (void *)w_vscb, (void *)w_crtv, (void *)w_cdsv, (void *)w_map,
                             (void *)w_unmap, (void *)w_upd, (void *)w_dip, (void *)w_d, (void *)w_dii, (void *)w_di, (void *)w_ecl, (void *)w_vsset, (void *)w_pssmp, (void *)w_rsvp, (void *)w_pssrv, (void *)w_psset, (void *)w_pscb};
    static HMODULE d3d;
    static int foreign;
    if (!d3d) d3d = GetModuleHandleW(L"d3d11.dll");
    void **vt = *(void ***)g_ctx;
    int i = 0;
    while (i < g_nvt && g_vts[i].vt != vt) i++;
    if (i == g_nvt) {
        if (g_nvt == 16) return;   // shortcut: 16 tables at most (2 seen offline)
        g_vts[g_nvt++].vt = vt;
    }
    for (int s = 0; s < NSLOT; s++) {
        if (vt[idx[s]] == fn[s]) continue;
        HMODULE owner = NULL;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)vt[idx[s]], &owner);
        if (g_vts[i].orig[s] && owner != d3d) {
            // not d3d11 swapping its own functions back: another mod hooked the slot after us and calls ours as its
            // original; hooking again would make ours call it back forever (Attila 6.3 stack overflow). Left to it.
            if (!foreign++) {
                wchar_t name[MAX_PATH] = L"?";
                if (owner) GetModuleFileNameW(owner, name, MAX_PATH);
                const wchar_t *b = wcsrchr(name, L'\\');
                g_log("bridge probe: context slot %u is now hooked by %ls - left to it (only logged once)", idx[s], b ? b + 1 : name);
            }
            continue;
        }
        g_vts[i].orig[s] = vt[idx[s]];
        patch_slot(&vt[idx[s]], fn[s]);
    }
}

static void bp_report(void) {
    g_log("bridge probe: %u presents (%u not on the first Present's thread), sync interval 0/1/2/3/more: %u/%u/%u/%u/%u, captures %d, "
          "camera writes recorded %u%s", g_presents, g_present_other_thread, g_sync[0], g_sync[1], g_sync[2], g_sync[3], g_sync[4],
          g_captures, g_cam_writes, g_sc ? "" : " - no swapchain seen");
    g_log("  D3D11CreateDevice(AndSwapChain) calls seen %d, device %s, nested Presents skipped %u, ExecuteCommandList %u", g_creates,
          g_ctx ? "known" : "not known yet", g_nested, g_ecl);
    if (g_live)
        g_log("  frame bridge %s: %u frames handed over, %u pacing timeouts, HUD-less copies %u, no camera %u, camera-locked mask frames %u, jittered projections %u, UI projections kept stable %u, World filtered %u, camera outliers %u, motion repair passes %u, weapon sky passes %u, pre-weapon scenes %u, render-size HUD-less images %u (render %ux%u), Arma settings changes kept at the panel's size %u, fallback frames %u",
              g_live_state == 1 ? "running" : g_live_state == 2 ? "off" : "not started", fgb_frames(), fgb_pace_timeouts(), g_br_hud,
              g_br_novp, g_wm_frames, g_jit_writes, g_ui_unjittered, fgb_filtered_frames(), g_camera_outliers, fgb_fill_frames(), fgb_sky_passes(), early_count, g_lr_draws, g_rw, g_rh, ar_settings_overrides(), g_fb_frames);
    if (g_live_state == 1) {
        static unsigned last_game, last_shown;
        unsigned game = fgb_frames(), shown = fgb_shown();
        if (game > last_game && shown >= last_shown)
            g_log("  frame generation set %s, interval shown/game %.2fx (%u/%u)",
                  g_fg == 0 ? "off" : g_fg == 1 ? "2x" : g_fg == 2 ? "3x" : "4x",
                  (double)(shown-last_shown)/(game-last_game), shown-last_shown, game-last_game);
        last_game = game;
        last_shown = shown;
        static double gpu0, cpu0;
        static unsigned ng0, nc0;
        double gpu, cpu;
        unsigned ng, nc;
        fgb_motion_cost(&gpu, &ng, &cpu, &nc);
        if (ng > ng0 && nc > nc0)
            g_log("  motion pass interval GPU %.3f ms (%u), CPU %.3f ms (%u)",
                  (gpu-gpu0)/(ng-ng0), ng-ng0, (cpu-cpu0)/(nc-nc0), nc-nc0);
        gpu0 = gpu; cpu0 = cpu; ng0 = ng; nc0 = nc;
        if (g_recent_p99 > 0) g_log("  rendered frame time P99 %.2f ms (latest 120 frames)", g_recent_p99);
    }
    for (int i = 0; i < 8 && g_callers[i].n; i++) {
        HMODULE mod = NULL;
        char name[MAX_PATH] = "?";
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)g_callers[i].ret, &mod);
        GetModuleFileNameA(mod, name, MAX_PATH);
        const char *b = strrchr(name, '\\');
        g_log("  Present called from %s+0x%X, first game return address on the stack +0x%X: %u times", b ? b + 1 : name,
              (unsigned)(g_callers[i].ret - (UINT_PTR)mod), g_callers[i].game_ret, g_callers[i].n);
    }
}

// once per Present: ends a capture, arms / starts the next one
// Benchmark log (DLSS_LOG 42): while bench_go.txt exists in the game folder, one row per frame into
// bench\bench_<date-time>.csv - the frame's interval, the hand-off to the helper (fgb_present, its waits included), the
// mode, per-object work and the GPU timing totals (fgbridge.c's timestamps, read back 6 frames late: tools/bench.py takes
// the differences). PresentMon (tools/profile.ps1) gives what reached the screen.
static FILE *g_bl;
static double g_bl_present_ms;   // this frame's fgb_present
static void bench_row(void);
static void bp_frame(void) {
    bench_row();   // before om_frame clears this frame's per-object counts
    g_frame++;
    g_frame_msaa = 0;
    fill_poll();
    history_tick();
    quick_frame();
    mc_frame();
    om_frame();
    if (g_wm_draws) {   // the mask starts empty each frame (2: no camera-locked surface)
        static const FLOAT none[4] = {2, 2, 2, 2};
        ID3D11DeviceContext_ClearRenderTargetView(g_ctx, g_wm_rtv, none);
        g_wm_draws = 0;
    }
    g_cam_locked = 0;
    if (g_capturing) {
        g_capturing = 0;
        fprintf(g_cap, "== end of captured frame: %u draws, %u target changes\n", g_draws, g_sets);
        fclose(g_cap);
        g_cap = NULL;
    }
    if (g_camera_left && !--g_camera_left && g_cam) { fclose(g_cam); g_cam = NULL; }
    hook_context();   // cheap when the slots are still ours
    if (g_armed && g_sc && !g_camera_left) {   // a capture uses the swapchain's device (other devices may appear later)
        ID3D11Device *d = NULL;
        if (SUCCEEDED(IDXGISwapChain_GetDevice(g_sc, &iid_device, (void **)&d))) {
            if (d != g_dev) {
                if (g_ctx) ID3D11DeviceContext_Release(g_ctx);
                if (g_dev) ID3D11Device_Release(g_dev);
                if (g_staging) ID3D11Texture2D_Release(g_staging);
                g_staging = NULL;
                g_dev = d;
                ID3D11Device_GetImmediateContext(g_dev, &g_ctx);
                hook_context();
                g_log("bridge probe: capture uses the swapchain's device (not the first D3D11CreateDevice one)");
            } else ID3D11Device_Release(d);
        }
        g_armed = 0;
        g_captures++;
        wchar_t p[MAX_PATH];
        _snwprintf(p, MAX_PATH, L"%ls\\bridge_capture_%d.txt", g_dir, g_captures);
        g_cap = _wfopen(p, L"w");
        _snwprintf(p, MAX_PATH, L"%ls\\bridge_camera_%d.bin", g_dir, g_captures);
        g_cam = _wfopen(p, L"wb");
        if (g_cap) {
            DXGI_SWAP_CHAIN_DESC d;
            IDXGISwapChain_GetDesc(g_sc, &d);
            g_capturing = 1;
            g_dumps = g_sets = g_draws = 0;
            g_camera_left = 4;
            g_cam_bytes = 0;
            char t[600];
            set_begin(targets(t, sizeof t));
            fprintf(g_cap, "== bridge capture %d, frame %u; swapchain %ux%u format %u buffers %u swap effect %u windowed %d flags 0x%x\n"
                           "== targets at frame start: %s\n", g_captures, g_frame, d.BufferDesc.Width, d.BufferDesc.Height,
                    d.BufferDesc.Format, d.BufferCount, d.SwapEffect, d.Windowed, d.Flags, t);
            g_log("bridge probe: capture %d started (frame %u)", g_captures, g_frame);
        }
    }
    if ((g_frame & 31) == 0) {   // bridge_go.txt (made when the user says "ready") arms the next capture
        wchar_t p[MAX_PATH];
        _snwprintf(p, MAX_PATH, L"%ls\\bridge_go.txt", g_dir);
        if (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES && DeleteFileW(p)) g_armed = 1;
    }
    static DWORD last;
    DWORD now = GetTickCount();
    if (!last) last = now;
    if (now - last >= 30000) { last = now; bp_report(); }
}

static HRESULT(STDMETHODCALLTYPE *r_present)(IDXGISwapChain *, UINT, UINT);
static HRESULT(STDMETHODCALLTYPE *r_create_sc)(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **);
// DXGI's own Present / CreateSwapChain (Attila 6.3.2): r_present / r_create_sc are what the slots held when hooked, which
// can be another mod's hook (the Steam overlay hooks early); a mod that hooks again on top of ours then leads back to us.
// The mod's own calls (fallback swapchain, nested Presents) go to DXGI's own when they can.
static HRESULT(STDMETHODCALLTYPE *g_present_real)(IDXGISwapChain *, UINT, UINT);
static HRESULT(STDMETHODCALLTYPE *g_create_real)(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **);
static void *dxgi_own(void **vt, size_t slot, void *saved, const char *name) {
    HMODULE m = NULL, sm = NULL;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)vt, &m);
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)saved, &sm);
    if (m && sm == m) return saved;
    void *orig = fgb_vt_original(vt, slot);
    char who[MAX_PATH] = "?";
    if (sm) GetModuleFileNameA(sm, who, MAX_PATH);
    const char *bn = strrchr(who, '\\');
    g_log("frame bridge: %s was already hooked by %s - the mod's own calls go to %s", name, bn ? bn + 1 : who,
          orig ? "DXGI's own (read from the DLL file)" : "that hook (DXGI's own not found)");
    return orig ? orig : saved;
}
static void *unhooked(void *fn, void **cache, const char *name) {
    if (*cache) return *cache;
    void *u = fgb_unhooked(fn);
    if (!u) g_log("frame bridge: DXGI's %s starts with a jump (another mod hooked it there) - the mod calls the hooked function", name);
    return *cache = u ? u : fn;
}
static HRESULT STDMETHODCALLTYPE dxgi_present(IDXGISwapChain *sc, UINT sync, UINT flags) {
    static void *cache;
    if (!g_present_real) return S_OK;
    return ((HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, UINT, UINT))unhooked((void *)g_present_real, &cache, "Present"))(sc, sync, flags);
}
static HRESULT STDMETHODCALLTYPE dxgi_create_sc(IDXGIFactory *f, IUnknown *dev, DXGI_SWAP_CHAIN_DESC *d, IDXGISwapChain **out) {
    static void *cache;
    return ((HRESULT(STDMETHODCALLTYPE *)(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **))unhooked(
        (void *)g_create_real, &cache, "CreateSwapChain"))(f, dev, d, out);
}
// the bridge off for the session (helper gone, back buffer resized, new swapchain): the game keeps presenting on the
// hidden window and its frames reach the window through the mod's own swapchain (fgb_fallback_frame)
static void bridge_off(void) {
    history_release();
    fgb_stop();
    g_live_state = 2;
}

static HRESULT STDMETHODCALLTYPE present_body(IDXGISwapChain *sc, UINT sync, UINT flags);
// A Present inside a Present on the same thread (Attila 6.3.2: the Steam overlay's hook led through another mod back into
// ours, round and round until the stack overflowed) goes straight to DXGI. Logged once with its caller.
static HRESULT STDMETHODCALLTYPE w_present(IDXGISwapChain *sc, UINT sync, UINT flags) {
    if (g_present_depth) {
        if (!g_nested++) {
            UINT_PTR ret = (UINT_PTR)__builtin_return_address(0);
            HMODULE m = NULL;
            char at[MAX_PATH] = "?";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)ret, &m))
                GetModuleFileNameA(m, at, MAX_PATH);
            const char *b = strrchr(at, '\\');
            g_log("bridge probe: Present called while a Present was running (from %s+0x%X) - it goes straight to DXGI (only logged once)",
                  b ? b + 1 : at, (unsigned)(ret - (UINT_PTR)m));
        }
        return dxgi_present(sc, sync, flags);
    }
    g_present_depth = 1;
    HRESULT hr = present_body(sc, sync, flags);
    g_present_depth = 0;
    return hr;
}
static HRESULT STDMETHODCALLTYPE present_body(IDXGISwapChain *sc, UINT sync, UINT flags) {
    if (sc != g_sc) return r_present(sc, sync, flags);
    g_presents++;
    if (!g_main_tid) g_main_tid = GetCurrentThreadId();
    if (GetCurrentThreadId() != g_main_tid) g_present_other_thread++;
    g_sync[sync < 4 ? sync : 4]++;
    UINT_PTR ret = (UINT_PTR)__builtin_return_address(0);
    unsigned game = 0;
    game_callers((const UINT_PTR *)__builtin_frame_address(0), &game, 1);
    for (int i = 0; i < 8; i++) {
        if (g_callers[i].n && (g_callers[i].ret != ret || g_callers[i].game_ret != game)) continue;
        g_callers[i].ret = ret; g_callers[i].game_ret = game; g_callers[i].n++;
        break;
    }
    if (g_capturing && g_cap) {
        char t[600];
        targets(t, sizeof t);
        fprintf(g_cap, "Present(sync %u, flags 0x%x) (game +0x%X), draws %u: %s\n", sync, flags, game, g_draws, t);
        dump_bb("at Present");
    }
    if (g_live_state == 1) {   // the helper presents (started in w_create_sc)
        DXGI_SWAP_CHAIN_DESC d;
        ID3D11Resource *bb = backbuffer();
        if (bb && SUCCEEDED(IDXGISwapChain_GetDesc(sc, &d))) {
            if (d.BufferDesc.Width != g_live_w || d.BufferDesc.Height != g_live_h || !fgb_active()) {
                // shortcut: a resize (or a helper that died) ends the bridge for the session; restart the game to get it back
                g_log("frame bridge: back buffer %ux%u (was %ux%u), helper %s - bridge off until the game restarts", d.BufferDesc.Width,
                      d.BufferDesc.Height, g_live_w, g_live_h, fgb_active() ? "running" : "gone");
                bridge_off();
            } else {
                panel_frame(bb);
                {
                    LARGE_INTEGER q0, q1, qf;
                    QueryPerformanceCounter(&q0);
                    fgb_present(bb);
                    QueryPerformanceCounter(&q1); QueryPerformanceFrequency(&qf);
                    g_bl_present_ms = (double)(q1.QuadPart - q0.QuadPart) * 1000 / qf.QuadPart;
                }
                {   // the helper's fences stuck at all ones (its GPU device was lost): a new helper, 3 times a session at most
                    static int lost;
                    if (!g_switch && fgb_fences_lost()) {
                        if (lost++ < 3) {
                            g_log("frame bridge: the helper's GPU fences are stuck (its device was lost) - starting a new helper (%d of 3)", lost);
                            g_switch = 1;
                        } else g_log("frame bridge: the GPU reset the helper several times - bridge off until the game restarts");
                    }
                }
                if (g_switch && fgb_active()) switch_now();
                if (g_live_state != 1) { ID3D11Resource_Release(bb); bp_frame(); return S_OK; }   // switch_now ended the bridge
                sweep_step();
                render_size_frame();
                render_request_age();
                if (g_sr_on) {   // the next frame's
                    fgb_jitter(&g_jx, &g_jy);
                    // what DLSS is told (the picture keeps g_jx / g_jy): the jitter as applied. Measured (DLSS_LOG 31,
                    // tools/jlag.py, 12 consecutive inputs): the picture carries this frame's jitter, same direction
                    float bx = g_jx, by = g_jy;   // dev (the sweep's jsx= / jsy= / joff=): the sign per axis, the frame
                    if (g_joff) fgb_jitter_at(g_joff, &bx, &by);
                    float tx = (float)g_jsx * bx, ty = (float)g_jsy * by;
                    if (g_jtest == 1) tx = ty = 0;   // dev (the sweep's jtest=): variants of it
                    else if (g_jtest == 2) tx = -tx;
                    else if (g_jtest == 3) ty = -ty;
                    else if (g_jtest == 4 || g_jtest == 5) fgb_jitter_at(g_jtest == 4 ? -1 : 1, &tx, &ty);
                    else if (g_jtest == 6) { tx = -tx; ty = -ty; }
                    fgb_set_jitter(tx, ty);
                }
                ID3D11Resource_Release(bb);
                bp_frame();
                return S_OK;
            }
        }
        if (bb) ID3D11Resource_Release(bb);
    }
    if (sc == g_hid_sc && g_live_state == 2) {   // after the bridge: the frame goes to the window through the mod's swapchain
        ID3D11Resource *bb = backbuffer();
        IDXGISwapChain *own = bb ? fgb_fallback_frame(bb, dxgi_create_sc) : NULL;
        if (bb) ID3D11Resource_Release(bb);
        bp_frame();
        if (!own) return S_OK;
        if (!g_fb_frames++) g_log("frame bridge: the game's frames go to its window through the mod's own swapchain");
        return dxgi_present(own, sync, flags);
    }
    bp_frame();
    return r_present(sc, sync, flags);
}

// ---- the panel's choices
static const char *const SR_KEYS[6] = {"off", "dlaa", "quality", "balanced", "performance", "ultra_performance"};
// each mode's render size / output size (0: not one of Arma's ratios, greyed out)
static const float SR_RATIO[6] = {1, 1, 2.0f / 3, 0, 0.5f, 0};
static const char *const CAP_KEYS[5] = {"off", "auto", "60", "90", "120"};
static const unsigned CAP_FPS[5] = {0, 0, 60, 90, 120};
// the shared helper's options, as Rome 2's: DLSS preset (NVIDIA's model: default = K for DLAA / Quality, M Performance),
// sharpening of the upscaled picture (AMD's RCAS con), V-Sync of the shown frames, the frame-rate counter's corner, and the
// technology (auto: NVIDIA DLSS where the GPU has it, AMD FSR for the rest; fsr; dlss; mixed: DLSS + AMD FSR frame generation)
static const char *const PRESET_KEYS[5] = {"default", "j", "k", "l", "m"};
static const unsigned PRESET_NGX[5] = {0, 10, 11, 12, 13};
static const char *const SHARP_KEYS[4] = {"off", "low", "medium", "high"};
static const float SHARP_CON[4] = {0, 0.42f, 0.66f, 0.87f};
static const char *const FPSC_KEYS[5] = {"off", "top_left", "top_right", "bottom_left", "bottom_right"};
static const char *const TECH_KEYS[4] = {"auto", "fsr", "dlss", "mixed"};
static int g_preset, g_sharp = 2, g_vsync = 1, g_fpsc, g_tech;   // g_sharp: Medium by default (DLSS_LOG 41)
static unsigned tech_helper(void) { return g_tech == 1 ? 2 : g_tech == 3 ? 3 : 1; }   // fgbridge.c's: auto and dlss both 1
static void sr_apply(void) {   // DLSS on when chosen, and always below native (see g_rw)
    int below = g_rw < g_live_w;
    g_sr_on = (g_sr_want || below) && g_rw <= g_live_w;   // Sampling above 100%: no DLSS (it cannot scale down)
    if (!g_sr_on) g_jx = g_jy = 0;
    fgb_set_sr(g_sr_on, g_rw, g_rh);
    fgp_set_note(!g_sr_want && below ? L"Arma's Sampling is below 100%, so DLSS stays on (set Sampling to 100% to turn it off)"
                 : g_rw > g_live_w ? L"Arma's Sampling is above 100%: DLSS is off (it needs 100% or less)" : NULL);
    fgp_set_sr_choices(6);   // all six drawn; fgp_set_sr_mask says which take a click (the caption shows the render size)
}
static void sr_set(int mode) {   // 0 off, 1 DLAA, 2 Quality, 4 Performance
    g_sr_mode = mode >= 0 && mode < 6 ? mode : 0;
    g_sr_want = g_sr_mode != 0;
    float r = SR_RATIO[g_sr_mode];
    if (g_ar_ok && r > 0) {   // Arma renders at the mode's size (asked once the frame is out)
        UINT w = (UINT)(g_live_w * r + 0.5f), h = (UINT)(g_live_h * r + 0.5f);
        if (w != g_rw || h != g_rh) { g_req_w = w; g_req_h = h; g_req_tries = 0; g_req_age = 0; InterlockedExchange(&g_req_on, 1); }
        else InterlockedExchange(&g_req_on, 0);   // already that size: an older request is dropped
    }
    sr_apply();
}
// Scoped (DLSS_LOG 66): the world camera's zoom (its projection's x scale) over 1.12x the least seen (hip: 1.0 at the
// default field of view; RHS 3D aimed 1.25, zoomed 3-6, RHS 2D 8.6, a red dot 1.0) for 6 frames; out after 15 below.
// Only the lens's motion pass (fgbridge.c) runs then. Switching to native while scoped was tried: each render-size change
// froze Arma 0.6-0.7 s (it rebuilds its targets), every time the scope went up or down.
static float g_fx_min = 1e9f; static int g_scoped, g_scope_run;
static void scope_tick(float fx) {
    if (!(fx > 0.05f)) return;
    if (fx < g_fx_min) g_fx_min = fx;
    int want = fx > g_fx_min * 1.12f;
    if (want == g_scoped) { g_scope_run = 0; return; }
    if (++g_scope_run < (want ? 6 : 15)) return;
    g_scope_run = 0;
    g_scoped = want;
    fgb_set_scoped(want);
    g_log(want ? "frame bridge: scoped (zoom %.2f, hip %.2f) - the lens's motion measured" : "frame bridge: scope down (zoom %.2f, hip %.2f)", fx, g_fx_min);
}
// after the frame went to the helper: the render size asked of Arma (its own set-render-size method; armarender.c)
static void render_request(void) {   // Arma's main thread only (input_tick)
    if (!InterlockedCompareExchange(&g_req_on, 0, 0)) return;
    if (ar_set(g_req_w, g_req_h, g_rw, g_rh)) {
        g_log("presets: asked Arma for %ux%u (from %ux%u) - %s", g_req_w, g_req_h, g_rw, g_rh, SR_KEYS[g_sr_mode]);
        InterlockedExchange(&g_req_on, 0);
    } else if (++g_req_tries == 120) {   // two seconds of polls: the engine's size never matched the one rendered
        g_log("presets: Arma's engine object did not match (render %ux%u) - %ux%u not set; use Arma's Sampling", g_rw, g_rh, g_req_w, g_req_h);
        InterlockedExchange(&g_req_on, 0);
    }
}
// the render size the panel's mode wants, for Arma's own settings changes (armarender.c's set-settings hook: a mission
// load no longer puts the stored Sampling back); none before the bridge runs or without the presets
static int panel_want(UINT *w, UINT *h) {
    float r = SR_RATIO[g_sr_mode];
    if (!g_ar_ok || g_live_state != 1 || r <= 0) return 0;
    *w = (UINT)(g_live_w * r + 0.5f);
    *h = (UINT)(g_live_h * r + 0.5f);
    return 1;
}
static void input_tick(void) {   // after each message-pump call of the game
    DWORD t = GetCurrentThreadId();
    g_poll_tid = t;
    if (t == g_load_tid && !g_present_depth) render_request();
}
// Arma's message pump (main thread, once or more per loop, outside rendering) and its Raw Input (mouse / keyboard)
static BOOL(WINAPI *r_peek)(LPMSG, HWND, UINT, UINT, UINT);
static BOOL WINAPI w_peek(LPMSG m, HWND w, UINT a, UINT b, UINT rm) {
    BOOL r = r_peek(m, w, a, b, rm);
    input_tick();
    return r;
}
static UINT(WINAPI *r_rawdata)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
static UINT WINAPI w_rawdata(HRAWINPUT h, UINT cmd, LPVOID data, PUINT size, UINT hdr) {
    UINT r = r_rawdata(h, cmd, data, size, hdr);
    if (cmd == RID_INPUT && data && r != (UINT)-1 && r >= sizeof(RAWINPUTHEADER)) fgp_raw_input((RAWINPUT *)data);
    return r;
}
// per frame on the render thread: a request no main-thread poll took within ~5 s is dropped (logged with the threads)
static void render_request_age(void) {
    if (!InterlockedCompareExchange(&g_req_on, 0, 0) || ++g_req_age < 600) return;
    g_log("presets: %ux%u not set - no message-pump call on Arma's main thread outside Present (main %lu, pump seen on %lu, Present on %u); use Arma's Sampling",
          g_req_w, g_req_h, g_load_tid, g_poll_tid, g_main_tid);
    InterlockedExchange(&g_req_on, 0);
}
// once per frame, after the helper took it: the render size Arma used this frame applies from the next one
static void render_size_frame(void) {
    UINT w = g_fmax_w, h = g_fmax_h;
    g_fmax_w = g_fmax_h = 0;
    if (!w || (w == g_rw && h == g_rh)) return;
    g_rw = w; g_rh = h;
    float r = (float)w / g_live_w;
    g_log("frame bridge: Arma renders %ux%u (Sampling %.0f%%) - %s", w, h, r * 100,
          r > 1.001f ? "above native: DLSS off" : r > 0.99f ? "DLAA / off" : r >= 0.64f ? "DLSS Quality" : r >= 0.55f ? "DLSS Balanced"
          : r >= 0.45f ? "DLSS Performance" : "DLSS Ultra Performance");
    // the panel shows the mode in effect (also after Arma's own Sampling menu); a size of no mode: none lit
    int mode = r > 0.99f && r < 1.001f ? (g_sr_want ? 1 : 0) : r > 0.66f && r < 0.67f ? 2 : r > 0.49f && r < 0.51f ? 4 : -1;
    if (mode >= 0) g_sr_mode = mode;
    fgp_set_sr(mode);
    sr_apply();
}
// dev runs: fgbridge_on.txt holds the choices (line 3 frames to generate, line 4 words: "dlaa", "cap<choice>" unless
// auto, "preset<key>" unless default, "sharp<key>" unless low, "vsyncoff", "fps<corner>", "tech<key>" unless auto, and the
// test words kept)
static void settings_save(void) {
    char l4[192] = {0};
    char capw[16] = {0}, prw[16] = {0}, shw[16] = {0}, fpw[24] = {0}, tew[16] = {0};
    const char *motion = g_motion_mode == MOTION_FAST ? "nomotion" : g_motion_mode == MOTION_WORLD ? "worldmotion" : "";
    const char *w[9] = {g_sr_mode ? SR_KEYS[g_sr_mode] : "", capw, prw, shw, g_vsync ? "" : "vsyncoff", fpw, tew, motion, g_on_test};
    if (g_fcap != 1) snprintf(capw, sizeof capw, "cap%s", CAP_KEYS[g_fcap]);
    if (g_preset) snprintf(prw, sizeof prw, "preset%s", PRESET_KEYS[g_preset]);
    if (g_sharp != 2) snprintf(shw, sizeof shw, "sharp%s", SHARP_KEYS[g_sharp]);   // the default (Medium) not written
    if (g_fpsc) snprintf(fpw, sizeof fpw, "fps%s", FPSC_KEYS[g_fpsc]);
    if (g_tech) snprintf(tew, sizeof tew, "tech%s", TECH_KEYS[g_tech]);
    for (int i = 0; i < 9; i++)
        if (w[i][0]) snprintf(l4 + strlen(l4), sizeof l4 - strlen(l4), "%s%s", l4[0] ? " " : "", w[i]);
    wchar_t temp[MAX_PATH];
    if (wcslen(g_set_path)+20 >= MAX_PATH) { g_log("panel settings path too long"); return; }
    swprintf(temp,MAX_PATH,L"%ls.%lu.tmp",g_set_path,GetCurrentProcessId());
    FILE *f = _wfopen(temp, L"wx");
    if (!f) { g_log("F11 panel: %ls not writable - choices not saved", g_set_path); return; }
    int written = fprintf(f, "%s\n%s\n%u\n%s\n", g_on_lines[0], g_on_lines[1], g_fg, l4);
    if (fclose(f) || written < 0 || !MoveFileExW(temp,g_set_path,MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(temp);
        g_log("panel settings save failed, keeping previous file");
    }
}
// The frame cap on rendered frames, through NVIDIA Reflex's limiter in the helper (Rome 2). Auto (the default): with frame
// generation on, the screen's refresh rate / the frames shown per rendered frame, so every rendered frame gets its
// generated frames; no cap without frame generation. Reflex counts shown frames.
static unsigned g_refresh, g_cap_fps;
static unsigned refresh_hz(HWND w) {
    MONITORINFOEXW mi;
    DEVMODEW dm;
    memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi;
    memset(&dm, 0, sizeof dm); dm.dmSize = sizeof dm;
    HMONITOR m = MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST);
    if (!m || !GetMonitorInfoW(m, (MONITORINFO *)&mi) || !EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) return 0;
    return dm.dmDisplayFrequency > 1 ? dm.dmDisplayFrequency : 0;
}
static void cap_apply(void) {
    unsigned per = g_fg + 1;
    g_cap_fps = g_fcap == 1 ? (g_fg && g_refresh ? g_refresh / per : 0) : CAP_FPS[g_fcap];
    // microseconds per shown frame, rounded up: never above the screen's rate
    fgb_set_frame_limit(g_cap_fps ? (unsigned)ceil(1e6 / ((double)g_cap_fps * per)) : 0);
    fgp_set_cap(g_fcap, g_cap_fps);
    if (g_cap_fps) g_log("frame cap %s: %u rendered fps, %u shown (screen %u Hz, frame generation %ux)", CAP_KEYS[g_fcap], g_cap_fps,
                         g_cap_fps * per, g_refresh, per);
    else g_log("frame cap %s: none%s", CAP_KEYS[g_fcap], g_fcap == 1 ? (g_refresh ? " (frame generation off)" : " (screen rate unknown)") : "");
}
static void panel_sr(int mode) {
    sr_set(mode);
    g_log("F11 panel: DLSS %s%s", SR_KEYS[g_sr_mode], g_sr_want != g_sr_on ? " (stays on: Arma's Sampling is below 100%)" : "");
    settings_save();
}
static void panel_fg(int n) {
    g_fg = (unsigned)n;
    fgb_set_fg((unsigned)n);
    g_log("F11 panel: frame generation %s", n ? (n == 1 ? "2x" : n == 2 ? "3x" : "4x") : "off");
    cap_apply();   // Auto and the fixed caps depend on the frames shown per rendered frame
    settings_save();
}
static void panel_cap(int choice) {
    g_fcap = choice >= 0 && choice < 5 ? choice : 1;
    cap_apply();
    settings_save();
}
static const char *const motion_names[MOTION_COUNT] = {"full", "fast", "world"};
static void panel_motion(int mode) {
    if (mode < 0 || mode >= MOTION_COUNT) return;
    g_motion_mode = mode;
    fgb_world_filter(mode == MOTION_WORLD);
    g_log("F11 panel: motion vectors %s", motion_names[mode]);
    settings_save();
}
static void panel_preset(int choice) {
    g_preset = choice >= 0 && choice < 5 ? choice : 0;
    fgb_set_preset(PRESET_NGX[g_preset]);
    g_log("F11 panel: DLSS preset %s", PRESET_KEYS[g_preset]);
    settings_save();
}
static void panel_sharp(int choice) {
    g_sharp = choice >= 0 && choice < 4 ? choice : 2;
    fgb_set_sharpness(SHARP_CON[g_sharp]);
    g_log("F11 panel: sharpness %s", SHARP_KEYS[g_sharp]);
    settings_save();
}
static void panel_vsync(int on) {
    g_vsync = on != 0;
    fgb_set_vsync(g_vsync);
    g_log("F11 panel: V-Sync %s", g_vsync ? "on" : "off");
    settings_save();
}
static void panel_fps(int corner) {
    g_fpsc = corner >= 0 && corner < 5 ? corner : 0;
    g_log("F11 panel: frame-rate counter %s", FPSC_KEYS[g_fpsc]);
    settings_save();
}
static void panel_tech(int sr, int fg) {   // the panel's drop-downs: AMD FSR upscaling (both FSR), else DLSS with / without FSR frame generation
    g_tech = sr ? 1 : fg ? 3 : 2;
    g_switch = fgb_can_restart();   // a helper that can be replaced: now; otherwise from the next start
    g_log("F11 panel: technology %s (%s)", TECH_KEYS[g_tech], g_switch ? "switching now" : "from the next game start");
    settings_save();
}
// a new helper (with the picked technology) after this frame's Present, then every setting again (Rome 2's switch_now)
static void switch_now(void) {
    g_switch = 0;
    int r = fgb_restart(tech_helper());
    if (r < 0) { g_log("frame bridge: the helper could not be switched - bridge off until the game restarts"); bridge_off(); return; }
    if (!r) return;
    if (g_fg > fgb_fg_max()) g_fg = fgb_fg_max();
    fgb_set_fg(g_fg);
    sr_apply();
    fgb_set_preset(PRESET_NGX[g_preset]);
    fgb_set_sharpness(SHARP_CON[g_sharp]);
    fgb_set_vsync(g_vsync);
    cap_apply();
    fgp_set_fg((int)g_fg);
    fgp_set_presets_available(fgb_helper_has_presets());
    fgp_set_vsync_available(fgb_helper_has_vsync());
    fgp_set_vsync_driver(fgb_driver_vsync());
    fgp_set_tech(fgb_sr_backend() == 2, fgb_fg_backend() == 2);
}
// ---- Screenshots and the settings sweep (Rome 2's / Attila's, dev: tools/sweep_list.py, tools/shot_sheet.py).
// shot_go.txt in the game folder: the next frame's picture at its HUD-less point - DLSS's / FSR's output (or the game's
// scene at Off), before Arma draws its UI and pause menu over it - to shot_<n>.raw (u32 width, height, DXGI format, then
// the rows) with a "screenshot" log line of the settings. sweep.txt: one combination per line, keys left out keep the
// current value: tech=dlss|fsr sr=off|dlaa|quality|performance sharp=off|low|medium|high preset=default|j|k|l|m
// fg=off|2x|3x|4x motion=on|off|world (per-object motion), jtest=normal|zero|flipx|flipy|prev|next|flipxy (what DLSS is told
// of the jitter - Rome 2's Jitter Test; back to normal after),
// jsx= / jsy= +1|-1 (the applied jitter's sign per axis), joff= -1|0|1 (of the frame before / this / after), wait=<frames> (to settle, default 90; 400 after a DLSS / FSR
// switch; a Super Resolution change waits for Arma's new render size too), noshot (a timed line: fps and the per-object
// pass per frame logged, no picture), cap [capn=N: N frames] (after the shot, a motion capture of three frames: every frame's input and
// DLSS output, its jitter, depth, motion vectors - tools/diag.py; needs "motioncap" on fgbridge_on.txt line 4). Each line goes through the F11 panel's own functions; at the end the settings from
// before come back. Pause the game first (Esc) when the shots should compare the same picture.
static int g_shots;
static const char *const JTEST_KEYS[7] = {"normal", "zero", "flipx", "flipy", "prev", "next", "flipxy"};
static void shot_log(int n) {
    static const char *const FGW[4] = {"off", "2x", "3x", "4x"};
    g_log("screenshot %d: shot_%d.raw - super resolution %s (%s), render %ux%u, sharpness %s, preset %s, frame generation %s, motion %s, "
          "jitter told x %+d y %+d frame %+d", n, n,
          SR_KEYS[g_sr_mode], !g_sr_on ? "-" : fgb_sr_backend() == 2 ? "AMD FSR" : "NVIDIA DLSS", g_rw, g_rh, SHARP_KEYS[g_sharp],
          PRESET_KEYS[g_preset], FGW[g_fg < 4 ? g_fg : 0], motion_names[g_motion_mode], g_jsx, g_jsy, g_joff);
}
static void shot_take(ID3D11Resource *bb) {   // at the HUD-less point, after the bridge put the upscaled picture in
    g_shot_armed = 0;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)bb, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc.Count = 1; d.SampleDesc.Quality = 0;
    ID3D11Texture2D *stg = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &stg))) return;
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)stg, bb);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ORIG(map_fn, S_MAP, g_ctx)(g_ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &m))) {
        wchar_t p[MAX_PATH];
        _snwprintf(p, MAX_PATH, L"%ls\\shot_%d.raw", g_dir, ++g_shots);
        FILE *f = _wfopen(p, L"wb");
        if (f) {
            unsigned hdr[3] = {d.Width, d.Height, d.Format};
            fwrite(hdr, 4, 3, f);
            for (UINT y = 0; y < d.Height; y++) fwrite((const unsigned char *)m.pData + (size_t)y * m.RowPitch, 4, d.Width, f);
            fclose(f);
            shot_log(g_shots);
        }
        ORIG(unmap_fn, S_UNMAP, g_ctx)(g_ctx, (ID3D11Resource *)stg, 0);
    }
    ID3D11Texture2D_Release(stg);
}
static char g_sweep[96][128];
static int g_sweep_n, g_sweep_i = -1, g_sweep_wait, g_sweep_waited, g_sweep_shot, g_sweep_cap, g_sweep_old[6], g_sweep_fcap;
static UINT g_sweep_w, g_sweep_h;    // the render size the line's mode wants (0: any)
static LARGE_INTEGER g_sweep_t0;
static unsigned g_sweep_f0, g_sweep_om0;
static double g_sweep_gpu0[4];   // at the line's start: GPU frame interval total, HUD-less step total, motion pass GPU / CPU totals
static unsigned g_sweep_gpun0[4];
void fgb_gpu_totals(double *interval_ms, unsigned *intervals, double *hud_ms, unsigned *huds);
static int sweep_key(const char *l, const char *key, const char *const *names, int n) {
    const char *v = strstr(l, key);
    if (!v) return -1;
    v += strlen(key);
    for (int i = n; i-- > 0;)
        if (!strncmp(v, names[i], strlen(names[i])) && (!v[strlen(names[i])] || strchr(" \t\r\n", v[strlen(names[i])]))) return i;
    return -1;
}
static void sweep_set(int tech, int sr, int sharp, int preset, int fg, int motion) {   // through the panel's functions; -1 keeps it
    if (motion >= 0 && motion != g_motion_mode) panel_motion(motion);   // first: the saves below keep it
    if (tech >= 0 && tech != g_tech) { panel_tech(tech == 1, tech == 1 || tech == 3); g_tech = tech; }   // the exact pick back
    if (sr >= 0 && sr != g_sr_mode) { panel_sr(sr); fgp_set_sr(sr); }
    if (sharp >= 0 && sharp != g_sharp) { panel_sharp(sharp); fgp_set_sharp(sharp); }
    if (preset >= 0 && preset != g_preset) { panel_preset(preset); fgp_set_preset(preset); }
    if (fg >= 0 && (unsigned)fg != g_fg && (unsigned)fg <= fgb_fg_max()) { panel_fg(fg); fgp_set_fg(fg); }
}
static void sweep_apply(const char *l) {
    static const char *const TECH_W[2] = {"dlss", "fsr"}, *const MOTION_W[MOTION_COUNT] = {"on", "off", "world"}, *const FGW[4] = {"off", "2x", "3x", "4x"};
    int t = sweep_key(l, "tech=", TECH_W, 2), sr = sweep_key(l, "sr=", SR_KEYS, 6), jt = sweep_key(l, "jtest=", JTEST_KEYS, 7);
    if (jt >= 0 && jt != g_jtest) { g_jtest = jt; g_log("sweep: DLSS told %s jitter", JTEST_KEYS[jt]); }
    const char *od = strstr(l, "omdbg=");
    g_omdbg = od ? atoi(od + 6) : 0;   // dev: back to normal on lines without it
    const char *oc = strstr(l, "omcost=");
    g_omcost = oc ? atoi(oc + 7) : 0;
    const char *os_ = strstr(l, "omsubpx=");
    if (os_) g_om_subpx_th = (float)atof(os_ + 8);   // dev: kept for the following lines; back to 0.03 after the sweep
    const char *of_ = strstr(l, "omfar=");
    g_om_far_px = of_ ? (float)atof(of_ + 6) : 6;   // dev: per line (A / B lines alternate)
    g_om_timing = 1;
    g_om_cpu = 0; g_om_sov = 0; g_om_calls = 0; memset(g_om_tpart, 0, sizeof g_om_tpart); memset(g_om_tsec, 0, sizeof g_om_tsec);
    fgb_gpu_totals(&g_sweep_gpu0[0], &g_sweep_gpun0[0], &g_sweep_gpu0[1], &g_sweep_gpun0[1]);
    fgb_motion_cost(&g_sweep_gpu0[2], &g_sweep_gpun0[2], &g_sweep_gpu0[3], &g_sweep_gpun0[3]);
    static const char *const LR_W[4] = {"auto", "redraw", "point", "load"};
    int lm = sweep_key(l, "lr=", LR_W, 4);
    if (lm >= 0) g_lr_mode = lm;
    const char *jv;
    if ((jv = strstr(l, "jsx="))) g_jsx = atoi(jv + 4) < 0 ? -1 : 1;
    if ((jv = strstr(l, "jsy="))) g_jsy = atoi(jv + 4) < 0 ? -1 : 1;
    if ((jv = strstr(l, "joff="))) g_joff = atoi(jv + 5) < -1 ? -1 : atoi(jv + 5) > 1 ? 1 : atoi(jv + 5);
    if (sr >= 0 && SR_RATIO[sr] <= 0) { g_log("sweep: %s is not one of Arma's render sizes - kept %s", SR_KEYS[sr], SR_KEYS[g_sr_mode]); sr = -1; }
    int old_tech = g_tech, old_sr = g_sr_mode;
    sweep_set(t < 0 ? -1 : t ? 1 : 2, sr, sweep_key(l, "sharp=", SHARP_KEYS, 4), sweep_key(l, "preset=", PRESET_KEYS, 5), sweep_key(l, "fg=", FGW, 4),
              sweep_key(l, "motion=", MOTION_W, MOTION_COUNT));
    const char *fc = strstr(l, "fcap=");   // dev: this line's rendered-frame cap (0 none); the panel's choice back after
    if (fc) {
        unsigned v = (unsigned)atoi(fc + 5), per = g_fg + 1;
        g_cap_fps = v; g_sweep_fcap = 1;
        fgb_set_frame_limit(v ? (unsigned)ceil(1e6 / ((double)v * per)) : 0);
        g_log("sweep: frame cap %u rendered fps (%u shown)", v, v * per);
    } else if (g_sweep_fcap) { g_sweep_fcap = 0; cap_apply(); }
    g_sweep_wait = g_tech != old_tech ? 400 : 90;
    const char *w = strstr(l, "wait=");
    if (w && atoi(w + 5) > 0) g_sweep_wait = atoi(w + 5);
    g_sweep_w = g_sweep_h = 0;
    // a new mode: Arma's new size first
    if (g_ar_ok && g_sr_mode != old_sr && SR_RATIO[g_sr_mode] > 0) { g_sweep_w = (UINT)(g_live_w * SR_RATIO[g_sr_mode] + 0.5f); g_sweep_h = (UINT)(g_live_h * SR_RATIO[g_sr_mode] + 0.5f); }
    g_sweep_waited = 0;
    g_sweep_shot = 0;
    g_sweep_cap = 0;
    QueryPerformanceCounter(&g_sweep_t0);
    g_sweep_f0 = g_frame;
    g_sweep_om0 = g_om_draws;
}
static void bench_row(void) {
    static LARGE_INTEGER last, qf;
    static double last_om, last_mp;
    static unsigned last_rh, last_skip, last_sub, last_icp;
    if (!qf.QuadPart) QueryPerformanceFrequency(&qf);
    if ((g_frame & 31) == 0) {   // the trigger file, every 32 frames
        wchar_t p[MAX_PATH];
        _snwprintf(p, MAX_PATH, L"%ls\\bench_go.txt", g_dir);
        int want = GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
        if (want && !g_bl) {
            SYSTEMTIME st; GetLocalTime(&st);
            _snwprintf(p, MAX_PATH, L"%ls\\bench", g_dir); CreateDirectoryW(p, NULL);
            _snwprintf(p, MAX_PATH, L"%ls\\bench\\bench_%04u%02u%02u_%02u%02u%02u.csv", g_dir, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
            g_bl = _wfopen(p, L"w");
            if (g_bl) {
                setvbuf(g_bl, NULL, _IOFBF, 1 << 20);
                fprintf(g_bl, "frame,time,qpc_ms,frame_ms,present_ms,tech,sr,fg_shown,render_w,render_h,sharp,preset,motion,om_draws,om_still_skipped,om_far_chunks_skipped,so_vertices,om_cpu_ms,"
                              "motion_pass_cpu_total_ms,motion_pass_cpu_n,gpu_frame_total_ms,gpu_frame_n,gpu_hudless_total_ms,gpu_hudless_n,motion_pass_gpu_total_ms,motion_pass_gpu_n,rehooks,record_copies,cam_x,cam_y,camera_frame\n");
                g_om_timing = 1;
                g_log("benchmark log on: %ls", p);
            }
            QueryPerformanceCounter(&last);
            last_om = g_om_cpu; last_rh = g_rehooks; last_skip = g_om_ownskip; last_sub = g_om_subpx; last_icp = g_om_icopies;
            return;
        }
        if (!want && g_bl) { fclose(g_bl); g_bl = NULL; g_om_timing = g_sweep_i >= 0; g_log("benchmark log off"); return; }
    }
    if (!g_bl) return;
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    double fms = (double)(now.QuadPart - last.QuadPart) * 1000 / qf.QuadPart;
    last = now;
    SYSTEMTIME st; GetLocalTime(&st);
    double g[6]; unsigned gn[6];
    fgb_gpu_totals(&g[0], &gn[0], &g[1], &gn[1]);
    fgb_motion_cost(&g[2], &gn[2], &g[3], &gn[3]);
    (void)last_mp;
    // the camera's motion this frame (DLSS_LOG 53): where a point at the screen's centre and depth 0.98 was last frame,
    // render pixels (previous minus current) - a frame with the wrong camera shows as a spike between its neighbours
    float cam[2] = {0, 0};
    {
        const float *r = g_om_reproj;
        float x = r[2] * 0.98f + r[3], y = r[6] * 0.98f + r[7], w = r[14] * 0.98f + r[15];
        if (fabsf(w) > 1e-6f) { cam[0] = x / w * 0.5f * (float)g_rw; cam[1] = -y / w * 0.5f * (float)g_rh; }
    }
    fprintf(g_bl, "%u,%02u:%02u:%02u.%03u,%.3f,%.3f,%.3f,%s,%s,%u,%u,%u,%s,%s,%d,%d,%u,%u,%.0f,%.4f,%.3f,%u,%.3f,%u,%.3f,%u,%.3f,%u,%u,%u,%.2f,%.2f,%d\n",
            g_frame, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, (double)now.QuadPart * 1000 / qf.QuadPart, fms, g_bl_present_ms,
            !g_sr_on ? "off" : fgb_sr_backend() == 2 ? "fsr" : "dlss", SR_KEYS[g_sr_mode], g_fg + 1, g_rw, g_rh, SHARP_KEYS[g_sharp], PRESET_KEYS[g_preset],
            g_motion_mode != MOTION_FAST && g_om_ok, g_om_nseg, g_om_ownskip - last_skip, g_om_subpx - last_sub, g_om_used / 16.0 * 2 - poseBypassed, g_om_cpu - last_om,
            g[3], gn[3], g[0], gn[0], g[1], gn[1], g[2], gn[2], g_rehooks - last_rh, g_om_icopies - last_icp,
            cam[0], cam[1], g_om_vp_frame == g_frame);
    last_om = g_om_cpu; last_rh = g_rehooks; last_skip = g_om_ownskip; last_sub = g_om_subpx; last_icp = g_om_icopies;
}
static void sweep_poll(void) {   // every 32 frames while no sweep runs
    if (g_sweep_i >= 0 || g_live_state != 1 || (g_frame & 31)) return;
    wchar_t p[MAX_PATH];
    _snwprintf(p, MAX_PATH, L"%ls\\shot_go.txt", g_dir);
    if (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES && DeleteFileW(p)) g_shot_armed = 1;
    _snwprintf(p, MAX_PATH, L"%ls\\sweep.txt", g_dir);
    FILE *f = GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES ? _wfopen(p, L"r") : NULL;
    if (!f) return;
    g_sweep_n = 0;
    while (g_sweep_n < 96 && fgets(g_sweep[g_sweep_n], sizeof g_sweep[0], f))
        if (g_sweep[g_sweep_n][0] != '#' && strchr(g_sweep[g_sweep_n], '=')) g_sweep[g_sweep_n][strcspn(g_sweep[g_sweep_n], "\r\n")] = 0, g_sweep_n++;
    fclose(f);
    DeleteFileW(p);
    if (!g_sweep_n) return;
    int old[6] = {g_tech, g_sr_mode, g_sharp, g_preset, (int)g_fg, g_motion_mode};
    memcpy(g_sweep_old, old, sizeof old);
    g_log("sweep: %d combinations from sweep.txt (shots from shot_%d.raw on)", g_sweep_n, g_shots + 1);
    g_sweep_i = 0;
    sweep_apply(g_sweep[0]);
}
static void sweep_step(void) {   // once per frame, after it went to the helper
    sweep_poll();
    if (g_sweep_i < 0 || g_switch) return;
    if (g_sweep_cap) {   // the line's capture (three frames) runs: on when it is written
        if ((g_mc_force || g_mc_left) && g_sweep_cap++ < 600) return;
        g_log("sweep %d: motion capture %d - %s", g_sweep_i + 1, g_mc_k, g_sweep[g_sweep_i]);
    } else if (g_sweep_shot) {   // the shot was asked for this frame: taken at its HUD-less point (or none came: on anyway)
        if (g_shot_armed && g_sweep_shot++ < 30) return;
        g_shot_armed = 0;
        if (strstr(g_sweep[g_sweep_i], " cap") || !strncmp(g_sweep[g_sweep_i], "cap", 3)) {   // then everything of three frames
            if (!g_mc) g_log("sweep %d: cap needs the motioncap word on fgbridge_on.txt line 4 - no capture", g_sweep_i + 1);
            else {
                const char *cn = strstr(g_sweep[g_sweep_i], "capn=");
                g_mc_frames = cn && atoi(cn + 5) >= 2 ? (atoi(cn + 5) > 24 ? 24 : atoi(cn + 5)) : 3;   // consecutive frames
                g_mc_force = 1; g_sweep_cap = 1; return;
            }
        }
    } else {
        int sized = !g_sweep_w || (g_rw == g_sweep_w && g_rh == g_sweep_h);   // Arma renders at the mode's size
        if (++g_sweep_waited < g_sweep_wait || (!sized && g_sweep_waited < 1200)) return;
        LARGE_INTEGER t, qf;
        QueryPerformanceCounter(&t); QueryPerformanceFrequency(&qf);
        double s = (double)(t.QuadPart - g_sweep_t0.QuadPart) / qf.QuadPart;
        unsigned fr = g_frame - g_sweep_f0;
        int nsw = 0, top[4] = {-1, -1, -1, -1};
        for (int i = 0; i < 8192; i++) {
            nsw += g_om_sway[i] > g_frame && g_om_jump[i] <= g_frame;
            if (!g_omvs[i].bc || !(g_om_rmax[i] > 0 || g_om_mmax[i] > 0)) continue;
            for (int k = 0; k < 4; k++)
                if (top[k] < 0 || g_om_rmax[i] + g_om_mmax[i] > g_om_rmax[top[k]] + g_om_mmax[top[k]]) { for (int q = 3; q > k; q--) top[q] = top[q - 1]; top[k] = i; break; }
        }
        for (int k = 0; k < 4 && top[k] >= 0; k++)
            g_log("  instanced records changed most: VS %016llx rotation %.6f, place beyond the camera's move %.5f m (%s)", mc_sum(g_omvs[top[k]].bc, g_omvs[top[k]].len),
                  g_om_rmax[top[k]], g_om_mmax[top[k]], g_om_sway[top[k]] > g_frame ? "sways" : "still");
        memset(g_om_rmax, 0, sizeof g_om_rmax); memset(g_om_mmax, 0, sizeof g_om_mmax);
        g_log("sweep %d of %d: %s (%.1f fps over %.1f s, render %ux%u%s; per-object motion %.1f draws a frame, %d swaying instanced shaders, %u flag readbacks, %u mismatched chunks left out)",
              g_sweep_i + 1, g_sweep_n, g_sweep[g_sweep_i], s > 0 ? fr / s : 0, s, g_rw, g_rh, sized ? "" : " - NOT the mode's size",
              fr ? (double)(g_om_draws - g_sweep_om0) / fr : 0, nsw, g_om_reads, g_om_badjobs);
        {   // where the time went (per frame): the GPU's whole frame, the motion pass on the GPU / CPU, om_draw on the game's thread
            double g[4]; unsigned gn[4];
            fgb_gpu_totals(&g[0], &gn[0], &g[1], &gn[1]);
            fgb_motion_cost(&g[2], &gn[2], &g[3], &gn[3]);
            for (int i = 0; i < 4; i++) { g[i] -= g_sweep_gpu0[i]; gn[i] -= g_sweep_gpun0[i]; }
            g_log("  cost a frame: frame %.2f ms (GPU busy-to-busy %.2f ms), motion pass GPU %.3f ms / CPU %.3f ms, per-object draws on the game's thread %.3f ms, stream-out %.2f M vertices (omcost %d)",
                  fr && s > 0 ? s * 1000 / fr : 0, gn[0] ? g[0] / gn[0] : 0, gn[2] ? g[2] / gn[2] : 0, gn[3] ? g[3] / gn[3] : 0,
                  fr ? g_om_cpu / fr : 0, fr ? g_om_sov / fr / 1e6 : 0, g_omcost);
            if (fr) g_log("  per-object draws a frame: %.0f calls; ms without a pass %.3f, before the passes %.3f, the passes %.3f; of all: unseen check %.3f, instanced lookup %.3f, pairing %.3f",
                          (double)g_om_calls / fr, g_om_tsec[0] / fr, g_om_tsec[1] / fr, g_om_tsec[2] / fr, g_om_tpart[0] / fr, g_om_tpart[1] / fr, g_om_tpart[2] / fr);
        }
        g_log("  instanced records compared: %u jobs (%.1f a frame), GPU threads seeing sway %u, a jump %u; largest camera move given %.4f m; %.1f draws a frame left out under %.2f px",
              g_om_jobs, fr ? (double)g_om_jobs / fr : 0, g_om_swayjobs, g_om_jumpjobs, g_om_dcam_max, fr ? (double)g_om_subpx / fr : 0, OM_SUBPX);
        g_om_subpx = 0;
        g_log("  still objects skipped (own motion under %.2f px): %.1f draws a frame; draw hooks found swapped back by d3d11 %.1f times a frame", OM_SUBPX, fr ? (double)g_om_ownskip / fr : 0, fr ? (double)g_rehooks / fr : 0);
        g_log("  gun layer: %s, %.1f redraws a frame, handed over in %u frames, laid over the output in %u", g_gl_ok ? "on" : "OFF", fr ? (double)g_gl_draws / fr : 0, g_gl_handed, fgb_gun_layer_frames());
        g_log("  scope lens's exact motion: %s, %.1f lens draws mapped a frame", g_lm_ok ? "on" : "OFF", fr ? (double)g_lm_draws / 6 / fr : 0);
        g_gl_draws = g_gl_handed = 0; g_lm_draws = 0;
        g_rehooks = 0;
        g_om_ownskip = 0;
        g_om_jobs = g_om_swayjobs = g_om_jumpjobs = 0; g_om_dcam_max = 0;
        if (!strstr(g_sweep[g_sweep_i], "noshot")) { g_shot_armed = 1; g_sweep_shot = 1; return; }
    }
    if (++g_sweep_i < g_sweep_n) { sweep_apply(g_sweep[g_sweep_i]); return; }
    g_sweep_i = -1;   // the settings from before the sweep
    g_jtest = 0; g_jsx = g_jsy = 1; g_joff = 0; g_lr_mode = 0; g_omdbg = 0; g_omcost = 0; g_om_timing = 0; g_om_subpx_th = 0.03f; g_om_far_px = 6;
    sweep_set(g_sweep_old[0], g_sweep_old[1], g_sweep_old[2], g_sweep_old[3], g_sweep_old[4], g_sweep_old[5]);
    if (g_sweep_fcap) { g_sweep_fcap = 0; cap_apply(); }
    g_log("sweep done: %d lines, shots up to shot_%d.raw; the settings from before are back", g_sweep_n, g_shots);
}
// Nearest-rank P99 of 120 game intervals is the second largest. Scan
// twice a second, with no sorting, allocation or additional GPU queries.
typedef struct {
    LONGLONG ticks[120], last, start;
    unsigned count, next, frames, shown;
} FrameTimes;
static double frame_p99(const FrameTimes *m, LONGLONG hz) {
    if (m->count < 120) return 0;
    LONGLONG worst = 0, second = 0;
    for (unsigned i = 0; i < 120; i++) {
        LONGLONG t = m->ticks[i];
        if (t >= worst) { second = worst; worst = t; }
        else if (t > second) second = t;
    }
    return second * 1000.0 / hz;
}
static int frame_sample(FrameTimes *m, LONGLONG now, LONGLONG hz, unsigned shown) {
    LONGLONG delta = now - m->last;
    if (!m->last || delta < 0 || delta > hz) {   // discard loading / restart gaps over one second
        m->start = m->last = now;
        m->shown = shown;
        m->count = m->next = m->frames = 0;
        return 0;
    }
    m->last = now;
    m->ticks[m->next] = delta;
    m->next = (m->next + 1) % 120;
    if (m->count < 120) m->count++;
    m->frames++;
    return now - m->start >= hz / 2;
}
static void panel_frame(ID3D11Resource *bb) {
    static FrameTimes m;
    static LARGE_INTEGER qf;
    LARGE_INTEGER t;
    if (!qf.QuadPart) QueryPerformanceFrequency(&qf);
    QueryPerformanceCounter(&t);
    unsigned sh = fgb_shown();
    int ready = frame_sample(&m, t.QuadPart, qf.QuadPart, sh);
    if (!m.count) g_recent_p99 = 0;
    if (ready) {
        double dt = (double)(t.QuadPart - m.start) / qf.QuadPart;
        g_recent_p99 = frame_p99(&m, qf.QuadPart);
        fgp_set_fps(m.frames / dt, (sh - m.shown) / dt, g_recent_p99);
        m.frames = 0; m.start = t.QuadPart; m.shown = sh;
    }
    fgp_set_msaa(g_sr_on ? g_frame_msaa : 0);
    fgp_frame(bb, g_out_hwnd);
}

// The helper's flip swapchain needs the game's window to itself (Attila: "Access is denied" next to the game's), so the
// bridge starts before the game's swapchain exists and the game's swapchain goes to a hidden window of the same size.
static HWND hidden_window(UINT w, UINT h) {
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"fgb_hidden";
    RegisterClassW(&wc);
    return CreateWindowExW(0, L"fgb_hidden", L"", WS_POPUP, 0, 0, w, h, NULL, NULL, wc.hInstance, NULL);
}
// Exclusive fullscreen on the hidden window would cover the screen with a picture nobody draws (Attila 6.3.1): the game's
// swapchain stays windowed; its fullscreen requests are answered without switching, and it is told the state it asked for.
static BOOL g_fs_wanted;
static HRESULT(STDMETHODCALLTYPE *r_setfs)(IDXGISwapChain *, BOOL, IDXGIOutput *);
static HRESULT(STDMETHODCALLTYPE *r_getfs)(IDXGISwapChain *, BOOL *, IDXGIOutput **);
static HRESULT STDMETHODCALLTYPE w_setfs(IDXGISwapChain *sc, BOOL fs, IDXGIOutput *target) {
    if (sc != g_hid_sc) return r_setfs(sc, fs, target);
    if (fs != g_fs_wanted) g_log("frame bridge: the game switches to %s - kept as a borderless window", fs ? "fullscreen" : "windowed");
    g_fs_wanted = fs;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE w_getfs(IDXGISwapChain *sc, BOOL *fs, IDXGIOutput **target) {
    if (sc != g_hid_sc) return r_getfs(sc, fs, target);
    if (fs) *fs = g_fs_wanted;
    if (target) {
        *target = NULL;
        if (g_fs_wanted && FAILED(IDXGISwapChain_GetContainingOutput(sc, target))) *target = NULL;
    }
    return S_OK;
}

static void take_swapchain(IDXGISwapChain *sc) {
    if (g_sc == sc) return;   // D3D11CreateDeviceAndSwapChain's swapchain came through the factory's CreateSwapChain already
    g_sc = sc;   // shortcut: the newest swapchain is the game's (a resize recreates buffers, not the swapchain)
    if (g_staging) { ID3D11Texture2D_Release(g_staging); g_staging = NULL; }
    void **vt = *(void ***)sc;
    void **sl = &vt[offsetof(IDXGISwapChainVtbl, Present) / sizeof(void *)];
    // DXGI slots are hooked once (all swapchains share the vtable): a mod hooked on top of ours calls ours as its
    // original, so hooking again would make ours call it back forever (Attila 6.3, a new swapchain in game)
    if (!r_present) {
        r_present = *sl;
        patch_slot(sl, (void *)w_present);
        g_present_real = dxgi_own(vt, offsetof(IDXGISwapChainVtbl, Present) / sizeof(void *), (void *)r_present, "Present");
    }
    if (sc == g_hid_sc && !r_setfs) {
        sl = &vt[offsetof(IDXGISwapChainVtbl, SetFullscreenState) / sizeof(void *)];
        r_setfs = *sl;
        patch_slot(sl, (void *)w_setfs);
        sl = &vt[offsetof(IDXGISwapChainVtbl, GetFullscreenState) / sizeof(void *)];
        r_getfs = *sl;
        patch_slot(sl, (void *)w_getfs);
    }
}
static void log_sc_desc(const char *what, const DXGI_SWAP_CHAIN_DESC *d, HRESULT hr) {
    g_log("bridge probe: %s %ux%u format %u buffers %u swap effect %u windowed %d flags 0x%x sample count %u -> 0x%08lx%s", what,
          d->BufferDesc.Width, d->BufferDesc.Height, d->BufferDesc.Format, d->BufferCount, d->SwapEffect, d->Windowed, d->Flags,
          d->SampleDesc.Count, hr, g_sc ? " (a later swapchain: the probe follows it)" : "");
}
static HRESULT STDMETHODCALLTYPE w_create_sc(IDXGIFactory *f, IUnknown *dev, DXGI_SWAP_CHAIN_DESC *d, IDXGISwapChain **out) {
    if (!d || !dev) return r_create_sc(f, dev, d, out);
    DXGI_SWAP_CHAIN_DESC dd = *d;
    if (g_live_state == 1) {   // shortcut: a second swapchain (settings change) ends the bridge; restart the game to get it back
        g_log("frame bridge: the game makes a new swapchain (%ux%u) - DLSS off until the game restarts", d->BufferDesc.Width, d->BufferDesc.Height);
        bridge_off();
    }
    if (g_live && g_live_state == 0) {
        // the swapchain's device is the game's (here inside D3D11CreateDeviceAndSwapChain: the device is made already)
        ID3D11Device *nd = NULL;
        if (SUCCEEDED(IUnknown_QueryInterface(dev, &iid_device, (void **)&nd)) && nd != g_dev) {
            if (g_ctx) ID3D11DeviceContext_Release(g_ctx);
            if (g_dev) ID3D11Device_Release(g_dev);
            g_dev = nd;
            nd = NULL;
            ID3D11Device_GetImmediateContext(g_dev, &g_ctx);
            hook_context();
        }
        if (nd) ID3D11Device_Release(nd);
        RECT rc = {0};
        GetClientRect(d->OutputWindow, &rc);
        g_live_w = d->BufferDesc.Width ? d->BufferDesc.Width : (UINT)rc.right;
        g_live_h = d->BufferDesc.Height ? d->BufferDesc.Height : (UINT)rc.bottom;
        HWND hid = NULL;
        g_live_state = g_ctx && (hid = hidden_window(g_live_w, g_live_h)) &&
                               fgb_start(g_dev, g_ctx, d->OutputWindow, g_live_w, g_live_h, d->BufferDesc.Format, g_helper, g_sl, g_dir, g_fg, g_log)
                           ? 1 : 2;
        if (g_live_state == 1) {
            wm_init();
            fgb_history_callback(history_pack);
            fgb_world_filter(g_motion_mode == MOTION_WORLD);
            g_rw = g_live_w; g_rh = g_live_h;
            g_sr_want = g_sr_mode != 0;
            g_log("frame bridge: DLSS %s (%s; projection jittered)", SR_KEYS[g_sr_mode],
                  g_ar_ok ? "the modes set Arma's render size" : "render size from Arma's Sampling: 100% = DLAA, below = DLSS upscaling");
            // The helper clamps unsupported multipliers. Use its effective
            // value for both the Reflex limit and the F11 readout.
            if (g_fg > fgb_fg_max()) g_fg = fgb_fg_max();
            g_refresh = refresh_hz(d->OutputWindow);
            g_out_hwnd = d->OutputWindow;
            cap_apply();
            FgpApply ap = {panel_sr, panel_fg, panel_motion, panel_cap, panel_preset, panel_sharp, NULL, panel_vsync, panel_fps, panel_tech, NULL};
            fgb_set_preset(PRESET_NGX[g_preset]);
            fgb_set_sharpness(SHARP_CON[g_sharp]);
            fgb_set_vsync(g_vsync);
            // motion: MotionMode, -1 when the pass could not be made
            int pok = fgp_init(g_dev, g_ctx, g_live_w, g_live_h, d->BufferDesc.Format, g_sr_mode, (int)g_fg, g_om_ok ? g_motion_mode : -1, ap);
            fgp_set_key(VK_F11, L"F11");   // Arma: F1..F10 pick squad members
            fgp_set_sr_mask(g_ar_ok ? 0x17 : 0x03);   // Off, DLAA, Quality, Performance (with Arma's render size reachable)
            fgp_set_preset(g_preset);
            fgp_set_sharp(g_sharp);
            fgp_set_presets_available(fgb_helper_has_presets());
            fgp_set_vsync(g_vsync);
            fgp_set_vsync_available(fgb_helper_has_vsync());
            fgp_set_vsync_driver(fgb_driver_vsync());
            fgp_set_fps_counter(g_fpsc);
            {   // the drop-downs show the pick; auto shows what runs
                int tsr = g_tech == 1, tfg = g_tech == 1 || g_tech == 3;
                if (g_tech == 0) { tsr = fgb_sr_backend() == 2; tfg = fgb_fg_backend() == 2; }
                fgp_set_tech(tsr, tfg);
            }
            sr_set(g_sr_mode);   // the saved mode: Arma is asked for its size once the first frame is out
            fgp_set_cap(g_fcap, g_cap_fps);
            g_log("F11 panel: %s (F11 opens it; arrow keys or the mouse change it; choices are saved)", pok ? "ready" : "NOT available");
            dd.OutputWindow = hid; dd.BufferDesc.Width = g_live_w; dd.BufferDesc.Height = g_live_h;
            if (!dd.Windowed) {
                dd.Windowed = TRUE;
                g_fs_wanted = TRUE;
                g_log("frame bridge: the game asked for exclusive fullscreen - it runs as a borderless window while the bridge is on");
            }
            g_out_hwnd = d->OutputWindow;
        } else if (hid) DestroyWindow(hid);
    }
    // after the bridge a swapchain on the game's window is never shown (fgbridge.c, fallback): the game's new one goes to a
    // hidden window too and its frames reach the window through the mod's swapchain
    if (g_live_state == 2 && g_out_hwnd && d->OutputWindow == g_out_hwnd) {
        RECT rc = {0};
        GetClientRect(d->OutputWindow, &rc);
        UINT w = d->BufferDesc.Width ? d->BufferDesc.Width : (UINT)rc.right, h = d->BufferDesc.Height ? d->BufferDesc.Height : (UINT)rc.bottom;
        HWND hid = w && h ? hidden_window(w, h) : NULL;
        if (hid) {
            dd.OutputWindow = hid; dd.BufferDesc.Width = w; dd.BufferDesc.Height = h;
            g_fs_wanted = !d->Windowed;
            dd.Windowed = TRUE;
        }
    }
    fgb_fallback_close();   // ours belongs to the previous swapchain
    g_hid_sc = NULL;
    HRESULT hr = r_create_sc(f, dev, &dd, out);
    int hidden = SUCCEEDED(hr) && dd.OutputWindow != d->OutputWindow;
    if (FAILED(hr) && g_live_state == 1) { g_log("frame bridge: the game's swapchain on the hidden window failed (0x%08lx) - bridge off", hr); bridge_off(); }
    if (FAILED(hr) && dd.OutputWindow != d->OutputWindow) hr = r_create_sc(f, dev, d, out);
    log_sc_desc(hidden ? "CreateSwapChain (on the bridge's hidden window)" : "CreateSwapChain", d, hr);
    if (SUCCEEDED(hr) && out && *out) {
        if (hidden) g_hid_sc = *out;
        take_swapchain(*out);
    }
    return hr;
}

typedef HRESULT(WINAPI *factory_fn)(REFIID, void **);
static factory_fn r_factory;
static HRESULT WINAPI w_factory(REFIID r, void **out) {
    HRESULT hr = r_factory(r, out);
    if (SUCCEEDED(hr) && out && *out) {
        void **vt = *(void ***)*out;
        void **sl = &vt[offsetof(IDXGIFactoryVtbl, CreateSwapChain) / sizeof(void *)];
        if (!r_create_sc) {
            r_create_sc = *sl;
            patch_slot(sl, (void *)w_create_sc);
            g_create_real = dxgi_own(vt, offsetof(IDXGIFactoryVtbl, CreateSwapChain) / sizeof(void *), (void *)r_create_sc, "CreateSwapChain");
        }
    }
    return hr;
}

typedef HRESULT(WINAPI *create_fn)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT,
                                   ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
static create_fn r_create;
static void take_device(const char *how, UINT flags, HRESULT hr, const D3D_FEATURE_LEVEL *got, ID3D11Device **dev) {
    g_creates++;
    g_log("bridge probe: %s #%d flags 0x%x -> 0x%08lx, feature level 0x%x", how, g_creates, flags, hr, got ? *got : 0);
    if (SUCCEEDED(hr) && dev && *dev) mc_device_hooks(*dev);
    // the first device only (Attila: video / overlay devices appear later and are not the game's)
    if (SUCCEEDED(hr) && dev && *dev && !g_ctx) {
        g_dev = *dev;
        ID3D11Device_AddRef(g_dev);
        ID3D11Device_GetImmediateContext(g_dev, &g_ctx);
        hook_context();
    }
}
static HRESULT WINAPI w_create(IDXGIAdapter *a, D3D_DRIVER_TYPE t, HMODULE sw, UINT flags, const D3D_FEATURE_LEVEL *fl, UINT nfl,
                               UINT sdk, ID3D11Device **dev, D3D_FEATURE_LEVEL *got, ID3D11DeviceContext **ctx) {
    HRESULT hr = r_create(a, t, sw, flags, fl, nfl, sdk, dev, got, ctx);
    take_device("D3D11CreateDevice", flags, hr, got, dev);
    return hr;
}
typedef HRESULT(WINAPI *createsc_fn)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT,
                                     const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
static createsc_fn r_createsc;
static HRESULT WINAPI w_createsc(IDXGIAdapter *a, D3D_DRIVER_TYPE t, HMODULE sw, UINT flags, const D3D_FEATURE_LEVEL *fl, UINT nfl, UINT sdk,
                                 const DXGI_SWAP_CHAIN_DESC *scd, IDXGISwapChain **sc, ID3D11Device **dev, D3D_FEATURE_LEVEL *got,
                                 ID3D11DeviceContext **ctx) {
    HRESULT hr = r_createsc(a, t, sw, flags, fl, nfl, sdk, scd, sc, dev, got, ctx);
    take_device("D3D11CreateDeviceAndSwapChain", flags, hr, got, dev);
    if (scd) log_sc_desc("swapchain from D3D11CreateDeviceAndSwapChain", scd, hr);
    if (SUCCEEDED(hr) && sc && *sc) take_swapchain(*sc);
    return hr;
}

static void *iat_hook(HMODULE m, const char *dll, const char *name, void *to) {
    unsigned char *b = (unsigned char *)m;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(b + ((IMAGE_DOS_HEADER *)m)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dd->VirtualAddress) return NULL;
    for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(b + dd->VirtualAddress); d->Name; d++) {
        if (_stricmp((char *)(b + d->Name), dll) != 0 || !d->OriginalFirstThunk) continue;
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(b + d->OriginalFirstThunk), *iat = (IMAGE_THUNK_DATA *)(b + d->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            if (strcmp((char *)((IMAGE_IMPORT_BY_NAME *)(b + names->u1.AddressOfData))->Name, name) != 0) continue;
            void *old = (void *)iat->u1.Function;
            DWORD prot;
            if (!old || !VirtualProtect(&iat->u1.Function, sizeof(void *), PAGE_READWRITE, &prot)) return NULL;
            iat->u1.Function = (DWORD_PTR)to;
            VirtualProtect(&iat->u1.Function, sizeof(void *), prot, &prot);
            return old;
        }
    }
    return NULL;
}

// m: arma3_x64.exe (from the proxy's DllMain: its imports are bound, its startup code has not run); dir: the game folder
int install_bridgeprobe(HMODULE m, const wchar_t *dir, void (*log)(const char *fmt, ...)) {
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((unsigned char *)m + ((IMAGE_DOS_HEADER *)m)->e_lfanew);
    g_base = (UINT_PTR)m;
    g_size = nt->OptionalHeader.SizeOfImage;
    g_log = log;
    wcsncpy(g_dir, dir, MAX_PATH - 1);
    r_create = (create_fn)iat_hook(m, "d3d11.dll", "D3D11CreateDevice", (void *)w_create);
    r_createsc = (createsc_fn)iat_hook(m, "d3d11.dll", "D3D11CreateDeviceAndSwapChain", (void *)w_createsc);
    r_factory = (factory_fn)iat_hook(m, "dxgi.dll", "CreateDXGIFactory", (void *)w_factory);
    log("bridge probe: imports wrapped: D3D11CreateDevice %s, D3D11CreateDeviceAndSwapChain %s, CreateDXGIFactory %s (exe timestamp %08lX)",
        r_create ? "yes" : "NO", r_createsc ? "yes" : "NO", r_factory ? "yes" : "NO", (unsigned long)nt->FileHeader.TimeDateStamp);
    if (!r_create && !r_createsc) { log("bridge probe: no D3D11 device import found - not installed"); return 0; }
    log("bridge probe on: D3D11 device / swapchain watched; bridge_go.txt in the game folder captures the next frame");
    // dev: fgbridge_on.txt (helper64.exe path, Streamline dir, frames to generate 0..3, options); release: the package's
    // FrameBridge folder next to this DLL (helper, NVIDIA's and AMD's files) and the choices in FrameBridge\settings.txt
    // (lines 1-2 empty, made by the panel; none at first: the defaults)
    _snwprintf(g_set_path, MAX_PATH, L"%ls\\fgbridge_on.txt", g_dir);
    FILE *f = _wfopen(g_set_path, L"r");
    int rel = 0;
    if (!f) {
        wchar_t h[MAX_PATH];
        _snwprintf(h, MAX_PATH, L"%ls\\FrameBridge\\helper64.exe", g_dir);
        rel = GetFileAttributesW(h) != INVALID_FILE_ATTRIBUTES;
        if (rel) { _snwprintf(g_set_path, MAX_PATH, L"%ls\\FrameBridge\\settings.txt", g_dir); f = _wfopen(g_set_path, L"r"); }
    }
    if (f || rel) {
        char l[4][MAX_PATH] = {{0}};
        for (int i = 0; f && i < 4 && fgets(l[i], MAX_PATH, f); i++) l[i][strcspn(l[i], "\r\n")] = 0;
        if (f) fclose(f);
        if (rel) {
            l[0][0] = l[1][0] = 0;   // never paths from the file: the package's folder
            _snwprintf(g_helper, MAX_PATH, L"%ls\\FrameBridge\\helper64.exe", g_dir);
            _snwprintf(g_sl, MAX_PATH, L"%ls\\FrameBridge", g_dir);
        } else {
            MultiByteToWideChar(CP_ACP, 0, l[0], -1, g_helper, MAX_PATH);
            MultiByteToWideChar(CP_ACP, 0, l[1], -1, g_sl, MAX_PATH);
        }
        g_fg = (unsigned)atoi(l[2]);
        g_live = g_helper[0] && g_sl[0] && g_fg <= 3;
        snprintf(g_on_lines[0], MAX_PATH, "%s", l[0]);
        snprintf(g_on_lines[1], MAX_PATH, "%s", l[1]);
        {   // "preset<key>", "sharp<key>", "fps<corner>", "tech<key>", "vsyncoff"; the defaults without a word
            char t[MAX_PATH + 2];
            snprintf(t, sizeof t, " %s ", l[3]);   // whole words
            for (char *c = t; *c; c++) if (*c == '\t') *c = ' ';
            // Legacy "dlss" means DLAA. "techdlss" only chooses the backend.
            g_dlaa = strstr(t, " dlss ") || strstr(t, " dlaa ");
            g_sr_mode = strstr(t, " quality ") ? 2 : strstr(t, " performance ") ? 4 : g_dlaa ? 1 : rel && !f ? 2 : 0;
            g_motion_mode = strstr(t, " nomotion ") ? MOTION_FAST : strstr(t, " worldmotion ") ? MOTION_WORLD : MOTION_FULL;
            g_fcap = 1;
            char w[32];
            for (int i = 0; i < 5; i++) { snprintf(w, sizeof w, " cap%s ", CAP_KEYS[i]); if (strstr(t, w)) g_fcap = i; }
            for (int i = 0; i < 5; i++) { snprintf(w, sizeof w, " preset%s ", PRESET_KEYS[i]); if (strstr(t, w)) g_preset = i; }
            for (int i = 0; i < 4; i++) { snprintf(w, sizeof w, " sharp%s ", SHARP_KEYS[i]); if (strstr(t, w)) g_sharp = i; }
            for (int i = 0; i < 5; i++) { snprintf(w, sizeof w, " fps%s ", FPSC_KEYS[i]); if (strstr(t, w)) g_fpsc = i; }
            for (int i = 0; i < 4; i++) { snprintf(w, sizeof w, " tech%s ", TECH_KEYS[i]); if (strstr(t, w)) g_tech = i; }
            g_vsync = !strstr(t, " vsyncoff ");
        }
        fgb_set_tech(tech_helper());
        g_mc = strstr(l[3], "motioncap") != NULL;   // motion capture for the benchmark (kept on save, as the test words)
        snprintf(g_on_test, sizeof g_on_test, "%s%s%s", strstr(l[3], "fakeamd") ? "fakeamd" : "", strstr(l[3], "fakeamd") && g_mc ? " " : "",
                 g_mc ? "motioncap" : "");   // "nomotion" is the panel's (Motion Vectors: Fast), saved with the choices
        if (g_live) g_dev_di8_created = fgp_di8_created;
        if (g_live) {   // DllMain: Arma's main thread
            g_load_tid = GetCurrentThreadId();
            r_peek = (BOOL(WINAPI *)(LPMSG, HWND, UINT, UINT, UINT))iat_hook(m, "user32.dll", "PeekMessageA", (void *)w_peek);
            r_rawdata = (UINT(WINAPI *)(HRAWINPUT, UINT, LPVOID, PUINT, UINT))iat_hook(m, "user32.dll", "GetRawInputData", (void *)w_rawdata);
            log("  input: message pump %s, Raw Input %s (the panel's mouse / keys, the presets' main-thread calls)",
                r_peek ? "hooked" : "NOT found", r_rawdata ? "hooked" : "NOT found");
        }
        if (g_live) g_ar_ok = ar_init((const unsigned char *)m, (unsigned)g_size, log);
        if (g_ar_ok && ar_hook_settings(NULL, panel_want, log)) log("presets: Arma's own settings changes keep the panel's render size");
        if (strstr(l[3], "fakeamd")) { fgb_set_test_not_nvidia(1); log("  test: GPU treated as not NVIDIA (AMD FSR in auto)"); }
        log("frame bridge %s: helper %ls, Streamline %ls, frame generation %ux%s; preset %s, sharpness %s, V-Sync %s, FPS counter %s, technology %s",
            g_live ? "armed" : "NOT armed (bad settings file)", g_helper, g_sl, g_fg + 1, g_dlaa ? ", DLSS" : "", PRESET_KEYS[g_preset],
            SHARP_KEYS[g_sharp], g_vsync ? "on" : "off", FPSC_KEYS[g_fpsc], TECH_KEYS[g_tech]);
    }
    return 1;
}
