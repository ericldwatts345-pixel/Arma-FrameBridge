#include "build_mode.h"
// Game-side D3D11 producer. The helper owns D3D12 presentation.
// Motion is measured in render pixels, previous minus current. HUD-less
// color and depth are ready before UI drawing. Present submits final color
// and any requested layers under the versioned shared-fence protocol.
#define COBJMACROS
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "profile_shared.h"
#include "bridge_path.h"
#include "frame_bridge.h"
#include "shader_links.h"
#include "shader_programs.h"
#include "shaders/color.h"
#ifdef FGB_RELEASE
#include "release_pair.h"
static HANDLE g_helper_pin;
#endif
#define FGB_DROP(p) do { if(p){ IUnknown_Release((IUnknown*)(p)); (p)=NULL; } } while(0)
#define FGB_CLOSE(p) do { if(p){ CloseHandle(p); (p)=NULL; } } while(0)
#include "view_history.h"
#include "world_depth.h"

static const GUID iid_dxgi_resource1 = {0x30961379, 0x4609, 0x4a41, {0x99, 0x8e, 0x54, 0xfe, 0x56, 0x7e, 0xe0, 0xc1}};
static const GUID iid_device5 = {0x8ffde202, 0xa0e7, 0x45df, {0x9e, 0x01, 0xe8, 0x37, 0x80, 0x1b, 0x5e, 0xa0}};
static const GUID iid_context4 = {0x917600da, 0xf58c, 0x4c33, {0x98, 0xd8, 0x3e, 0x15, 0xb3, 0x90, 0xfa, 0x24}};
static const GUID iid_fence = {0xaffde9d1, 0x1df7, 0x4bb7, {0x8a, 0x34, 0x0f, 0x46, 0x25, 0x1d, 0xab, 0x80}};

static ID3D11Device *g_dev;
static ID3D11DeviceContext *g_ctx;
static ID3D11DeviceContext4 *g_ctx4;
static ID3D11Fence *g_fence, *g_fsr, *g_fdone;   // game: 2n+1 / 2n+2; helper SR queue: n+1; helper present queue: n+1
static ID3D11Texture2D *g_final, *g_hud, *g_d32, *g_mv, *g_srout[2], *g_dcopy;
static UINT g_gpu_vendor;          // the game's adapter (fgb_start): the panel's choices
static wchar_t g_gpu_name[128];
static int gpu_nv_sr=-1,gpu_nv_fg=-1;
static FgbShared *g_sh;
static void remember_support(void){
    // Saved only across restarts of the same device. A forced FSR launch
    // skips the NVIDIA SDK and must not erase an earlier feature query.
    uint32_t caps=g_sh->helper_caps;
    if(caps&FGB_CAP_NV_QUERIED){
        gpu_nv_sr=!!(caps&FGB_CAP_NV_SR);gpu_nv_fg=!!(caps&FGB_CAP_NV_FG);
    }else{
        if(g_sh->sr_backend==1)gpu_nv_sr=1;
        if(g_sh->fg_backend==1)gpu_nv_fg=g_sh->fg_max>0;
    }
}
static ID3D11UnorderedAccessView *g_d32_uav, *g_mv_uav;
static ID3D11ShaderResourceView *g_dcopy_srv, *prior_depth_srv;
static ID3D11Texture2D *prior_depth;
static float prior_jx, prior_jy;
static int prior_valid,prior_seeded,prior_failed;
static ID3D11ComputeShader *g_cs;
static ID3D11Buffer *g_cb;
static HANDLE g_handles[9], g_map, g_wake, g_wake2, g_ack, g_helper;   // wake: the helper SR thread, wake2: its present thread
static HWND g_hwnd;           // the game's window (the helper presents into it)
static UINT g_w, g_h, g_dw, g_dh;
static uint32_t g_n;          // the frame being built
static int g_hud_done, g_waited, g_live, g_hud_post;   // g_hud_post: this frame's HUD-less image after SR is the game's (fgb_hud_post)
static uint32_t g_vsync_off;   // the player turned V-Sync off (fgb_set_vsync)
static double g_vpd[16], g_prev_vpd[16]; static unsigned g_vpd_n = ~0u;   // the game side's vp in double (fgb_set_vpd), frame g_n's
// The helper's view-projections, both about this frame's eye (the world origin moved there): it makes frame generation's
// clipToPrevClip from them in float, and with Arma's camera ~6,500 units out that came 5-35 px off every frame (still
// scenery shook on generated frames only - grass, a door; DLSS took this side's double vectors); about the eye 0.001 px
// (the same motion: prev x T x inv(vp x T) = prev x inv(vp)). Eye: where clip x, y, w are 0 (rows 0, 1, 3).
// shortcut: AMD FSR's cameraPosition (from these in the helper) is then the origin every frame; upgrade if FSR's frame
// generation is seen to need the world position (send it beside the matrices)
void fgb_set_vpd(const double vp[16]) { memcpy(g_vpd, vp, sizeof g_vpd); g_vpd_n = g_n; }
void fgb_camera_rel(const double *vp, const double *prev, float *vp_out, float *prev_out) {
    const double *r[3] = {vp, vp + 4, vp + 12};
    double a[3][3], b[3], e[3] = {0};
    for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) a[i][j] = r[i][j]; b[i] = -r[i][3]; }
    double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                 a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    if (det > 1e-30 || det < -1e-30)
        for (int k = 0; k < 3; k++) {
            double t[3][3];
            for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) t[i][j] = j == k ? b[i] : a[i][j];
            e[k] = (t[0][0] * (t[1][1] * t[2][2] - t[1][2] * t[2][1]) - t[0][1] * (t[1][0] * t[2][2] - t[1][2] * t[2][0]) +
                    t[0][2] * (t[1][0] * t[2][1] - t[1][1] * t[2][0])) / det;
        }
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 3; j++) { vp_out[i * 4 + j] = (float)vp[i * 4 + j]; prev_out[i * 4 + j] = (float)prev[i * 4 + j]; }
        vp_out[i * 4 + 3] = (float)(vp[i * 4] * e[0] + vp[i * 4 + 1] * e[1] + vp[i * 4 + 2] * e[2] + vp[i * 4 + 3]);
        prev_out[i * 4 + 3] = (float)(prev[i * 4] * e[0] + prev[i * 4 + 1] * e[1] + prev[i * 4 + 2] * e[2] + prev[i * 4 + 3]);
    }
}
// the latency cap: at the end of frame n the CPU waits for the GPU to finish frame n - 1 (fence 2n), so the game queues at
// most one frame (as the driver's "max frame latency 1"; user 2026-11-02: "the camera becomes sluggish" when the GPU is
// the limit). fgb_set_latency_cap; cost and waits in fgb_latency_stats.
static int g_lat_cap = 1;
static HANDLE g_lat_ev;
static double g_lat_ms;
static unsigned g_lat_waits, g_lat_frames;
static int g_have_prev;
static unsigned g_pace_timeouts;
static int g_sr;              // DLSS SR on
static UINT g_rw, g_rh;       // render size (the top-left of the targets)
static float g_jx, g_jy;      // this frame's jitter (render pixels, x right, y down)
static uint32_t g_preset;     // DLSS preset (NVIDIA's number, 0 = its default per mode)
// Sharpening of the DLSS output (games with DLSS built in ship one: NVIDIA took it out of DLSS; Rome 2 DLSS_LOG 45 / 46):
// AMD FidelityFX's RCAS (robust contrast-adaptive sharpening, MIT licence) as a compute pass, from the output into
// g_sharp, then into the back buffer and back into the shared output (frame generation tells the UI from the scene by
// comparing that with the final image: a sharpened final against an unsharpened copy would look like UI everywhere).
// g_sharpness: RCAS's con.x (exp2(-stops)), 0 off.
static ID3D11ComputeShader *g_sharp_cs;
static ID3D11Texture2D *g_sharp;
static ID3D11UnorderedAccessView *g_sharp_uav;
static ID3D11ShaderResourceView *g_srout_srv[2];
static ID3D11Buffer *g_sharp_cb;
static float g_sharpness;
static ID3D11ShaderResourceView *g_scene_srv, *g_motion_srv, *g_gl_d32_srv;
static int scene_depth_view(void){
    return g_gl_d32_srv || (g_d32 && SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,
        (ID3D11Resource*)g_d32,NULL,&g_gl_d32_srv)));
}
static int g_world_filter;
static unsigned g_filtered_frames;
static void (*g_log)(const char *fmt, ...);
static int g_reset_next;
static int discontinuity;
// depth -> R32F and camera motion vectors from depth: previous pixel = (prev_vp x inv(vp)) x ndc, the product made on the
// CPU in double (fgb_make_vectors): the two steps in float on the GPU moved a still picture 0.1-0.35 px at far depth
// with the camera ~1000 units from the origin (Rome 2 battle, sweep 2026-11-02), and FSR smeared and lost its history.
// A viewport shifted left / up by the jitter leaves the last column / row of the render undrawn (measured on an RTX 5090:
// every pixel of it, at any jitter below 0): its depth is taken from the one before (jit_edge_fill does the colour)
static WorldRange world_range={0,1}, previous_range={0,1};
static uint32_t verified_near=~0u;
static float eye_near=.07f,prior_eye_near=.07f;
static void cabin_poll(void);
static int cabin_camera(void);
static ID3D11ShaderResourceView *cabin_fit(void);
static ID3D11ShaderResourceView *cabin_pose(void);
void fgb_set_eye_near(float value){
    cabin_poll();
    verified_near=value>0 && isfinite(value)?g_n:~0u;
    eye_near=value>0 && isfinite(value)?value:1.f;
    // Reject a discontinuous clip step immediately. Check smaller changes
    // against both real camera matrices once the transform is available.
    if(g_world_filter && g_have_prev && !cabin_camera() && clip_jump(eye_near,prior_eye_near))g_reset_next=1;
}
void fgb_set_world_range(float lo,float hi){world_range=(WorldRange){lo,hi};}
#include "foreground_motion.h"
static void world_snapshots(void);
void fgb_world_filter(int on) {
    if(on!=g_world_filter){
        if(g_live)g_reset_next=1;
        prior_valid=prior_seeded=0;
    }
    g_world_filter=on;
    if(on && g_live)world_snapshots();
}
unsigned fgb_filtered_frames(void) { return g_filtered_frames; }
static unsigned g_sharp_frames;
// The per-object pass leaves holes inside moving units: shields, lances and dithered parts keep the camera's motion
// (in-game capture, AGENT_LOG 161), and AMD FSR's upscaler smears there (DLSS forgives it). After the pass, a pixel
// without motion of its own takes the nearest one with it (rings 1, 2, 3, 4, 8, 12 pixels, 8 directions) at nearly the
// same depth: linear depth within 3 % (1 - d is proportional to 1 / z for this depth). cam: the camera-only vectors from
// before the pass, obj: after it.
// Positive means a rigid rotation. Negative stores signed previous
// inverse depth from an actual skinned pose. Zero is unclassified.
// The depth-tested object replay writes it alongside the winning vector.
static ID3D11RenderTargetView *rotation_rtv;
static ID3D11ShaderResourceView *rotation_srv;
static UINT rotation_frame=~0u;
ID3D11RenderTargetView *fgb_rotation_target(void){
    static int failed;
    if(failed)return NULL;
    if(!rotation_rtv){
        ID3D11Texture2D *tex=NULL;
        D3D11_TEXTURE2D_DESC d={g_w,g_h,1,1,DXGI_FORMAT_R16_FLOAT,{1,0},D3D11_USAGE_DEFAULT,
            D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE,0,0};
        failed=FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&tex)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)tex,NULL,&rotation_srv)) ||
            FAILED(ID3D11Device_CreateRenderTargetView(g_dev,(ID3D11Resource*)tex,NULL,&rotation_rtv));
        if(tex)ID3D11Texture2D_Release(tex);
        if(failed){
            if(rotation_srv)ID3D11ShaderResourceView_Release(rotation_srv);
            rotation_srv=NULL;g_log("World 24 rotation mask unavailable");return NULL;
        }
    }
    static const float zero[4]={0};
    ID3D11DeviceContext_ClearRenderTargetView(g_ctx,rotation_rtv,zero);
    rotation_frame=g_n;
    return rotation_rtv;
}
static ID3D11ComputeShader *g_fill_cs;
static ID3D11Texture2D *g_mvcam, *g_mvobj;
static ID3D11ShaderResourceView *g_mvcam_srv, *g_mvobj_srv;
static ID3D11Buffer *g_fill_cb;
static unsigned g_fill_frames;
static float g_fill_unitk = 0.5f;   // moving units in FSR's reactive mask (bridgetest unitk=)
// AMD FSR's reactive mask (AGENT_LOG 163; AMD's guide: objects without usable motion - particles, smoke, alpha-blended
// parts - marked up to 0.9 so FSR leans on the current frame there). Attila draws its transparent effects in one stage
// (+0x1C99FB8) into the HDR scene after lighting: the scene is copied at that stage's entry (opaque only) and compared
// at the next stage's entry; where the effects changed it, the mask rises with the change relative to the brightness.
static ID3D11Texture2D *g_react, *g_opq, *g_cur;   // the mask (shared with the helper), the scene before / after the effects
static ID3D11UnorderedAccessView *g_react_uav;
static ID3D11RenderTargetView *g_react_rtv;   // bridgetest react
static ID3D11ShaderResourceView *g_opq_srv, *g_cur_srv;
static ID3D11ComputeShader *g_react_cs;
static ID3D11Buffer *g_react_cb;
// the mask's floor (AGENT_LOG 183): relative changes below it are not marked - Attila's haze over the distance changed
// the whole background a little and FSR Quality lost half its detail there; fgb_set_react_floor (fsrtest.txt "rfloor=")
static float g_react_floor;
static int g_fill_mode = 2;   // the reticle fill's outline (gli_src near: 0, 1, 2): 2, the lines alone - in game (RHS's
// ladder) the nearest native: half 2 px's difference, its flicker, the target clear between the bars, no white edge past native's
void fgb_set_react_floor(float f) { g_react_floor = f < 0 ? 0 : f > 0.95f ? 0.95f : f; }
static ID3D11Resource *g_react_hdr;   // the scene texture seen at the stage entry
static HANDLE g_react_handle;
static unsigned g_react_begun = ~0u, g_react_frame = ~0u, g_react_frames;
static unsigned g_gl_react_frames;   // frames the scope glass went into the mask (gun_glass_fill)
// The UI layer for frame generation (DLSS_LOG 60; NVIDIA's DLSS-G guide: a HUD-less image AND a UI buffer are "critical"
// for UI quality, with user interface recomposition the HUD and the scene are interpolated apart): premultiplied colour
// and alpha of everything laid over the HUD-less image - the game's UI draws after the HUD-less point, drawn again into it
// by bridgeprobe.c. Final = UI.rgb + (1 - UI.a) x HUD-less. Shared as "ui"; cleared at each HUD-less point (and at a
// Present without one); a helper without it never opens it.
static ID3D11Texture2D *g_ui;
static ID3D11RenderTargetView *g_ui_rtv;
static HANDLE g_ui_handle;
static int g_own_draw;   // our own draws through the game's context: not the game's UI
#include "world_compute.h"
#include "phase_bias.h"
#include "sky_history.h"
static unsigned g_sr_frames, g_sr_timeouts, g_sr_slow;   // g_sr_slow: DLSS outputs that came after over 250 ms (logged, first 20)
static double g_sr_wait_ms, g_sr_wait_max;

static DWORD WINAPI watchdog(void *arg);
static HANDLE g_helper_job, g_watchdog;
#include "renderer/submission.inl"
static int inverse4(const double *m, double *out) {   // Gauss-Jordan, row-major
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 8; c++) a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r);
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++) if (fabs(a[r][c]) > fabs(a[p][c])) p = r;
        if (fabs(a[p][c]) < 1e-12) return 0;
        for (int k = 0; k < 8; k++) { double t = a[c][k]; a[c][k] = a[p][k]; a[p][k] = t; }
        double d = a[c][c];
        for (int k = 0; k < 8; k++) a[c][k] /= d;
        for (int r = 0; r < 4; r++) {
            if (r == c) continue;
            double f = a[r][c];
            for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k];
        }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) out[r * 4 + c] = a[r][c + 4];
    return 1;
}

#include "renderer/startup.inl"
void fgb_set_fg(uint32_t frames_to_generate) { if (g_sh) g_sh->fg_frames = frames_to_generate > g_sh->fg_max ? g_sh->fg_max : frames_to_generate; }
unsigned fgb_fg_max(void) { return g_sh ? g_sh->fg_max : 0; }   // generated frames this GPU allows (0 = none)

// per-object motion (fgmotion.c): draws over the camera motion vectors, after the camera pass and before the inputs are
// published; gets the game's depth and this frame's jitter
static int (*g_motion_pass)(ID3D11ShaderResourceView *depth, float jx, float jy);
void fgb_set_motion(int (*pass)(ID3D11ShaderResourceView *depth, float jx, float jy)) { g_motion_pass = pass; }
ID3D11UnorderedAccessView *fgb_depth_uav(void) { return g_d32_uav; }
ID3D11Texture2D *fgb_depth_tex(void) { return g_d32; }   // the depth DLSS / FSR get (the motion pass: a scope glass's world behind)
ID3D11Texture2D *fgb_mv_texture(void) { return g_mv; }
// the UI layer's target for the game's draws after this frame's HUD-less point (NULL: none, or one of our own draws)
static FrameWork work;
FrameWork fgb_work(void){return work;}
static unsigned readers;

static int overlay_supported(void);
static int fgb_fg_backend_nv(void);
static ID3D11RenderTargetView *frame_ui;
static ID3D11ShaderResourceView *frame_coverage;
static ID3D11RenderTargetView *ui_destination(int covered);
static int projection_clean;
static FrameUses plan_frame(void){
    return frame_uses(g_sh && (g_sh->helper_caps&FGB_CAP_SNAPSHOT),g_sr,fgb_sr_backend(),
        g_sh?g_sh->fg_frames:0,fgb_fg_backend_nv(),overlay_supported(),readers);
}
int fgb_consumers(unsigned flags){
    readers=flags;
    need=plan_frame();
    return need.scene;
}
static uint32_t ui_incomplete_n=~0u;
void fgb_ui_incomplete(void){ui_incomplete_n=g_n;}
ID3D11RenderTargetView *fgb_ui_rtv(void) { return g_live && g_hud_done && !g_own_draw && ui_incomplete_n!=g_n ? frame_ui : NULL; }
ID3D11Texture2D *fgb_ui_tex(void) { return g_ui; }
ID3D11Texture2D *fgb_final_tex(void) { return g_final; }
ID3D11Texture2D *fgb_dlss_in(void) { return g_hud; }
ID3D11Texture2D *fgb_react_tex(void) { return g_react; }   // AMD FSR's reactive mask (the probe)
unsigned fgb_gl_react_frames(void) { unsigned n = g_gl_react_frames; g_gl_react_frames = 0; return n; }
static ID3D11Texture2D *g_sr_last;   // DLSS / FSR's output this frame (before the gun layer's composite)
ID3D11Texture2D *fgb_sr_out(void) { return output_sr==g_n?g_sr_last:NULL; }
ID3D11Texture2D *fgb_previous_sr(void){return g_n && output_sr==g_n-1?g_sr_last:NULL;}
void fgb_set_limit_auto(int on){g_limit_auto=on;}
void fgb_set_frame_limit(uint32_t us) { if (g_sh) g_sh->frame_limit_us = us; }   // NVIDIA Reflex frame limit (0 none)
// DLSS preset for every mode, NVIDIA's number (10..13 = J..M, 0 its default per mode); the helper applies it from the next frame
void fgb_set_preset(unsigned preset) { if(g_live && g_preset!=preset)g_reset_next=1; g_preset = preset; if (g_sh) g_sh->sr_preset = preset; }
int fgb_helper_has_presets(void) { return g_sh && (g_sh->helper_caps & FGB_CAP_PRESET); }   // an older add-on's helper: 0
// V-Sync of the helper's presents (on by default: its frames never get windowed G-Sync, and without V-Sync they tear);
// off = the player's choice (g_vsync_off, above). An older helper keeps V-Sync on.
void fgb_set_vsync(int on) { g_vsync_off = !on; if (g_sh) g_sh->vsync_off = g_vsync_off; }
int fgb_helper_has_vsync(void) { return g_sh && (g_sh->helper_caps & FGB_CAP_VSYNC); }
// NVIDIA's driver Vertical sync for the helper (it overrides the choice above): FgbShared::driver_vsync, 0 unknown
int fgb_driver_vsync(void) { return g_sh && g_sh->helper_ok ? (int)g_sh->driver_vsync : 0; }
// Sharpening of the DLSS output: RCAS's con (exp2(-stops)), 0 off. Takes effect from the next frame.
void fgb_set_sharpness(float con) { g_sharpness = con; }
unsigned fgb_sharp_frames(void) { return g_sharp_frames; }   // frames sharpened so far
// Each helper counts from zero. Carry the last total over an F11 switch
// so the panel's unsigned half-second delta cannot jump by 2^32.
static uint32_t g_shown_base;
unsigned fgb_shown(void) { return g_shown_base + (g_sh ? g_sh->shown : 0); }
static void restart_counter(void) {
    g_shown_base = fgb_shown();
    g_sh->shown = 0;
}

// DLSS SR on / off and the render size (<= the output size; equal = DLAA). Takes effect from the next frame.
void fgb_set_sr(int on, UINT render_w, UINT render_h) {
    if(g_live && (g_sr!=on || (on && (render_w!=g_rw || render_h!=g_rh))))g_reset_next=1;
    g_sr = on;
    g_rw = on ? render_w : g_w; g_rh = on ? render_h : g_h;
    if (g_sh) { g_sh->render_w = g_rw; g_sh->render_h = g_rh; g_sh->sr_on = on; }
}

static float halton(unsigned i, unsigned b) {
    float f = 1, r = 0;
    for (; i; i /= b) { f /= b; r += f * (i % b); }
    return r;
}

// this frame's sub-pixel offset in render pixels (x right, y down; 0 with SR off): Halton(2, 3), 8 x (output / render)^2
// phases (NVIDIA's DLSS guide), the same value the helper passes to DLSS as the jitter
void fgb_jitter(float *jx, float *jy) {
    if (!g_sr || !fgb_active()) { *jx = *jy = 0; return; }
    unsigned phases = (unsigned)(8.0f * ((float)g_w / g_rw) * ((float)g_h / g_rh) + 0.5f);
    unsigned i = g_n % (phases ? phases : 8) + 1;
    *jx = g_jx = halton(i, 2) - 0.5f;
    *jy = g_jy = halton(i, 3) - 0.5f;
}

void fgb_set_jitter(float jx, float jy) { g_jx = jx; g_jy = jy; }
void fgb_jitter_at(int d, float *jx, float *jy) {   // dev: the offset of the frame d frames from this one (the panel's Jitter Test)
    unsigned phases = (unsigned)(8.0f * ((float)g_w / g_rw) * ((float)g_h / g_rh) + 0.5f);
    if (!phases) phases = 8;
    unsigned i = (g_n % phases + phases + (unsigned)d) % phases + 1;
    *jx = halton(i, 2) - 0.5f;
    *jy = halton(i, 3) - 0.5f;
}   // dev: this frame's offset replaced (the panel's "No jitter")
UINT fgb_render_w(void) { return g_rw; }
UINT fgb_render_h(void) { return g_rh; }

#include "renderer/gpu_time.inl"
// the GPU must not overwrite the shared textures before the helper has copied the previous frame (fence 2n)
// AGENT_LOG 109: with a Wait in the game's queue every frame, the game ran ~75 fps where it ran 120-135 without the
// add-on, its main thread blocked in D3D11 calls 3x as long, and the GPU was half idle: the driver holds the game's
// commands behind the Wait. Usually the helper has read the frame long before: the Wait is only queued when it has not.
static int wait_previous(void) {
    if(!g_live || __atomic_load_n(&waits_closed,__ATOMIC_ACQUIRE) || fgb_fences_lost())return 0;
    if(g_waited)return 1;
    tq(TQ_DIS);
    if(!g_n){g_waited=1;return 1;}
    g_wait_frames++;
    UINT64 completed=ID3D11Fence_GetCompletedValue(g_fdone);
    if(completed==UINT64_MAX)return 0;
    if(completed>=g_n){tq(TQ_W1);g_waited=1;return 1;}
    g_wait_queued++;
    tq(TQ_W0);
    int ok=depend_on(g_fdone,g_n,&previous_wait);
    g_waited=ok;
    tq(TQ_W1);
    return ok;
}

// main-thread time of the bridge per frame (AGENT_LOG 102: the game ran at 40 fps with the bridge vs 110 without)
static LARGE_INTEGER g_cpu_qf;
static double g_hud_ms, g_present_ms, g_pace_ms;
static unsigned g_cpu_frames;
static double ms_since(LARGE_INTEGER t0) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    if (!g_cpu_qf.QuadPart) QueryPerformanceFrequency(&g_cpu_qf);
    return (double)(t.QuadPart - t0.QuadPart) * 1000.0 / g_cpu_qf.QuadPart;
}
void fgb_cpu_stats(double *hud_ms, double *present_ms, double *pace_ms, unsigned *frames) {
    *hud_ms = g_hud_ms; *present_ms = g_present_ms; *pace_ms = g_pace_ms; *frames = g_cpu_frames;
    g_hud_ms = g_present_ms = g_pace_ms = 0; g_cpu_frames = 0;
}
static void fgb_hudless_(ID3D11Resource *input, ID3D11Resource *backbuffer, ID3D11Resource *depth, const float vp[16]);
static void depth_upscale(void);
// after the render's copy into dst: with the viewport shifted left (jx < 0) / up (jy < 0) the render's last column / row
// was never drawn (the clear colour: DLSS kept it and smeared it into lines along the right edge while the camera moved;
// Rome 2's player report, measured here too); it gets the one before it from src
static void jit_edge_fill(ID3D11DeviceContext *ctx, ID3D11Resource *dst, ID3D11Resource *src, UINT rw, UINT rh, float jx, float jy) {
    UINT dx = jx < 0 && rw > 1, dy = jy < 0 && rh > 1;
    if (dx) {
        D3D11_BOX b = {rw - 2, 0, 0, rw - 1, rh - dy, 1};
        ID3D11DeviceContext_CopySubresourceRegion(ctx, dst, 0, rw - 1, 0, 0, src, 0, &b);
    }
    if (dy) {
        D3D11_BOX b = {0, rh - 2, 0, rw - dx, rh - 1, 1};
        ID3D11DeviceContext_CopySubresourceRegion(ctx, dst, 0, 0, rh - 1, 0, src, 0, &b);
    }
    if (dx && dy) {
        D3D11_BOX b = {rw - 2, rh - 2, 0, rw - 1, rh - 1, 1};
        ID3D11DeviceContext_CopySubresourceRegion(ctx, dst, 0, rw - 1, rh - 1, 0, src, 0, &b);
    }
}
// input: where the HUD-less colour is read (its top-left render-size corner); backbuffer: where DLSS SR's output goes.
// The same for games that render below native size into the corner of full-size targets (Rome 2); Arma 3 renders into
// render-sized targets and scales up into the back buffer itself, so its input is a render-sized image of its own.
void fgb_hudless_in(ID3D11Resource *input, ID3D11Resource *backbuffer, ID3D11Resource *depth, const float vp[16]) {
    LARGE_INTEGER t0;
    QueryPerformanceCounter(&t0);
    fgb_hudless_(input, backbuffer, depth, vp);
    if (g_tq_set[g_n % 8] & 1 << TQ_W1) tq(TQ_H1);
    g_hud_ms += ms_since(t0);
}
void fgb_hudless(ID3D11Resource *backbuffer, ID3D11Resource *depth, const float vp[16]) { fgb_hudless_in(backbuffer, backbuffer, depth, vp); }
// after the SR round trip and ReShade's effects on its output (bridgeprobe.c): the back buffer, still without the UI, is
// frame generation's HUD-less image (a helper without FGB_CAP_HUD_POST keeps its SR output: the effects only in the final)
void fgb_hud_post(ID3D11Resource *backbuffer) {
    if (!fgb_active() || !g_hud_done || !(g_sh->helper_caps & FGB_CAP_HUD_POST)) return;
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_hud, backbuffer);
    g_hud_post = 1;
}
// the hole fill around the per-object pass (fill_src): begin keeps the camera-only vectors, end fills the holes. Also
// called by bridgetest (boxmv) around its own object vectors.
static int snapshots_tried;
static uint64_t snapshot_bytes;
static int new_snapshot(ID3D11Texture2D **texture,ID3D11ShaderResourceView **view){
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(g_mv,&d);
    d.BindFlags=D3D11_BIND_SHADER_RESOURCE;d.MiscFlags=0;
    d.Usage=D3D11_USAGE_DEFAULT;d.CPUAccessFlags=0;
    if(FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,texture)) ||
       FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)*texture,NULL,view))){
        FGB_DROP(*texture);return 0;
    }
    return 1;
}
static void world_snapshots(void){
    if(!g_world_filter || !g_mv || snapshots_tried)return;
    snapshots_tried=1;
    if(!g_mvobj_srv && !new_snapshot(&g_mvobj,&g_mvobj_srv)){
        if(g_log)g_log("World: object snapshot unavailable, retaining raw motion");
        return;
    }
    // Rider and FG still consume the object snapshot if fill is disabled.
    if(g_fill_cs && !g_mvcam_srv && !new_snapshot(&g_mvcam,&g_mvcam_srv) && g_log)
        g_log("World: camera snapshot unavailable, retaining object motion");
}
static void snapshot_rect(ID3D11Texture2D *dst,UINT rw,UINT rh){
    if(rw==g_w && rh==g_h)
        ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)dst,(ID3D11Resource*)g_mv);
    else{
        D3D11_BOX rect={0,0,0,rw,rh,1};
        ID3D11DeviceContext_CopySubresourceRegion(g_ctx,(ID3D11Resource*)dst,0,0,0,0,(ID3D11Resource*)g_mv,0,&rect);
    }
    snapshot_bytes+=(uint64_t)rw*rh*4;
}
void fgb_fill_begin(UINT rw,UINT rh){
    if(g_tq_set[g_n%8] & 1<<TQ_M0)tq(TQ_MW);
    if(g_world_filter)world_snapshots();
    if(g_fill_cs && g_mvcam_srv && g_mvobj_srv && rw && rh && rw<=g_w && rh<=g_h)
        snapshot_rect(g_mvcam,rw,rh);
}
void fgb_fill_end(UINT rw, UINT rh) {
    if(!g_fill_cs || !g_mvobj_srv || !g_mvcam_srv || !rw || !rh || rw>g_w || rh>g_h)return;
    snapshot_rect(g_mvobj,rw,rh);
    struct { UINT w, h; float tol, unitk; } k = {rw, rh, g_world_filter ? 0 : 0.03f, !g_world_filter && g_sr && g_react_uav && fgb_sr_backend() == 2 ? g_fill_unitk : 0};
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)g_fill_cb, 0, NULL, &k, 0, 0);
    // the game's compute bindings in the slots used, put back afterwards
    ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
    ID3D11ShaderResourceView *osrv[4] = {0}; ID3D11UnorderedAccessView *ouav[3] = {0}; ID3D11Buffer *ocb[2] = {0}, *cb[2]={g_fill_cb,g_cb};
    ID3D11DeviceContext_CSGetShader(g_ctx, &ocs, oci, &onci);
    ID3D11DeviceContext_CSGetShaderResources(g_ctx, 0, 4, osrv);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(g_ctx, 0, 3, ouav);
    ID3D11DeviceContext_CSGetConstantBuffers(g_ctx, 0, 2, ocb);
    ID3D11ShaderResourceView *srv[4] = {g_mvcam_srv, g_mvobj_srv, prior_depth_srv,rotation_frame==g_n?rotation_srv:NULL};
    ID3D11UnorderedAccessView *uav[3] = {g_mv_uav, g_d32_uav, k.unitk>0 ? g_react_uav : NULL};
    ID3D11DeviceContext_CSSetShader(g_ctx, g_fill_cs, NULL, 0);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 4, srv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 3, uav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 2, cb);
    ID3D11DeviceContext_Dispatch(g_ctx, (rw + 7) / 8, (rh + 7) / 8, 1);
    ID3D11ShaderResourceView *nsrv[4] = {0};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 4, nsrv);
    ID3D11DeviceContext_CSSetShader(g_ctx, ocs, onci ? oci : NULL, onci);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 4, osrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 3, ouav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 2, ocb);
    if (ocs) ID3D11ComputeShader_Release(ocs);
    for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
    for (int i = 0; i < 4; i++) if (osrv[i]) ID3D11ShaderResourceView_Release(osrv[i]);
    for (int i = 0; i < 3; i++) if (ouav[i]) ID3D11UnorderedAccessView_Release(ouav[i]);
    for(int i=0;i<2;i++)if(ocb[i]) ID3D11Buffer_Release(ocb[i]);
    g_fill_frames++;
    if (k.unitk > 0) g_react_frame = g_n;   // the mask holds this frame's units: the HUD-less step keeps it
}
unsigned fgb_fill_frames(void) { return g_fill_frames; }   // frames whose holes were filled so far
// the reactive mask around Attila's transparent-effects stage (bridgeprobe.c bp_enter); only while AMD FSR upscales
static int react_copy(ID3D11Texture2D **t, ID3D11ShaderResourceView **srv, ID3D11Resource *src) {
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src, &d);
    if (*t) { D3D11_TEXTURE2D_DESC o; ID3D11Texture2D_GetDesc(*t, &o);
        if (o.Width != d.Width || o.Height != d.Height || o.Format != d.Format) { ID3D11ShaderResourceView_Release(*srv); ID3D11Texture2D_Release(*t); *t = NULL; *srv = NULL; } }
    if (!*t) {
        if (d.SampleDesc.Count != 1 || d.ArraySize != 1) return 0;
        d.MipLevels = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.CPUAccessFlags = 0; d.MiscFlags = 0;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, t))) { *t = NULL; return 0; }
        if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)*t, NULL, srv))) { ID3D11Texture2D_Release(*t); *t = NULL; return 0; }
    }
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)*t, 0, 0, 0, 0, src, 0, NULL);
    return 1;
}
void fgb_react_begin(ID3D11Resource *hdr) {
    if (!g_react_cs || !fgb_active() || !g_sr || fgb_sr_backend() != 2 || !hdr) return;
    if (!react_copy(&g_opq, &g_opq_srv, hdr)) return;
    if (g_react_hdr) ID3D11Resource_Release(g_react_hdr);
    g_react_hdr = hdr; ID3D11Resource_AddRef(hdr);
    g_react_begun = g_n;
}
void fgb_react_end(void) {
    if (g_react_begun != g_n || !g_react_hdr || !react_copy(&g_cur, &g_cur_srv, g_react_hdr)) return;
    if(!wait_previous())return;   // the helper may still read the previous frame's mask
    UINT rw = g_sr ? g_rw : g_w, rh = g_sr ? g_rh : g_h;
    struct { UINT w, h; float scale, cap, floor_, pad[3]; } k = {rw, rh, 1.0f, 0.9f, g_react_floor, {0, 0, 0}};
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)g_react_cb, 0, NULL, &k, 0, 0);
    ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
    ID3D11ShaderResourceView *osrv[2] = {0}; ID3D11UnorderedAccessView *ouav = NULL; ID3D11Buffer *ocb = NULL;
    ID3D11DeviceContext_CSGetShader(g_ctx, &ocs, oci, &onci);
    ID3D11DeviceContext_CSGetShaderResources(g_ctx, 0, 2, osrv);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(g_ctx, 0, 1, &ouav);
    ID3D11DeviceContext_CSGetConstantBuffers(g_ctx, 0, 1, &ocb);
    ID3D11ShaderResourceView *srv[2] = {g_opq_srv, g_cur_srv};
    ID3D11DeviceContext_CSSetShader(g_ctx, g_react_cs, NULL, 0);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 2, srv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 1, &g_react_uav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &g_react_cb);
    ID3D11DeviceContext_Dispatch(g_ctx, (rw + 7) / 8, (rh + 7) / 8, 1);
    ID3D11ShaderResourceView *nsrv[2] = {0};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 2, nsrv);
    ID3D11DeviceContext_CSSetShader(g_ctx, ocs, onci ? oci : NULL, onci);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 2, osrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 1, &ouav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &ocb);
    if (ocs) ID3D11ComputeShader_Release(ocs);
    for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
    for (int i = 0; i < 2; i++) if (osrv[i]) ID3D11ShaderResourceView_Release(osrv[i]);
    if (ouav) ID3D11UnorderedAccessView_Release(ouav);
    if (ocb) ID3D11Buffer_Release(ocb);
    g_react_frame = g_n;
    g_react_frames++;
}
unsigned fgb_react_frames(void) { return g_react_frames; }   // frames with a mask made so far
// Active presentation route and capabilities from the helper on this adapter.
static int fgb_fg_backend_nv(void) { return g_sh && g_sh->fg_backend <= 1; }   // 0 (older helper) or 1: NVIDIA's
void fgb_gpu_caps(int *dlss_sr, int *dlss_fg) {
    // 0 unavailable, 1 confirmed, -1 untested (a selectable alternative,
    // never a recommendation). A model name is not a feature query.
    *dlss_sr=g_gpu_vendor==0x10DE?gpu_nv_sr:0;
    *dlss_fg=g_gpu_vendor==0x10DE?gpu_nv_fg:0;
}
const wchar_t *fgb_gpu_name(void) { return g_gpu_name; }
static unsigned g_mv_frame = ~0u, invalid_depth_frame=~0u;
static void clear_projection(void){
    static const float zero[4]={0},farZ[4]={1,1,1,1};
    ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g_ctx,g_d32_uav,farZ);
    ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g_ctx,g_mv_uav,zero);
    g_have_prev=prior_seeded=prior_valid=sky.valid=0;
    invalid_depth_frame=g_n;
    g_reset_next=1;
}
static LARGE_INTEGER last_scene_tick;
static double scene_gap_ms(void) {
    LARGE_INTEGER now,freq;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    double ms=last_scene_tick.QuadPart ? (now.QuadPart-last_scene_tick.QuadPart)*1000./freq.QuadPart : 0;
    last_scene_tick=now;
    return ms;
}
static D3D11_TEXTURE2D_DESC g_dfail;   // the depth buffer the copy failed for: not tried (and logged) again every frame
// Round only the completed clip-to-clip transform. Rounding the two world
// translations first loses small changes, especially on nearby terrain.
static void camera_input(double cur[16], const float vp[16]) {
    if (g_vpd_n == g_n) memcpy(cur, g_vpd, sizeof g_vpd);
    else for (int i = 0; i < 16; i++) cur[i] = vp[i];
}
static int camera_transform(const double cur[16], const double prev[16], float out[16]) {
    double inv[16];
    if (!inverse4(cur, inv)) return 0;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double t = 0;
            for (int k = 0; k < 4; k++) t += prev[i * 4 + k] * inv[k * 4 + j];
            out[i * 4 + j] = (float)t;
        }
    return 1;
}
// This frame's depth copy for DLSS and motion vectors (camera, then the per-object pass): once per frame, at the first
// call - fgb_motion_vectors() (another mod's early effects, right after the scene's geometry) or the HUD-less point.
// Returns 1 if they are made. Before writing, the GPU waits until the helper has read the previous frame's.
int fgb_make_vectors(ID3D11Resource *depth, const float vp[16]) {
    if (!fgb_active()) return 0;
    if (g_mv_frame == g_n) return 1;
    projection_clean=0;
    double gap=scene_gap_ms();
    discontinuity=0;
    double cur[16];
    camera_input(cur, vp);
    const double *prev = g_have_prev ? g_prev_vpd : cur;
    // depth: own copy (the game's depth may be bound as the depth target right now), read as R24 by the compute pass
    D3D11_TEXTURE2D_DESC dd;
    if(!wait_previous())return 0;
    if(!depth)goto novec;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)depth, &dd);
    if (!memcmp(&dd, &g_dfail, sizeof dd)) goto novec;
    // A same-size fallback can have different samples or format. A failed
    // CopyResource has no HRESULT and would silently replay old geometry.
    if ((dd.Format!=DXGI_FORMAT_R24G8_TYPELESS && dd.Format!=DXGI_FORMAT_D24_UNORM_S8_UINT) ||
        dd.SampleDesc.Count!=1 || dd.MipLevels!=1 || dd.ArraySize!=1) {
        g_dfail=dd;
        g_log("frame bridge: incompatible depth %u (samples %u, mips %u, layers %u), clearing projection",
            dd.Format,dd.SampleDesc.Count,dd.MipLevels,dd.ArraySize);
        goto novec;
    }
    int sr = g_sr;
    UINT rw = sr ? g_rw : g_w, rh = sr ? g_rh : g_h;
    float jx = sr ? g_jx : 0, jy = sr ? g_jy : 0;
    int native_world=g_world_filter && rw==g_w && rh==g_h;
    int reuse=prior_seeded && native_world && g_have_prev && !g_reset_next && g_mv_frame+1==g_n;
    prior_valid=0;
    if (!g_dcopy || dd.Width != g_dw || dd.Height != g_dh) {
        if(g_dcopy)g_reset_next=1;
        reuse=0;
        D3D11_TEXTURE2D_DESC game = dd;
        if(prior_depth_srv) ID3D11ShaderResourceView_Release(prior_depth_srv);
        if(prior_depth) ID3D11Texture2D_Release(prior_depth);
        prior_depth=NULL; prior_depth_srv=NULL; reuse=prior_seeded=prior_failed=0;
        if (g_dcopy_srv) ID3D11ShaderResourceView_Release(g_dcopy_srv);
        if (g_dcopy) ID3D11Texture2D_Release(g_dcopy);
        g_dcopy = NULL; g_dcopy_srv = NULL;
        dd.MiscFlags = 0; dd.CPUAccessFlags = 0; dd.Usage = D3D11_USAGE_DEFAULT;
        dd.Format=DXGI_FORMAT_R24G8_TYPELESS;
        dd.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd = {0};
        sd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &dd, NULL, &g_dcopy)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_dcopy, &sd, &g_dcopy_srv))) {
            if (g_dcopy) ID3D11Texture2D_Release(g_dcopy);
            g_dcopy = NULL;
            g_dfail = game;
            g_log("frame bridge: depth format %u with %u samples not supported - no motion vectors", game.Format, game.SampleDesc.Count);
            goto novec;
        }
        // Alternate two raw depth copies. Neither weapon reconstruction nor
        // the helper's post-processing can change this previous-frame depth.
        g_dw=dd.Width;g_dh=dd.Height;
    }
    if(native_world && !prior_depth_srv && !prior_failed){
        D3D11_TEXTURE2D_DESC pd;
        ID3D11Texture2D_GetDesc(g_dcopy,&pd);
        D3D11_SHADER_RESOURCE_VIEW_DESC sd={DXGI_FORMAT_R24_UNORM_X8_TYPELESS,D3D11_SRV_DIMENSION_TEXTURE2D,{{0}}};
        sd.Texture2D.MipLevels=1;
        if(FAILED(ID3D11Device_CreateTexture2D(g_dev,&pd,NULL,&prior_depth)) ||
           FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)prior_depth,&sd,&prior_depth_srv))){
            FGB_DROP(prior_depth);prior_failed=1;
            g_log("World previous depth unavailable, retaining camera reprojection");
        }
        reuse=0;
    }
    if(native_world && prior_depth_srv){
        ID3D11Texture2D *t=g_dcopy; g_dcopy=prior_depth; prior_depth=t;
        ID3D11ShaderResourceView *s=g_dcopy_srv; g_dcopy_srv=prior_depth_srv; prior_depth_srv=s;
    }
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_dcopy, depth);
    float reproj[16];
    if (!camera_transform(cur, prev, reproj)) goto novec;
    float jump=view_jump(reproj);
    discontinuity=g_world_filter && g_have_prev && history_break(jump,gap);
    int zoom=0;
    if(g_world_filter && g_have_prev && !cabin_camera() && fabsf(prior_eye_near/eye_near-1.f)>=.06f){
        // Keep the actual depth pair for a proven continuous clip adjustment.
        // layer() rejects same-lens guesses. The projection-aware paths need
        // both the previous depth flag and the clip-change flag together.
        if(clip_continuous(reproj,eye_near,prior_eye_near,jump))zoom=1;
        else {reuse=0;g_reset_next=1;}
    }
    if(discontinuity){
        static unsigned breaks;
        reuse=0;
        g_reset_next=1;
        if(++breaks<=12 || breaks%100==0)
            g_log("World 24 temporal reset %u at frame %u: %s, gap %.1f ms",breaks,g_n,gap>100?"stall":"view change",gap);
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) goto novec;
    float *c = m.pData;
    memcpy(c, reproj, sizeof reproj);
    memset(c+16,0,16*sizeof *c);
    c[20]=world_range.lo; c[21]=world_range.hi;
    c[22]=previous_range.lo; c[23]=previous_range.hi;
    c[24]=eye_near; c[25]=prior_eye_near; c[26]=prior_eye_near/eye_near;
    c[28]=(float)hypot(hypot(cur[0],cur[1]),cur[2]);
    c[29]=(float)hypot(hypot(prev[0],prev[1]),prev[2]);
    c[31]=(float)cabin_camera();
    prior_eye_near=eye_near;
    previous_range=world_range;
    c[16]=prior_jx; c[17]=prior_jy;
    prior_jx=jx; prior_jy=jy;
    prior_seeded=native_world && prior_depth_srv;
    prior_valid=prior_seeded && reuse && !g_reset_next && !discontinuity;
    c[18]=(float)prior_valid;
    c[19]=(float)(zoom && prior_valid);
    c[32] = (float)rw; c[33] = (float)rh; c[34] = jx; c[35] = jy;
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cb, 0);
    // the game's compute bindings in the slots we use, put back afterwards
    ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
    ID3D11ShaderResourceView *osrv[3] = {0}; ID3D11UnorderedAccessView *ouav[2] = {0}; ID3D11Buffer *ocb = NULL;
    ID3D11DeviceContext_CSGetShader(g_ctx, &ocs, oci, &onci);
    ID3D11DeviceContext_CSGetShaderResources(g_ctx, 0, 3, osrv);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(g_ctx, 0, 2, ouav);
    ID3D11DeviceContext_CSGetConstantBuffers(g_ctx, 0, 1, &ocb);
    ID3D11UnorderedAccessView *uav[2] = {g_d32_uav, g_mv_uav};
    // hand_estimate runs a separate compute dispatch. Bind the camera
    // shader *after* that pass, even if it skipped this frame.
    ID3D11ShaderResourceView *inputs[3]={g_dcopy_srv,prior_depth_srv,reuse && !cabin_camera() ? hand_estimate(rw,rh) : NULL};
    ID3D11DeviceContext_CSSetShader(g_ctx, g_cs, NULL, 0);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 3, inputs);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, uav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &g_cb);
    ID3D11DeviceContext_Dispatch(g_ctx, (rw + 7) / 8, (rh + 7) / 8, 1);
    ID3D11DeviceContext_CSSetShader(g_ctx, ocs, onci ? oci : NULL, onci);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 3, osrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, ouav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &ocb);
    if (ocs) ID3D11ComputeShader_Release(ocs);
    for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
    for(int i=0;i<3;i++)if(osrv[i])ID3D11ShaderResourceView_Release(osrv[i]);
    for (int i = 0; i < 2; i++) if (ouav[i]) ID3D11UnorderedAccessView_Release(ouav[i]);
    if (ocb) ID3D11Buffer_Release(ocb);
    if (g_motion_pass) {
        LARGE_INTEGER q0, q1, qf;
        QueryPerformanceCounter(&q0);
        if (g_tq_set[g_n % 8] & 1 << TQ_DIS) tq(TQ_M0);
        if (g_motion_pass(g_dcopy_srv, jx, jy)) fgb_fill_end(rw, rh);   // the pass calls fgb_fill_begin after its wind draws
        if (g_tq_set[g_n % 8] & 1 << TQ_M0) tq(TQ_M1);
        QueryPerformanceCounter(&q1); QueryPerformanceFrequency(&qf);
        g_mp_cpu += (double)(q1.QuadPart - q0.QuadPart) * 1000 / qf.QuadPart; g_mp_cpu_n++;
    }
    if (0) {
novec:;
        clear_projection();
        discontinuity=1;
    }
    fgb_camera_rel(cur, prev, (float *)g_sh->vp, (float *)g_sh->prev_vp);
    memcpy(g_prev_vpd, cur, sizeof cur);
    g_have_prev = invalid_depth_frame!=g_n;
    g_mv_frame = g_n;
    return 1;
}

#include "renderer/foreground.inl"
#include "rider_motion.h"
#include "renderer/cabin.inl"
#include "overlay_guard.h"

// After a native SR timeout leave shared inputs untouched until Present.
// A stalled game can take seconds to reach that boundary. Do not add a
// second blocking wait, enqueue an unacknowledged dependency, or restart
// a dead helper. Only rejoin the same, fully retired SR transaction.
static int late_sr_eligible(void){
    unsigned required=FGB_CAP_LATE_NATIVE|FGB_CAP_SNAPSHOT|FGB_CAP_HUD_POST;
    return g_sh && (g_sh->helper_caps&required)==required &&
        g_sh->sr_backend==2 && g_sh->fg_backend==2 &&
        g_rw==g_w && g_rh==g_h && g_hud_done && submitted_sr==g_n &&
        !g_sh->error && !__atomic_load_n(&waits_closed,__ATOMIC_ACQUIRE) &&
        WaitForSingleObject(g_helper,0)==WAIT_TIMEOUT &&
        __atomic_load_n(&g_sh->frames,__ATOMIC_ACQUIRE)==g_n &&
        __atomic_load_n(&g_sh->sr_frames,__ATOMIC_ACQUIRE)==g_n+1;
}
static void sr_status(const char *reason){
    g_log("frame bridge: %s frame %u, CPU display %u/%u SR %u/%u, GPU game %llu SR %llu display %llu, error %u",
        reason,g_n,g_sh->done,g_sh->frames,g_sh->sr_done,g_sh->sr_frames,
        (unsigned long long)completion(g_fence),(unsigned long long)completion(g_fsr),
        (unsigned long long)completion(g_fdone),g_sh->error);
}
void fgb_check_late_sr(void){
    if(!late_sr_pending)return;
    late_sr_pending=0;
    if(late_sr_eligible() && __atomic_load_n(&g_sh->sr_done,__ATOMIC_ACQUIRE)==g_n+1 &&
       __atomic_load_n(&g_sh->done,__ATOMIC_ACQUIRE)==g_n &&
       completion(g_fsr)==g_n+1 && completion(g_fdone)==g_n &&
       completion(g_fence)==2ull*g_n+1 && SUCCEEDED(ID3D11Device_GetDeviceRemovedReason(g_dev))){
        ((FgbExtended*)g_sh)->frame[g_n%4].failed=FGB_LATE_NATIVE;
        ui_incomplete_n=g_n; // forward the complete native back buffer
        g_have_prev=prior_seeded=prior_valid=gun_history_valid=sky.valid=0;
        g_reset_next=1;
        g_live=1;
        sr_status("late SR retired, resuming after native");
    }else{
        sr_status("late SR still unavailable, switching to fallback at");
        if(WaitForSingleObject(g_helper,0)==WAIT_TIMEOUT)TerminateProcess(g_helper,1);
    }
}
static void fgb_hudless_(ID3D11Resource *input, ID3D11Resource *backbuffer, ID3D11Resource *depth, const float vp[16]) {
    if (!fgb_active()) return;
    need=plan_frame();
    if(!need.scene || !wait_previous())return;
    work.scenes++;
    if(need.react && g_react_uav && g_react_frame!=g_n){
        float z[4]={0};
        ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g_ctx,g_react_uav,z);
        work.react++;
    }
    int obscured=g_sr && overlay_poll();
    frame_ui=ui_destination(obscured);
    if(frame_ui){
        float z[4]={0};
        ID3D11DeviceContext_ClearRenderTargetView(g_ctx,frame_ui,z);
        work.ui++;
    }
    int sr = g_sr;
    UINT rw = sr ? g_rw : g_w, rh = sr ? g_rh : g_h;
    float jx = sr ? g_jx : 0, jy = sr ? g_jy : 0;
    if (!fgb_make_vectors(depth, vp)) return;
    scene_color(input,rw,rh,jx,jy);
    cabin_view();
    rider_frame(rw,rh);
    if(discontinuity){
        // Discard all vectors after the object and weapon passes. Retain
        // the new scene as a valid reference for the following frame.
        static const float zero[4]={0};
        ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g_ctx,g_mv_uav,zero);
    }
    g_hud_done = 1;
    if (!sr) { gun_composite(NULL, rw, rh, 0, 0); lens_reticle(NULL); lens_paste(backbuffer); return; }   // native: the game drew the gun - into the UI layer only
    // DLSS SR round trip: inputs ready (2n+1) -> the helper's DLSS output n % 2 (SR fence n+1) -> into the back buffer, then the UI
    g_sh->jitter_x = jx; g_sh->jitter_y = jy;
    if(!signal_inputs(2ull*g_n+1))return;
    note_first_sr(g_n);
    if(g_sh->helper_caps & FGB_CAP_RESET_RING)
        g_sh->reset=fgb_reset_put(g_sh->reset,g_n,g_reset_next||discontinuity);
    submitted_sr=g_n;
    publish_frame(g_n,obscured?FGB_COVERED:FGB_SCENE,g_reset_next||discontinuity);
    __atomic_store_n(&g_sh->sr_frames, g_n + 1, __ATOMIC_RELEASE);
    SetEvent(g_wake);
    SetEvent(g_wake2);
    // the GPU wait below must never wait for a helper that is gone (a D3D11 fence cannot be signalled from the CPU):
    // Wait for the helper to take the input. Its queue signals n+1 after submission.
    LARGE_INTEGER q0, q1, qf;
    QueryPerformanceCounter(&q0);
    QueryPerformanceFrequency(&qf);
    // A slow frame is not a dead helper: the helper waits for its earlier DLSS passes on the GPU, so a GPU stall (the
    // driver compiling ReShade's shaders when its effects load; Rome 2 1.8: a player lost DLSS "after ReShade loaded")
    // delays it. 6.9.0 gave up after 250 ms; now only when the helper has failed or exited, or after the watchdog deadline.
    unsigned limit_ms=stall_limit_ms(__atomic_load_n(&g_sh->done,__ATOMIC_ACQUIRE));
    if(stall_limit_ms(g_n)>limit_ms)limit_ms=stall_limit_ms(g_n);
    if(!await_submission(&g_sh->sr_done,g_n+1,limit_ms)){
        g_sr_timeouts++;
        late_sr_pending=limit_ms==3000 && late_sr_eligible() && !fgb_fences_lost();
        g_live=0;
        sr_status(late_sr_pending?"SR timeout, recheck at Present for":"SR submission failed at");
        if(!late_sr_pending && WaitForSingleObject(g_helper,0)==WAIT_TIMEOUT)TerminateProcess(g_helper,1);
        return;
    }
    QueryPerformanceCounter(&q1);
    double ms = (q1.QuadPart - q0.QuadPart) * 1000.0 / qf.QuadPart;
    if(need.profile)sample_ring[g_n%FGB_SAMPLES].ack_ms=ms;
    if (ms > 250 && g_sr_slow++ < 20) g_log("frame bridge: DLSS output for frame %u came after %.0f ms (the GPU was busy) - kept going", g_n, ms);
    g_sr_wait_ms += ms;
    if (ms > g_sr_wait_max) g_sr_wait_max = ms;
    g_sr_frames++;
    if(!depend_on(g_fsr,g_n+1,&sr_wait))return;
    int fallback=(g_sh->helper_caps & FGB_CAP_SNAPSHOT) && ((FgbExtended*)g_sh)->frame[g_n%4].failed;
    if(fallback){
        static unsigned failures;
        if(++failures<=8 || failures%100==0)g_log("World 24 SR fallback at frame %u (%u failures)",g_n,failures);
        g_reset_next=1;g_have_prev=prior_seeded=prior_valid=gun_history_valid=0;
        if(rw==g_w && rh==g_h)
            ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)g_srout[g_n%2],(ID3D11Resource*)g_hud);
        else if(!g_sharp_cs || !g_scene_srv){
            g_log("World 24 SR fallback unavailable, bridge off");
            g_live=0;return;
        }
    }
    int filter = g_world_filter && rw == g_w && rh == g_h && g_scene_srv;
    int scale_fallback=fallback && (rw!=g_w || rh!=g_h);
    g_sr_last=g_srout[g_n%2];
    if ((g_sharpness > 0 || filter || scale_fallback) && g_sharp_cs) {   // the game's compute bindings in the slots used, put back afterwards
        recover_scene(rw,rh,jx,jy,filter,scale_fallback,fallback);
        work.filtered++;
        if(need.writeback){
            ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)g_srout[g_n%2],(ID3D11Resource*)g_sharp);
            work.writeback++;
        }else g_sr_last=g_sharp;
        ID3D11DeviceContext_CopyResource(g_ctx, backbuffer, (ID3D11Resource *)g_sharp);
        if (g_sharpness > 0) g_sharp_frames++;
        if (filter) g_filtered_frames++;
    } else ID3D11DeviceContext_CopyResource(g_ctx, backbuffer, (ID3D11Resource *)g_srout[g_n % 2]);
    output_sr=g_n;
    weapon_layers(backbuffer,rw,rh,jx,jy);
    lens_paste(backbuffer);   // while scoped, the lens into the UI layer too (with its ring and reticle)
    if (rw < g_w || rh < g_h) depth_upscale();
}

// Below native size (AGENT_LOG 103) the game's depth buffer holds the scene shrunk into its top-left corner, but what the
// game draws after the HUD-less point is full size and depth tested against it (unit icons, outlines: half of the unit
// icons were hidden with Performance). So the depth goes back to full size here: a full-screen pass writes each pixel's
// depth from the copy taken above (nearest render pixel), stencil and colour untouched.
static ID3D11VertexShader *g_up_vs;
static ID3D11PixelShader *g_up_ps;
static ID3D11DepthStencilState *g_up_dss;
static ID3D11RasterizerState *g_up_rs;
static ID3D11Buffer *up_size;
static int depth_destination(ID3D11DepthStencilView *dsv){
    if(!dsv)return 0;
    D3D11_DEPTH_STENCIL_VIEW_DESC view;
    ID3D11DepthStencilView_GetDesc(dsv,&view);
    if(view.ViewDimension!=D3D11_DSV_DIMENSION_TEXTURE2D || view.Texture2D.MipSlice ||
       (view.Flags&D3D11_DSV_READ_ONLY_DEPTH))return 0;
    ID3D11Resource *res=NULL;
    ID3D11DepthStencilView_GetResource(dsv,&res);
    if(!res)return 0;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D*)res,&d);
    ID3D11Resource_Release(res);
    return d.Width==g_w && d.Height==g_h && d.SampleDesc.Count==1 && d.ArraySize==1;
}
static int g_up_failed;
static unsigned g_up_frames;

static void depth_upscale(void) {
    if(g_up_failed || !g_dcopy_srv || invalid_depth_frame==g_n || g_mv_frame!=g_n ||
       !g_rw || !g_rh || !g_w || !g_h || g_dw<g_rw || g_dh<g_rh || g_rw>g_w || g_rh>g_h)return;
    ID3D11DeviceContext *c=g_ctx;
    ID3D11RenderTargetView *rtv[8]={0};ID3D11DepthStencilView *dsv=NULL;
    ID3D11DeviceContext_OMGetRenderTargets(c,8,rtv,&dsv);
    D3D11_VIEWPORT vp[16];UINT nvp=16;
    if(!depth_destination(dsv))goto discard;
    ID3D11DeviceContext_RSGetViewports(c,&nvp,vp);
    if(nvp!=1 || vp[0].TopLeftX!=0 || vp[0].TopLeftY!=0 || vp[0].Width!=g_w || vp[0].Height!=g_h)goto discard;
    if (!g_up_vs) {
        pD3DCompile comp=fgb_compile;
        ID3DBlob *v = NULL, *f = NULL;
        D3D11_DEPTH_STENCIL_DESC dd = {TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_ALWAYS, FALSE, 0, 0, {0}, {0}};
        D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, FALSE};
        D3D11_BUFFER_DESC size={16,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER,0,0,0};
        if (!comp || FAILED(comp(up_src, strlen(up_src), "fgb_up", NULL, NULL, "vs", "vs_5_0", 0, 0, &v, NULL)) ||
            FAILED(comp(up_src, strlen(up_src), "fgb_up", NULL, NULL, "ps", "ps_5_0", 0, 0, &f, NULL)) ||
            FAILED(ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(v), ID3D10Blob_GetBufferSize(v), NULL, &g_up_vs)) ||
            FAILED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(f), ID3D10Blob_GetBufferSize(f), NULL, &g_up_ps)) ||
            FAILED(ID3D11Device_CreateDepthStencilState(g_dev, &dd, &g_up_dss)) || FAILED(ID3D11Device_CreateRasterizerState(g_dev, &rd, &g_up_rs)) ||
            FAILED(ID3D11Device_CreateBuffer(g_dev,&size,NULL,&up_size))) {
            g_log("frame bridge: depth upscale pass not built - the UI may be hidden below native size");
            g_up_failed = 1;
        }
        if (v) ID3D10Blob_Release(v);
        if (f) ID3D10Blob_Release(f);
        if(g_up_failed){
            FGB_DROP(g_up_vs);FGB_DROP(g_up_ps);FGB_DROP(g_up_dss);FGB_DROP(g_up_rs);FGB_DROP(up_size);
            goto discard;
        }
    }
    ID3D11RasterizerState *rs = NULL; ID3D11DepthStencilState *dss = NULL; UINT sref = 0;
    ID3D11VertexShader *vs = NULL; ID3D11PixelShader *ps = NULL; ID3D11GeometryShader *gs = NULL; ID3D11HullShader *hs = NULL; ID3D11DomainShader *ds = NULL;
    ID3D11InputLayout *il = NULL; D3D11_PRIMITIVE_TOPOLOGY topo; ID3D11ShaderResourceView *srv = NULL; ID3D11Buffer *cb = NULL;
    ID3D11DeviceContext_RSGetState(c, &rs);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &dss, &sref);
    ShaderLinks links;
    GET_LINKS(c,VS,vs);
    GET_LINKS(c,PS,ps);
    GET_LINKS(c,GS,gs);
    GET_LINKS(c,HS,hs);
    GET_LINKS(c,DS,ds);
    ID3D11DeviceContext_IAGetInputLayout(c, &il);
    ID3D11DeviceContext_IAGetPrimitiveTopology(c, &topo);
    ID3D11DeviceContext_PSGetShaderResources(c, 0, 1, &srv);
    ID3D11DeviceContext_PSGetConstantBuffers(c, 1, 1, &cb);

    D3D11_VIEWPORT full = {0, 0, (float)g_w, (float)g_h, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(c,0,NULL,dsv,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,0,NULL,NULL);
    ID3D11DeviceContext_RSSetViewports(c, 1, &full);
    ID3D11DeviceContext_RSSetState(c, g_up_rs);
    ID3D11DeviceContext_OMSetDepthStencilState(c, g_up_dss, 0);
    ID3D11DeviceContext_VSSetShader(c, g_up_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, g_up_ps, NULL, 0);
    ID3D11DeviceContext_GSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_HSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(c, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &g_dcopy_srv);
    float size[4]={(float)g_rw,(float)g_rh,1.f/g_w,1.f/g_h};
    ID3D11DeviceContext_UpdateSubresource(c,(ID3D11Resource*)up_size,0,NULL,size,0,0);
    ID3D11DeviceContext_PSSetConstantBuffers(c,1,1,&up_size);
    g_own_draw=1;
    ID3D11DeviceContext_Draw(c, 3, 0);
    g_own_draw=0;
    if (!g_up_frames++) g_log("frame bridge: depth buffer back to full size after DLSS (render %ux%u)", g_rw, g_rh);

    UINT nrt = 0;
    for (UINT i = 0; i < 8; i++) if (rtv[i]) nrt = i + 1;
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(c,nrt,rtv,dsv,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,0,NULL,NULL);
    ID3D11DeviceContext_RSSetViewports(c, nvp, vp);
    ID3D11DeviceContext_RSSetState(c, rs);
    ID3D11DeviceContext_OMSetDepthStencilState(c, dss, sref);
    c->lpVtbl->VSSetShader(c, vs, LINKS(vs));DROP_LINKS(vs);
    c->lpVtbl->PSSetShader(c, ps, LINKS(ps));DROP_LINKS(ps);
    c->lpVtbl->GSSetShader(c, gs, LINKS(gs));DROP_LINKS(gs);
    c->lpVtbl->HSSetShader(c, hs, LINKS(hs));DROP_LINKS(hs);
    c->lpVtbl->DSSetShader(c, ds, LINKS(ds));DROP_LINKS(ds);
    ID3D11DeviceContext_IASetInputLayout(c, il);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, topo);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &srv);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 1, 1, &cb);

#define REL(x) if (x) (x)->lpVtbl->Release(x)
    REL(rs); REL(dss); REL(vs); REL(ps); REL(gs); REL(hs); REL(ds); REL(il); REL(srv); REL(cb);
#undef REL
discard:
    for(unsigned i=0;i<8;i++)FGB_DROP(rtv[i]);
    FGB_DROP(dsv);
}

void fgb_sr_stats(unsigned *frames, unsigned *timeouts, double *wait_avg_ms, double *wait_max_ms) {
    *frames = g_sr_frames; *timeouts = g_sr_timeouts;
    *wait_avg_ms = g_sr_frames ? g_sr_wait_ms / g_sr_frames : 0; *wait_max_ms = g_sr_wait_max;
    g_sr_frames = 0; g_sr_wait_ms = g_sr_wait_max = 0;
}

// The helper keeps a small ring of per-frame tokens. A slow present must
// never let the producer lap it. Spin briefly, then sleep during long stalls.
static int pace_previous(uint32_t target) {
    return !target || await_submission(&g_sh->done,target,stall_limit_ms(target-1));
}

#include "fg_compose.h"
// The HUD-less color was copied earlier. Pack depth and final vectors
// after any FG correction, before the helper can read the shared textures.
static HistoryPack pack_history;
void fgb_history_callback(HistoryPack pack){pack_history=pack;}
static void resize_window(void);
void fgb_present(ID3D11Resource *backbuffer) {
    if (!fgb_active()) return;
    resize_window();
    LARGE_INTEGER t0, tp;
    QueryPerformanceCounter(&t0);
    if(!wait_previous())return;
    tq(TQ_P0);
    if(!g_hud_done){
        need=plan_frame();
        work.menu++;
        if(!projection_clean || need.menu_copy){
            clear_projection();
            if(g_ui_rtv){float z[4]={0};ID3D11DeviceContext_ClearRenderTargetView(g_ctx,g_ui_rtv,z);}
            projection_clean=1;
        }else invalid_depth_frame=g_n;
        g_sh->jitter_x=g_sh->jitter_y=0;
        memcpy((void*)g_sh->prev_vp,(const void*)g_sh->vp,sizeof g_sh->vp);
        if(need.menu_copy){
            ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)g_hud,backbuffer);
            work.menu_copy++;
        }
    }
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_final, backbuffer);
    if(g_hud_done && ui_incomplete_n==g_n){
        // Preserve the complete real frame and prevent double-applied HUD
        // coverage. This path runs after the SR dependency was enqueued.
        float zero[4]={0};
        if(g_ui_rtv)ID3D11DeviceContext_ClearRenderTargetView(g_ctx,g_ui_rtv,zero);
        if(submitted_sr==g_n && !(g_sh->helper_caps&FGB_CAP_HUD_POST))
            ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)g_srout[g_n%2],backbuffer);
        else ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)g_hud,backbuffer);
        g_hud_post=1;
    }
    compose.compared=0;
    int published=submitted_sr==g_n;
    int failed=published && (g_sh->helper_caps&FGB_CAP_SNAPSHOT) && ((FgbExtended*)g_sh)->frame[g_n%4].failed;
    int covered=published && (g_sh->helper_caps&FGB_CAP_OVERLAY) &&
        ((FgbExtended*)g_sh)->frame[g_n%4].scene==FGB_COVERED;
    uint32_t requested=published ? fgb_display(g_sh,g_n).fg : g_sh->fg_frames;
    uint32_t frame_fg=failed || covered || (!g_hud_done && (g_sh->helper_caps&FGB_CAP_SNAPSHOT))?0:requested;
    overlay_sample(output_sr==g_n?g_srout_srv[g_n%2]:NULL);
    int corrected=0;
    if(g_world_filter && g_hud_done && frame_ui && frame_fg && fgb_fg_backend_nv() &&
       g_sr && !g_hud_post && g_rw==g_w && g_rh==g_h && output_sr==g_n)
        corrected=compose_frame(g_srout_srv[g_n%2]);
    if(!corrected){
        compose.valid=0;
        if(g_hud_done && frame_coverage && ui_incomplete_n!=g_n)
            ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)g_ui,(ID3D11Resource*)compose.temp);
    }
    if(pack_history){
        unsigned passes=((g_reset_next || discontinuity || !g_hud_done)?WORLD_RESET:0) |
                        (covered?WORLD_COVERED:0) | (!g_hud_done?WORLD_NO_SCENE:0) |
                        (rider_labels()?WORLD_RIDER:0) | (sweep_view()?WORLD_SWEEP:0) |
                        (hand.valid && hand.frame==g_n ? WORLD_HAND_PASS:0) |
                        (sky.valid && sky.frame==g_n ? WORLD_SKY_PASS:0) |
                        (compose.compared?WORLD_FG_COMPARE:0) |
                        (cabin_camera() && cabin_pose()?WORLD_INTERIOR_VIEW:0) |
                        (invalid_depth_frame==g_n ? WORLD_NO_DEPTH:0);
        pack_history(compose.compared?g_mvobj_srv:NULL,frame_fg,passes,
            rider_labels(),sweep_view(),requested,rider_labels()?g_dcopy_srv:NULL,cabin_pose());
    }
    tq(TQ_END);
    tq_close();
    if (g_n >= 6) tq_read(g_n - 6);
    if(!signal_inputs(2ull*g_n+2))return;
    if (g_lat_cap && g_n) {
        g_lat_frames++;
        if (ID3D11Fence_GetCompletedValue(g_fence) < 2ull * g_n && (g_lat_ev || (g_lat_ev = CreateEventW(NULL, FALSE, FALSE, NULL))) &&
            SUCCEEDED(ID3D11Fence_SetEventOnCompletion(g_fence, 2ull * g_n, g_lat_ev))) {
            LARGE_INTEGER tl;
            QueryPerformanceCounter(&tl);
            WaitForSingleObject(g_lat_ev, 100);   // a GPU that stopped (device lost) must not hang the game
            g_lat_ms += ms_since(tl);
            g_lat_waits++;
        }
    }
    if(g_sh->helper_caps & FGB_CAP_RESET_RING){
        if(!published)
            g_sh->reset=fgb_reset_put(g_sh->reset,g_n,!g_hud_done || g_reset_next || discontinuity);
    } else g_sh->reset = !g_hud_done || g_reset_next;
    if(!published)
        publish_frame(g_n,g_hud_done,!g_hud_done||g_reset_next||discontinuity);
    g_reset_next = !g_hud_done || !g_have_prev;
    // frame generation's HUD-less image after SR: the game's own (fgb_hud_post) or the helper's SR output
    uint32_t bit = 1u << (g_n % 32);
    g_sh->hud_post = g_hud_post && g_hud_done ? g_sh->hud_post | bit : g_sh->hud_post & ~bit;
    // a frame without the scene (menu, pause, loading): the next one counts the camera as not moved, not as moved
    // since the last scene frame, seconds ago (one frame of huge wrong motion vectors: a smear after every menu)
    if (!g_hud_done || !g_have_prev) {gun_history_valid=compose.valid=sky.valid=0;last_scene_tick.QuadPart=0;}
    __atomic_store_n(&g_sh->frames, g_n + 1, __ATOMIC_RELEASE);
    SetEvent(g_wake);
    SetEvent(g_wake2);
    QueryPerformanceCounter(&tp);
    if (!pace_previous(g_n)) {
        g_pace_timeouts++;
        g_log("frame bridge: previous present %u did not complete - falling back", g_n);
        g_live = 0;
    }
    g_pace_ms += ms_since(tp);
    g_present_ms += ms_since(t0);
    g_cpu_frames++;
    g_n++;
    g_hud_done = g_waited = g_hud_post = 0;
    frame_ui=NULL;frame_coverage=NULL;
    g_jx = g_jy = 0;   // a frame that never asked fgb_jitter() is not jittered
}

unsigned fgb_frames(void) { return g_n; }
void fgb_set_latency_cap(int on) { g_lat_cap = on; }
void fgb_latency_stats(double *wait_ms, unsigned *waits, unsigned *frames) {   // totals since the start: callers take differences
    *wait_ms = g_lat_ms; *waits = g_lat_waits; *frames = g_lat_frames;
}
unsigned fgb_pace_timeouts(void) { return g_pace_timeouts; }

#include "renderer/retirement.inl"
// n bytes of a loaded DLL as its file on disk has them (addr inside the DLL), and the file's own base address (the
// loaded header's ImageBase is rewritten to where the DLL is loaded). 0 if anything does not fit.
static int file_bytes(const void *addr, void *out, DWORD n, HMODULE *mod, UINT_PTR *file_base) {
    HMODULE m = NULL;
    wchar_t path[MAX_PATH];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)addr, &m) ||
        !BRIDGE_MODULE(m,path))
        return 0;
    const unsigned char *b = (const unsigned char *)m;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(b + ((const IMAGE_DOS_HEADER *)b)->e_lfanew);
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    DWORD rva = (DWORD)((const unsigned char *)addr - b), off = 0, got = 0, got2 = 0;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++)
        if (rva >= sec[i].VirtualAddress && rva + n <= sec[i].VirtualAddress + sec[i].SizeOfRawData)
            off = rva - sec[i].VirtualAddress + sec[i].PointerToRawData;
    HANDLE f = off ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    if (f == INVALID_HANDLE_VALUE) return 0;
    if (SetFilePointer(f, (LONG)off, NULL, FILE_BEGIN) != off || !ReadFile(f, out, n, &got, NULL)) got = 0;
    DWORD base_at = (DWORD)((const unsigned char *)&nt->OptionalHeader.ImageBase - b);
    if (SetFilePointer(f, (LONG)base_at, NULL, FILE_BEGIN) != base_at || !ReadFile(f, file_base, sizeof *file_base, &got2, NULL)) got2 = 0;
    CloseHandle(f);
    *mod = m;
    return got == n && got2 == sizeof *file_base;
}

// The function a vtable slot held before anyone hooked it: the vtable entry as the DLL file has it, moved to where the
// DLL is loaded. NULL if anything does not fit.
void *fgb_vt_original(void **vt, size_t slot) {
    HMODULE m = NULL, fm = NULL;
    UINT_PTR v = 0, file_base = 0;
    if (!file_bytes(&vt[slot], &v, sizeof v, &m, &file_base)) return NULL;
    UINT_PTR fn = (UINT_PTR)v - file_base + (UINT_PTR)m;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)fn, &fm) || fm != m)
        return NULL;
    return (void *)fn;
}

// A Windows function as it is in its DLL: fn itself when its first bytes are as in the DLL file, NULL when another mod has
// put a jump over them (6.3.2 test: dxgi's Present started with E9 and led through the UI mod back into our Present hook;
// the caller then logs it and calls the hooked function). 64-bit DXGI has no "mov edi,edi" hot-patch start that the
// 32-bit version could rebuild past the jump, so here it only tells intact from hooked (Arma 3).
void *fgb_unhooked(void *fn) {
    unsigned char disk[12];
    HMODULE m = NULL;
    UINT_PTR file_base = 0;
    if (!fn || !file_bytes(fn, disk, sizeof disk, &m, &file_base)) return NULL;
    return memcmp(fn, disk, sizeof disk) ? NULL : fn;
}

#include "renderer/fallback.inl"
