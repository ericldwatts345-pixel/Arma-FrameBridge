#include "build_mode.h"
// Arma 3 x64, D3D11. Observe scene and UI boundaries on the immediate
// context. The game supplies its own geometry, projection and viewport.
// Normal startup accepts only the packaged helper. Low-level diagnostic
// overrides are available to the developer build.
#define COBJMACROS
#include <windows.h>
#include "bridge_path.h"
#include "frame_bridge.h"
#include "settings_panel.h"
#include "shader_links.h"
#include "shader_programs.h"
#include "shaders/motion.h"
static int reconstruct=1,passes_started;
#include "motion_mode.h"
#include "settings_source.h"
static int benchmark_requested;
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
void (*g_log_tick)(void);
static UINT_PTR g_base, g_size;   // arma3_x64.exe
static ID3D11Device *g_dev;
static ID3D11DeviceContext *g_ctx;
static IDXGISwapChain *g_sc;
static int g_creates;

static unsigned g_frame, g_presents, g_present_other_thread, g_sync[5], g_main_tid, g_nested, g_ecl;
static struct { UINT_PTR ret; unsigned game_ret, n; } g_callers[8];
#ifdef FGB_DEV
static int g_armed;
#endif
static int g_capturing, g_captures, g_camera_left;
static unsigned g_dumps, g_sets, g_draws, g_set_draws, g_set_bb, g_cam_writes, g_cam_bytes;
static FILE *g_cap, *g_cam;
static ID3D11Texture2D *g_staging;

static const GUID iid_resource = {0xdc8e63f3, 0xd12b, 0x4952, {0xb4, 0x7b, 0x5e, 0x45, 0x02, 0x6a, 0x86, 0x2d}};
static const GUID iid_device = {0xdb6f6ddb, 0xac77, 0x4e88, {0x82, 0x53, 0x81, 0x9d, 0xf9, 0xbb, 0xf1, 0x40}};

#include "world_depth.h"
static double g_recent_p99;
static int g_switch;   // a new helper after this frame's Present: a panel pick of DLSS / FSR, or recovery
static void switch_now(ID3D11Resource *bb);
static void apply_backend(void);
// live bridge state: 0 not started, 1 running, 2 permanent fallback, 3 switching through fallback
static int g_live;
static _Atomic int g_live_state;
static wchar_t g_helper[MAX_PATH], g_sl[MAX_PATH], g_set_path[MAX_PATH];   // g_set_path: where the panel's choices are kept
static unsigned g_fg;
static UINT g_live_w, g_live_h;
static HWND game_hidden;
static int bridge_descriptor(const DXGI_SWAP_CHAIN_DESC *d,UINT w,UINT h){
    return d && w && h && w<=D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION && h<=D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
           d->BufferDesc.Format==DXGI_FORMAT_R8G8B8A8_UNORM && d->SampleDesc.Count==1 && !d->SampleDesc.Quality &&
           (d->BufferUsage&DXGI_USAGE_RENDER_TARGET_OUTPUT);
}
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
static void scope_tick(float fx);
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
// Observe, don't overwrite the saved Sampling choice. A matching depth
// format, viewport and stable recurrence outrank an auxiliary target's size.
typedef struct {UINT w,h,views,matched;} RenderCandidate;
static RenderCandidate candidates[12];
static UINT candidate_count,observed_vw,observed_vh;
static void observe_depth(const D3D11_TEXTURE2D_DESC *d){
    if(!d->Width || !d->Height || d->ArraySize!=1 || d->MipLevels!=1 || d->SampleDesc.Count!=1 ||
       d->Format!=DXGI_FORMAT_R24G8_TYPELESS || !(d->BindFlags&D3D11_BIND_DEPTH_STENCIL) ||
       llabs((long long)d->Width*g_live_h-(long long)d->Height*g_live_w)>g_live_w)return;
    UINT i=0;
    while(i<candidate_count && (candidates[i].w!=d->Width || candidates[i].h!=d->Height))i++;
    if(i==_countof(candidates))return;
    if(i==candidate_count)candidates[candidate_count++]=(RenderCandidate){d->Width,d->Height,0,0};
    candidates[i].views++;
    if(observed_vw==d->Width && observed_vh==d->Height)candidates[i].matched++;
}
static int g_sr_want = 1;                 // the panel / settings choice
static ID3D11Texture2D *g_lr;             // the render-sized HUD-less input (the upscale draw drawn again)
static ID3D11RenderTargetView *g_lr_rtv;
static UINT g_lr_w, g_lr_h;
static unsigned g_lr_frame = ~0u, g_lr_draws;
// the F11 panel (fgpanel.c, Rome 2's with keyboard control for Arma) and the choices it changes
// armarender.c: Arma's own render size (Sampling) set from the panel's DLSS modes
#include "armarender.h"
static int panel_want(UINT *w, UINT *h);
static int g_ar_ok;                 // the method and the engine object fit this game version
static int g_sr_mode;               // 0 off, 1 DLAA, 2 Quality, 3 Balanced, 4 Performance, 5 Ultra Performance
// A render size asked of Arma. Carried out on Arma's main thread (the one that loaded this DLL; its main loop and video
// menu run there) from its message pump (PeekMessageA), never inside Present: Present runs on the main thread too, and a
// size change from inside it waited for room in the render-command ring that another thread drains (0x169B3EB) while
// that thread waited for the main thread to leave Present (in-game freeze, DLSS_LOG 16 / 17).
static UINT g_req_w, g_req_h;
static volatile LONG g_req_on;      // set (release) after w / h by the panel's thread, taken by the main thread
static SRWLOCK request_lock=SRWLOCK_INIT;
static unsigned g_req_tries;
static uint64_t request_generation,request_deadline;
static int request_busy;
static void cancel_request(void){
    AcquireSRWLockExclusive(&request_lock);
    request_generation++;
    InterlockedExchange(&g_req_on,0);
    ReleaseSRWLockExclusive(&request_lock);
}
static void request_size(UINT w,UINT h){
    AcquireSRWLockExclusive(&request_lock);
    request_generation++;
    g_req_w=w;g_req_h=h;g_req_tries=0;
    request_deadline=GetTickCount64()+5000;
    InterlockedExchange(&g_req_on,g_live_state==1 && (w!=g_rw || h!=g_rh || request_busy));
    ReleaseSRWLockExclusive(&request_lock);
}
static DWORD g_load_tid, g_poll_tid;   // the thread that loaded this DLL; the last thread seen pumping messages
static __thread int g_present_depth;   // inside the game's Present on this thread (also the nested-Present guard)
static void panel_commit(void);
static void cancel_request(void);
static int g_sweep_i=-1;
static int batching,temporary_settings,save_after_switch;
#ifdef FGB_DEV
static unsigned committed_files;
#endif
static unsigned pending_mask,desired_fg;
static int pending[10];
static int queued(int slot,int value){
    if(batching!=1)return 0;
    pending_mask|=1u<<slot;
    pending[slot]=value;
    return 1;
}
void (*g_dev_di8_created)(void *di);   // proxy.c calls it with the game's DirectInput: the panel hides its keys / clicks
static char g_on_lines[2][MAX_PATH], g_on_test[64];   // fgbridge_on.txt's helper / Streamline lines and test words, kept on save
static int g_fcap = 1;   // the frame cap choice: 0 off, 1 auto, 2.. 60 / 90 / 120
static void panel_frame(ID3D11Resource *bb);
static void render_size_frame(void);
static void render_request(void);
static void render_request_age(void);
static float g_jx, g_jy;
static unsigned g_jit_writes, g_msaa_seen, g_ui_unjittered, g_frame_msaa;
#include "optics_targets.h"
static ID3D11Texture2D *g_wm;   // the gun layer, the camera-locked mask (defined with their passes below)
static ID3D11Texture2D *g_wdp; static unsigned g_wdp_frame;   // the world's depth before the gun (lm_keep_depth, below)
static unsigned g_wm_draws;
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
static int dump_supported(const D3D11_TEXTURE2D_DESC *d){
    return d->Width>=2 && d->Height>=2 && d->Width<=16384 && d->Height<=16384 &&
           d->ArraySize==1 && d->MipLevels==1 && d->SampleDesc.Count==1 &&
           (d->Format==DXGI_FORMAT_R8G8B8A8_UNORM || d->Format==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
            d->Format==DXGI_FORMAT_B8G8R8A8_UNORM || d->Format==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
}
static void dump_bb(const char *where) {
    if (g_dumps >= 40) return;
    ID3D11Resource *bb = backbuffer();
    if (!bb) { fprintf(g_cap, "    -> no back buffer to dump\n"); return; }
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)bb, &d);
    HRESULT hr;
    ID3D11Device *device=NULL;
    ID3D11Resource_GetDevice(bb,&device);
    int supported=device && device==g_dev && dump_supported(&d);
    if(device)ID3D11Device_Release(device);
    if(!supported){ID3D11Resource_Release(bb);return;}
    if(g_staging){
        D3D11_TEXTURE2D_DESC old;
        ID3D11Texture2D_GetDesc(g_staging,&old);
        ID3D11Texture2D_GetDevice(g_staging,&device);
        int same=device==g_dev && dump_supported(&old) && old.Width==d.Width && old.Height==d.Height &&
                 old.Format==d.Format && old.SampleDesc.Quality==d.SampleDesc.Quality;
        if(device)ID3D11Device_Release(device);
        if(!same){ID3D11Texture2D_Release(g_staging);g_staging=NULL;}
    }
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
    unsigned hw=d.Width/2,hh=d.Height/2,hdr[3]={hw,hh,d.Format};
    int ok=m.pData && m.RowPitch>=4*d.Width &&
           BRIDGE_PATH(p,L"%ls\\bridge_bb_%d_%02u.raw",g_dir,g_captures,g_dumps);
    unsigned *row=ok?malloc((size_t)hw*4):NULL;
    FILE *f=row?_wfopen(p,L"wb"):NULL;
    ok=f && fwrite(hdr,4,3,f)==3;
    for(unsigned y=0;ok && y<hh;y++){
        const unsigned *src=(const unsigned*)((const unsigned char*)m.pData+(size_t)y*2*m.RowPitch);
        for(unsigned x=0;x<hw;x++)row[x]=src[x*2];
        ok=fwrite(row,4,hw,f)==hw;
    }
    if(f){if(fclose(f))ok=0;if(!ok)DeleteFileW(p);}
    free(row);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_staging, 0);
    if(!ok){fprintf(g_cap,"    -> dump rejected or incomplete\n");return;}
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
typedef struct { void **vt; void *orig[NSLOT], *foreign[NSLOT]; } ContextHooks;
static ContextHooks g_vts[16],*last_hooks;
static unsigned hook_scans, hook_foreign, hook_lookups;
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
            g_log("World 24 depth viewport %.7g..%.7g, %u samples, adjusted %u/%u frames",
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
    if(!reconstruct)return;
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
    ContextHooks *k=last_hooks;
    if(!k || k->vt!=vt){hook_context();return;}
#define CHANGED(name,fn,s) (vt[offsetof(ID3D11DeviceContextVtbl,name)/sizeof(void*)]!=(void*)fn && \
     vt[offsetof(ID3D11DeviceContextVtbl,name)/sizeof(void*)]!=k->foreign[s])
    if(CHANGED(Draw,w_d,S_D) || CHANGED(DrawIndexed,w_dip,S_DIP) ||
       CHANGED(DrawIndexedInstanced,w_dii,S_DII) || CHANGED(DrawInstanced,w_di,S_DI))hook_context();
#undef CHANGED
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
    ID3D11Resource *r = NULL, *bb = rtv0?backbuffer():NULL;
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
    observe_depth(&td);
    if (td.Width == g_rw && td.Height == g_rh) {
        g_lv_main = 1;   // the main view (prepass, MSAA scene, resolve); shadows / scopes use other sizes
        if (td.Format == DXGI_FORMAT_R24G8_TYPELESS && td.ArraySize == 1) scene_samples = td.SampleDesc.Count;
        if (td.SampleDesc.Count > g_frame_msaa) g_frame_msaa = td.SampleDesc.Count;
        if (td.SampleDesc.Count > 1 && g_sr_on && !g_msaa_seen++)
            g_log("frame bridge: the game renders with %ux MSAA - DLSS replaces it: set Antialiasing (FSAA) and PPAA off in Arma's "
                  "video options (MSAA costs GPU time and blurs what DLSS gets)", td.SampleDesc.Count);
        // the depth the bridge reads: single-sample R24G8 (with MSAA on, Arma's resolve; prepass depth is D24S8 with no
        // shader view)
        if (td.SampleDesc.Count == 1 && td.Format == DXGI_FORMAT_R24G8_TYPELESS && td.ArraySize==1 && td.MipLevels==1) {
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
#include "shader_cache.h"
typedef void(STDMETHODCALLTYPE *vsset_fn)(ID3D11DeviceContext *, ID3D11VertexShader *, ID3D11ClassInstance *const *, UINT);
// Texture mip bias below native size (Rome 2's DLSS_LOG 45 / 46, NVIDIA's DLSS guide 3.5): the scene's textures are
// sampled with log2(render width / output width) more bias (Quality -0.58, Performance -1; none at DLAA, as Rome 2 settled
// on: NVIDIA's extra -1 changed the game's look), else they come out one mip too blurry for the upscaled picture. Only
// while the main view draws (scene-sized depth bound); shadow-comparison samplers and samplers with no mips as they are.
// The game's samplers are kept referenced (a freed one's address must not come back as another sampler).
typedef void(STDMETHODCALLTYPE *smp_fn)(ID3D11DeviceContext *, UINT, UINT, ID3D11SamplerState *const *);
typedef void(STDMETHODCALLTYPE *rsvp_fn)(ID3D11DeviceContext *, UINT, const D3D11_VIEWPORT *);
typedef void(STDMETHODCALLTYPE *pssrv_fn)(ID3D11DeviceContext *, UINT, UINT, ID3D11ShaderResourceView *const *);
typedef struct {ID3D11SamplerState *game,*ours;uint64_t used;} MipEntry;
static MipEntry g_mip[64][4];
static unsigned g_nmip;
static uint64_t mip_clock;
static ID3D11Device *mip_device; // identity only; g_dev owns the device
static UINT mip_w,mip_output;
static float mip_bias;
static void retire_mip(MipEntry entry){
    if(entry.game)ID3D11SamplerState_Release(entry.game);
    if(entry.ours)ID3D11SamplerState_Release(entry.ours);
}
static void mip_reset(void){
    if(g_nmip){
        for(unsigned i=0;i<_countof(g_mip);i++)
            for(unsigned k=0;k<4;k++)retire_mip(g_mip[i][k]);
        memset(g_mip,0,sizeof g_mip);
    }
    g_nmip=mip_w=mip_output=0;mip_device=NULL;
}
static ID3D11SamplerState *mip_biased(ID3D11SamplerState *s,MipEntry *old){
    uint32_t hash=(uint32_t)((UINT_PTR)s>>4)*2654435761u;
    MipEntry *set=g_mip[hash>>26],*victim=set;
    for(unsigned i=0;i<4;i++){
        if(set[i].game==s){set[i].used=++mip_clock;return set[i].ours;}
        if(set[i].used<victim->used)victim=set+i;
    }
    D3D11_SAMPLER_DESC d;
    ID3D11SamplerState_GetDesc(s,&d);
    if((d.Filter&0x80) || !(d.MaxLOD>0))return s;
    d.MipLODBias=fmaxf(-16,d.MipLODBias+mip_bias);
    ID3D11SamplerState *o=NULL;
    if(FAILED(ID3D11Device_CreateSamplerState(g_dev,&d,&o)))return s;
    ID3D11SamplerState_AddRef(s);
    if(victim->game)*old=*victim;
    else g_nmip++;
    *victim=(MipEntry){s,o,++mip_clock};
    return o;
}
static void STDMETHODCALLTYPE w_pssmp(ID3D11DeviceContext *c, UINT start, UINT n, ID3D11SamplerState *const *s) {
    if(c==g_ctx && g_live_state==1 && g_lv_main && g_sr_on && g_rw && g_rw<g_live_w && s && n && n<=16){
        if(g_rw!=mip_w || g_live_w!=mip_output || g_dev!=mip_device){
            mip_reset();
            mip_device=g_dev;mip_w=g_rw;mip_output=g_live_w;
            mip_bias=log2f((float)mip_w/mip_output);
        }
        ID3D11SamplerState *b[16];
        MipEntry evicted[16];unsigned count=0;
        for(UINT i=0;i<n;i++){
            MipEntry old={0};
            b[i]=s[i]?mip_biased(s[i],&old):NULL;
            if(old.game)evicted[count++]=old;
        }
        ORIG(smp_fn,S_PSSMP,c)(c,start,n,b);
        // A later slot may have displaced an earlier slot's replacement.
        while(count)retire_mip(evicted[--count]);
        return;
    }
    ORIG(smp_fn,S_PSSMP,c)(c,start,n,s);
}
// viewport and pixel-shader-resource sets: only the re-hook check - d3d11 swapped its draws back at these too (DLSS_LOG
// 62: bridgelive_test's scope lens and glass, drawn after only these, went unhooked once a redraw of the glass was added)
static void STDMETHODCALLTYPE w_rsvp(ID3D11DeviceContext *c, UINT n, const D3D11_VIEWPORT *vp) {
    ORIG(rsvp_fn, S_RSVP, c)(c, n, vp);
    if(c==g_ctx && g_live_state==1 && n==1 && vp && vp->TopLeftX==0 && vp->TopLeftY==0 &&
       vp->Width>0 && vp->Height>0 && vp->Width<=16384 && vp->Height<=16384){
        observed_vw=(UINT)(vp->Width+0.5f);observed_vh=(UINT)(vp->Height+0.5f);
    }else if(c==g_ctx)observed_vw=observed_vh=0;
    if (c == g_ctx && g_live_state == 1) rehook_check(c);
}
// A glass draw can switch pixel shaders immediately before Draw, after
// the last vertex/texture state change. Check the context at that point too.
typedef void(STDMETHODCALLTYPE *psset_fn)(ID3D11DeviceContext *,ID3D11PixelShader *,ID3D11ClassInstance *const *,UINT);
static void STDMETHODCALLTYPE w_psset(ID3D11DeviceContext *c, ID3D11PixelShader *ps, ID3D11ClassInstance *const *ci, UINT n) {
    ORIG(psset_fn,S_PSSET,c)(c,ps,ci,n);
    if(c==g_ctx && g_live_state==1 && (g_lv_main || g_lv_bb))rehook_check(c);
}
// The post-process shader can bind its last constants immediately before
// the scene copy. Missing that draw includes the first HUD draw in SR.
static void STDMETHODCALLTYPE w_pscb(ID3D11DeviceContext *c,UINT start,UINT n,ID3D11Buffer *const *b){
    ORIG(cbs_fn,S_PSCB,c)(c,start,n,b);
    // A PS constant update can replace the draw slots even between a
    // weapon pixel-shader bind and its very next draw (75% eyepiece).
    if(c==g_ctx && g_live_state==1 && (g_lv_main || g_lv_bb))rehook_check(c);
}
static void STDMETHODCALLTYPE w_pssrv(ID3D11DeviceContext *c, UINT start, UINT n, ID3D11ShaderResourceView *const *v) {
    ORIG(pssrv_fn, S_PSSRV, c)(c, start, n, v);
    if (c == g_ctx && g_live_state == 1) rehook_check(c);
}
static void STDMETHODCALLTYPE w_vsset(ID3D11DeviceContext *c, ID3D11VertexShader *vs, ID3D11ClassInstance *const *ci, UINT n) {
    ORIG(vsset_fn, S_VSSET, c)(c, vs, ci, n);
    if(c==g_ctx && g_live_state==1 && reconstruct)g_om_vi=bind_vertex_shader(vs);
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

#include "renderer/capture.inl"

// candidate camera buffers: every constant buffer up to 4096 bytes (Arma's layout is unknown); returns its size
typedef float Projection[28];
_Static_assert(sizeof(Projection)==112,"Arma cb2 upload width");
typedef struct {ID3D11DeviceContext *ctx;ID3D11Resource *res;void *data;UINT sub,bytes;int scene,record;} LiveMap;
static LiveMap mapped_cb[64];
static unsigned mapped_count,mapped_overflows;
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
static int g_gl_now,g_gl_shared; static unsigned g_gl_frame=~0u,g_gl_draws,g_gl_handed;
static ID3D11ShaderResourceView *g_wdp_srv,*g_lm_saved;
static D3D11_VIEWPORT g_lm_vp[16]; static UINT g_lm_nvp; static D3D11_RECT g_lm_sc[16]; static UINT g_lm_nsc;
static int g_lm_now;
static unsigned g_lm_frame=~0u,g_wdp_frame=~0u,g_lm_draws;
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
            ID3DBlob *b=NULL;
            pD3DCompile compile=fgb_compile;
            if (!compile || FAILED(compile(msdepth_src,sizeof msdepth_src-1,"msDepth",NULL,NULL,"cs","cs_5_0",0,0,&b,NULL))) return 0;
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
        g_gl_frame==g_frame ? gun[0].color : NULL, g_gl_frame==g_frame ? gun[!g_gl_shared].color : NULL,
        g_gl_frame==g_frame ? gun[0].depth : NULL,g_gl_frame==g_frame ? gun[!g_gl_shared].depth : NULL};
    static const wchar_t *names[]={L"early",L"wdp",L"din",L"dz",L"mv",L"sr",L"out",L"glr",L"glo",L"gldr",L"gldo"};
    for (unsigned i=0;i<_countof(tex);i++) if (tex[i]) mc_tex((ID3D11Resource *)tex[i],names[i]);
}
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
static int wm_apply(ID3D11ShaderResourceView *depth, float jx, float jy) {
    if (!g_wm_draws || !depth) return 0;   // nothing camera-locked this frame (or no depth to test it against)
    g_wm_frames++;
    float k[24] = {0};
    memcpy(k, g_om_reproj, 64);
    UINT rw=g_rw<g_live_w?g_rw:g_live_w,rh=g_rh<g_live_h?g_rh:g_live_h;
    if(!rw || !rh)return 0;
    k[16]=(float)rw;k[17]=(float)rh;k[18]=jx;k[19]=jy;
    k[22]=scene_range.lo; k[23]=scene_range.hi;
    k[20]=0;   // the lens's exact motion off: its edge left to the camera's far motion as before (DLSS_LOG 64)
    k[21] = g_gl_frame == g_frame && g_wdp_frame == g_frame && g_wdp_srv;   // the gun layer's coverage and the world's depth: glass shows the world
    if (g_lm_frame == g_frame) fgb_lens_layer(lens_out[RENDER_WHITE].read,lens_out[RENDER_BLACK].read,lens_out[OUTPUT_WHITE].read,lens_out[OUTPUT_BLACK].read);
    ORIG(upd_fn, S_UPD, g_ctx)(g_ctx, (ID3D11Resource *)g_wm_cb, 0, NULL, k, 0, 0);
    ID3D11Buffer *ocb = NULL;
    ID3D11DeviceContext_CSGetConstantBuffers(g_ctx, 0, 1, &ocb);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &g_wm_cb);
    // the game's compute bindings in the slots we use, put back afterwards (as fgbridge.c's camera pass)
    ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
    ID3D11ShaderResourceView *osrv[4] = {0}; ID3D11UnorderedAccessView *ouav[2] = {0};
    ID3D11DeviceContext_CSGetShader(g_ctx, &ocs, oci, &onci);
    ID3D11DeviceContext_CSGetShaderResources(g_ctx, 0, 4, osrv);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(g_ctx, 0, 2, ouav);
    ID3D11DeviceContext_CSSetShader(g_ctx, g_wm_cs, NULL, 0);
    ID3D11ShaderResourceView *msrv[4]={g_wm_srv,depth,k[21]>0?g_wdp_srv:NULL,k[21]>0?gun[0].read:NULL};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,4,msrv);
    ID3D11UnorderedAccessView *wuv[2] = {g_wm_mv_uav, k[21] > 0 ? fgb_depth_uav() : NULL};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, wuv, NULL);
    ID3D11DeviceContext_Dispatch(g_ctx,(rw+7)/8,(rh+7)/8,1);
    if (k[21] > 0) fgb_background(early_frame==g_frame ? early_srv : NULL,g_wdp_srv);
    if (g_gl_frame == g_frame) {
        fgb_gun_layer(gun[0].read,gun[0].depthRead,gun[!g_gl_shared].read,gun[!g_gl_shared].depthRead);
        g_gl_handed++;
    }
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 4, osrv);
    ID3D11DeviceContext_CSSetShader(g_ctx, ocs, onci ? oci : NULL, onci);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, ouav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &ocb);
    if (ocb) ID3D11Buffer_Release(ocb);
    if (ocs) ID3D11ComputeShader_Release(ocs);
    for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
    for (int i = 0; i < 4; i++) if (osrv[i]) ID3D11ShaderResourceView_Release(osrv[i]);
    for (int i = 0; i < 2; i++) if (ouav[i]) ID3D11UnorderedAccessView_Release(ouav[i]);
    return 0;   // no per-object vectors drawn: fgbridge.c fills no holes
}
#include "renderer/motion_storage.inl"
#include "renderer/motion_matching.inl"
#include "renderer/motion_raster.inl"
#include "renderer/motion_classify.inl"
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
        SpatialNode *tree=spatial_tree(me,sg->h);
        int found=0;
        if(tree)found=spatial_find(me,tree,o,sg->pt,o,0,ANY_OTHER)!=NULL;
        else for(int k=g_om_head[me][sg->h];k>=0;k=g_om_obj[me][k].next){
            const OmObj *q=&g_om_obj[me][k];
            if(k!=sg->oi && om_same_mesh(q,o) && spatial_dist(q,sg->pt)<OM_PAIR_NEAR){found=1;break;}
        }
        if(found){
            sg->taken=1;sg->id=0;
            g_om_obj[me][sg->oi].id=++g_om_nextid;
            g_om_taken++;
        }
    }
}
static unsigned borrowed_depths,fallback_depths;
static int motion_pass(ID3D11ShaderResourceView *depth, float jx, float jy) {
    // Raw R24 at the camera-copy instant. Borrow it strictly within
    // this callback. Standalone replay can supply a scene resource only.
    if(depth)borrowed_depths++;
    else if((g_wm_draws || g_om_nseg) && om_depth()){depth=g_om_dep_srv;fallback_depths++;}
    int objects=g_motion_mode!=MOTION_FAST && g_om_ok;
    if(objects){
        for(int i=0;i<g_om_nring;i++)om_ring_flush(g_om_ring+i);
        om_taken();om_classify();om_own_read();
    }
    ID3D11Texture2D *pmv = g_mcf && g_mc_probe ? fgb_mv_texture() : NULL;
    wchar_t pn[16];
    if (pmv) { BRIDGE_PATH(pn, L"mvcam_f%d", g_mc_fi); mc_tex((ID3D11Resource *)pmv, pn); }
    if (g_wm_ok) wm_apply(depth, jx, jy);
    if (pmv) { BRIDGE_PATH(pn, L"mvwm_f%d", g_mc_fi); mc_tex((ID3D11Resource *)pmv, pn); }
    // Snapshot after the optic/weapon mask, so its motion is never a donor.
    int repair = g_motion_mode == MOTION_WORLD && g_om_ok && g_om_nseg && !g_omdbg;
    if (repair) fgb_fill_begin(g_rw,g_rh);
    if(objects)om_apply(depth);
    if (quick_left && fgb_mv_texture()) mc_tex((ID3D11Resource *)fgb_mv_texture(),L"mvBeforeFill");
    if (pmv) { BRIDGE_PATH(pn, L"mvom_f%d", g_mc_fi); mc_tex((ID3D11Resource *)pmv, pn); }
    if(objects){om_so_dump();om_own();}
    return repair;
}
// Core, classifier and advisory readback have separate lifetimes.
// One unsuccessful setup must not retain its predecessor's partial set.
#define OM_DROP(p) do{if(p){IUnknown_Release((IUnknown*)(p));(p)=NULL;}}while(0)
#define OM_ARRAY(a) do{for(unsigned k=0;k<_countof(a);k++)OM_DROP(a[k]);}while(0)
static void classifier_retire(void){
    g_om_cls_ok=0;
    OM_ARRAY(g_om_isrv);OM_ARRAY(g_om_flst);OM_DROP(g_om_fuav);OM_DROP(g_om_prefix);
    OM_DROP(g_om_jsrv);OM_DROP(g_om_jb);OM_DROP(g_om_fsrv);OM_DROP(g_om_flag);OM_DROP(g_om_cs);
}
static void owner_retire(void){
    g_om_own_ok=0;
    OM_ARRAY(g_om_own_st);OM_DROP(g_om_own_uav);OM_DROP(g_om_own_ssrv);
    OM_DROP(g_om_own_sb);OM_DROP(g_om_own_buf);OM_DROP(g_om_own_cb);OM_DROP(g_om_own_cs);
}
static void om_retire(void){
    g_om_ok=0;
    owner_retire();classifier_retire();
    OM_ARRAY(g_om_inst);OM_ARRAY(g_om_so_srv);OM_ARRAY(g_om_so);
    OM_DROP(g_om_rtv);OM_DROP(g_om_bs);OM_DROP(g_om_dss);OM_DROP(g_om_rs);
    OM_DROP(g_om_vs);OM_DROP(g_om_ps);OM_DROP(g_om_il);OM_ARRAY(projection_cb);
    projection_valid=0;OM_DROP(g_om_cb4);OM_DROP(g_om_pcb);
}
static void om_break_chain(void){
    om_ring_cancel();
    g_om_nseg=g_om_njob=g_om_mapped=g_om_used=g_om_used_inst=poseBypassed=seed_bytes=0;
    poses=(PoseSpace){0};
    flag_samples.active=own_samples.active=0;
    memset(g_om_head,-1,sizeof g_om_head);
    memset(g_om_tail,-1,sizeof g_om_tail);
    memset(g_om_cur,-1,sizeof g_om_cur);
    for(int k=0;k<2;k++){
        g_om_n[k]=g_om_iused[k]=0;
        spatial_clear(k);projection_reset(k);
    }
    for(unsigned i=0;i<_countof(g_pools);i++){
        OM_DROP(g_pools[i].source);OM_DROP(g_pools[i].view);OM_DROP(g_pools[i].copy);
    }
    memset(g_pools,0,sizeof g_pools);
    for(unsigned i=0;i<g_om_ncbs;i++)if(g_om_cbs[i].b)IUnknown_Release((IUnknown*)g_om_cbs[i].b);
    memset(g_om_cbs,0,sizeof g_om_cbs);g_om_ncbs=0;
}
#undef OM_ARRAY
#undef OM_DROP

static int om_prepare(int mode){
    if(mode==MOTION_FAST || g_om_ok)return 1;
    if(!om_init()){om_retire();return 0;}
    if(!(g_om_cls_ok=om_cls_init()))classifier_retire();
    if(!(g_om_own_ok=om_own_init()))owner_retire();
    return 1;
}
static int motion_fallback,motion_intent;
static int select_motion(int mode){
    motion_intent=mode;
    int available=!reconstruct || om_prepare(mode);
    if(!available){
        mode=MOTION_FAST;
        g_log("Motion allocation failed. Fast remains available. Select Full or World again to retry.");
    }
    if(g_motion_mode!=mode)om_break_chain();
    g_motion_mode=mode;
    motion_fallback=!available;
    // Register even on a cold Fast start, to support a later F11 change.
    fgb_set_motion(motion_pass);
    fgb_world_filter(mode==MOTION_WORLD);
    return available;
}
#include "renderer/hud_replay.inl"
// Per context, resource and subresource. Mapping is synchronous and the
// game's mapping keeps the resource alive until the corresponding Unmap.
static HRESULT STDMETHODCALLTYPE w_map(ID3D11DeviceContext *c,ID3D11Resource *r,UINT sub,D3D11_MAP t,UINT flags,D3D11_MAPPED_SUBRESOURCE *m){
    if(t==D3D11_MAP_WRITE_DISCARD && c==g_ctx && g_om_nring)om_ring_discard(r);
    HRESULT hr=ORIG(map_fn,S_MAP,c)(c,r,sub,t,flags,m);
    int record=g_mcf && !g_mc_probe;
    int scene=(g_camera_left && g_cam) || (g_lv_main && reconstruct);
    if((record || scene) && c==g_ctx && SUCCEEDED(hr) && m && m->pData && r && t!=D3D11_MAP_READ){
        UINT bytes=mc_cbuffer_size(r);
        scene=scene && bytes<=4096 && (g_cam || bytes==sizeof(Projection) || bytes==240);
        if(bytes && (record || scene)){
            if(mapped_count<_countof(mapped_cb))mapped_cb[mapped_count++]=(LiveMap){c,r,m->pData,sub,bytes,scene,record};
            else if(!mapped_overflows++)g_log("motion: simultaneous constant buffer map limit reached");
        }
    }
    return hr;
}
static void STDMETHODCALLTYPE w_unmap(ID3D11DeviceContext *c,ID3D11Resource *r,UINT sub){
    if(c==g_ctx)for(unsigned i=mapped_count;i;){
        LiveMap a=mapped_cb[--i];
        if(a.ctx!=c || a.res!=r || a.sub!=sub)continue;
        mapped_cb[i]=mapped_cb[--mapped_count];
        if(a.record && g_mcf)mc_cb_write(r,a.data,a.bytes);
        if(a.scene && g_cam)cam_record(r,a.data,a.bytes,"map");
        if(a.scene && g_lv_main && reconstruct){
            live_cb(a.data,a.bytes);
            if(a.bytes==sizeof(Projection) || a.bytes==240){
                float raw[60];
                memcpy(raw,a.data,a.bytes);
                int changed=a.bytes==sizeof(Projection) && jit_patch(a.data);
                g_om_njx=changed?g_jx:0;g_om_njy=changed?g_jy:0;
                if(g_om_ok && g_motion_mode!=MOTION_FAST)om_cb_note(r,raw,a.bytes);
            }
        }
        break;
    }
    ORIG(unmap_fn,S_UNMAP,c)(c,r,sub);
    if(c==g_ctx && g_live_state==1)rehook_check(c);
}
static void STDMETHODCALLTYPE w_upd(ID3D11DeviceContext *c,ID3D11Resource *r,UINT sub,const D3D11_BOX *box,const void *data,UINT rp,UINT dp){
    Projection jit;
    int record=g_mcf && !g_mc_probe;
    if(c==g_ctx && !box && !sub && data && r && (record || (g_camera_left && g_cam) || (g_lv_main && reconstruct))){
        UINT size=mc_cbuffer_size(r);
        if(record && size)mc_cb_write(r,data,size);
        if(size && size<=4096){
            if(g_camera_left && g_cam)cam_record(r,data,size,"update");
            if(g_lv_main && reconstruct && (size==sizeof(Projection) || size==240)){
                live_cb(data,size);
                const void *raw=data;
                int changed=0;
                if(size==sizeof(Projection) && g_sr_on){
                    memcpy(jit,data,sizeof jit);
                    if((changed=jit_patch(jit)))data=jit;
                }
                g_om_njx=changed?g_jx:0;g_om_njy=changed?g_jy:0;
                if(g_om_ok && g_motion_mode!=MOTION_FAST)om_cb_note(r,raw,size);
            }
        }
    }
    ORIG(upd_fn,S_UPD,c)(c,r,sub,box,data,rp,dp);
    if(c==g_ctx && g_live_state==1)rehook_check(c);
}
#include "renderer/optics_replay.inl"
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
#define DRAW_HOOK(call) \
    if(!reconstruct || c!=g_ctx){call;draw_done(c);return;}                         \
    WmSaved s_;                                 \
    g_dl_wm = 0;                                \
    if (ui_begin(c, &s_)) { call; wm_end(c, &s_); } \
    keep_world(c);                              \
    call;                                       \
    LrSaved l_;                                 \
    if (wm_begin(c, &s_)) { call; wm_end(c, &s_); } \
    if (lm_begin(c, &s_, RENDER_WHITE)) { call; lm_end(c, &s_); } \
    if (lm_begin(c, &s_, RENDER_BLACK)) { call; lm_end(c, &s_); } \
    if (lm_begin(c, &s_, OUTPUT_WHITE)) { call; lm_end(c, &s_); } \
    if (lm_begin(c, &s_, OUTPUT_BLACK)) { call; lm_end(c, &s_); } \
    if (gl_begin(c, &s_, 0)) { call; gl_end(c, &s_); } \
    if (gl_begin(c, &s_, 1)) { call; gl_end(c, &s_); } \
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
    if(!keep){g_om_b2=g_om_b4=NULL;g_om_vi=-1;g_lv_main=g_lv_bb=g_cam_locked=0;}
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
    last_hooks=&g_vts[i];
    hook_scans++;
    for (int s = 0; s < NSLOT; s++) {
        void *address=vt[idx[s]];
        if(address==fn[s]){last_hooks->foreign[s]=NULL;continue;}
        if(!address || address==last_hooks->foreign[s])continue;
        last_hooks->foreign[s]=NULL;
        hook_lookups++;
        HMODULE owner = NULL;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)address, &owner);
        if (g_vts[i].orig[s] && owner != d3d) {
            // not d3d11 swapping its own functions back: another mod hooked the slot after us and calls ours as its
            // original; hooking again would make ours call it back forever (Attila 6.3 stack overflow). Left to it.
            last_hooks->foreign[s]=address;hook_foreign++;
            if (!foreign++) {
                wchar_t name[MAX_PATH] = L"?";
                if (owner) BRIDGE_MODULE(owner,name);
                const wchar_t *b = wcsrchr(name, L'\\');
                g_log("bridge probe: context slot %u is now hooked by %ls - left to it (only logged once)", idx[s], b ? b + 1 : name);
            }
            continue;
        }
        if(vt[idx[s]]!=address)continue;
        int repair=g_vts[i].orig[s]!=NULL;
        g_vts[i].orig[s]=address;
        patch_slot(&vt[idx[s]],fn[s]);
        if(repair && vt[idx[s]]==fn[s])g_rehooks++;
    }
}

static unsigned transition_shown,transition_frames;
static void bp_report(void) {
    g_log("motion: %u new animated draws seeded before first match",seed_only);
    g_log("motion depth: %u shared camera views, %u standalone copies",borrowed_depths,fallback_depths);
    g_log("motion search: %u max bucket, %llu indexed queries, %llu leaf candidates, %llu projection copies / %llu uploads avoided, %llu uploads",
          spatial_peak,spatial_queries,spatial_candidates,projection_saved,uploads_saved,projection_uploads);
    g_log("bridge probe: %u table scans, %u module lookups, %u external changes",hook_scans,hook_lookups,hook_foreign);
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
        unsigned game = fgb_frames()+transition_frames, shown = fgb_shown()+transition_shown;
        if (game > last_game && shown >= last_shown)
            g_log("  frame generation set %s, interval shown/game %.2fx (%u/%u)%s",
                  g_fg == 0 ? "off" : g_fg == 1 ? "2x" : g_fg == 2 ? "3x" : "4x",
                  (double)(shown-last_shown)/(game-last_game), shown-last_shown,game-last_game,fgb_fg_backend()==2?" (AMD estimate)":"");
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
        wchar_t name[MAX_PATH] = L"?";
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)g_callers[i].ret, &mod);
        BRIDGE_MODULE(mod,name);
        const wchar_t *b = wcsrchr(name, L'\\');
        g_log("  Present called from %ls+0x%X, capture caller +0x%X: %u times", b ? b + 1 : name,
              (unsigned)(g_callers[i].ret - (UINT_PTR)mod), g_callers[i].game_ret, g_callers[i].n);
    }
}

// once per Present: ends a capture, arms / starts the next one
static int g_preset, g_sharp = 2, g_vsync = 1, g_fpsc, g_tech;   // g_sharp: Medium by default (DLSS_LOG 41)
#include "bench_writer.h"
static void plan_passes(void){
    if(g_live_state!=1)return;
    int recording=record_enabled && !hist.disabled && hist.saves<HIST_LIMIT && !hist.job;
    unsigned flags=(recording || quick_left || g_mcf || g_omdbg || g_shot_armed?READ_COLOR:0) |
        (g_mcf?READ_REACT:0) | (report.file || g_om_timing?READ_TIMING:0) |
        (recording || report.file || g_om_timing || g_omdbg?READ_STATS:0);
    int run=fgb_consumers(flags);
    if(run!=reconstruct){
        reconstruct=run;
        om_break_chain();
        g_om_vi=-1;g_om_b2=g_om_b4=NULL;
        g_cam_locked=0;g_pk_frame=g_scene_frame=g_hud_frame=~0u;
        if(!run)return;
    }
    if(run && (!passes_started || (!g_om_ok && g_motion_mode!=MOTION_FAST))){
        if(!passes_started){passes_started=1;wm_init();}
        else select_motion(g_motion_mode);
        fgp_motion_state(g_motion_mode,motion_fallback);
    }
}
static void bp_frame(void) {
    bench_row();   // before om_frame clears this frame's per-object counts
    g_frame++;
    g_frame_msaa = 0;
    if(!(g_frame&31) && g_log_tick)g_log_tick();
    if(FGB_DEVELOPMENT)fill_poll();
    history_tick();
    quick_frame();
    if(FGB_DEVELOPMENT)mc_frame();
    plan_passes();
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
#ifdef FGB_DEV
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
        FILE *txt=BRIDGE_PATH(p,L"%ls\\bridge_capture_%d.txt",g_dir,g_captures)?_wfopen(p,L"w"):NULL;
        FILE *cam=txt && BRIDGE_PATH(p,L"%ls\\bridge_camera_%d.bin",g_dir,g_captures)?_wfopen(p,L"wb"):NULL;
        if(!txt || !cam || g_cam || g_cap){
            if(cam)fclose(cam);
            if(txt)fclose(txt);
            g_log("bridge probe: capture pair unavailable or previous capture active");
        }else{
            g_cap=txt;g_cam=cam;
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
        BRIDGE_PATH(p, L"%ls\\bridge_go.txt", g_dir);
        if (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES && DeleteFileW(p)) g_armed = 1;
    }
#endif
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
    wchar_t who[MAX_PATH] = L"?";
    if (sm) BRIDGE_MODULE(sm,who);
    const wchar_t *bn = wcsrchr(who, L'\\');
    g_log("frame bridge: %s was already hooked by %ls - the mod's own calls go to %s", name, bn ? bn + 1 : who,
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
    if (!g_present_real) return DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
    return ((HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, UINT, UINT))unhooked((void *)g_present_real, &cache, "Present"))(sc, sync, flags);
}
static HRESULT STDMETHODCALLTYPE dxgi_create_sc(IDXGIFactory *f, IUnknown *dev, DXGI_SWAP_CHAIN_DESC *d, IDXGISwapChain **out) {
    static void *cache;
    return ((HRESULT(STDMETHODCALLTYPE *)(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **))unhooked(
        (void *)g_create_real, &cache, "CreateSwapChain"))(f, dev, d, out);
}
// the bridge off for the session (helper gone, back buffer resized, new swapchain): the game keeps presenting on the
// hidden window and its frames reach the window through the mod's own swapchain (fgb_fallback_frame)
// Keep device and swapchain bookkeeping for the forwarding hooks. All
// backing storage used only for augmented draws can retire independently.
static void release_passes(void){
    passes_started=0;reconstruct=0;
    shader_collect(1);
    ui_depth_release();
    g_om_ok=g_wm_ok=0;
    om_ring_cancel();
    mapped_count=0;
    for(unsigned i=0;i<g_om_ncbs;i++)if(g_om_cbs[i].b)IUnknown_Release((IUnknown*)g_om_cbs[i].b);
    memset(g_om_cbs,0,sizeof g_om_cbs);g_om_ncbs=0;
    g_lv_main=g_lv_bb=0;
#define FGB_DROP(p) do{if(p){IUnknown_Release((IUnknown*)(p));(p)=NULL;}}while(0)
#define RETIRE_ARRAY(a) do{for(unsigned k=0;k<_countof(a);k++)FGB_DROP(a[k]);}while(0)
    detail_cancel();
    for(int i=0;i<g_mc_npend;i++)FGB_DROP(g_mc_pend[i].st);
    g_mc_npend=0;
    for(unsigned i=0;i<g_mc_ntex;i++)FGB_DROP(g_mc_tex[i]);
    g_mc_ntex=0;
    for(unsigned i=0;i<_countof(g_pools);i++){
        FGB_DROP(g_pools[i].source);FGB_DROP(g_pools[i].view);FGB_DROP(g_pools[i].copy);
    }
    mip_reset();
    for(int i=0;i<g_nuib;i++){FGB_DROP(g_uib[i].game);FGB_DROP(g_uib[i].ui);}
    for(int i=0;i<g_nglb;i++){FGB_DROP(g_glb[i].game);FGB_DROP(g_glb[i].gl);}
    g_nmip=g_nuib=g_nglb=0;
    optics_release();
    om_retire();
    dv_release();RETIRE_ARRAY(g_so_st);
    FGB_DROP(g_lrl_vs);FGB_DROP(g_lrl_ps);FGB_DROP(g_lr_point);FGB_DROP(g_lr_rtv);
    FGB_DROP(g_lr);FGB_DROP(g_scene_depth);FGB_DROP(g_pr_so);FGB_DROP(g_pr_st);
    FGB_DROP(g_om_dep_srv);FGB_DROP(g_om_dep);FGB_DROP(early_srv);FGB_DROP(early_color);
    FGB_DROP(ms_out);FGB_DROP(ms_cs);FGB_DROP(ms_view);FGB_DROP(ms_copy);
    FGB_DROP(g_lm_saved);FGB_DROP(g_wdp_srv);FGB_DROP(g_wdp);FGB_DROP(g_wm_rtv);
    FGB_DROP(g_wm_srv);FGB_DROP(g_wm_mv_uav);FGB_DROP(g_wm_ps);FGB_DROP(g_wm_lps);
    FGB_DROP(g_wm_cb);FGB_DROP(g_wm_cs);FGB_DROP(g_wm_dss);FGB_DROP(g_wm_bs);
    FGB_DROP(g_wm);
#undef RETIRE_ARRAY
#undef FGB_DROP
    fgp_release();
}
static void bridge_off(void) {
    if(g_live_state==2)return;
    g_live_state=2;
    fgp_deactivate();
    cancel_request();
    g_switch=pending_mask=0;
    save_after_switch=0;
    g_sweep_i=-1;temporary_settings=0;
    bench_close();
    g_jx=g_jy=0;
    fgb_history_callback(NULL);
    history_release();
    fgb_stop();
    release_passes();
}

static HRESULT STDMETHODCALLTYPE present_body(IDXGISwapChain *sc, UINT sync, UINT flags);
// A Present inside a Present on the same thread (Attila 6.3.2: the Steam overlay's hook led through another mod back into
// ours, round and round until the stack overflowed) goes straight to DXGI. Logged once with its caller.
// A hidden game chain is permanently occluded. Probe the actual fallback
// on its owning thread. A different process owns the helper chain, so use
// the visible parent as a conservative hint without sending a frame.
static HRESULT probe_output(IDXGISwapChain *sc,UINT sync,UINT flags){
    if(sc!=g_hid_sc || !g_live_state)
        return g_present_depth?dxgi_present(sc,sync,flags):r_present(sc,sync,flags);
    if(g_dev){
        HRESULT removed=ID3D11Device_GetDeviceRemovedReason(g_dev);
        if(FAILED(removed))return removed;
    }
    RECT rc;
    if(!g_out_hwnd || !IsWindowVisible(g_out_hwnd) || IsIconic(g_out_hwnd) ||
       !GetClientRect(g_out_hwnd,&rc) || rc.right<=0 || rc.bottom<=0)return DXGI_STATUS_OCCLUDED;
    if((g_live_state==2 || g_live_state==3) && g_main_tid==GetCurrentThreadId()){
        IDXGISwapChain *visible=fgb_fallback_sc();
        if(visible)return dxgi_present(visible,sync,flags);
        HRESULT status=fgb_fallback_status();
        if(FAILED(status))return status;
        // A transient creation failure may need a real Present to retry.
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE w_present(IDXGISwapChain *sc, UINT sync, UINT flags) {
    if(flags&DXGI_PRESENT_TEST)return probe_output(sc,sync,flags);
    if (g_present_depth) {
        if (!g_nested++) {
            UINT_PTR ret = (UINT_PTR)__builtin_return_address(0);
            HMODULE m = NULL;
            wchar_t at[MAX_PATH] = L"?";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)ret, &m))
                BRIDGE_MODULE(m,at);
            const wchar_t *b = wcsrchr(at, L'\\');
            g_log("bridge probe: Present called while a Present was running (from %ls+0x%X) - it goes straight to DXGI (only logged once)",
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
    if(flags&DXGI_PRESENT_TEST)return probe_output(sc,sync,flags);
    if(sc!=g_sc)return r_present(sc,sync,flags);
    g_presents++;
    if (!g_main_tid) g_main_tid = GetCurrentThreadId();
    if (GetCurrentThreadId() != g_main_tid) g_present_other_thread++;
    g_sync[sync < 4 ? sync : 4]++;
    UINT_PTR ret = (UINT_PTR)__builtin_return_address(0);
    unsigned game = 0;
    if(FGB_DEVELOPMENT && (g_capturing || g_mcf))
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
    if(g_live_state==3 && sc==g_hid_sc){
        ID3D11Resource *bb=backbuffer();
        DXGI_SWAP_CHAIN_DESC d;
        int ok=bb && SUCCEEDED(IDXGISwapChain_GetDesc(sc,&d)) &&
               d.BufferDesc.Width==g_live_w && d.BufferDesc.Height==g_live_h && bridge_descriptor(&d,g_live_w,g_live_h);
        if(ok)fgp_transition(bb);
        IDXGISwapChain *own=ok?fgb_fallback_frame(bb,dxgi_create_sc):NULL;
        if(bb)ID3D11Resource_Release(bb);
        LARGE_INTEGER start={0},end;
        if(report.file)QueryPerformanceCounter(&start);
        HRESULT display=own?dxgi_present(own,sync,flags):ok?fgb_fallback_status():E_FAIL;
        if(report.file){QueryPerformanceCounter(&end);bench_direct(display,start,end);}
        transition_frames++;
        if(display==S_OK)transition_shown++;
        int ready=(SUCCEEDED(display) || display==DXGI_ERROR_WAS_STILL_DRAWING)?fgb_switch_poll():-1;
        if(ready<0){
            g_log("frame bridge: replacement failed; using game frames");
            bridge_off();
            if(!ok)goto fallback;
            if(FAILED(display) && display!=DXGI_ERROR_WAS_STILL_DRAWING)fgb_fallback_close();
        }else if(ready){
            g_live_state=1;
            fgb_fallback_close();
            apply_backend();
            fgb_jitter(&g_jx,&g_jy);
            fgb_set_jitter(g_jx,g_jy);
        }
        bp_frame();
        return display;
    }
    if (g_live_state == 1) {   // the helper presents (started in w_create_sc)
        DXGI_SWAP_CHAIN_DESC d;
        ID3D11Resource *bb = backbuffer();
        if (bb && SUCCEEDED(IDXGISwapChain_GetDesc(sc, &d))) {
            fgb_check_late_sr();
            if (d.BufferDesc.Width != g_live_w || d.BufferDesc.Height != g_live_h || !bridge_descriptor(&d,g_live_w,g_live_h) || !fgb_active()) {
                // shortcut: a resize (or a helper that died) ends the bridge for the session; restart the game to get it back
                g_log("frame bridge: back buffer %ux%u (was %ux%u), helper %s - bridge off until the game restarts", d.BufferDesc.Width,
                      d.BufferDesc.Height, g_live_w, g_live_h, fgb_active() ? "running" : "gone");
                bridge_off();
            } else {
                batching=1;
                panel_frame(bb);
                batching=0;
                if(report.file){
                    unsigned producer=fgb_frames();
                    LARGE_INTEGER q0,q1;
                    QueryPerformanceCounter(&q0);
                    fgb_present(bb);
                    QueryPerformanceCounter(&q1);
                    bench_take(producer,fgb_frames()==producer?"failed":"bridge",
                               (double)(q1.QuadPart-q0.QuadPart)*1000/report.freq.QuadPart);
                }else fgb_present(bb);
                if(!fgb_active())bridge_off();
                if(g_live_state==1){
                    panel_commit();
                    static unsigned lost;
                    if(fgb_fences_lost()){
                        if(lost>=3 || !fgb_can_restart()){
                            g_log("frame bridge: recovery unavailable after %u attempt(s), switching to fallback",lost);
                            bridge_off();
                        }else{
                            g_log("frame bridge: lost GPU fences, restarting helper %u/3",++lost);
                            g_switch=2;
                        }
                    }
                }
                if(g_switch && g_live_state==1)switch_now(bb);
                if(g_live_state==3){ID3D11Resource_Release(bb);bp_frame();return S_OK;}
                if(g_live_state!=1){ID3D11Resource_Release(bb);goto fallback;}
                if(FGB_DEVELOPMENT)sweep_step();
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
fallback:
    if (sc == g_hid_sc && g_live_state == 2) {   // after the bridge: the frame goes to the window through the mod's swapchain
        ID3D11Resource *bb = backbuffer();
        IDXGISwapChain *own = bb ? fgb_fallback_frame(bb, dxgi_create_sc) : NULL;
        if (bb) ID3D11Resource_Release(bb);
        bp_frame();
        if(!own){
            if(bb)return fgb_fallback_status();
            HRESULT reason=g_dev?ID3D11Device_GetDeviceRemovedReason(g_dev):E_FAIL;
            return FAILED(reason)?reason:DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
        }
        if (!g_fb_frames++) g_log("frame bridge: the game's frames go to its window through the mod's own swapchain");
        HRESULT result=dxgi_present(own,sync,flags);
        if(FAILED(result) && result!=DXGI_ERROR_WAS_STILL_DRAWING)fgb_fallback_close();
        return result;
    }
    bp_frame();
    return r_present(sc, sync, flags);
}

#include "renderer/settings.inl"
#include "renderer/sweep.inl"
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
    if (!m->last || delta < 0 || shown<m->shown) {   // discard loading / restart gaps over one second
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
    unsigned sh = fgb_shown()+transition_shown;
    int ready = frame_sample(&m, t.QuadPart, qf.QuadPart, sh);
    if (!m.count) g_recent_p99 = 0;
    if (ready) {
        double dt = (double)(t.QuadPart - m.start) / qf.QuadPart;
        g_recent_p99 = frame_p99(&m, qf.QuadPart);
        fgp_set_fps(m.frames / dt, (sh - m.shown) / dt, g_recent_p99);
        m.frames = 0; m.start = t.QuadPart; m.shown = sh;
    }
    static ULONGLONG next_display;
    ULONGLONG now=GetTickCount64();
    if(now>=next_display){
        next_display=now+1000;
        unsigned hz=refresh_hz(g_out_hwnd);
        if(hz!=g_refresh){g_refresh=hz;cap_apply();fgp_set_refresh(g_refresh);}
    }
    fgp_set_msaa(g_sr_on ? g_frame_msaa : 0);
    fgp_frame(bb, g_out_hwnd);
}
#include "renderer/swapchain.inl"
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
    if(SUCCEEDED(hr) && sc && *sc && (!g_hid_sc || *sc==g_hid_sc))take_swapchain(*sc);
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
    SettingsSource source;
    if(!dir || !BRIDGE_PATH(g_dir,L"%ls",dir) || !settings_source(g_dir,&source)){
        log("frame bridge: package missing or unusable path, forwarding input only");
        return 0;
    }
    r_create = (create_fn)iat_hook(m, "d3d11.dll", "D3D11CreateDevice", (void *)w_create);
    r_createsc = (createsc_fn)iat_hook(m, "d3d11.dll", "D3D11CreateDeviceAndSwapChain", (void *)w_createsc);
    r_factory = (factory_fn)iat_hook(m, "dxgi.dll", "CreateDXGIFactory", (void *)w_factory);
    log("bridge probe: imports wrapped: D3D11CreateDevice %s, D3D11CreateDeviceAndSwapChain %s, CreateDXGIFactory %s (exe timestamp %08lX)",
        r_create ? "yes" : "NO", r_createsc ? "yes" : "NO", r_factory ? "yes" : "NO", (unsigned long)nt->FileHeader.TimeDateStamp);
    if (!r_create && !r_createsc) { log("bridge probe: no D3D11 device import found - not installed"); return 0; }
    if(source.packaged || source.lines[0][0]){
        if(source.read_only)log("settings unavailable or malformed: using recovery profile, original file preserved");
        memcpy(g_helper,source.helper,sizeof g_helper);
        memcpy(g_sl,source.runtime,sizeof g_sl);
        memcpy(g_set_path,source.path,sizeof g_set_path);
        if(source.read_only)g_set_path[0]=0;
        PlayerOptions options=source.options;
        g_fg=desired_fg=options.fg;
        g_live=g_helper[0] && g_sl[0];
        memcpy(g_on_lines,source.lines,sizeof g_on_lines);
        g_dlaa=options.sr==1;g_sr_mode=options.sr;
        g_motion_mode=options.motion;g_fcap=options.cap;
        g_preset=options.preset;g_sharp=options.sharp;g_fpsc=options.fps;
        g_tech=options.tech;g_vsync=options.vsync;
        record_enabled=options.history;benchmark_requested=options.benchmark;
        fgb_set_tech(tech_helper());
#ifdef FGB_DEV
        int fake=!source.packaged && strstr(source.lines[3],"fakeamd")!=NULL;
        g_mc=!source.packaged && strstr(source.lines[3],"motioncap")!=NULL;
        snprintf(g_on_test,sizeof g_on_test,"%s%s%s",fake?"fakeamd":"",fake && g_mc?" ":"",g_mc?"motioncap":"");
        fgb_set_test_not_nvidia(fake);
        if(fake)log("  test: GPU treated as not NVIDIA (AMD FSR in auto)");
#endif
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
        else if(g_ar_ok)log("Automatic Sampling can set a size, but a mission reload may restore Arma's Sampling.");
        log("frame bridge %s: helper %ls, Streamline %ls, frame generation %ux%s; preset %s, sharpness %s, V-Sync %s, FPS counter %s, technology %s",
            g_live ? "armed" : "NOT armed (bad settings file)", g_helper, g_sl, g_fg + 1, g_dlaa ? ", DLSS" : "", PRESET_KEYS[g_preset],
            SHARP_KEYS[g_sharp], g_vsync ? "on" : "off", FPSC_KEYS[g_fpsc], TECH_KEYS[g_tech]);
    }
    return 1;
}
