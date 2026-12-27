// Test for the live frame bridge glue in bridgeprobe.c: the test exe stands in for arma3_x64.exe and renders frames the way
// the captures show Arma 3 does (DLSS_LOG.md 2/3): CreateDXGIFactory, then D3D11CreateDeviceAndSwapChain (its swapchain
// comes through the factory's CreateSwapChain); per frame 4 draws into the back buffer before the scene (the FPS counter),
// a shadow pass (64x64 depth, orthographic projection and light view written), a D24S8 prepass and the 4x MSAA scene
// (main camera written: 112-byte projection, 240-byte object-to-world / object-to-view), the depth resolve into a
// single-sample R24G8, a scope picture-in-picture (own size, own camera), then one back-buffer target set: the scene copy
// (blue) and the UI (red) on top, Present. In the MSAA scene, after the world: the first-person weapon (near 0.01, a
// triangle in the top-left) and the scope optics (zoomed, near 0.1), so the last projection written is not the world's.
// Default build: fgbridge.c is replaced by the stubs below, which check what the glue hands over: the HUD-less copy is
// taken after the blue copy and before the red UI, with the resolved depth and this frame's main camera as world-space
// view-projection (the most-written projection, not the weapon's or the scope's written after it); the motion pass the
// glue registers zeroes the motion vectors under the weapon and nowhere else (from frame 1: it needs the world's near); the game's swapchain goes to a hidden window, windowed, its fullscreen requests answered; a helper that
// dies ends the bridge (fgb_stop) and the game's frames go to the fallback. DLAA ("dlaa" in fgbridge_on.txt): SR is
// switched on at native size, and the projection the GPU gets (read back by a pixel shader) carries this frame's jitter
// from fgb_jitter (x right, y down) while the camera handed over stays unjittered; none after the bridge ends.
// The F11 panel (stub build): it draws over the back buffer while open; at frame 150 it switches DLAA off (no jitter
// from then on), frame generation to 3x and the frame cap to 60 (Reflex limit for 60 rendered fps at 3x); the choices
// are saved to fgbridge_on.txt with the helper / Streamline lines and the test word kept.
// -DSAMPLING: the game renders its scene and post-processing at 3/4 size (Arma's Sampling 75%) and scales up in its first
// draw into the back buffer. The glue learns the render size from frame 0 on, draws that upscale draw again into a
// render-sized image (the HUD-less input, checked: render-sized, blue), jitters in render pixels, and keeps DLSS on when
// the panel picks Off (it cannot be off below native).
// -DREAL_BRIDGE (with fgbridge.c linked): the real helper; usage: bridgelive_test.exe <helper64.exe> <streamline dir>
//   checks that the helper shows 2 frames per Present with frame generation 2x and that every frame had a HUD-less copy.
#ifndef REAL_BRIDGE
#define ar_set fixture_sampling
#endif
#include "../bridgeprobe.c"
#include <stdarg.h>
#include <math.h>

static void tlog(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vprintf(fmt, a);
    va_end(a);
    putchar('\n');
}
static const GUID iid_factory = {0x7b7166ec, 0x21c7, 0x44ae, {0xb2, 0x1a, 0xc9, 0xae, 0x32, 0x1a, 0xe3, 0x69}};
static const GUID iid_tex2d = {0x6f15aaf2, 0xd208, 0x4e89, {0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c}};
#define CHECK(c, ...) do { if (!(c)) { printf("FAILED: " __VA_ARGS__); putchar('\n'); return 1; } } while (0)
#ifdef REAL_BRIDGE   // like bridgetest: frame generation shows in a normal-sized foreground window
#ifdef TEST_1440P
#define W 2560
#define H 1440
#else
#define W 1280
#define H 720
#endif
#else
#define W 320
#define H 180
#endif
#ifdef SAMPLING
#define RW (W * 3 / 4)
#define RH (H * 3 / 4)
#else
#define RW W
#define RH H
#endif
void fgp_test_choose(int row,int value);
static int g_fr;   // the test's frame number
static int s_lens_ok, s_lens_bad;   // the scope lens's vectors (DLSS_LOG 56)
#ifdef REAL_BRIDGE
static int s_rlr_ok, s_rlr_bad;   // the real helper: the lens's reticle in the UI layer (DLSS_LOG 64)
#endif
static int s_pk, s_pk_done; static unsigned long s_pk_ms;   // the scope probe's capture: its number, the frame it ended, its slowest frame
#ifdef REAL_BRIDGE
static int s_rgl_ok, s_rgl_bad, s_lp_ok, s_lp_bad;   // the real helper: the scope glass's reticle line in the UI layer, dark and covered (DLSS_LOG 65)
#endif
#define LENS_CX (RW * 0.875f + RW / 16.0f)   // the test lens's viewport centre (render px), its magnification 2 (DLSS_LOG 64)
#define LENS_CY (RH * 0.05f + RH / 16.0f)
static int flight,escort;
static char air_flag[2]="0";
static char s_lcx[24], s_lcy[24], s_lrw[16], s_lrh[16];
static const D3D_SHADER_MACRO s_lens_def[] = {{"LCX", s_lcx}, {"LCY", s_lcy}, {"LRW", s_lrw}, {"LRH", s_lrh}, {"AIR",air_flag}, {NULL, NULL}};
// RHS 3D's eyepiece (the probe's draw list): camera-locked, blended, depth written, nearly clear in the middle and
// solid at its rim, the world behind it - DLSS must get the world's motion through it and the gun's at its rim
#define EYE_X0 (RW * 0.30f)
#define EYE_Y0 (RH * 0.62f)
#define EYE_DX 1.5f   // its picture's slide a frame (render px): not the camera's, not the gun's
#define EYE_DY (-0.75f)
#define EYE_S (RH * 0.16f)
static char s_ex[24], s_ey[24], s_er[24];
static const D3D_SHADER_MACRO s_eye_def[] = {{"EX", s_ex}, {"EY", s_ey}, {"ER", s_er}, {"LCX",s_lcx}, {"LCY",s_lcy}, {"LRW",s_lrw}, {"LRH",s_lrh}, {"AIR",air_flag}, {NULL, NULL}};
static int s_eye_ok, s_eye_bad, s_eye_rim_ok, s_eye_rim_bad;
#ifdef REAL_BRIDGE
// the eyepiece's sliding picture drawn with the bound target (its square blue around it): its jitter and slide as the
// eyepiece's - in game the eyepiece's picture is in Arma's finished frame, where the bridge's lens pass measures it
static void eye_picture(ID3D11DeviceContext *ctx, ID3D11Device *dev, ID3DBlob *upb) {
    static ID3D11PixelShader *ups; static ID3D11Buffer *ukb;
    if (!ups) ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(upb), ID3D10Blob_GetBufferSize(upb), NULL, &ups);
    if (!ukb) { D3D11_BUFFER_DESC kd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0}; ID3D11Device_CreateBuffer(dev, &kd, NULL, &ukb); }
    float uk[4] = {g_live_state == 1 ? g_jx : 0, g_live_state == 1 ? g_jy : 0, EYE_DX * g_fr, EYE_DY * g_fr};
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)ukb, 0, NULL, uk, 0, 0);
    ID3D11PixelShader *ops2 = NULL; ID3D11DeviceContext_PSGetShader(ctx, &ops2, NULL, NULL);
    ID3D11DeviceContext_PSSetShader(ctx, ups, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 5, 1, &ukb);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11Buffer *nb = NULL; ID3D11DeviceContext_PSSetConstantBuffers(ctx, 5, 1, &nb);
    ID3D11DeviceContext_PSSetShader(ctx, ops2, NULL, 0);
    if (ops2) ID3D11PixelShader_Release(ops2);
}
#endif
static float eye_alpha(float r) { float t = (r - 0.6f) / 0.35f; return 0.1f + 0.9f * (t < 0 ? 0 : t > 1 ? 1 : t); }
static int s_crate_x = -1, s_crate_y = -1, s_crate_ok, s_crate_bad, s_crate_gap_ok;   // the crate A (DLSS_LOG 54)
static int s_twin_x = -1, s_twin_y = -1, s_twin_ok, s_twin_bad;   // the jumping twin's pixel and its counts (DLSS_LOG 52)
#define HEAD_STEP .006f
#define MORPH_STEP .004f
static int s_stable_head, s_remapped_head, s_head_ok, s_head_bad;   // the skinned shuffled chunk (Arma's heads and gear, DLSS_LOG 52)
#define OBJ_DX 0.0005f   // the moving object (mv_check): view-space x per frame, its distance
#define OBJ_Z 1.5f
static int s_mip_ok, s_mip_bad;   // the scene sampler's mip bias checks
static int s_shuf_recovered;
static int s_grass_ok, s_grass_bad, s_clump_ok, s_clump_bad, s_shuf_ok, s_shuf_bad;
static unsigned s_subpx_seen, s_ownskip_seen;   // g_om_subpx / g_om_ownskip cumulative across sweeps   // s_shuf: the chunk whose instances swap   // s_clump: the rigid instanced one   // the instanced skinned object's motion

// Arma's projection as stored (row-vector: clip = [x y z 1] x P): 90 deg horizontal FOV, near 0.893, far ~5000x near
static void arma_proj(float p[16], float fx, float fy) {
    const float n = (flight || escort)?.07f:0.893f, q = 1.0002f;
    const float m[16] = {fx, 0, 0, 0, 0, fy, 0, 0, 0, 0, q, 1, 0, 0, -n * q, 0};
    memcpy(p, m, 64);
}
// the main camera at frame fr: world position (6609 + fr * 0.05, 87.7, 3795) (Arma's world coordinates), turning slowly
// (yaw); view rows (column-vector, translation in column 3): world -> view
static void main_view(int fr, float v[16]) {
    float yaw = 0.3f + 0.002f * fr, c = cosf(yaw), s = sinf(yaw);
    float px = 6609.4f + (flight?.51f:.05f) * fr, py = 87.7f, pz = 3795.4f;
    float r[9] = {c, 0, -s, 0, 1, 0, s, 0, c};
    for (int i = 0; i < 3; i++) {
        v[i * 4] = r[i * 3]; v[i * 4 + 1] = r[i * 3 + 1]; v[i * 4 + 2] = r[i * 3 + 2];
        v[i * 4 + 3] = -(r[i * 3] * px + r[i * 3 + 1] * py + r[i * 3 + 2] * pz);
    }
    v[12] = v[13] = v[14] = 0; v[15] = 1;
}
// cb4 for an object: object-to-world (rotated 40 deg, scaled 2, at (6500 + k, 80, 3300)) and object-to-view = view x it
static void object_cb4(const float view[16], int k, float cb[60]) {
    memset(cb, 0, 240);
    float c = cosf(0.7f) * 2, s = sinf(0.7f) * 2;
    float ow[16] = {c, 0, s, 6500.0f + k, 0, 2, 0, 80, -s, 0, c, 3300, 0, 0, 0, 1};
    memcpy(cb, ow, 48);
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 4; j++) {
            float t = 0;
            for (int m = 0; m < 4; m++) t += view[i * 4 + m] * ow[m * 4 + j];
            cb[16 + i * 4 + j] = t;
        }
}
// what the glue must hand over: transpose(P) x view
static void expected_vp(int fr, float vp[16]) {
    float p[16], v[16];
    arma_proj(p, 1.0f, (float)RW / RH);
    main_view(fr, v);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) vp[i * 4 + j] = p[i] * v[j] + p[4 + i] * v[4 + j] + p[8 + i] * v[8 + j] + p[12 + i] * v[12 + j];
}

// a half float (the motion vectors), for both builds
static float half_f(unsigned short h) {
    unsigned e = h >> 10 & 31, m = h & 1023;
    float v = e ? ldexpf(1.0f + m / 1024.0f, (int)e - 15) : ldexpf(m / 1024.0f, -14);
    return h & 0x8000 ? -v : v;
}
#ifndef REAL_BRIDGE
static int s_started, s_active = 1, s_stopped, s_hud_bad, s_present_n, s_fallback_n;
static unsigned s_hud_n;
static HWND s_hwnd;
static ID3D11Texture2D *s_stage;
static unsigned s_panel_px;   // a pixel inside the F11 panel at frame 120
static ID3D11Resource *s_resolved;   // the depth the glue must take
static float s_max_err;
static int (*s_motion)(ID3D11ShaderResourceView *, float, float);
static ID3D11Texture2D *s_mv, *s_mvst;
static ID3D11RenderTargetView *s_mv_rtv;
static int s_mask_ok, s_mask_bad, s_world_ok, s_world_locked;
void fgb_set_motion(int (*pass)(ID3D11ShaderResourceView *depth, float jx, float jy)) { s_motion = pass; }
// fgbridge.c's UI layer (DLSS_LOG 60): RGBA8 at the output size, cleared at the frame's first UI draw (the HUD-less point)
static ID3D11Texture2D *s_ui, *s_ui_st;
static ID3D11RenderTargetView *s_ui_rtv;
static int s_ui_fr = -1, s_ui_ok, s_ui_bad;
void fgb_ui_incomplete(void){}
ID3D11RenderTargetView *fgb_ui_rtv(void) {
    if (!s_ui) {
        D3D11_TEXTURE2D_DESC d = {W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
        ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &s_ui);
        ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)s_ui, NULL, &s_ui_rtv);
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &s_ui_st);
    }
    if (s_ui_fr != g_fr) { float z[4] = {0}; ID3D11DeviceContext_ClearRenderTargetView(g_ctx, s_ui_rtv, z); s_ui_fr = g_fr; }
    return s_ui_rtv;
}
ID3D11Texture2D *fgb_ui_tex(void) { return s_ui; }
ID3D11Texture2D *fgb_final_tex(void) { return NULL; }
ID3D11Texture2D *fgb_dlss_in(void) { return NULL; }
ID3D11Texture2D *fgb_sr_out(void) { return NULL; }
ID3D11Texture2D *fgb_previous_sr(void){return NULL;}
int fgb_consumers(unsigned readers){(void)readers;return 1;}
ID3D11Texture2D *fgb_react_tex(void) { return NULL; }
void fgb_set_scoped(int on) { (void)on; }
void fgb_set_fill_mode(int m) { (void)m; }
void fgb_set_vpd(const double vp[16]) { (void)vp; }
void fgb_background(ID3D11ShaderResourceView *a, ID3D11ShaderResourceView *b) { (void)a; (void)b; }
ID3D11UnorderedAccessView *fgb_depth_uav(void) { return NULL; }
ID3D11Texture2D *fgb_depth_tex(void) { return NULL; }
// the gun layer the glue hands over (DLSS_LOG 63): render-size / output-size colour and depth
static ID3D11ShaderResourceView *s_gl[4]; static int s_gl_fr = -1, s_gl_ok, s_gl_bad;
void fgb_gun_layer(ID3D11ShaderResourceView *cr, ID3D11ShaderResourceView *dr, ID3D11ShaderResourceView *co, ID3D11ShaderResourceView *dout) {
    s_gl[0] = cr; s_gl[1] = dr; s_gl[2] = co; s_gl[3] = dout; s_gl_fr = g_fr;
}
unsigned fgb_gun_layer_frames(void) { return 0; }
int fgb_share_near_replay(void) { return 0; }
static int s_lr_fr = -1, s_lr_ok, s_lr_bad;   // the lens over white / black handed over (DLSS_LOG 64)
void fgb_lens_layer(ID3D11ShaderResourceView *w1r, ID3D11ShaderResourceView *w0r, ID3D11ShaderResourceView *w1o, ID3D11ShaderResourceView *w0o) {
    (void)w1r; (void)w0r; (void)w1o; (void)w0o; s_lr_fr = g_fr;
}
static int s_no_motion;
ID3D11Texture2D *fgb_mv_texture(void) {
    if(s_no_motion)return NULL;
    if (!s_mv) {   // like fgbridge.c's: R16G16_FLOAT, shader resource + UAV + render target
        D3D11_TEXTURE2D_DESC d = {W, H, 1, 1, DXGI_FORMAT_R16G16_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                                  D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET, 0, 0};
        ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &s_mv);
        ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)s_mv, NULL, &s_mv_rtv);
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &s_mvst);
    }
    return s_mv;
}
// the moving object in front of the camera (drawn after the depth resolve, in the main view): its object-to-view is a
// translation to view (OBJ_X0 + OBJ_DX * frame, 0, OBJ_Z), its object-to-world what that is in the world (the camera
// stays consistent); a triangle around the screen's centre, nearer than the resolve's depth 0.5
static int s_obj_ok, s_obj_bad;
// the motion vectors after the glue's motion pass: (1, 1) everywhere before it (the camera's); the per-object pass then
// gives the first-person weapon (camera-locked) its own motion - here none, its vertex shader has no camera - and the
// moving object (-OBJ_DX / OBJ_Z x RW / 2 px in x, previous minus current); the world keeps (1, 1)
static int mv_check(void) {
    static const FLOAT one[4] = {1, 1, 1, 1};
    s_subpx_seen = g_om_subpx;
    s_ownskip_seen = g_om_ownskip;
    if (g_omdbg && g_omdbg != 4) return 1;   // the probe's frames (mode 4 keeps the vectors: only counts): the motion vectors hold shader checksums, not motion
    ID3D11DeviceContext_ClearRenderTargetView(g_ctx, s_mv_rtv, one);
    float jx = g_live_state == 1 && g_sr_on ? g_jx : 0, jy = g_live_state == 1 && g_sr_on ? g_jy : 0;   // this frame's (in the projection the GPU got)
    if (g_motion_mode == MOTION_WORLD)
        for (int i = 0; i < g_om_nseg; i++) s_world_locked += g_om_seg[i].locked;
    s_motion(NULL, jx, jy);
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)s_mvst, (ID3D11Resource *)s_mv);
    D3D11_MAPPED_SUBRESOURCE m;
    unsigned weapon = 1, world = 0, obj = 0, grass = 0, clump = 0, shuf = 0;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)s_mvst, 0, D3D11_MAP_READ, 0, &m))) {
        weapon = *(const unsigned *)((const char *)m.pData + (RH / 10) * m.RowPitch + (RW / 10) * 4);
        if (s_gl_fr == g_fr && s_gl[1] && g_fr >= 3 && g_live_state == 1) {   // the gun layer: the weapon in both its depths
            int ok = 1;
            for (int i = 0; i < 2; i++) {
                static ID3D11Texture2D *st[2];
                ID3D11Resource *r = NULL;
                ID3D11ShaderResourceView_GetResource(s_gl[1 + 2 * i], &r);
                if (!st[i]) {
                    D3D11_TEXTURE2D_DESC kd;
                    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r, &kd);
                    kd.Usage = D3D11_USAGE_STAGING; kd.BindFlags = 0; kd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; kd.MiscFlags = 0;
                    ID3D11Device_CreateTexture2D(g_dev, &kd, NULL, &st[i]);
                }
                ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)st[i], r);
                if (r) ID3D11Resource_Release(r);
                D3D11_MAPPED_SUBRESOURCE dm;
                if (!st[i] || FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)st[i], 0, D3D11_MAP_READ, 0, &dm))) { ok = 0; continue; }
                int sw = i ? W : RW, sh = i ? H : RH;   // render size / output size
                unsigned gd = ((const unsigned *)((const char *)dm.pData + (size_t)(sh / 10) * dm.RowPitch))[sw / 10] & 0xFFFFFF;
                if (gd >= 0xFFFFFF) { ok = 0; if (s_gl_bad < 3) printf("  gun layer %s at frame %d: weapon depth %06x (want < ffffff)\n", i ? "output size" : "render size", g_fr, gd); }
                ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)st[i], 0);
            }
            {   // its coverage (alpha, render size): the weapon 2 (opaque), the glass's reticle line 1 (blended over the
                // glass's opaque copy: a + d x (1 - a) with a = 1)
                static ID3D11Texture2D *cs;
                ID3D11Resource *r = NULL;
                ID3D11ShaderResourceView_GetResource(s_gl[0], &r);
                if (!cs) {
                    D3D11_TEXTURE2D_DESC kd;
                    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r, &kd);
                    kd.Usage = D3D11_USAGE_STAGING; kd.BindFlags = 0; kd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; kd.MiscFlags = 0;
                    ID3D11Device_CreateTexture2D(g_dev, &kd, NULL, &cs);
                }
                ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)cs, r);
                if (r) ID3D11Resource_Release(r);
                D3D11_MAPPED_SUBRESOURCE cm;
                if (cs && SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)cs, 0, D3D11_MAP_READ, 0, &cm))) {
                    int rx = (RW * 7 / 8 + RW / 64 + 1 + 7) & ~7, ry = RH * 8 / 10 + RH / 64 + 1;
                    float wa = half_f(((const unsigned short *)((const char *)cm.pData + (size_t)(RH / 10) * cm.RowPitch))[(RW / 10) * 4 + 3]);
                    float la = half_f(((const unsigned short *)((const char *)cm.pData + (size_t)ry * cm.RowPitch))[rx * 4 + 3]);
                    if (fabsf(wa - 2) > 0.01f || fabsf(la - 1) > 0.01f) { ok = 0; if (s_gl_bad < 3) printf("  gun layer coverage at frame %d: weapon %g, reticle line %g (want 2, 1)\n", g_fr, wa, la); }
                    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)cs, 0);
                }
            }
            if (ok) s_gl_ok++; else s_gl_bad++;
        }
        if (g_fr >= 3 && g_live_state == 1 && g_wdp && g_wdp_frame == g_frame) {   // the lens (DLSS_LOG 64): it shows the scene at
            // s = c + (p - c) / 2: its motion 2x the world's there (that pixel's depth before the gun, the camera's reprojection)
            int lx = RW * 7 / 8 + RW / 64 + 1, ly = RH / 20 + RH / 64 + 1;
            unsigned lp = *(const unsigned *)((const char *)m.pData + ly * m.RowPitch + lx * 4);
            float lvx = half_f((unsigned short)lp), lvy = half_f((unsigned short)(lp >> 16));
            float sxp = LENS_CX + (lx + 0.5f - LENS_CX) * 0.5f, syp = LENS_CY + (ly + 0.5f - LENS_CY) * 0.5f;
            static ID3D11Texture2D *dst;
            if (!dst) {
                D3D11_TEXTURE2D_DESC dd;
                ID3D11Texture2D_GetDesc(g_wdp, &dd);
                dd.Usage = D3D11_USAGE_STAGING; dd.BindFlags = 0; dd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; dd.MiscFlags = 0;
                ID3D11Device_CreateTexture2D(g_dev, &dd, NULL, &dst);
            }
            float wz = 1;
            D3D11_MAPPED_SUBRESOURCE zm;
            ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)dst, (ID3D11Resource *)g_wdp);
            if (dst && SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)dst, 0, D3D11_MAP_READ, 0, &zm))) {
                wz = (((const unsigned *)((const char *)zm.pData + (size_t)(int)syp * zm.RowPitch))[(int)sxp] & 0xFFFFFF) / 16777215.0f;
                ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)dst, 0);
            }
            (void)wz;   // the lens's exact motion is off (its edge left as it was): the camera's far motion there
            const float *r = g_om_reproj;
            float cx = lx + 0.5f - jx, cy = ly + 0.5f - jy, nx = cx / RW * 2 - 1, ny = 1 - cy / RH * 2;
            float qx = r[0] * nx + r[1] * ny + r[2] * 0.9999f + r[3], qy = r[4] * nx + r[5] * ny + r[6] * 0.9999f + r[7],
                  qw = r[12] * nx + r[13] * ny + r[14] * 0.9999f + r[15];
            float ex = (qx / qw * 0.5f + 0.5f) * RW - cx, ey = (0.5f - qy / qw * 0.5f) * RH - cy;
            (void)sxp;
            if (s_lr_fr == g_fr) {
                static ID3D11Texture2D *ws[2];
                float wv[2][2] = {{0}};   // [white, black][clear, reticle]
                int ry = ly; while (ry % 16 != 8) ry++;
                for (int i = 0; i < 2; i++) {
                    if (!ws[i]) {
                        D3D11_TEXTURE2D_DESC kd;
                        ID3D11Texture2D_GetDesc(lens_out[RENDER_WHITE+i].color, &kd);
                        kd.Usage = D3D11_USAGE_STAGING; kd.BindFlags = 0; kd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; kd.MiscFlags = 0;
                        ID3D11Device_CreateTexture2D(g_dev, &kd, NULL, &ws[i]);
                    }
                    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)ws[i], (ID3D11Resource *)lens_out[RENDER_WHITE+i].color);
                    D3D11_MAPPED_SUBRESOURCE wm;
                    if (ws[i] && SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)ws[i], 0, D3D11_MAP_READ, 0, &wm))) {
                        wv[i][0] = ((const float *)((const char *)wm.pData + (size_t)ly * wm.RowPitch))[lx * 4 + 1];
                        wv[i][1] = ((const float *)((const char *)wm.pData + (size_t)ry * wm.RowPitch))[lx * 4 + 1];
                        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)ws[i], 0);
                    }
                }
                float clear = wv[0][0] - wv[1][0], line = wv[0][1] - wv[1][1];
                if (fabsf(clear - 0.8f) < 0.01f && fabsf(line) < 0.01f) s_lr_ok++;
                else if (s_lr_bad++ < 3) printf("  scope lens over white / black at frame %d: the world through it %g (clear), %g (reticle), want 0.8, 0\n", g_fr, clear, line);
            }
            if (fabsf(lvx - ex) < 0.02f + fabsf(ex) * 0.002f && fabsf(lvy - ey) < 0.02f + fabsf(ey) * 0.002f && (fabsf(ex) > 0.05f || fabsf(ey) > 0.05f)) s_lens_ok++;
            else if (s_lens_bad++ < 3) printf("  scope lens at frame %d: (%g %g), want the far camera motion (%g %g)\n", g_fr, lvx, lvy, ex, ey);
        }
        world = *(const unsigned *)((const char *)m.pData + (RH * 8 / 10) * m.RowPitch + (RW * 8 / 10) * 4);
        if (g_fr >= 10) {   // Two skinned instances exchange slots while moving by HEAD_STEP.
            unsigned hd = *(const unsigned *)((const char *)m.pData + (RH * 873 / 1000) * m.RowPitch + (RW * 4 / 5) * 4);
            // A third record stays in place in the same draw as the two
            // swapped records. It must retain its own motion in World mode.
            if(g_motion_mode==MOTION_WORLD){
                unsigned stable=*(const unsigned*)((const char*)m.pData+(RH*873/1000)*m.RowPitch+(RW*7/10)*4);
                if(fabsf(half_f((unsigned short)stable))<.002f && fabsf(half_f((unsigned short)(stable>>16)))<.002f)s_stable_head++;
            }
            float hx=half_f((unsigned short)hd),hy=half_f((unsigned short)(hd>>16));
            float expected=(g_fr&1?-1.f:1.f)*HEAD_STEP/OBJ_Z*RW*.5f;
            float ey=g_fr>=71 && g_fr<90 ? (g_fr&1?1.f:-1.f)*MORPH_STEP/OBJ_Z*RW*.5f:0;
            int recovered=g_motion_mode==MOTION_WORLD && fabsf(hx-expected)<.002f && fabsf(hy-ey)<.002f;
            if(recovered){s_remapped_head++;s_head_ok++;}
            else if(hd==0x3C003C00u)s_head_ok++;
            else if(s_head_bad++<3)printf("  wrong animated motion at frame %d: (%g %g), expected %g or camera\n",g_fr,hx,hy,expected);
        }
        if (g_fr >= 3 && s_twin_x >= 0 && s_twin_x < RW && s_twin_y >= 0 && s_twin_y < RH) {
            unsigned tw = *(const unsigned *)((const char *)m.pData + s_twin_y * m.RowPitch + s_twin_x * 4);
            float twx = half_f((unsigned short)tw), twy = half_f((unsigned short)(tw >> 16));
            if (fabsf(twx) < 5 && fabsf(twy) < 5) s_twin_ok++;
            else if (s_twin_bad++ < 3) printf("  jumping twin at frame %d: (%g %g), want the camera's (under 5 px)\n", g_fr, twx, twy);
        }
        if (g_fr >= 10 && g_fr % 8 != 5 && s_crate_x >= 0 && s_crate_x < RW && s_crate_y >= 0 && s_crate_y < RH) {
            unsigned cr = *(const unsigned *)((const char *)m.pData + s_crate_y * m.RowPitch + s_crate_x * 4);
            float crx = half_f((unsigned short)cr), cry = half_f((unsigned short)(cr >> 16));
            // still in view: 0 (paired) or the camera's (left out: ~5 px sideways); B's place is 18.3 px up
            if (fabsf(crx) < 7 && fabsf(cry) < 3) { s_crate_ok++; s_crate_gap_ok += g_fr % 8 == 6; }
            else if (s_crate_bad++ < 3) printf("  crate A at frame %d: (%g %g), want no vertical motion (still)\n", g_fr, crx, cry);
        }
        if (g_fr >= 3 && g_live_state == 1 && g_wdp && g_wdp_frame == g_frame) {   // RHS 3D's eyepiece: the world's motion through it
            // (its alpha 0.1: all of it), the gun's (none here) where it is solid - the world's depth behind it, the camera's
            // reprojection, as the glue's camera pass
            static ID3D11Texture2D *ed;
            if (!ed) {
                D3D11_TEXTURE2D_DESC dd;
                ID3D11Texture2D_GetDesc(g_wdp, &dd);
                dd.Usage = D3D11_USAGE_STAGING; dd.BindFlags = 0; dd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; dd.MiscFlags = 0;
                ID3D11Device_CreateTexture2D(g_dev, &dd, NULL, &ed);
            }
            D3D11_MAPPED_SUBRESOURCE zm;
            ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)ed, (ID3D11Resource *)g_wdp);
            if (ed && SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)ed, 0, D3D11_MAP_READ, 0, &zm))) {
                float ecx = EYE_X0 + EYE_S / 2, ecy = EYE_Y0 + EYE_S / 2, er = EYE_S / 2;
                // the middle, part-way, glass within 6 px of the rim (alpha 0.68: a thin ring as the scope's outer rings - the
                // gun's, no world), the solid rim
                static const float rr[4] = {0.0f, 0.3f, 0.83f, 0.985f};   // r 0.3: over 6 px inside the rim at both scene sizes
                for (int t = 0; t < 4; t++) {
                    int px = (int)(ecx - rr[t] * er), py = (int)ecy;   // to the left (a world object covers its right)
                    float r = sqrtf((px + 0.5f - ecx) * (px + 0.5f - ecx) + (py + 0.5f - ecy) * (py + 0.5f - ecy)) / er;
                    float a = eye_alpha(r), fw = t >= 2 ? 0 : (1 - a) * 2; if (fw > 1) fw = 1; if (fw < 0) fw = 0;
                    float wz = ((const float *)((const char *)zm.pData + (size_t)py * zm.RowPitch))[px]; // MSAA resolve R32F
                    // The exact world depth, including clear sky, goes through the lens.
                    const float *q = g_om_reproj;
                    float cx = px + 0.5f - jx, cy = py + 0.5f - jy, nx = cx / RW * 2 - 1, ny = 1 - cy / RH * 2;
                    float qx = q[0] * nx + q[1] * ny + q[2] * wz + q[3], qy = q[4] * nx + q[5] * ny + q[6] * wz + q[7], qw = q[12] * nx + q[13] * ny + q[14] * wz + q[15];
                    float ex = ((qx / qw * 0.5f + 0.5f) * RW - cx) * fw, ey = ((0.5f - qy / qw * 0.5f) * RH - cy) * fw;
                    unsigned ep = *(const unsigned *)((const char *)m.pData + py * m.RowPitch + px * 4);
                    float vx = half_f((unsigned short)ep), vy = half_f((unsigned short)(ep >> 16));
                    int ok = fabsf(vx - ex) < 0.02f + 0.01f * fabsf(ex) && fabsf(vy - ey) < 0.02f + 0.01f * fabsf(ey);
                    if (t >= 2) { if (ok) s_eye_rim_ok++; else if (s_eye_rim_bad++ < 3) printf("  eyepiece rim (alpha %.2f) at frame %d: (%g %g), want the gun's (%g %g)\n", a, g_fr, vx, vy, ex, ey); }
                    else if (fabsf(ex) + fabsf(ey) > 0.2f) {   // the camera moved enough to tell the world's motion from the gun's 0
                        if (ok) s_eye_ok++; else if (s_eye_bad++ < 3) printf("  eyepiece at r %.2f (alpha %.2f) at frame %d: (%g %g), want the world's x %.2f (%g %g)\n", r, a, g_fr, vx, vy, fw, ex, ey);
                    }
                }
                ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)ed, 0);
            }
        }
        obj = *(const unsigned *)((const char *)m.pData + (RH / 2) * m.RowPitch + (RW / 2) * 4);
        grass = *(const unsigned *)((const char *)m.pData + (RH / 2) * m.RowPitch + (RW / 4) * 4);
        clump = *(const unsigned *)((const char *)m.pData + (RH / 2) * m.RowPitch + (RW * 3 / 4) * 4);
        shuf = *(const unsigned *)((const char *)m.pData + (RH * 826 / 1000) * m.RowPitch + (RW / 5) * 4);
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)s_mvst, 0);
    }
    float wx = half_f((unsigned short)weapon), wy = half_f((unsigned short)(weapon >> 16)), ox = half_f((unsigned short)obj), oy = half_f((unsigned short)(obj >> 16));
    // the weapon: its vertex shader has no camera, so no motion of its own - 0, with or without the jitter (the pass takes
    // both positions from unjittered projections: in game the sky, which ignores the jitter, shook by the jitter's change)
    float ewx = 0, ewy = 0, eox = -OBJ_DX / OBJ_Z * RW / 2;
    int wok = fabsf(wx - ewx) < 2e-3f && fabsf(wy - ewy) < 2e-3f, ook = fabsf(ox - eox) < 2e-3f && fabsf(oy) < 2e-3f;
    if (g_fr >= 2) {   // the grass: its previous place from last frame's instance record (this frame's would give 0)
        float gx = half_f((unsigned short)grass), gy = half_f((unsigned short)(grass >> 16));
        int gok = fabsf(gx - eox) < 2e-3f && fabsf(gy) < 2e-3f;
        s_grass_ok += gok;
        if (!gok && grass != 0x3C003C00u && s_grass_bad++ < 3) printf("  bad grass motion at frame %d: (%g %g), want (%g 0)\n", g_fr, gx, gy, eox);
        float cx = half_f((unsigned short)clump), cy = half_f((unsigned short)(clump >> 16));
        int cok = fabsf(cx - eox) < 2e-3f && fabsf(cy) < 2e-3f;
        s_clump_ok += cok;
        if (!cok && clump != 0x3C003C00u && s_clump_bad++ < 3) printf("  bad clump motion at frame %d: (%g %g), want (%g 0)\n", g_fr, cx, cy, eox);
        // Move both shuffled actors slightly on alternate frames. World
        // may map them correctly. An all-zero or cross-slot answer fails.
        float step=(g_fr&1?-1.f:1.f)*HEAD_STEP/OBJ_Z*RW*.5f;
        if(shuf==0x3C003C00u)s_shuf_ok++;
        else if(g_motion_mode==MOTION_WORLD && fabsf(half_f((unsigned short)shuf)-step)<.002f &&
                fabsf(half_f((unsigned short)(shuf>>16)))<.002f){s_shuf_recovered++;s_shuf_ok++;}
        else if(g_fr>=10 && s_shuf_bad++<3)printf("  bad shuffled chunk at frame %d: %08x, expected %.4f or camera\n",g_fr,shuf,step);
    }
    if (g_fr >= 2) {
        if (g_motion_mode == MOTION_WORLD && wok && ook) s_world_ok++;
        s_obj_ok += ook;
        int cam = obj == 0x3C003C00u;   // the camera's: a frame the object was not paired (a render-size change)
        if (!ook && !cam && s_obj_bad++ < 3) printf("  bad object motion at frame %d: (%g %g), want (%g 0)\n", g_fr, ox, oy, eox);
    }
    if ((!wok || world != 0x3C003C00u) && s_mask_bad++ < 3) {   // half floats: (1, 1)
        printf("  bad motion vectors at frame %d: weapon (%g %g) (want %g %g), world %08x (want 3c003c00)\n", g_fr, wx, wy, ewx, ewy, world);
    }
    return wok && world == 0x3C003C00u;
}
int fgb_start(ID3D11Device *dev, ID3D11DeviceContext *ctx, HWND hwnd, UINT w, UINT h, DXGI_FORMAT fmt, const wchar_t *helper,
              const wchar_t *sl, const wchar_t *logdir, unsigned fg, void (*log)(const char *, ...)) {
    (void)dev; (void)ctx; (void)fmt; (void)helper; (void)sl; (void)logdir; (void)fg; (void)log;
    s_started++;
    s_hwnd = hwnd;
    return w == W && h == H;
}
// the HUD-less copy: the back buffer's centre must be the scene's blue copy (not the red UI or FPS counter, not last
// frame's picture), the depth the resolved one, and vp this frame's main camera (not the shadow or scope camera)
static ID3D11Texture2D *s_in_stage;   // the HUD-less input's size (render size below native)
static int s_hud_native, s_hud_render;
static void hud_check(ID3D11Resource *in, ID3D11Resource *depth, const float vp[16]) {
    if (!s_stage) {
        D3D11_TEXTURE2D_DESC s = {W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
        ID3D11Device_CreateTexture2D(g_dev, &s, NULL, &s_stage);
    }
    D3D11_TEXTURE2D_DESC id;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)in, &id);
    if (!s_in_stage) {
        D3D11_TEXTURE2D_DESC s = id;
        s.Usage = D3D11_USAGE_STAGING; s.BindFlags = 0; s.CPUAccessFlags = D3D11_CPU_ACCESS_READ; s.MiscFlags = 0;
        ID3D11Device_CreateTexture2D(g_dev, &s, NULL, &s_in_stage);
    }
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)s_in_stage, in);
    D3D11_MAPPED_SUBRESOURCE m;
    unsigned px = 0;
    if (id.Width == RW && id.Height == RH && SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)s_in_stage, 0, D3D11_MAP_READ, 0, &m))) {
        px = *(const unsigned *)((const char *)m.pData + (RH / 2) * m.RowPitch + (RW / 2) * 4);
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)s_in_stage, 0);
    }
    float e[16], err = 0;
    expected_vp(g_fr, e);
    for (int i = 0; i < 16; i++) {
        float d = fabsf(vp[i] - e[i]) / (fabsf(e[i]) > 1 ? fabsf(e[i]) : 1);
        if (d > err) err = d;
    }
    if (err > s_max_err) s_max_err = err;
    int ok = px == 0xFFFF0000u && depth == s_resolved && err < 1e-4f;
#ifdef SAMPLING
    if (g_fr >= 2) s_mask_ok += s_motion && mv_check();   // the world's near plane is known from frame 1's camera
#else
    if (g_fr >= 1) s_mask_ok += s_motion && mv_check();
#endif
    if (!ok && s_hud_bad++ < 3)
        printf("  bad HUD-less copy at frame %d: centre %08x (input %ux%u), resolved depth %d, vp error %g (vp[3] %g, expected %g)\n", g_fr, px,
               id.Width, id.Height, depth == s_resolved, err, vp[3], e[3]);
    s_hud_n++;
}
void fgb_hudless(ID3D11Resource *bb, ID3D11Resource *depth, const float vp[16]) { s_hud_native++; hud_check(bb, depth, vp); }
void fgb_hudless_in(ID3D11Resource *in, ID3D11Resource *bb, ID3D11Resource *depth, const float vp[16]) {
    (void)bb;
    s_hud_render++;
    hud_check(in, depth, vp);
}
// the frame handed over: at frame 120 the panel is open, so a pixel inside it is the panel's, not the red UI
void fgb_present(ID3D11Resource *bb) {
    if (g_fr == 120) {
        if (!s_stage) {   // made by the HUD-less check too; here when no HUD-less frame came (a broken glue: fail, not crash)
            D3D11_TEXTURE2D_DESC sd = {W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
            ID3D11Device_CreateTexture2D(g_dev, &sd, NULL, &s_stage);
        }
        ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)s_stage, bb);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)s_stage, 0, D3D11_MAP_READ, 0, &m))) {
            s_panel_px = *(const unsigned *)((const char *)m.pData + 30 * m.RowPitch + 60 * 4);
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)s_stage, 0);
        }
    }
    s_present_n++;
}
void fgb_check_late_sr(void) {}
int fgb_active(void) { return s_active; }
void fgb_gpu_totals(double *interval_ms, unsigned *intervals, double *hud_ms, unsigned *huds) { *interval_ms = *hud_ms = 0; *intervals = *huds = 0; }
void fgb_motion_cost(double *gpu_ms, unsigned *gpu_n, double *cpu_ms, unsigned *cpu_n) { *gpu_ms = *cpu_ms = 0; *gpu_n = *cpu_n = 0; }
int fgb_sample(uint32_t frame,Sample *out){
    *out=empty_sample(frame);
    return 0;
}
unsigned fgb_frames(void) { return (unsigned)s_present_n; }
unsigned fgb_pace_timeouts(void) { return 0; }
unsigned fgb_fg_max(void) { return 1; }
void fgb_stop(void) { s_stopped++; }
IDXGISwapChain *fgb_fallback_frame(ID3D11Resource *src, HRESULT(STDMETHODCALLTYPE *create)(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **)) {
    (void)src; (void)create;
    s_fallback_n++;
    return NULL;   // not this frame: the glue returns S_OK
}
IDXGISwapChain *fgb_fallback_sc(void){return NULL;}
void fgb_fallback_close(void) {}
HRESULT fgb_fallback_status(void){return S_OK;}
void *fgb_vt_original(void **vt, size_t slot) { (void)vt; (void)slot; return NULL; }
void *fgb_unhooked(void *fn) { return fn; }
void fgb_set_test_not_nvidia(int on) { (void)on; }
// the shared helper's options: NVIDIA DLSS for both, nothing to switch
void fgb_set_preset(unsigned preset) { (void)preset; }
void fgb_world_filter(int on) { (void)on; }
void fgb_set_eye_near(float value){(void)value;}
void fgb_set_world_range(float lo,float hi){(void)lo;(void)hi;}
ID3D11RenderTargetView *fgb_rotation_target(void){return NULL;}
void fgb_history_callback(HistoryPack pack){(void)pack;}
unsigned fgb_filtered_frames(void) { return 0; }
void fgb_fill_begin(UINT rw,UINT rh) {}
unsigned fgb_fill_frames(void) { return 0; }
unsigned fgb_sky_passes(void) { return 0; }
void fgb_set_sharpness(float con) { (void)con; }
void fgb_set_vsync(int on) { (void)on; }
int fgb_helper_has_presets(void) { return 1; }
int fgb_helper_has_vsync(void) { return 1; }
int fgb_driver_vsync(void) { return 0; }
unsigned fgb_sr_backend(void) { return 1; }
unsigned fgb_fg_backend(void) { return 1; }
void fgb_set_tech(unsigned tech) { (void)tech; }
int fgb_switch_begin(unsigned tech){(void)tech;return 0;}
int fgb_switch_poll(void){return -1;}
static int can_restart;
int fgb_can_restart(void) { return can_restart; }
int fgb_fences_lost(void) { return 0; }
int fgb_restart(unsigned tech) { (void)tech; return 0; }
void fgb_gpu_caps(int *dlss_sr, int *dlss_fg) { *dlss_sr = *dlss_fg = 1; }
static float s_jx, s_jy;   // the jitter handed out last (the current frame's)
static float s_far_seen;   // the largest far cutoff seen (the sweep's omfar=7 line)
static int s_told_n, s_told_bad;   // the sweep's jtest=flipx: DLSS told the frame's jitter with x reversed
void fgb_set_jitter(float jx, float jy) {   // told: the applied jitter; the sweep's flipx: x reversed
    int flipx = g_jtest == 2;
    s_told_n += flipx;
    if (flipx ? jx != -s_jx || jy != s_jy : jx != s_jx || jy != s_jy) s_told_bad++;
}
void fgb_jitter_at(int d, float *jx, float *jy) { (void)d; *jx = *jy = 0; }
const wchar_t *fgb_gpu_name(void) { return L"NVIDIA GeForce RTX 4090"; }
static int s_sr_on, s_sr_w, s_sr_h, s_jit_n;
static unsigned s_fg = 1, s_limit_us;
UINT fgb_render_w(void) { return W; }
UINT fgb_render_h(void) { return H; }
void fgb_set_fg(uint32_t n) { s_fg = n; }
void fgb_set_limit_auto(int on){(void)on;}
void fgb_set_frame_limit(uint32_t us) { s_limit_us = us; }
unsigned fgb_shown(void) { return (unsigned)s_present_n * 2; }
void fgp_test_open(int open);

void fgb_set_sr(int on, UINT w, UINT h) { s_sr_on = on; s_sr_w = (int)w; s_sr_h = (int)h; }
void fgb_jitter(float *jx, float *jy) {   // a different offset each frame, both signs
    s_jit_n++;
    *jx = s_jx = (float)((s_jit_n * 5) % 16) / 16.0f - 0.47f;
    *jy = s_jy = (float)((s_jit_n * 3) % 9) / 9.0f - 0.44f;
}
#else
void fgb_set_fg(unsigned frames_to_generate);
#endif

#ifndef REAL_BRIDGE
static DWORD WINAPI other_pump(void *arg) { (void)arg; input_tick(); return 0; }   // a message pump on another thread
// Arma's Raw Input for the mouse, through the panel's filter: what the game then sees is left in r
static void raw_mouse(RAWINPUT *r, LONG dx, LONG dy, USHORT buttons) {
    memset(r, 0, sizeof *r);
    r->header.dwType = RIM_TYPEMOUSE;
    r->data.mouse.lLastX = dx; r->data.mouse.lLastY = dy;
    r->data.mouse.usButtonFlags = buttons;
    fgp_raw_input(r);
}
#endif
static void write_cb(ID3D11DeviceContext *ctx, ID3D11Buffer *b, const void *data, size_t n) {
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
    memcpy(m.pData, data, n);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)b, 0);
}

// om_pair on its own (DLSS_LOG 54): last frame's objects of one kind, one bucket, slot 1
static int pair_case(float dist, float mv) {
    memset(g_om_obj[1], 0, 2 * sizeof g_om_obj[1][0]);
    OmObj *q = &g_om_obj[1][0];
    q->vs = (void *)1; q->vb = (void *)2; q->t[0] = 100 + dist; q->mv = mv; q->next = -1;
    g_om_cur[1][7] = 0;
    OmObj o = {0};
    o.vs = (void *)1; o.vb = (void *)2; o.t[0] = 100;
    OmObj *p = om_pair(&o, 1, 7);
    g_om_cur[1][7] = -1;
    memset(g_om_obj[1], 0, 2 * sizeof g_om_obj[1][0]);
    return p == q;
}
// one projection write as live_cb sees it (Arma's layout: row-vector, w = z), near n and zoom fx
static void proj_write(float n, float fx) {
    const float q = 1.0002f, p[28] = {fx, 0, 0, 0, 0, fx * 16 / 9.0f, 0, 0, 0, 0, q, 1, 0, 0, -n * q, 0};
    live_cb(p, 112);
}
// Exercise the selection without a device. Use a wrapping history with
// the requested and effective rates deliberately diverging at a menu.
static int history_window_test(void){
    memset(&hist,0,sizeof hist);
    hist.head=9;hist.count=HIST_PRE;hist.w=7;hist.h=3;hist.layers=3;
    HistStamp s={.requested=1,.tick=10000,.frame=200};
    unsigned first=0;
    for(unsigned age=1;age<=HIST_PRE;age++){
        hist.stamps[(hist.head+HIST_N-age)%HIST_N]=(HistStamp){
            .requested=1,.fg=1,.frame=200-age,.tick=s.tick-20*age};
    }
    s.fg=0;s.passes=WORLD_COVERED;history_switch(&s);
    CHECK(!hist.prior,"temporary pause counted as a manual switch");
    s.requested=s.passes=0;
    CHECK(history_select_prior(&s,&first)==HIST_PAIR && hist.stamps[first].frame==164,
          "wanted 12 frames ending 500ms before change");
    history_switch(&s);
    CHECK(hist.prior && !hist.job && !hist.writer && !hist.saves &&
        hist.prior->n==HIST_PAIR && hist.prior->stamps[11].frame==175,
        "toggle started a save or missed the selected run");
    hist.priorRead=HIST_PAIR;
    history_prior_tick(1,s.tick+HIST_HOLD_MS);
    CHECK(hist.prior,"early comparison expiry");
    history_prior_tick(1,s.tick+HIST_HOLD_MS+1);
    CHECK(!hist.prior && !hist.priorRead,"comparison expiry");
    history_switch(&s);history_prior_tick(0,s.tick+1);
    CHECK(!hist.prior,"comparison crossed focus loss");
    hist.before=10;history_switch(&s);hist.before=0;
    CHECK(!hist.prior,"existing manual capture displaced");
    // The newest five slots straddle the end of the buffer.
    hist.head=2;hist.count=5;
    for(unsigned age=1;age<=5;age++)
        hist.stamps[(hist.head+HIST_N-age)%HIST_N]=(HistStamp){
            .requested=1,.fg=1,.frame=200-age,.tick=s.tick-20*age};
    CHECK(history_select_prior(&s,&first)==5 && first==HIST_N-3,"wrapping history");
    HistStamp *middle=&hist.stamps[HIST_N-1];
    unsigned reject[]={WORLD_COVERED,WORLD_NO_SCENE,WORLD_NO_DEPTH};
    for(unsigned k=0;k<_countof(reject);k++){
        middle->passes=reject[k];
        CHECK(!history_select_prior(&s,&first),"joined across a non-scene");
    }
    middle->passes=WORLD_RESET;
    CHECK(history_select_prior(&s,&first)==3 && first==HIST_N-1,"crossed a cut");
    middle->passes=0;middle->frame=170;
    CHECK(!history_select_prior(&s,&first),"stitched discontinuous frames");
    middle->frame=197;middle->fg=0;
    CHECK(!history_select_prior(&s,&first),"included wrong effective mode");
    middle->fg=1;history_switch(&s);
    CHECK(hist.prior,"small comparison missing");
    middle->requested=0;history_switch(&s);
    CHECK(!hist.prior,"stale comparison retained on rapid change");
    middle->requested=1;s.tick+=3000;
    CHECK(!history_select_prior(&s,&first),"stale samples");
    memset(&hist,0,sizeof hist);
    puts("Capture windows, timing, wraparound, mixed modes, expiry, focus, cuts and gaps passed");
    return 0;
}
#ifndef REAL_BRIDGE
#include "settings_test.h"
#endif
int main(int argc, char **argv) {
    if(history_window_test())return 1;
    {
        FrameTimes m = {0};
        LONGLONG now = 100;
        CHECK(!frame_sample(&m, now, 1000, 0), "first sample counted a phantom frame");
        for (int i = 1; i <= 120; i++) {
            now += i == 1 ? 90 : i == 2 ? 45 : 10;
            frame_sample(&m, now, 1000, i);
            if (i == 119) CHECK(!frame_p99(&m, 1000), "P99 before window full");
        }
        CHECK(frame_p99(&m, 1000) == 45, "P99 rank");
        frame_sample(&m, now + 10, 1000, 121);
        CHECK(frame_p99(&m, 1000) == 10, "expired sample in P99");
        CHECK(frame_sample(&m,now+2000,1000,122) && m.count==120 && m.ticks[(m.next+119)%120]==1990, "loading gap excluded");
    }
    {
        float proj[28] = {0};
        proj[11] = 1;
        g_rw = 2560; g_rh = 1440; g_sr_on = g_live_state = 1;
        g_jx = 0.25f; g_jy = -0.25f;
        g_lv_bb = 1;
        CHECK(!jit_patch(proj) && !proj[8] && !proj[9], "back-buffer model jitter");
        g_lv_bb = 0; g_hud_frame = g_frame;
        CHECK(!jit_patch(proj) && !proj[8] && !proj[9], "post-scene model jitter");
        g_hud_frame = ~0u;
        CHECK(jit_patch(proj) && proj[8] && proj[9], "world jitter missing");
        g_rw = g_rh = g_live_state = g_sr_on = g_ui_unjittered = g_jit_writes = 0;
        g_jx = g_jy = 0;
    }
    {
        float object[60] = {0}, vp[16];
        object[0] = object[5] = object[10] = object[16] = object[21] = object[26] = 1;
        g_motion_mode = MOTION_WORLD;
        for (int frame = 1; frame <= 3; frame++) {
            g_frame = frame;
            proj_write(.8f, 1);
            for (int i = 0; i < 11; i++) {
                object[27] = (frame == 2 || (frame == 3 && i == 1) || i == 10) ? .5f : 0;
                live_cb(object, 240);
            }
            CHECK(scene_camera(g_pk, vp) && vp[15] == (frame == 1 ? 0 : .5f) && g_camera_outliers == 1,
                  "camera outlier, cut or ambiguous sample");
        }
        proj_write(.01f, 1);
        CHECK(g_npk==2 && world_key(g_pk+1)==g_pk+1,"camera selected without evidence");
        world_votes[0]=8;
        CHECK(world_key(g_pk+1)==g_pk,"weapon projection replaced world");
        g_motion_mode = MOTION_FULL;
        g_camera_outliers = 0;
    }
    {
        OmObj *q = g_om_obj[1], o = {0};
        q[0].islot = o.islot = -1;
        q[0].next = -1;
        g_om_head[1][7] = 0;
        o.t[0] = 1.5f;
        CHECK(!om_reacquire(&o,1,7), "first jump matched without evidence");
        q[0] = o;
        q[0].next = -1;
        o.t[0] = 3.1f;
        CHECK(om_reacquire(&o,1,7)==q, "fast translation missed");
        o.t[0] = 0;
        CHECK(!om_reacquire(&o,1,7), "opposite motion matched");
        o.t[0] = 3.1f;
        q[1] = q[0]; q[0].next = 1;
        CHECK(!om_reacquire(&o,1,7), "ambiguous match");
        memset(q,0,2*sizeof *q);
        g_om_head[1][7] = -1;
        g_motion_mode = MOTION_WORLD;
        float oa[60]={0},ob[60]={0};
        OmObj ra={.cb4=oa},rb={.cb4=ob};
        ra.cb4[0]=ra.cb4[5]=ra.cb4[10]=rb.cb4[10]=1;
        rb.cb4[1]=-1;rb.cb4[4]=1;
        CHECK(om_rotation(&ra,&rb) && !om_rotation(&ra,&ra),"rigid rotation detection");
        rb.cb4[1]=1;
        CHECK(!om_rotation(&ra,&rb),"reflected basis accepted");
        rb.offset=32;
        CHECK(!om_same_mesh(&ra,&rb),"mesh ranges aliased");
        PoseSpace space={0};
        PoseRange r={0};
        CHECK(pose_plan(&space,1024,0,64,1,0,&r) && r.now==960 && r.old==960 && !r.hit,"first pose");
        CHECK(pose_plan(&space,1024,64,64,1,0,&r) && r.now==896 && r.old==896,"second pose");
        CHECK(pose_plan(&space,1024,128,16,1,0,&r) && !r.keep && r.now==0,"tail limit");
        space=(PoseSpace){.previous=space.current};
        CHECK(pose_plan(&space,1024,0,64,1,896,&r) && r.hit && r.old==896 && r.now==960,"pose permutation");
        CHECK(pose_plan(&space,1024,64,64,1,40,&r) && !r.hit && r.old==832 && r.now==896,"bad prior address");
        CHECK(!pose_plan(&space,1024,128,848,0,0,&r),"overwrite retained poses");
        CHECK(pose_plan(&space,1024,128,832,0,0,&r) && !r.keep && !r.now && !r.old,"unused gap");
        CHECK(!pose_plan(&space,1024,1024,~0u,1,896,&r),"overflow");
        space=pose_next(&(PoseSpace){.current=128,.seeds=128},1024,256);
        CHECK(pose_limit(&space,1024)==256 && pose_group_fits(&space,1024,128) &&
              !pose_group_fits(&space,1024,144),"pose slack");
        CHECK(pose_plan(&space,1024,0,128,1,896,&r) && r.hit,"retained single");
        CHECK(pose_group_fits(&space,1024,128),"singles do not debit group quota");
        CHECK(pose_plan(&space,1024,128,128,1,0,&r) && r.keep && !r.hit && r.old==768,"extended generation");
        space.groups=128;
        CHECK(!pose_group_fits(&space,1024,16),"retained group bound");
        space=pose_next(&space,1024,256);
        CHECK(pose_plan(&space,1024,0,128,1,768,&r) && r.hit && r.old==768,"extended hit");
        CHECK(pose_plan(&space,1024,128,720,0,0,&r) && !r.keep,"ordinary pressure");
        CHECK(pose_plan(&space,1024,848,48,1,0,&r) && !r.keep && r.old==720,"late seed throttled");
        space=pose_next(&space,1024,896);
        CHECK(space.limit==128 && !space.groups,"protect full previous stream");
        // Check physical allocation on both sides of each swap. The
        // addresses offered as hits are exact ranges retained last time.
        UINT seed=0x3f915u,saved[2][96]={0};
        unsigned trials=0,hits=0,extended=0;
        space=(PoseSpace){0};
        for(UINT step=0;step<1500;step++){
            UINT used=0,cap=16384,id=step&1;
            memset(saved[id],0,sizeof saved[id]);
            for(UINT n=0;n<96;n++){
                seed=1664525u*seed+1013904223u;
                UINT bytes=16*(1+(n*13)%16);
                int wanted=(seed>>29)<(step%9);
                PoseSpace prev=space;
                if(!pose_plan(&space,cap,used,bytes,wanted,saved[1-id][n],&r)){
                    CHECK(!memcmp(&prev,&space,sizeof prev),"failed allocation mutated space");
                    continue;
                }
                UINT front=used-prev.current,back=cap-prev.previous-prev.seeds;
                if(r.keep){
                    CHECK(r.now==cap-space.current && r.now>=front && r.now+bytes==cap-prev.current,"current pose range");
                    if(r.hit){
                        CHECK(r.old==saved[1-id][n] && r.old>=cap-space.previous && r.old<=cap-bytes,"saved hit range");
                        hits++;extended+=r.old<cap-cap/8;
                    }else CHECK(r.old==back-bytes && r.old>=front && space.seeds==prev.seeds+bytes,"seed range");
                    saved[id][n]=r.now;
                }else CHECK(r.now==front && r.old==front && front+bytes<=back,"ordinary range");
                used+=bytes;trials++;
                CHECK(space.current<=cap/4 && space.seeds<=space.current &&
                      used<=cap && used-space.current<=cap-space.previous-space.seeds,"streams overlap");
            }
            space=pose_next(&space,cap,used);
        }
        CHECK(trials>100000 && hits>4000 && extended>100,"insufficient pose turnover");
        printf("  pose space: %u allocations, %u matched, %u in extended range\n",trials,hits,extended);
        PoseKey ka={0},kb={0};
        ka.mesh=kb.mesh=(void*)1;
        ka.saved=896;
        CHECK(pose_match(&kb,&ka)==896,"same draw");
        kb.indexOffset=4;
        CHECK(!pose_match(&kb,&ka),"different triangles");
        OmObj target={0},*old=g_om_obj[1];
        target.islot=-1;target.pose=ka;
        for(int i=0;i<3;i++){old[i]=target;old[i].next=i==2?-1:i+1;}
        old[0].t[0]=.14f;old[1].t[0]=.02f;old[2].t[0]=.005f;old[2].pose=kb;
        g_om_cur[1][7]=0;
        CHECK(om_pair(&target,1,7)==old+1,"touching actors swapped");
        old[1].used=1;
        CHECK(om_pair(&target,1,7)==old,"one-to-one attachment");
        g_om_cur[1][7]=-1;
        memset(old,0,sizeof(*old)*3);
        g_om_used = g_om_used_inst = g_so_bytes / 2;
        g_pressure = 121;
        for (int i=0;i<80;i++) om_budget();
        CHECK(om_space(1, 3*g_so_bytes/16) && !om_space(1, g_so_bytes/4+16), "dynamic reserve bounds");
        g_om_used=g_om_used_inst=g_inst_limit;
        CHECK(!om_space(1,16) && !om_pose_space(0,16) && om_pose_space(1,g_so_bytes/16) &&
              !om_pose_space(1,g_so_bytes/16+16),"bounded animated relief");
        g_om_used=g_inst_limit+g_so_bytes/16;
        g_om_used_inst=g_om_used;
        CHECK(!om_pose_space(1,16) && !om_pose_space(1,~0u),"instance reserve intact");
        g_om_used_inst=g_so_bytes/2;
        g_om_used = g_so_bytes;
        CHECK(!om_pose_space(1,16),"pose physical limit");
        CHECK(!om_space(0,16) && !om_space(1,~0u), "stream-out overflow");
        om_budget();
        CHECK(g_inst_limit == g_so_bytes/2, "single draws did not reclaim space");
        g_pressure = g_om_used = g_om_used_inst = 0;
        g_motion_mode = MOTION_FULL;
    }
    {   // camera-locked against this frame's world near plane (DLSS_LOG 56): zoomed in, Arma's world near goes 4.6 -> 2.1
        // between frames; against last frame's (4.6) the whole world (2.1) counted camera-locked
        int w1, g1, w2, g2;
        g_world_near = 4.6f; g_frame = 1000;
        proj_write(2.1f, 5); w1 = g_cam_locked; proj_write(0.01f, 5); g1 = g_cam_locked;
        g_world_near = 2.1f; g_frame = 1001;
        proj_write(4.6f, 5); w2 = g_cam_locked; proj_write(0.01f, 5); g2 = g_cam_locked;
        printf("  camera-locked, zoomed with the world's near plane moving: world %d %d (0 0), weapon %d %d (1 1)\n", w1, w2, g1, g2);
        CHECK(!w1 && !w2 && g1 && g2, "camera-locked with a moving world near plane");
        g_frame = 0; g_pk_frame = ~0u; g_npk = 0; g_pk_cur = -1; g_world_near = g_frame_near = 0; g_cam_locked = 0;
    }
    {   // still last frame: no jump past 20 cm (a crate took one 2.3 m away); a mover: up to twice its last move and 20 cm
        int still_near = pair_case(0.15f, 0), still_far = pair_case(2.3f, 0), still_edge = pair_case(0.25f, 0),
            mover = pair_case(1.5f, 1.0f), mover_far = pair_case(2.5f, 1.0f);
        printf("  pairing: still 15 cm %d, still 25 cm %d, still 2.3 m %d, moving 1 m/frame at 1.5 m %d, at 2.5 m %d\n",
               still_near, still_edge, still_far, mover, mover_far);
        CHECK(still_near && !still_edge && !still_far && mover && !mover_far, "pairing limits");
    }
    wchar_t dir[MAX_PATH];
    GetTempPathW(MAX_PATH, dir);
    swprintf(dir + wcslen(dir), MAX_PATH - wcslen(dir), L"bridgelive_test_%lu", GetCurrentProcessId());
    CreateDirectoryW(dir, NULL);
    wchar_t p[MAX_PATH];
    swprintf(p, MAX_PATH, L"%ls\\fgbridge_on.txt", dir);
    FILE *on = _wfopen(p, L"w");
#ifdef REAL_BRIDGE
    if (argc < 3) { printf("usage: bridgelive_test <helper64.exe> <streamline dir>\n"); return 1; }
    int depth_off = argc == 4 && !strcmp(argv[3], "--world-depth-off");
    int fsr_menu = argc == 4 && !strcmp(argv[3], "--fsr-menu");
    int world_off = depth_off || (argc == 4 && !strcmp(argv[3], "--world-off"));
    int idle=argc==4 && !strcmp(argv[3],"--idle");
    int sr_only = idle || world_off || (argc == 4 && !strcmp(argv[3], "--sr-only"));
    int rotorFlight=argc==4 && !strcmp(argv[3],"--world-rotor");
    flight=rotorFlight || (argc==4 && !strcmp(argv[3],"--world-sweep"));
    if(flight)air_flag[0]=rotorFlight?'2':'1';
    escort=argc==4 && !strcmp(argv[3],"--world-escort");
    if(escort)air_flag[0]='3';
    int compressed = flight || escort || depth_off || (argc == 4 && !strcmp(argv[3], "--world-depth"));
    int menu = fsr_menu || (argc == 4 && !strcmp(argv[3], "--world-menu"));
    int fsr_overlay=argc==4 && !strcmp(argv[3],"--fsr-overlay");
    int covered = fsr_overlay || (argc == 4 && !strcmp(argv[3], "--world-overlay"));
    int toggle=argc==4 && !strcmp(argv[3],"--world-toggle");
    int recovery=argc==4 && !strcmp(argv[3],"--loss");
    int unavailable=argc==4 && !strcmp(argv[3],"--no-restart");
    int resize=argc==4 && !strcmp(argv[3],"--resize");
    int failure_case=recovery || unavailable || resize;
    int world = failure_case || toggle || covered || menu || compressed || world_off || (argc == 4 && !strcmp(argv[3], "--world"));
    int staged=argc==4 && !strcmp(argv[3],"--staged");
    int restart = staged || (argc == 4 && !strcmp(argv[3], "--restart"));
    int fsr = fsr_overlay || fsr_menu || (argc == 4 && !strcmp(argv[3], "--fsr"));
    int multi = argc == 4 && !strcmp(argv[3], "--4x") ? 4 : argc == 4 && !strcmp(argv[3], "--3x") ? 3 : 0;
    CHECK(argc == 3 || sr_only || restart || world || multi || fsr, "expected --world, --world-toggle, --world-sweep, --world-rotor, --world-escort, --world-overlay, --world-menu, --world-depth, --world-depth-off, --world-off, --fsr-menu, --fsr-overlay, --sr-only, --restart, --fsr, --3x or --4x");
    int expected = sr_only ? 1 : multi ? multi : 2;
    // Exercise the 4x saved setting on FSR, which only supports 2x.
    if(idle)fprintf(on,"%s\n%s\n0\nworldmotion sharpoff\n",argv[1],argv[2]);
    else
    fprintf(on, "%s\n%s\n%d\ndlss%s\n", argv[1], argv[2], fsr ? 3 : expected - 1, (fsr_overlay || fsr_menu) ? " techfsr worldmotion sharpoff history" : fsr ? " techfsr" : world ? " worldmotion sharpoff history" : "");
#else
    (void)argc; (void)argv;
    fprintf(on, "helper64.exe\nstreamline\n1\ndlss fakeamd motioncap\n");   // fakeamd, motioncap: test words that must be kept on save
#endif
    fclose(on);
#ifndef REAL_BRIDGE
    swprintf(p, MAX_PATH, L"%ls\\motioncap_run.txt", dir);   // the benchmark's motion capture runs from the start
    on = _wfopen(p, L"w");
    fclose(on);
#endif
    CHECK(install_bridgeprobe(GetModuleHandleW(NULL), dir, tlog) && g_live, "install / fgbridge_on.txt");
#ifdef REAL_BRIDGE
    fgb_set_scoped(1);
#ifdef TEST_PROFILE
    benchmark_requested=1;
#endif   // the test eyepiece: the lens pass runs as when scoped (the scene's zoom stays 1)
#endif
#ifndef REAL_BRIDGE
    g_ar_ok = 1;   // as in game (this exe is not Arma's: armarender.c's checks refused it); its calls still find no engine
#endif

    // the game's way: a factory first (adapters), then the device and swapchain in one call
    IDXGIFactory *fac;
    CHECK(SUCCEEDED(CreateDXGIFactory(&iid_factory, (void **)&fac)), "factory");
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"bltest";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, L"bltest", L"bridgelive_test", WS_POPUP | WS_VISIBLE, 0, 0, W, H, NULL, NULL, wc.hInstance, NULL);
    SetForegroundWindow(hwnd);
    // like Arma: blit, one buffer, windowed, ALLOW_MODE_SWITCH
    DXGI_SWAP_CHAIN_DESC scd = {{W, H, {0, 1}, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0}, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, 1,
                                hwnd, TRUE, DXGI_SWAP_EFFECT_DISCARD, DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH};
    IDXGISwapChain *sc;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
#ifndef REAL_BRIDGE
    g_motion_mode=MOTION_FAST;
#endif
    CHECK(SUCCEEDED(D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &scd, &sc, &dev,
                                                  NULL, &ctx)), "device and swapchain");
    CHECK(g_live_state == 1 && g_hid_sc == sc && g_sc == sc && g_dev == dev, "bridge not started (state %d, hidden %d)", g_live_state, g_hid_sc == sc);
    DXGI_SWAP_CHAIN_DESC got;
    IDXGISwapChain_GetDesc(sc, &got);
    CHECK(got.OutputWindow != hwnd && got.Windowed && g_out_hwnd == hwnd, "the game's swapchain is not on the hidden window");
#ifndef REAL_BRIDGE
    CHECK(s_started == 1 && s_hwnd == hwnd, "the helper is not started once, presenting into the game's window");
    CHECK(!g_om_ok && !g_om_so[0] && !g_om_inst[1] && !g_om_flag && !g_om_own_buf && g_wm_ok,"cold Fast allocated object motion");
    s_no_motion=1;
    CHECK(!select_motion(MOTION_WORLD) && g_motion_mode==MOTION_FAST && !g_om_so[0] && !g_om_vs,"failed motion setup leaked");
    s_no_motion=0;
    CHECK(select_motion(MOTION_WORLD) && g_om_ok && g_om_cls_ok && g_om_own_ok,"World first activation");
    ID3D11Buffer *beforeFast=g_om_so[0];
    g_om_n[1]=7;g_om_nseg=3;
    CHECK(select_motion(MOTION_FAST) && !g_om_n[1] && !g_om_nseg,"Fast kept old history");
    CHECK(select_motion(MOTION_FULL) && beforeFast==g_om_so[0],"motion buffers reallocated");
    fgp_motion_state(g_motion_mode,0);
    CHECK(!record_enabled,"history was not opt-in");
    fgp_test_choose(6,1);
    CHECK(record_enabled,"F11 capture history on");
    fgp_test_choose(6,0);
    CHECK(!record_enabled && !hist.count,"F11 capture history off");
    if(settings_fixture())return 1;

    {
        unsigned n=g_presents;
        unsigned kept=g_frame;
        float jx=g_jx,jy=g_jy;
        CHECK(IsWindowVisible(hwnd) && !IsWindowVisible(got.OutputWindow),"probe window configuration");
        for(unsigned i=0;i<48;i++)
            CHECK(IDXGISwapChain_Present(sc,0,DXGI_PRESENT_TEST)==S_OK,"probe used hidden output");
        ShowWindow(hwnd,SW_HIDE);
        CHECK(IDXGISwapChain_Present(sc,0,DXGI_PRESENT_TEST)==DXGI_STATUS_OCCLUDED,"probe missed hidden parent");
        ShowWindow(hwnd,SW_SHOWNOACTIVATE);
        CHECK(g_presents==n && !s_present_n && g_frame==kept && jx==g_jx && jy==g_jy,
              "DXGI test present advanced the game");
        DXGI_SWAP_CHAIN_DESC alt=scd;
        alt.SampleDesc.Count=4;
        CHECK(!bridge_descriptor(&alt,W,H),"MSAA swapchain accepted");
        alt.SampleDesc.Count=1;alt.BufferDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        CHECK(!bridge_descriptor(&alt,W,H),"BGRA swapchain accepted");
        alt.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        CHECK(!bridge_descriptor(&alt,W,H),"sRGB swapchain accepted");
        alt=scd;
        HWND other=hidden_window(W,H);
        alt.OutputWindow=other;
        IDXGISwapChain *second=NULL;
        HRESULT hr=IDXGIFactory_CreateSwapChain(fac,(IUnknown*)dev,&alt,&second);
        CHECK(SUCCEEDED(hr) && second && g_live_state==1 && g_hid_sc==sc && g_sc==sc && !s_stopped,"auxiliary swapchain displaced game");
        IDXGISwapChain_Release(second);DestroyWindow(other);
        second=NULL;alt=scd;alt.BufferCount=99;
        hr=IDXGIFactory_CreateSwapChain(fac,(IUnknown*)dev,&alt,&second);
        CHECK(FAILED(hr) && !second && g_live_state==1 && g_hid_sc==sc && g_sc==sc && !s_stopped,"failed replacement disturbed game");
    }
    {
        D3D11_TEXTURE2D_DESC d={W,H,1,1,DXGI_FORMAT_R24G8_TYPELESS,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_DEPTH_STENCIL,0,0};
        D3D11_DEPTH_STENCIL_VIEW_DESC v={DXGI_FORMAT_D24_UNORM_S8_UINT,D3D11_DSV_DIMENSION_TEXTURE2D,0,{0}};
        ID3D11Texture2D *original=NULL,*read=NULL;
        ID3D11DepthStencilView *private=NULL;
        WmSaved state={0};
        CHECK(SUCCEEDED(ID3D11Device_CreateTexture2D(dev,&d,NULL,&original)) &&
              SUCCEEDED(ID3D11Device_CreateDepthStencilView(dev,(ID3D11Resource*)original,&v,&state.dsv)),"HUD depth fixture");
        ID3D11DeviceContext_ClearDepthStencilView(ctx,state.dsv,D3D11_CLEAR_DEPTH|D3D11_CLEAR_STENCIL,.75f,33);
        CHECK(ui_replay_depth(ctx,&state,&private) && private!=state.dsv,"default LESS must have private depth");
        d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.Usage=D3D11_USAGE_STAGING;
        CHECK(SUCCEEDED(ID3D11Device_CreateTexture2D(dev,&d,NULL,&read)),"HUD readback");
        D3D11_MAPPED_SUBRESOURCE m;
        for(int i=0;i<2;i++){
            if(i)ID3D11DeviceContext_ClearDepthStencilView(ctx,private,D3D11_CLEAR_DEPTH|D3D11_CLEAR_STENCIL,.25f,34);
            ID3D11DeviceContext_CopyResource(ctx,(ID3D11Resource*)read,(ID3D11Resource*)(i?original:ui_depth.copy));
            CHECK(SUCCEEDED(ID3D11DeviceContext_Map(ctx,(ID3D11Resource*)read,0,D3D11_MAP_READ,0,&m)),"HUD depth read");
            unsigned pixel=*(unsigned*)m.pData;
            ID3D11DeviceContext_Unmap(ctx,(ID3D11Resource*)read,0);
            CHECK((pixel>>24)==33 && (pixel&0xffffff)>0xbffffd,"private HUD depth/stencil changed original");
        }
        D3D11_DEPTH_STENCIL_DESC ds={FALSE,D3D11_DEPTH_WRITE_MASK_ZERO,D3D11_COMPARISON_LESS,TRUE,255,255,
            {D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_INCR,D3D11_COMPARISON_ALWAYS},
            {D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_COMPARISON_ALWAYS}};
        CHECK(SUCCEEDED(ID3D11Device_CreateDepthStencilState(dev,&ds,&state.dss)) &&
              ui_replay_depth(ctx,&state,&private) && private!=state.dsv,"stencil increment not isolated");
        ID3D11DepthStencilState_Release(state.dss);
        ds.StencilWriteMask=0;
        CHECK(SUCCEEDED(ID3D11Device_CreateDepthStencilState(dev,&ds,&state.dss)) &&
              ui_replay_depth(ctx,&state,&private) && private==state.dsv,"read-only HUD replay copied depth");
        ID3D11DepthStencilState_Release(state.dss);ID3D11DepthStencilView_Release(state.dsv);
        ID3D11Texture2D_Release(original);ID3D11Texture2D_Release(read);
        puts("Isolated HUD depth and stencil with read-only fast path passed");
    }
    BOOL fs = FALSE;
    CHECK(SUCCEEDED(IDXGISwapChain_SetFullscreenState(sc, TRUE, NULL)) && SUCCEEDED(IDXGISwapChain_GetFullscreenState(sc, &fs, NULL)) && fs,
          "fullscreen request not answered as asked");
    IDXGISwapChain_GetDesc(sc, &got);
    CHECK(got.Windowed, "the hidden swapchain went exclusive fullscreen");
    // the DLSS modes that take a click with Arma's render size reachable: Off, DLAA, Quality, Performance (not Balanced /
    // Ultra Performance: no Arma ratio)
    int fgp_test_enabled(int row, int value);
    CHECK(fgp_test_enabled(0, 0) && fgp_test_enabled(0, 1) && fgp_test_enabled(0, 2) && !fgp_test_enabled(0, 3) &&
          fgp_test_enabled(0, 4) && !fgp_test_enabled(0, 5), "panel DLSS modes clickable: %d%d%d%d%d%d (want 111010)",
          fgp_test_enabled(0, 0), fgp_test_enabled(0, 1), fgp_test_enabled(0, 2), fgp_test_enabled(0, 3), fgp_test_enabled(0, 4), fgp_test_enabled(0, 5));
#endif

    // targets: back buffer; post target (R16G16B16A16F); MSAA scene colour + R24G8 depth; the D24S8 prepass depth; the
    // single-sample R24G8 resolve; the shadow map; the scope's colour + depth
    ID3D11Texture2D *bb, *post, *msc, *msd, *pre, *res, *shadow, *scope, *scoped;
    IDXGISwapChain_GetBuffer(sc, 0, &iid_tex2d, (void **)&bb);
    D3D11_TEXTURE2D_DESC td = {RW, RH, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &post);
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11ShaderResourceView *postsrv;   // the upscale draw reads the post target (as Arma's: R16G16B16A16_FLOAT at render size)
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)post, NULL, &postsrv);
    UINT scene_n=4;
#ifdef REAL_BRIDGE
    if (world_off) scene_n=1; // native single-sample scene, separate from the lens source
#endif
    td.SampleDesc.Count = scene_n;
    CHECK(SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &msc)), "MSAA colour");
    td.Format = DXGI_FORMAT_R24G8_TYPELESS; td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    CHECK(SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &msd)), "MSAA depth");
    td.SampleDesc.Count = 1;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &res);
    td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &pre);
    td.Format = DXGI_FORMAT_R24G8_TYPELESS; td.Width = td.Height = 64; td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &shadow);
    td.Width = td.Height = 128;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &scoped);
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &scope);
#ifndef REAL_BRIDGE
    s_resolved = (ID3D11Resource *)res;
#endif
    ID3D11RenderTargetView *bbv, *postv, *mscv, *scopev;
    ID3D11DepthStencilView *msdv, *prev, *resv, *shv, *scopedv;
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)bb, NULL, &bbv);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)post, NULL, &postv);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)msc, NULL, &mscv);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)scope, NULL, &scopev);
    D3D11_DEPTH_STENCIL_VIEW_DESC dvd = {DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_DSV_DIMENSION_TEXTURE2D, 0, {{0}}};
    ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)res, &dvd, &resv);
    ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)pre, &dvd, &prev);
    ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)shadow, &dvd, &shv);
    ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)scoped, &dvd, &scopedv);
    if (scene_n>1) dvd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
    ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)msd, &dvd, &msdv);
    D3D11_BUFFER_DESC bd = {112, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    ID3D11Buffer *cb2, *cb4;
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &cb2);
    bd.ByteWidth = 240;
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &cb4);
    ID3D11Buffer *morphCB=NULL;
    bd.ByteWidth=16;
    CHECK(SUCCEEDED(ID3D11Device_CreateBuffer(dev,&bd,NULL,&morphCB)),"morph buffer");
    bd.ByteWidth=240;
    // shaders (draws with nothing bound hung the GPU on the Rome 2 test PC): a full-screen triangle, blue / red pixel shaders
    static const char hlsl[] = "SamplerState lss : register(s0);\n"
                               "float4 vs(uint i : SV_VertexID) : SV_Position { float2 t = float2((i << 1) & 2, i & 2); return float4(t * float2(2, -2) + float2(-1, 1), 0.5, 1); }\n"
                               "float4 blue() : SV_Target { return float4(0, 0, 1, 1); }\n"
                               "float4 small(uint i : SV_VertexID) : SV_Position { float2 t = float2((i << 1) & 2, i & 2); return float4(t * float2(0.5, -0.5) + float2(-1, 1), 0.5, 1); }\n"
                               "float4 red() : SV_Target { return float4(1, 0, 0, 1); }\n"
                               // a scope glass (DLSS_LOG 63): opaque reticle lines (columns x % 8 < 2), a faint tint between
                               // (the lines dark but not black, the tint white: RHS's reticle came out white over the sky, DLSS_LOG 65)
                               "float4 reticle(float4 p : SV_Position) : SV_Target { return (uint)p.x % 8 < 2 ? float4(0.04, 0.04, 0.04, 1) : float4(1, 1, 1, 0.1); }\n"
                               // a scope's lens (DLSS_LOG 64): the scene magnified 2x about the lens's centre (LCX, LCY: the C side)
                               "#ifndef LCX\n#define LCX 0\n#define LCY 0\n#define LRW 1\n#define LRH 1\n#endif\n"
                               "Texture2D post : register(t0);\n"
                               "float4 lens(float4 p : SV_Position) : SV_Target { float2 c = float2(LCX, LCY);\n"
                               "  return post.SampleLevel(lss, (c + (p.xy - c) * 0.5) / float2(LRW, LRH), 0) * 0.8; }\n"
                               // RHS draws the reticle as a glass over the lens view, reading the scene too: black rows y % 16 == 8
                               "float4 lglass(float4 p : SV_Position) : SV_Target { float4 t = post.SampleLevel(lss, p.xy / float2(LRW, LRH), 0) * 0;\n"
                               "  return float4(t.rgb, (uint)p.y % 16 == 8 ? 1 : 0); }\n"
                               // RHS 3D's eyepiece: dark, its alpha 0.1 in the middle rising to 1 at its rim (eye_alpha)
                               "#ifndef EX\n#define EX 0\n#define EY 0\n#define ER 1\n#endif\n"
                               "cbuffer ek : register(b5) { float4 ek; }\n"   // xy: this frame's jitter (the picture is a render's), zw: the slide so far
                               "float4 eye(float4 p : SV_Position) : SV_Target { float r = length(p.xy - float2(EX, EY)) / ER;\n"
                               "  float2 u = p.xy - ek.xy - ek.zw;\n"   // the scene point this pixel shows, the picture slid by zw
                               "  float v = 0.5 + 0.25 * sin(0.31 * u.x + 1.7 * sin(0.13 * u.y)) + 0.25 * sin(0.27 * u.y + 1.3 * sin(0.11 * u.x));\n"
                               "  return float4(v, v, v, 0.1 + 0.9 * saturate((r - 0.6) / 0.35)); }\n"
                               "float4 upeye(float4 p : SV_Position) : SV_Target { float r = length(p.xy - float2(EX, EY)) / ER;\n"
                               "#if AIR==1 || AIR==2\n"
                               "  if(p.y>LRH*.21 && p.y<LRH*.37 && p.x>LRW*.58 && p.x<LRW*.93){\n"
                               "    float value=(uint(round(ek.z/1.5))&1)?.16:.92; return float4(value.xxx,1);}\n"
                               "#endif\n"
                               "  if (r > 0.9) return float4(0, 0, 1, 1);\n"
                               "  float2 u = p.xy - ek.xy - ek.zw;\n"
                               "  float v = 0.5 + 0.25 * sin(0.31 * u.x + 1.7 * sin(0.13 * u.y)) + 0.25 * sin(0.27 * u.y + 1.3 * sin(0.11 * u.x));\n"
                               "  return float4(v, v, v, 1); }\n"
                               // Arma's sky dome: full screen, camera-locked (a near-plane projection), behind everything
                               "float4 sky(uint i : SV_VertexID) : SV_Position { float2 t = float2((i << 1) & 2, i & 2); return float4(t * float2(2, -2) + float2(-1, 1), 0.99, 1); }\n"
                               "cbuffer c2 : register(b2) { float4 r[7]; }\n"
                               "float4 jit() : SV_Target { return float4(r[2].x, r[2].y, r[2].z, r[2].w); }\n"
                               "cbuffer c4 : register(b4) { float4 o4[15]; }\n"   // Arma's: clip = (object-to-view x p) x projection
                               "float4 obj(uint i : SV_VertexID) : SV_Position { float2 t = i == 0 ? float2(-0.5, -0.5) : i == 1 ? float2(0, 0.5) : float2(0.5, -0.5);   // clockwise: front-facing\n"
                               "  float4 p = float4(t, 0, 1); float3 v = float3(dot(o4[4], p), dot(o4[5], p), dot(o4[6], p));\n"
                               "  return v.x * r[0] + v.y * r[1] + v.z * r[2] + r[3]; }\n"
                               // Arma's grass: instanced and skinned - the plant's place in a per-instance record (here its
                               // view-space offset, moved each frame), the bones in t15 (read, unused here)
                               "Texture2D<float4> bones : register(t15);\n"
                               "float4 grass(float2 t : POSITION, uint4 bi : BLENDINDICES, float4 at : INSTPOS) : SV_Position {\n"
                               "  float3 v = float3(t + at.xy, at.z) + bones.Load(int3(bi.x & 1, 0, 0)).xyz * 0;\n"
                               "  return v.x * r[0] + v.y * r[1] + v.z * r[2] + r[3]; }\n"
                               // Arma's field grass: instanced, no bones - a 48-byte record: 3 rows of rotation xyz and place w
                               // (Arma's: relative to the camera), the wind's tilt in the rotation; "rock": the same, never moving
                               "float4 clump(float2 t : POSITION, float4 r0 : INSTPOS0, float4 r1 : INSTPOS1, float4 r2 : INSTPOS2) : SV_Position {\n"
                               "  float4 q = float4(t, 0, 1); float3 v = float3(dot(r0, q), dot(r1, q), dot(r2, q));\n"
                               "  return v.x * r[0] + v.y * r[1] + v.z * r[2] + r[3]; }\n"
                               // a still bush: skinned, at a fixed place in the world (object-to-view in cb4 rows 4-6, as Arma's)
                               "float4 bush(float2 t : POSITION, uint4 bi : BLENDINDICES) : SV_Position {\n"
                               "  float4 q = float4(t, 0, 1); float3 v = float3(dot(o4[4], q), dot(o4[5], q), dot(o4[6], q)) + bones.Load(int3(bi.x & 1, 0, 0)).xyz * 0;\n"
                               "  return v.x * r[0] + v.y * r[1] + v.z * r[2] + r[3]; }\n"
                               // Arma's soldiers' heads and gear (DLSS_LOG 52): instanced AND skinned, a transform record per
                               // instance (here 48 bytes, as the clump's), the instances in another order when the player moves
                               "cbuffer morph : register(b8){float4 offset;}\n"
                               "float4 head(float2 t : POSITION, uint4 bi : BLENDINDICES, float4 r0 : INSTPOS0, float4 r1 : INSTPOS1, float4 r2 : INSTPOS2) : SV_Position {\n"
                               "  float4 q = float4(t, 0, 1); float3 v = float3(dot(r0, q), dot(r1, q), dot(r2, q)) + bones.Load(int3(bi.x & 1, 0, 0)).xyz * 0;\n"
                               "  if(r0.w>.8)v.y+=offset.x;\n"
                               "  return v.x * r[0] + v.y * r[1] + v.z * r[2] + r[3]; }\n"
                               "float4 rock(float2 t : POSITION, float4 r0 : INSTPOS0, float4 r1 : INSTPOS1, float4 r2 : INSTPOS2) : SV_Position {\n"
                               "  float4 q = float4(t, 0, 1); float3 v = float3(dot(r0, q), dot(r1, q), dot(r2, q));\n"
                               "  return v.x * r[0] + v.y * r[1] + (v.z + 0.001) * r[2] + r[3]; }   // other code than the clump's (its own shader)\n";
    typedef HRESULT(WINAPI * comp_fn)(LPCVOID, SIZE_T, LPCSTR, const void *, void *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
    comp_fn comp = (comp_fn)(void *)GetProcAddress(LoadLibraryExA("d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32), "D3DCompile");
    snprintf(s_lcx, sizeof s_lcx, "%.4f", LENS_CX); snprintf(s_lcy, sizeof s_lcy, "%.4f", LENS_CY);
    snprintf(s_lrw, sizeof s_lrw, "%d", RW); snprintf(s_lrh, sizeof s_lrh, "%d", RH);
    snprintf(s_ex, sizeof s_ex, "%.4f", EYE_X0 + EYE_S / 2); snprintf(s_ey, sizeof s_ey, "%.4f", EYE_Y0 + EYE_S / 2); snprintf(s_er, sizeof s_er, "%.4f", EYE_S / 2);
    ID3DBlob *epb = NULL;
    ID3DBlob *upb = NULL;
    CHECK(comp && SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", s_eye_def, NULL, "eye", "ps_5_0", 0, 0, &epb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", s_eye_def, NULL, "upeye", "ps_5_0", 0, 0, &upb, NULL)), "eyepiece shader");
    ID3DBlob *gpb, *lpb, *tpb, *vsb, *bpb, *rpb, *wsb, *jpb, *osb, *gsb, *csb, *rsb, *ssb, *bsb, *hsb;
    CHECK(comp && SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "vs", "vs_5_0", 0, 0, &vsb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "blue", "ps_5_0", 0, 0, &bpb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "red", "ps_5_0", 0, 0, &rpb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "reticle", "ps_5_0", 0, 0, &tpb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", s_lens_def, NULL, "lens", "ps_5_0", 0, 0, &lpb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", s_lens_def, NULL, "lglass", "ps_5_0", 0, 0, &gpb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "small", "vs_5_0", 0, 0, &wsb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "sky", "vs_5_0", 0, 0, &ssb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "bush", "vs_5_0", 0, 0, &bsb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "jit", "ps_5_0", 0, 0, &jpb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "obj", "vs_5_0", 0, 0, &osb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "grass", "vs_5_0", 0, 0, &gsb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "clump", "vs_5_0", 0, 0, &csb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "rock", "vs_5_0", 0, 0, &rsb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "head", "vs_5_0", 0, 0, &hsb, NULL)), "shader compile");
    // the projection as the GPU got it: a pixel shader copies cb2's row 2 into a 1x1 float target
    ID3D11PixelShader *jps;
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(jpb), ID3D10Blob_GetBufferSize(jpb), NULL, &jps);
    ID3D11Texture2D *jt, *jst;
    ID3D11RenderTargetView *jtv;
    D3D11_TEXTURE2D_DESC jd = {1, 1, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Device_CreateTexture2D(dev, &jd, NULL, &jt);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)jt, NULL, &jtv);
    jd.Usage = D3D11_USAGE_STAGING; jd.BindFlags = 0; jd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(dev, &jd, NULL, &jst);
    D3D11_VIEWPORT jvp = {0, 0, 1, 1, 0, 1};
    int jit_ok = 0, jit_bad = 0;
    ID3D11VertexShader *vs, *wvs, *ovs, *gvs, *skvs;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(gsb), ID3D10Blob_GetBufferSize(gsb), NULL, &gvs);
    // the grass: a vertex buffer (a clockwise triangle, bone index 1), an instance buffer rewritten each frame, its layout, a
    // bone texture in t15
    ID3D11Buffer *gvb, *gib, *cib, *rib, *tib, *sib, *fib, *hib;
    ID3D11InputLayout *gil, *cil, *bil, *hil;
    ID3D11VertexShader *hvs;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(hsb), ID3D10Blob_GetBufferSize(hsb), NULL, &hvs);
    ID3D11VertexShader *bvs;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(bsb), ID3D10Blob_GetBufferSize(bsb), NULL, &bvs);
    ID3D11VertexShader *cvs, *rvs, *cvs2;   // cvs2: a second shader object from the clump's bytecode (Arma makes such copies)
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(csb), ID3D10Blob_GetBufferSize(csb), NULL, &cvs);
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(rsb), ID3D10Blob_GetBufferSize(rsb), NULL, &rvs);
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(csb), ID3D10Blob_GetBufferSize(csb), NULL, &cvs2);
    ID3D11ShaderResourceView *gbones, *alternate_bones;
    {
        struct { float x, y; unsigned bi[4]; } gv[3] = {{-0.3f, -0.3f, {1, 0, 0, 0}}, {0, 0.3f, {1, 0, 0, 0}}, {0.3f, -0.3f, {1, 0, 0, 0}}};
        D3D11_BUFFER_DESC vd = {sizeof gv, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
        D3D11_SUBRESOURCE_DATA vsd = {gv, 0, 0};
        ID3D11Device_CreateBuffer(dev, &vd, &vsd, &gvb);
        D3D11_BUFFER_DESC idd = {64, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
        ID3D11Device_CreateBuffer(dev, &idd, NULL, &gib);
        D3D11_INPUT_ELEMENT_DESC ge[3] = {{"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                          {"BLENDINDICES", 0, DXGI_FORMAT_R32G32B32A32_UINT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                          {"INSTPOS", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1}};
        ID3D11Device_CreateInputLayout(dev, ge, 3, ID3D10Blob_GetBufferPointer(gsb), ID3D10Blob_GetBufferSize(gsb), &gil);
        ID3D11Device_CreateInputLayout(dev, ge, 2, ID3D10Blob_GetBufferPointer(bsb), ID3D10Blob_GetBufferSize(bsb), &bil);
        D3D11_INPUT_ELEMENT_DESC ce[4] = {ge[0], {"INSTPOS", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1},
                                          {"INSTPOS", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1},
                                          {"INSTPOS", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1}};
        ID3D11Device_CreateInputLayout(dev, ce, 4, ID3D10Blob_GetBufferPointer(csb), ID3D10Blob_GetBufferSize(csb), &cil);
        D3D11_BUFFER_DESC rd4 = {4 * 48, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
        ID3D11Device_CreateBuffer(dev, &rd4, NULL, &cib);
        ID3D11Device_CreateBuffer(dev, &rd4, NULL, &rib);
        ID3D11Device_CreateBuffer(dev, &rd4, NULL, &tib);
        D3D11_BUFFER_DESC rd8 = {8 * 48, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
        ID3D11Device_CreateBuffer(dev, &rd8, NULL, &sib);
        rd8.ByteWidth=12*48;
        ID3D11Device_CreateBuffer(dev, &rd8, NULL, &hib);
        D3D11_INPUT_ELEMENT_DESC he[5] = {ge[0], ge[1], ce[1], ce[2], ce[3]};   // the mesh with its bone indices, the 48-byte records
        ID3D11Device_CreateInputLayout(dev, he, 5, ID3D10Blob_GetBufferPointer(hsb), ID3D10Blob_GetBufferSize(hsb), &hil);
        ID3D11Device_CreateBuffer(dev, &rd4, NULL, &fib);
        static const float bt[8] = {0};
        D3D11_TEXTURE2D_DESC btd = {2, 1, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        D3D11_SUBRESOURCE_DATA bsd = {bt, 32, 0};
        ID3D11Texture2D *btx;
        ID3D11Device_CreateTexture2D(dev, &btd, &bsd, &btx);
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)btx, NULL, &gbones);
        ID3D11Texture2D_Release(btx);
        CHECK(SUCCEEDED(ID3D11Device_CreateTexture2D(dev,&btd,&bsd,&btx)), "alternate pool");
        CHECK(SUCCEEDED(ID3D11Device_CreateShaderResourceView(dev,(ID3D11Resource *)btx,NULL,&alternate_bones)), "alternate view");
        ID3D11Texture2D_Release(btx);
    }
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(osb), ID3D10Blob_GetBufferSize(osb), NULL, &ovs);
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(wsb), ID3D10Blob_GetBufferSize(wsb), NULL, &wvs);
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(ssb), ID3D10Blob_GetBufferSize(ssb), NULL, &skvs);
    ID3D11PixelShader *blue, *red, *retps, *lensps, *lglassps;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &vs);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(bpb), ID3D10Blob_GetBufferSize(bpb), NULL, &blue);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(rpb), ID3D10Blob_GetBufferSize(rpb), NULL, &red);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(tpb), ID3D10Blob_GetBufferSize(tpb), NULL, &retps);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(lpb), ID3D10Blob_GetBufferSize(lpb), NULL, &lensps);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(gpb), ID3D10Blob_GetBufferSize(gpb), NULL, &lglassps);
    D3D11_VIEWPORT vp = {0, 0, W, H, 0, 1}, rvp = {0, 0, RW, RH, 0, 1}, svp = {0, 0, 64, 64, 0, 1}, pvp = {0, 0, 128, 128, 0, 1};
#ifdef REAL_BRIDGE
    ID3D11PixelShader *lowPS[2]={0};
    if(compressed){
        rvp.MinDepth=.01f;rvp.MaxDepth=.999f;
        // Force the production native path to handle both ends of the
        // viewport. Keep a strip at clear depth and shift a dark, rippled
        // foreground surface by (13,-7) every other frame. No gun redraw.
        static const char split[]=
            "float sampleDepth(float2 p){\n"
            "#if AIR==3\n"
            // Put the three animated triangles in front of the resolve.
            "  if(p.y>LRH*.62 && p.y<LRH*.77 && p.x>LRW*.53 && p.x<LRW*.88)discard;\n"
            "#endif\n"
            "  if(p.y<LRH*.08 && p.x<LRW*.72)discard;\n"
            "  if(p.y>LRH*.78 && p.y<LRH*.96 && p.x>LRW*.66 && p.x<LRW*.91)\n"
            "    return .0095+.00011*sin(.09*p.x+.013*p.y)+.00016*cos(.067*p.y-.019*p.x);\n"
            "  return .5045;}\n"
            "#if AIR==1 || AIR==2\n"
            "bool panel(float2 p){return p.y>LRH*.21 && p.y<LRH*.37 && p.x>LRW*.58 && p.x<LRW*.93;}\n"
            "#if AIR==2\n"
            // Recurring sloped card above the D24 horizon. The test helper
            // receives both a finite background and pure rotation in one pass.
            "float a(float4 p:SV_Position):SV_Depth{if(panel(p.xy)){if(p.y<LRH*.29)discard;return .998;}"
            "return sampleDepth(p.xy);}\n"
            "float b(float4 p:SV_Position):SV_Depth{if(panel(p.xy))return .85+.14*p.y/LRH;"
            "return sampleDepth(p.xy-float2(13,-7));}\n"
            "#else\n"
            "float a(float4 p:SV_Position):SV_Depth{if(panel(p.xy))discard;return sampleDepth(p.xy);}\n"
            "float b(float4 p:SV_Position):SV_Depth{if(panel(p.xy))return .94;return sampleDepth(p.xy-float2(13,-7));}\n"
            "#endif\n#else\n"
            "float a(float4 p:SV_Position):SV_Depth{return sampleDepth(p.xy);}\n"
            "float b(float4 p:SV_Position):SV_Depth{return sampleDepth(p.xy-float2(13,-7));}\n#endif\n";
        for(int j=0;j<2;j++){
            ID3DBlob *code=NULL;
            CHECK(SUCCEEDED(comp(split,sizeof split-1,"split",s_lens_def,NULL,j?"b":"a","ps_5_0",0,0,&code,NULL)),"depth slices");
            CHECK(SUCCEEDED(ID3D11Device_CreatePixelShader(dev,ID3D10Blob_GetBufferPointer(code),
                ID3D10Blob_GetBufferSize(code),NULL,lowPS+j)),"depth shader");
            ID3D10Blob_Release(code);
        }
    }
#endif

#ifdef REAL_BRIDGE
    // Starting GPU work in the background disables both DLSS-G and the
    // capture ring. Pump activation messages before the measured interval.
    // Never override user focus or lower the required display/capture counts.
    DWORD deadline=GetTickCount()+8000;
    while(GetForegroundWindow()!=hwnd && (LONG)(deadline-GetTickCount())>0){
        MSG pending;
        while(PeekMessageW(&pending,NULL,0,0,PM_REMOVE))DispatchMessageW(&pending);
        MsgWaitForMultipleObjects(0,NULL,FALSE,10,QS_ALLINPUT);
    }
    CHECK(GetForegroundWindow()==hwnd,"GPU test needs window focus before frame zero");
    int frames = sr_only ? 240 : 600;
    int expect_ui=world || (!sr_only && !fsr);
    if(idle) CHECK(!passes_started && !g_wm && !g_om_ok && !reconstruct,"cold passthrough allocated motion resources");   // 100 fps like bridgetest: frame generation needs a few seconds of steady frames
#else
    int frames = 240;
    int dead_at = 200;   // the helper "dies" at frame 200
#endif
    for (g_fr = 0; g_fr < frames; g_fr++) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
#ifndef REAL_BRIDGE
        if(g_fr==dead_at){
            CHECK(g_om_ok && g_om_cls_ok && g_om_own_ok,"motion pipelines unavailable before fallback");
            s_active=0;
        }
        // the off-camera counter (omdev.csv) for 30 frames, at 0.02 px (the moving object goes 0.053 px a frame): every
        // vector check below must hold
        if (g_fr == 100) { g_omdbg = 4; g_dv_px = 0.02f; }
        if (g_fr == 130) { g_omdbg = 0; g_dv_px = 8; }
        if (g_fr == 70) fgp_test_choose(2, MOTION_WORLD);
        if (g_fr == 90) {
            CHECK(s_world_ok >= 18 && !s_world_locked, "World: %d correct frames, %d camera-locked segments", s_world_ok, s_world_locked);
            fgp_test_choose(2, MOTION_FULL);
            CHECK(g_motion_mode == MOTION_FULL, "could not return to Full");
        }
        if (g_fr == 120) fgp_test_open(1);
        if (g_fr == 121) fgp_test_open(0);
        if (g_fr == 40 || g_fr == 100) {   // the benchmark log: on at 40, off at 100 (polled every 32 frames)
            swprintf(p, MAX_PATH, L"%ls\\bench_go.txt", dir);
            if (g_fr == 40) { FILE *bg = _wfopen(p, L"w"); if (bg) fclose(bg); }
            else DeleteFileW(p);
        }
#ifndef REAL_BRIDGE
        {   // the scope probe (motioncap_run.txt "probe"): 4 frames, the pictures written after them, the frames kept fast
            static DWORD last; DWORD now = GetTickCount();
            if (g_fr == 125) { swprintf(p, MAX_PATH, L"%ls\\motioncap_run.txt", dir); DeleteFileW(p); }   // no timed capture in between
            if (g_fr >= 132 && g_fr < 150 && !s_pk && !g_mc_left && !g_sweep_n && g_live_state == 1) {   // before the sweep (its caps, frame 161)
                g_mc_probe = 1; g_mc_frames = 4; g_mc_force = 1; s_pk = g_mc_k + 1; }
            if (s_pk && g_mc_probe && g_mcf && last && now - last > s_pk_ms) s_pk_ms = now - last;
            if (s_pk && g_mc_probe && !g_mc_left && g_mc_k == s_pk) { g_mc_probe = 0; g_mc_frames = 3; s_pk_done = g_fr; }
            last = now;
        }
#endif
        if (g_om_far_px > s_far_seen) s_far_seen = g_om_far_px;   // the sweep's omfar= (its first line)
        if (g_fr == 155) {   // the settings sweep: two lines with shots (sharpness high, then off with the camera's motion only)
            swprintf(p, MAX_PATH, L"%ls\\sweep.txt", dir);
            FILE *sw = _wfopen(p, L"w");
            fprintf(sw, "# test\nsharp=high wait=3 cap omfar=7\nsharp=off motion=off jtest=flipx lr=load wait=3\nmotion=on omdbg=3 wait=3 cap\n");
            fclose(sw);
        }
        {   // the panel's mouse (Arma: Raw Input, no cursor in play): moves the panel's cursor, the game sees nothing
            int fgp_test_button(int row, int value, int *x, int *y);
            void fgp_test_cursor(float *x, float *y);
            float fgp_test_scale(void);
            RAWINPUT r;
            if (g_fr == 129) raw_mouse(&r, 0, 0, 0);   // the game's mouse is seen (Raw Input)
            if (g_fr == 130) fgp_test_open(1);
            if (g_fr == 131) {   // off the panel first (bottom right): the game must still see nothing
                raw_mouse(&r, 100000, 100000, 0);
                CHECK(!r.data.mouse.lLastX && !r.data.mouse.lLastY, "the game saw the mouse while the panel was open (%ld %ld)",
                      r.data.mouse.lLastX, r.data.mouse.lLastY);
            }
            if (g_fr == 132) {   // then to frame generation "Off"
                int bx, by;
                float cx, cy, u = fgp_test_scale();
                CHECK(fgp_test_button(1, 0, &bx, &by), "no frame generation button");
                fgp_test_cursor(&cx, &cy);
                CHECK(cx > W * 0.9f && cy > H * 0.9f, "the cursor did not leave the panel (%g %g)", cx, cy);
                raw_mouse(&r, (LONG)((bx - cx) / u), (LONG)((by - cy) / u), 0);
                CHECK(!r.data.mouse.lLastX && !r.data.mouse.lLastY, "the game saw the mouse off the panel");
            }
            if (g_fr == 133) { raw_mouse(&r, 0, 0, RI_MOUSE_LEFT_BUTTON_DOWN); CHECK(!r.data.mouse.usButtonFlags, "the game saw the click"); }
            if (g_fr == 134) raw_mouse(&r, 0, 0, RI_MOUSE_LEFT_BUTTON_UP);
            if (g_fr == 135) {
                CHECK(s_fg == 0, "the click on frame generation Off did not take (fg %u)", s_fg);
                RAWINPUT k;   // the panel's keys are blanked for the game while it is open, others not
                memset(&k, 0, sizeof k);
                k.header.dwType = RIM_TYPEKEYBOARD; k.data.keyboard.VKey = VK_LEFT; k.data.keyboard.MakeCode = 0x4B;
                fgp_raw_input(&k);
                CHECK(k.data.keyboard.VKey == 0xFF && k.data.keyboard.MakeCode == KEYBOARD_OVERRUN_MAKE_CODE, "the game saw the panel's arrow key");
                k.data.keyboard.VKey = 'W'; k.data.keyboard.MakeCode = 0x11;
                fgp_raw_input(&k);
                CHECK(k.data.keyboard.VKey == 'W' && k.data.keyboard.MakeCode == 0x11, "a game key was blanked");
                fgp_test_open(0);
            }
            if (g_fr == 137) {
                raw_mouse(&r, 5, -3, 0);
                CHECK(r.data.mouse.lLastX == 5 && r.data.mouse.lLastY == -3, "the game does not get its mouse back after the panel closed");
                printf("  F11 panel mouse (Raw Input): cursor moved and clicked frame generation Off, the game saw none of it nor the panel's keys; back to the game after closing\n");
            }
        }
#ifdef SAMPLING
        if(g_fr==1)CHECK(!g_sr_on && !g_jx && !g_jy,"unconfirmed Sampling jittered");
        if(g_fr==2)CHECK(g_sr_on && g_rw==RW && g_rh==RH && g_sr_mode==1,"Sampling not confirmed or request changed");
#endif
        if(g_fr==180 && RW<W)CHECK(g_nmip && g_nmip<=256,"sampler cache unavailable or over budget");
        if (g_fr == 140) {   // a render size asked of Arma runs on its main thread outside Present only (message pump)
            fgp_test_choose(0, 2);   // Quality
            CHECK(g_req_on && g_req_w == (UINT)(W * 2.0f / 3 + 0.5f), "Quality asked for no render size");
            g_present_depth = 1;     // a pump call inside Present (Arma froze that way)
            input_tick();
            g_present_depth = 0;
            CHECK(g_req_tries == 0, "the render size was set from inside Present (Arma froze that way)");
            HANDLE t = CreateThread(NULL, 0, other_pump, NULL, 0, NULL);   // a pump call on another thread
            WaitForSingleObject(t, INFINITE);
            CloseHandle(t);
            CHECK(g_req_tries == 0, "the render size was set from a thread that is not Arma's main thread");
            input_tick();   // Arma's main thread, outside Present
            CHECK(g_req_tries == 1, "the render size was not asked on the main thread (tries %u)", g_req_tries);   // (no engine here)
            fgp_test_choose(0, 1);   // back to DLAA
#ifdef SAMPLING   // Arma renders at 3/4: DLAA is a new request (100%), replacing Quality's
            CHECK(g_req_on && g_req_w == W && g_req_h == H, "DLAA did not replace the Quality request (%ux%u)", g_req_w, g_req_h);
            InterlockedExchange(&g_req_on, 0);
#else             // the size Arma has: the pending request goes
            CHECK(!g_req_on, "an old render-size request stayed pending");
#endif
            printf("  presets: render size asked only on Arma's main thread outside Present, dropped when no longer needed\n");
        }
        if (g_fr == 150) {   // the panel: DLAA off, frame generation 3x, frame cap 60
            fgp_test_choose(0, 0);
            fgp_test_choose(1, 2);
            fgp_test_choose(3, 2);
        }
#else
        if(idle && (g_fr==59 || g_fr==119 || g_fr==179)){
            batching=1;fgp_test_choose(0,g_fr==119?0:1);batching=0;
        }
        if(failure_case && g_fr==48){
            // Exercise the real swapchain after weapon and HUD passes. The
            // removal sentinel is injected only into the game-side reader.
            unsigned prior=fgb_frames();
            CHECK(g_live_state==1 && prior==48 && fgb_active(),"bad initial state for recovery");
            if(resize){
                ID3D11DeviceContext_ClearState(ctx);
                ID3D11RenderTargetView_Release(bbv);
                ID3D11Texture2D_Release(bb);
                HRESULT hr=IDXGISwapChain_ResizeBuffers(sc,1,W-128,H-72,DXGI_FORMAT_UNKNOWN,scd.Flags);
                CHECK(SUCCEEDED(hr),"resize held old back buffer %08lx",hr);
            }else if(recovery){
                for(unsigned attempt=1;attempt<=3;attempt++){
                    fgb_test_loss(1);
                    CHECK(fgb_fences_lost(),"sentinel missed");
                    CHECK(SUCCEEDED(IDXGISwapChain_Present(sc,0,0)),"recovery step");
                    CHECK(g_live_state==1 && fgb_active() && !fgb_fences_lost() && !g_fb_frames &&
                          fgb_frames()==prior,"retry %u submitted work on invalid fences",attempt);
                    HWND child=FindWindowExW(hwnd,NULL,L"fgb_switch",NULL);
                    CHECK(child && IsWindowVisible(child),"replacement invisible");
                    CHECK(MoveWindow(hwnd,0,0,W-16*attempt,H-8*attempt,TRUE),"test parent resize");
                    CHECK(SUCCEEDED(IDXGISwapChain_Present(sc,0,0)) && fgb_frames()==++prior,
                          "replacement did not accept new work");
                    RECT rc,cc;
                    CHECK(GetClientRect(hwnd,&rc) && GetClientRect(child,&cc) && EqualRect(&rc,&cc),
                          "replacement size mismatch after attempt %u",attempt);
                    if(attempt==2){
                        ShowWindow(hwnd,SW_MINIMIZE);
                        CHECK(IDXGISwapChain_Present(sc,0,DXGI_PRESENT_TEST)==DXGI_STATUS_OCCLUDED &&
                              fgb_frames()==prior,"minimized parent probe");
                        CHECK(SUCCEEDED(IDXGISwapChain_Present(sc,0,0)) && fgb_frames()==++prior &&
                              !IsWindowVisible(child),"minimized child remained visible");
                        ShowWindow(hwnd,SW_RESTORE);
                        CHECK(SUCCEEDED(IDXGISwapChain_Present(sc,0,0)) && fgb_frames()==++prior &&
                              IsWindowVisible(child),"restored child is hidden");
                    }
                }
                fgb_test_loss(1);
            }else fgb_test_loss(2);
            fgp_test_open(1);
            g_req_on=1;
            for(unsigned pass=0;pass<12;pass++){
                CHECK(IDXGISwapChain_Present(sc,0,0)==S_OK && !fgb_active() && g_live_state==2 &&
                      fgb_frames()==prior && g_fb_frames==pass+1 && fgb_fallback_sc() &&
                      IsWindowVisible(fgb_fallback_window()) && !FindWindowExW(hwnd,NULL,L"fgb_switch",NULL),
                      "failed to stay on visible fallback %u",pass);
                RAWINPUT r={0};r.data.mouse.lLastX=22;r.data.mouse.lLastY=-8;fgp_raw_input(&r);
                unsigned draws=g_presents;
                CHECK(IDXGISwapChain_Present(sc,0,DXGI_PRESENT_TEST)==S_OK &&
                      g_presents==draws && g_fb_frames==pass+1,"visible fallback probe advanced state");
                CHECK(!g_req_on && r.data.mouse.lLastX==22 && r.data.mouse.lLastY==-8,"mouse or request retained");
                Sleep(5);
            }
            CHECK(ID3D11Device_GetDeviceRemovedReason(dev)==S_OK,"actual device loss");
            fgb_fallback_close();
            printf("recovery %d, resizing %d, unsupported %d: 12 visible fallback frames, no further shared work\n",
                   recovery,resize,unavailable);
            puts("all bridge live tests passed");
            return 0;
        }
        if(toggle && g_fr==165)fgb_set_fg(0);
        if(toggle && g_fr==245)fgb_set_fg(1);
        // Exercise the live frame limiter below the synthetic scene's
        // normal rate, then lift it without another FG mode change.
        if(toggle && g_fr==268)fgb_set_frame_limit(20834);
        if(toggle && g_fr==396)fgb_set_frame_limit(0);
        if (world && !menu && g_fr == (covered || toggle?380:150)) history_begin();
        if (menu && g_fr==300){
            // A loading screen has a final image but no world or camera.
            // Insert it between two complete scene phases.
            const FLOAT grey[4]={.17f,.17f,.17f,1};
            for(int pause=0;pause<60;pause++){
                ID3D11DeviceContext_ClearRenderTargetView(ctx,bbv,grey);
                CHECK(SUCCEEDED(IDXGISwapChain_Present(sc,0,0)),"no-scene Present %d",pause);
                CHECK(fgb_active(),"helper gone on no-scene frame %d",pause);
                if(pause==54)history_begin();
                Sleep(10);
            }
        }
        if (sr_only && !idle && !world && g_fr == 145) panel_motion(MOTION_WORLD);
        if (sr_only && !idle && !world && g_fr == 200) panel_motion(MOTION_FULL);
        if (restart && g_fr == 510) {
            unsigned before = fgb_shown();
            if(staged){
                LARGE_INTEGER tick,prev,freq;
                QueryPerformanceFrequency(&freq);
                QueryPerformanceCounter(&tick);
                ID3D11Resource *buffer=backbuffer();
                CHECK(buffer,"fallback source");
                g_switch=1;
                switch_now(buffer);
                ID3D11Resource_Release(buffer);
                CHECK(g_live_state==3,"replacement has no fallback");
                unsigned calls=0;double worst=0;
                ULONGLONG start=GetTickCount64();
                while(g_live_state==3 && GetTickCount64()-start<55000){
                    prev=tick;
                    CHECK(SUCCEEDED(IDXGISwapChain_Present(sc,0,0)),"pending present");
                    QueryPerformanceCounter(&tick);
                    double ms=(tick.QuadPart-prev.QuadPart)*1000.0/freq.QuadPart;
                    if(ms>worst)worst=ms;
                    calls++;
                    Sleep(5);
                }
                printf("Staged replacement %u fallback frames in %llu ms, longest step %.2f ms\n",calls,(unsigned long long)(GetTickCount64()-start),worst);
                CHECK(calls>=3 && g_live_state==1 && fgb_active() && fgb_shown()>=before,"failed staged replacement");
            }else CHECK(fgb_restart(1) == 1 && fgb_active() && fgb_shown() >= before, "live helper replacement");
        }
        if (g_fr == 450) fgb_set_fg(0);   // the helper reports the 2x phase when it ends
#endif
        float proj[28] = {0}, cb[60], view[16];
        ID3D11Buffer *cbs[5] = {NULL, NULL, cb2, NULL, cb4};
        ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
        ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 5, cbs);
        // frame start: the FPS counter, 4 draws into the back buffer (red), before the scene
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &bbv, NULL);
        ID3D11DeviceContext_PSSetShader(ctx, red, NULL, 0);
        for (int i = 0; i < 4; i++) ID3D11DeviceContext_Draw(ctx, 3, 0);
        {   // the post target rendered into early (Arma's scene colour is a render-sized target of this frame: the lens reads it)
            float z[4] = {0};
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &postv, NULL);
            ID3D11DeviceContext_ClearRenderTargetView(ctx, postv, z);
        }
        // prepass: D24S8 swapchain-sized depth, main camera (a first object)
        arma_proj(proj, 1.0f, (float)RW / RH);
        main_view(g_fr, view);
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &rvp);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, prev);
        ID3D11DeviceContext_ClearDepthStencilView(ctx, prev, D3D11_CLEAR_DEPTH, 1.0f, 0);
        write_cb(ctx, cb2, proj, 112);
        object_cb4(view, 0, cb);
        write_cb(ctx, cb4, cb, 240);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        // shadow pass: its own depth, an orthographic projection, the light's view
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &svp);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, shv);
        float ortho[28] = {0.01f, 0, 0, 0, 0, 0.01f, 0, 0, 0, 0, 0.001f, 0, 0, 0, 0.5f, 1};
        write_cb(ctx, cb2, ortho, 112);
        float light[16] = {0, 1, 0, -50, 1, 0, 0, 20, 0, 0, 1, -900, 0, 0, 0, 1};
        object_cb4(light, 1, cb);
        write_cb(ctx, cb4, cb, 240);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        // the MSAA scene: main camera, two more objects
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &rvp);
#ifdef REAL_BRIDGE
        float bg[4]={.4f,.4f,.4f,1};
        ID3D11DeviceContext_ClearRenderTargetView(ctx,mscv,bg);
#endif
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &mscv, msdv);
        {   // the scene's texture sampler: below native the glue binds a copy with log2(render / output) more mip bias
            static ID3D11SamplerState *smp;
            if (!smp) {
                D3D11_SAMPLER_DESC sd = {D3D11_FILTER_ANISOTROPIC, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP,
                                         0.25f, 16, D3D11_COMPARISON_NEVER, {0, 0, 0, 0}, 0, D3D11_FLOAT32_MAX};
                ID3D11Device_CreateSamplerState(dev, &sd, &smp);
            }
            ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &smp);
            ID3D11SamplerState *got = NULL;
            ID3D11DeviceContext_PSGetSamplers(ctx, 0, 1, &got);
            D3D11_SAMPLER_DESC gd = {0};
            if (got) { ID3D11SamplerState_GetDesc(got, &gd); ID3D11SamplerState_Release(got); }
            float want = 0.25f + (g_live_state == 1 && g_sr_on && g_rw < g_live_w ? log2f((float)g_rw / g_live_w) : 0);   // frame 0: size not known yet
            if (fabsf(gd.MipLODBias - want) < 1e-5f) s_mip_ok++;
            else if (s_mip_bad++ < 3) printf("  bad mip bias at frame %d: %g, want %g\n", g_fr, gd.MipLODBias, want);
        }
        ID3D11DeviceContext_ClearDepthStencilView(ctx, msdv, D3D11_CLEAR_DEPTH, 1.0f, 0);
        ID3D11DeviceContext_PSSetShader(ctx, blue, NULL, 0);
        {   // the sky dome first: camera-locked (near 0.01) and full screen, then hidden by the world - the mask must not
            // take the world's camera motion under it (the world check: the camera's 3c003c00 at 0.8 / 0.8)
            float kproj[28] = {0};
            arma_proj(kproj, 1.0f, (float)RW / RH);
            kproj[14] = -0.02f * kproj[10];   // its own projection (near 0.02), not one more of the weapon's
            write_cb(ctx, cb2, kproj, 112);
            object_cb4(view, 13, cb);
            write_cb(ctx, cb4, cb, 240);
            ID3D11DeviceContext_VSSetShader(ctx, skvs, NULL, 0);
            // the right side only (its check reads 0.8 / 0.8): in game nothing opaque lies under RHS's eyepiece in the gun
            // layer (the probe: its alpha 0.07-0.84 inside the lens) - the eyepiece copy (left) must not get the dome under it
            D3D11_VIEWPORT kvp = {RW * 0.45f, 0, RW * 0.55f, (float)RH, 0, 1};
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &kvp);
            ID3D11DeviceContext_Draw(ctx, 3, 0);
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &rvp);
            ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
        }
        for (int k = 2; k < 4; k++) {
            write_cb(ctx, cb2, proj, 112);
            object_cb4(view, k * 37, cb);
            write_cb(ctx, cb4, cb, 240);
            ID3D11DeviceContext_Draw(ctx, 3, 0);
        }
        {   // a hidden (zero-scaled) object last: its object-to-world cannot be inverted, the camera must come from the others
            float zero[60] = {0};
            write_cb(ctx, cb2, proj, 112);
            write_cb(ctx, cb4, zero, 240);
            ID3D11DeviceContext_Draw(ctx, 3, 0);
        }
        // the first-person weapon (near 0.01, top-left triangle) and the scope optics (zoomed, near 0.1, no draw here):
        // written after the world, in the main view
        float wproj[28] = {0};
        arma_proj(wproj, 1.0f, (float)RW / RH);
        wproj[14] = -0.01f * wproj[10];
#ifdef REAL_BRIDGE
        if (world_off) {
            // Depth-only weapon draw precedes the color pass on a new binding.
            ID3D11DeviceContext_OMSetRenderTargets(ctx,0,NULL,msdv);
            write_cb(ctx,cb2,wproj,112);
            ID3D11DeviceContext_Draw(ctx,0,0);
            CHECK(g_wdp_frame==g_frame && early_frame!=g_frame,"depth-only capture");
            ID3D11DeviceContext_OMSetRenderTargets(ctx,1,&mscv,msdv);
        }
#endif
        write_cb(ctx, cb2, wproj, 112);
        object_cb4(view, 9, cb);
        write_cb(ctx, cb4, cb, 240);
        ID3D11DeviceContext_VSSetShader(ctx, wvs, NULL, 0);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        {   // the scope's lens (DLSS_LOG 49, 56): camera-locked like the weapon, its pixel shader reads the scene rendered this
            // frame (the post target); a small triangle in the top-right corner, away from the other checks' pixels
            D3D11_VIEWPORT lvp = {RW * 0.875f, RH * 0.05f, RW / 8.0f, RH / 8.0f, 0, 1};
            ID3D11ShaderResourceView *nul = NULL;
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &lvp);
            ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &postsrv);
            ID3D11PixelShader *lops = NULL;
            ID3D11DeviceContext_PSGetShader(ctx, &lops, NULL, NULL);
            ID3D11DeviceContext_PSSetShader(ctx, lensps, NULL, 0);
            ID3D11DeviceContext_Draw(ctx, 3, 0);
            {   // the reticle glass over it, blended (as RHS)
                static ID3D11BlendState *lgb;
                if (!lgb) {
                    D3D11_BLEND_DESC bd = {0};
                    bd.RenderTarget[0].BlendEnable = TRUE;
                    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
                    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
                    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
                    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD; bd.RenderTarget[0].RenderTargetWriteMask = 15;
                    ID3D11Device_CreateBlendState(dev, &bd, &lgb);
                }
                ID3D11DeviceContext_OMSetBlendState(ctx, lgb, NULL, 0xFFFFFFFF);
                ID3D11DeviceContext_PSSetShader(ctx, lglassps, NULL, 0);
                if (g_live_state==1) CHECK(ctx->lpVtbl->Draw==w_d,"lost lens draw after shader change");
                ID3D11DeviceContext_Draw(ctx, 3, 0);
                ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
            }
            ID3D11DeviceContext_PSSetShader(ctx, lops, NULL, 0);
            if (lops) ID3D11PixelShader_Release(lops);
            ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &nul);
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &rvp);
        }
        {   // a scope's glass (DLSS_LOG 63): camera-locked, blended (opaque reticle lines, a faint tint) - bottom right
            static ID3D11BlendState *glass;
            if (!glass) {
                D3D11_BLEND_DESC bd = {0};
                bd.RenderTarget[0].BlendEnable = TRUE;
                bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
                bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
                bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
                bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD; bd.RenderTarget[0].RenderTargetWriteMask = 15;
                ID3D11Device_CreateBlendState(dev, &bd, &glass);
            }
            D3D11_VIEWPORT gvp = {RW * 0.875f, RH * 0.80f, RW / 8.0f, RH / 8.0f, 0, 1};
            ID3D11PixelShader *ops = NULL;
            ID3D11DeviceContext_PSGetShader(ctx, &ops, NULL, NULL);
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &gvp);
            ID3D11DeviceContext_OMSetBlendState(ctx, glass, NULL, 0xFFFFFFFF);
            ID3D11DeviceContext_PSSetShader(ctx, retps, NULL, 0);
            ID3D11DeviceContext_Draw(ctx, 3, 0);
            {   // RHS 3D's eyepiece (the probe's draw list: camera-locked, blended, depth written) over the open world
                static ID3D11PixelShader *eyeps;
                if (!eyeps) ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(epb), ID3D10Blob_GetBufferSize(epb), NULL, &eyeps);
                D3D11_VIEWPORT evp = {EYE_X0, EYE_Y0, EYE_S, EYE_S, 0, 1};
                ID3D11VertexShader *ovs = NULL;
                ID3D11DeviceContext_VSGetShader(ctx, &ovs, NULL, NULL);
                ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);   // the viewport's whole square
                ID3D11DeviceContext_RSSetViewports(ctx, 1, &evp);
                ID3D11DeviceContext_PSSetShader(ctx, eyeps, NULL, 0);
                static ID3D11Buffer *ekb;
                if (!ekb) { D3D11_BUFFER_DESC kd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0}; ID3D11Device_CreateBuffer(dev, &kd, NULL, &ekb); }
                float ek[4] = {g_live_state == 1 ? g_jx : 0, g_live_state == 1 ? g_jy : 0, EYE_DX * g_fr, EYE_DY * g_fr};
                ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)ekb, 0, NULL, ek, 0, 0);
                ID3D11Buffer *okb = NULL;
                ID3D11DeviceContext_PSGetConstantBuffers(ctx, 5, 1, &okb);
                ID3D11DeviceContext_PSSetConstantBuffers(ctx, 5, 1, &ekb);
                ID3D11DeviceContext_Draw(ctx, 3, 0);
                ID3D11DeviceContext_PSSetConstantBuffers(ctx, 5, 1, &okb);
                if (okb) ID3D11Buffer_Release(okb);
                ID3D11DeviceContext_VSSetShader(ctx, ovs, NULL, 0);
                if (ovs) ID3D11VertexShader_Release(ovs);
            }
            ID3D11DeviceContext_PSSetShader(ctx, ops, NULL, 0);
            if (ops) ID3D11PixelShader_Release(ops);
            ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &rvp);
        }
        ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
        float oproj[28] = {0};
        arma_proj(oproj, 3.0f, 3.0f * RW / RH);
        oproj[14] = -0.1f * oproj[10];
        write_cb(ctx, cb2, oproj, 112);
        object_cb4(view, 11, cb);
        write_cb(ctx, cb4, cb, 240);
#ifndef REAL_BRIDGE
        {   // read back what the GPU got for the optics' projection (row 2 was 0, 0, 1.0002, 1 as written)
            float ex = g_live_state == 1 && s_sr_on ? 2.0f * s_jx / RW : 0, ey = g_live_state == 1 && s_sr_on ? -2.0f * s_jy / RH : 0;
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &jvp);
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &jtv, NULL);
            ID3D11DeviceContext_PSSetConstantBuffers(ctx, 2, 1, &cb2);
            ID3D11DeviceContext_PSSetShader(ctx, jps, NULL, 0);
            ID3D11DeviceContext_Draw(ctx, 3, 0);
            ID3D11DeviceContext_PSSetShader(ctx, blue, NULL, 0);
            ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)jst, (ID3D11Resource *)jt);
            D3D11_MAPPED_SUBRESOURCE jm;
            float g4[4] = {9, 9, 9, 9};
            if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)jst, 0, D3D11_MAP_READ, 0, &jm))) {
                memcpy(g4, jm.pData, 16);
                ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)jst, 0);
            }
            int ok = fabsf(g4[0] - ex) < 1e-6f && fabsf(g4[1] - ey) < 1e-6f && g4[2] == oproj[10] && g4[3] == 1;
            jit_ok += ok && (ex != 0 || ey != 0);
            if (!ok && jit_bad++ < 3) printf("  bad jitter at frame %d: GPU row 2 (%g %g %g %g), want (%g %g %g 1)\n", g_fr, g4[0], g4[1], g4[2], g4[3], ex, ey, oproj[10]);
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &rvp);
        }
#endif
        // the depth resolve: one draw into the single-sample R24G8, no colour target
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, resv);
        ID3D11DeviceContext_ClearDepthStencilView(ctx, resv, D3D11_CLEAR_DEPTH, 1.0f, 0);
#ifdef REAL_BRIDGE
        if(compressed){
            // The actual resolve can contain multiple projections. SV_Depth
            // is clamped to the active viewport, use the full range here.
            D3D11_VIEWPORT full={0,0,RW,RH,0,1};
            ID3D11DeviceContext_RSSetViewports(ctx,1,&full);
            ID3D11DeviceContext_PSSetShader(ctx,lowPS[g_fr&1],NULL,0);
        }
#endif
        ID3D11DeviceContext_Draw(ctx, 3, 0);
#ifdef REAL_BRIDGE
        if(compressed){
            ID3D11DeviceContext_PSSetShader(ctx,blue,NULL,0);
            ID3D11DeviceContext_RSSetViewports(ctx,1,&rvp);
        }
#endif
        {   // the moving object (main view, depth tested against the resolve's 0.5)
            float otv[16] = {1, 0, 0, OBJ_DX * g_fr, 0, 1, 0, 0, 0, 0, 1, OBJ_Z, 0, 0, 0, 1}, ow[16] = {0};
            for (int i = 0; i < 3; i++)   // object-to-world = inverse(view) x object-to-view (view: rotation rows, translation)
                for (int j = 0; j < 4; j++) {
                    float t = 0;
                    for (int k = 0; k < 3; k++) t += view[k * 4 + i] * (otv[k * 4 + j] - (j == 3 ? view[k * 4 + 3] : 0));
                    ow[i * 4 + j] = t;
                }
            memset(cb, 0, 240);
            memcpy(cb, ow, 48);
            memcpy(cb + 16, otv, 48);
            write_cb(ctx, cb2, proj, 112);
            write_cb(ctx, cb4, cb, 240);
            ID3D11DeviceContext_VSSetShader(ctx, ovs, NULL, 0);
            ID3D11DeviceContext_Draw(ctx, 3, 0);
            {   // its twin up right (DLSS_LOG 52): every frame 0.3 units to the other side - as a reordered instance, its "last
                // frame" place is another object's; its pixels must keep the camera's motion, not a 30 px jump
                float tx = g_fr & 1 ? 0.9f : 0.6f, tv[16] = {1, 0, 0, tx, 0, 1, 0, 0.5f, 0, 0, 1, 1.6f, 0, 0, 0, 1}, tw[16] = {0};
                for (int i = 0; i < 3; i++)
                    for (int j = 0; j < 4; j++) {
                        float t = 0;
                        for (int k = 0; k < 3; k++) t += view[k * 4 + i] * (tv[k * 4 + j] - (j == 3 ? view[k * 4 + 3] : 0));
                        tw[i * 4 + j] = t;
                    }
                memset(cb, 0, 240);
                memcpy(cb, tw, 48);
                memcpy(cb + 16, tv, 48);
                write_cb(ctx, cb4, cb, 240);
                ID3D11DeviceContext_Draw(ctx, 3, 0);
                // the pixel both places cover (view 0.75, 0.5, 1.6), through the projection (row vectors, as the shader)
                float vx = 0.75f, vy = 0.5f, vz = 1.6f, cx = vx * proj[0] + vy * proj[4] + vz * proj[8] + proj[12], cy = vx * proj[1] + vy * proj[5] + vz * proj[9] + proj[13],
                      cw = vx * proj[3] + vy * proj[7] + vz * proj[11] + proj[15];
                s_twin_x = (int)((cx / cw * 0.5f + 0.5f) * RW); s_twin_y = (int)((0.5f - cy / cw * 0.5f) * RH);
            }
            {   // the still bush: placed in the world in front of frame 2's camera; the camera then moves and turns, the bush
                // does not - its own motion is 0, so after its first measure it keeps the camera's motion (skipped)
                static float bow[16];
                if (g_fr == 2) {
                    float otv0[16] = {1, 0, 0, 0.6f, 0, 1, 0, -0.45f, 0, 0, 1, 3, 0, 0, 0, 1};
                    for (int i = 0; i < 3; i++)
                        for (int j = 0; j < 4; j++) {
                            float t = 0;
                            for (int k = 0; k < 3; k++) t += view[k * 4 + i] * (otv0[k * 4 + j] - (j == 3 ? view[k * 4 + 3] : 0));
                            bow[i * 4 + j] = t;
                        }
                    bow[15] = 1;
                }
                if (g_fr >= 2) {
                    float otv[12];
                    for (int i = 0; i < 3; i++)
                        for (int j = 0; j < 4; j++) otv[i * 4 + j] = view[i * 4] * bow[j] + view[i * 4 + 1] * bow[4 + j] + view[i * 4 + 2] * bow[8 + j] + (j == 3 ? view[i * 4 + 3] : 0);
                    memset(cb, 0, 240);
                    memcpy(cb, bow, 48);
                    memcpy(cb + 16, otv, 48);
                    write_cb(ctx, cb2, proj, 112);
                    write_cb(ctx, cb4, cb, 240);
                    UINT bs1 = 24, bo1 = 0;
                    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &gvb, &bs1, &bo1);
                    ID3D11DeviceContext_IASetInputLayout(ctx, bil);
                    ID3D11DeviceContext_VSSetShaderResources(ctx, 15, 1, (g_fr & 1) ? &alternate_bones : &gbones);
                    ID3D11DeviceContext_VSSetShader(ctx, bvs, NULL, 0);
                    ID3D11DeviceContext_Draw(ctx, 3, 0);
                    // BL_STRESS=N (a CPU measure, not a check): N more skinned objects moving a little in the world each
                    // frame, as Arma's soldiers - the per-object pass's cost on the game's thread per frame
                    static int stress = -1;
                    if (stress < 0) { const char *e = getenv("BL_STRESS"); stress = e ? atoi(e) : 0; if (stress) g_om_timing = 1; }
                    for (int k = 0; k < stress; k++) {
                        float ow[12], otv[12];
                        memcpy(ow, bow, 48);
                        ow[3] += (k % 25) * 0.25f + 0.002f * g_fr; ow[7] += (k / 25) * 0.15f; ow[11] += (k % 7) * 0.3f;
                        for (int i = 0; i < 3; i++)
                            for (int j = 0; j < 4; j++) otv[i * 4 + j] = view[i * 4] * ow[j] + view[i * 4 + 1] * ow[4 + j] + view[i * 4 + 2] * ow[8 + j] + (j == 3 ? view[i * 4 + 3] : 0);
                        memset(cb, 0, 240);
                        memcpy(cb, ow, 48);
                        memcpy(cb + 16, otv, 48);
                        write_cb(ctx, cb2, proj, 112);
                        write_cb(ctx, cb4, cb, 240);
                        ID3D11DeviceContext_Draw(ctx, 3, 0);
                    }
                    // the crates (DLSS_LOG 54): two of the bush's kind, B 0.2 above A, still in view; A is left out every
                    // 8th frame (Arma: a frame without it), so the next frame A's last place is missing and the nearest of
                    // its kind is B's (0.206 away with the camera's move: past the 20 cm fast path; 18.3 px up, with the
                    // camera's ~5 px sideways under the 6 % clamp's 19.2) - frame generation drew a second crate there
                    for (int ci = 0; ci < 2; ci++) {
                        if (ci == 0 && g_fr % 8 == 5) continue;
                        // B above A (the camera's sideways move keeps them over 20 cm apart frame to frame)
                        float tv[16] = {1, 0, 0, -0.45f, 0, 1, 0, 0.35f + 0.2f * ci, 0, 0, 1, 1.75f, 0, 0, 0, 1}, tw[16] = {0};
                        for (int i = 0; i < 3; i++)
                            for (int j = 0; j < 4; j++) {
                                float t = 0;
                                for (int k = 0; k < 3; k++) t += view[k * 4 + i] * (tv[k * 4 + j] - (j == 3 ? view[k * 4 + 3] : 0));
                                tw[i * 4 + j] = t;
                            }
                        memset(cb, 0, 240);
                        memcpy(cb, tw, 48);
                        memcpy(cb + 16, tv, 48);
                        write_cb(ctx, cb2, proj, 112);
                        write_cb(ctx, cb4, cb, 240);
                        ID3D11DeviceContext_Draw(ctx, 3, 0);
                    }
                    {   // A's pixel that B does not cover: view (-0.45, 0.10, 1.75)
                        float vx = -0.45f, vy = 0.10f, vz = 1.75f, cx = vx * proj[0] + vy * proj[4] + vz * proj[8] + proj[12],
                              cy = vx * proj[1] + vy * proj[5] + vz * proj[9] + proj[13], cw = vx * proj[3] + vy * proj[7] + vz * proj[11] + proj[15];
                        s_crate_x = (int)((cx / cw * 0.5f + 0.5f) * RW); s_crate_y = (int)((0.5f - cy / cw * 0.5f) * RH);
                    }
                    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
                    {   // a shadow volume (DLSS_LOG 55): no colour, no depth written, lying on A and swinging 0.12 a frame (Arma's
                        // weapon volume swung with the light: 100-530 px on the suppressor) - it is never what is seen
                        static ID3D11DepthStencilState *nodw;
                        if (!nodw) {
                            D3D11_DEPTH_STENCIL_DESC dd = {TRUE, D3D11_DEPTH_WRITE_MASK_ZERO, D3D11_COMPARISON_LESS_EQUAL, FALSE, 0, 0,
                                                           {0}, {0}};
                            ID3D11Device_CreateDepthStencilState(dev, &dd, &nodw);
                        }
                        float tv[16] = {1, 0, 0, -0.45f + (g_fr & 1 ? 0.06f : -0.06f), 0, 1, 0, 0.10f, 0, 0, 1, 1.75f, 0, 0, 0, 1}, tw[16] = {0};
                        for (int i = 0; i < 3; i++)
                            for (int j = 0; j < 4; j++) {
                                float t = 0;
                                for (int k = 0; k < 3; k++) t += view[k * 4 + i] * (tv[k * 4 + j] - (j == 3 ? view[k * 4 + 3] : 0));
                                tw[i * 4 + j] = t;
                            }
                        memset(cb, 0, 240);
                        memcpy(cb, tw, 48);
                        memcpy(cb + 16, tv, 48);
                        write_cb(ctx, cb2, proj, 112);
                        write_cb(ctx, cb4, cb, 240);
                        ID3D11DeviceContext_OMSetDepthStencilState(ctx, nodw, 0);
                        ID3D11DeviceContext_VSSetShader(ctx, ovs, NULL, 0);
                        ID3D11DeviceContext_Draw(ctx, 3, 0);
                        ID3D11DeviceContext_OMSetDepthStencilState(ctx, NULL, 0);
                    }
                }
            }
            {   // the grass: one instance at view (-0.75 + OBJ_DX * frame, 0, OBJ_Z), its record rewritten each frame into the
                // next slot of a 4-record ring, the draw's start instance following it (Arma's: it moves every frame)
                D3D11_MAPPED_SUBRESOURCE im;
                UINT ring = (UINT)g_fr % 4;
                if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)gib, 0, D3D11_MAP_WRITE_DISCARD, 0, &im))) {
                    float at[16] = {0};
                    at[ring * 4] = -0.75f + OBJ_DX * g_fr; at[ring * 4 + 2] = OBJ_Z; at[ring * 4 + 3] = 1;
                    memcpy(im.pData, at, 64);
                    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)gib, 0);
                }
                ID3D11Buffer *gb[2] = {gvb, gib};
                UINT gs[2] = {24, 16}, go[2] = {0, 0};
                ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 2, gb, gs, go);
                ID3D11DeviceContext_IASetInputLayout(ctx, gil);
                ID3D11DeviceContext_VSSetShaderResources(ctx, 15, 1, (g_fr & 1) ? &alternate_bones : &gbones);
                ID3D11DeviceContext_VSSetShader(ctx, gvs, NULL, 0);
                D3D11_VIEWPORT gvp = rvp;   // a narrow depth range (as a weapon kept in front might use): the pass must use it
                gvp.MaxDepth = 0.6f;
                ID3D11DeviceContext_RSSetViewports(ctx, 1, &gvp);
                ID3D11DeviceContext_DrawInstanced(ctx, 3, 1, 0, ring);
                ID3D11DeviceContext_RSSetViewports(ctx, 1, &rvp);
                // the clump: the same ring, a 48-byte record at view (0.75 + OBJ_DX * frame, 0, OBJ_Z), tilted a little more
                // each frame about its place (the wind: what tells the glue it sways); the rock: a record that never changes
                if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)cib, 0, D3D11_MAP_WRITE_DISCARD, 0, &im))) {
                    float at[48] = {0}, an = 0.00015f * g_fr, *q = at + ring * 12;   // 1.5e-4 a frame: over the sway threshold (1e-4), under the check's 2e-3 px at the checked pixel
                    q[0] = cosf(an); q[1] = -sinf(an); q[3] = 0.75f + OBJ_DX * g_fr;
                    q[4] = sinf(an); q[5] = cosf(an);
                    q[10] = 1; q[11] = OBJ_Z;
                    memcpy(im.pData, at, sizeof at);
                    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)cib, 0);
                }
                if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)rib, 0, D3D11_MAP_WRITE_DISCARD, 0, &im))) {
                    float at[48] = {0}, *q = at + ring * 12;
                    q[0] = 1; q[3] = 0.75f; q[5] = 1; q[7] = 0.55f; q[10] = 1; q[11] = OBJ_Z;
                    memcpy(im.pData, at, sizeof at);
                    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)rib, 0);
                }
                UINT cs2[2] = {24, 48};
                ID3D11Buffer *cb2v[2] = {gvb, cib};
                ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 2, cb2v, cs2, go);
                ID3D11DeviceContext_IASetInputLayout(ctx, cil);
                ID3D11DeviceContext_VSSetShader(ctx, cvs, NULL, 0);
                ID3D11DeviceContext_DrawInstanced(ctx, 3, 1, 0, ring);
                // its twin: another chunk of the same shader, mesh and counts (records still, above the clump), drawn after
                // it - the pass must pair each with its own last-frame draw (the n-th with the n-th), not crosswise
                // in the clump's own buffer, DISCARD-mapped again (Arma's ring wrapping within a frame): the clump's records
                // must be kept from before this DISCARD
                if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)cib, 0, D3D11_MAP_WRITE_DISCARD, 0, &im))) {
                    float at[48] = {0}, *q = at + ring * 12;
                    q[0] = 1; q[3] = 0.75f; q[5] = 1; q[7] = 0.6f; q[10] = 1; q[11] = OBJ_Z;
                    memcpy(im.pData, at, sizeof at);
                    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)cib, 0);
                }
                ID3D11Buffer *tb2v[2] = {gvb, cib};
                ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 2, tb2v, cs2, go);
                ID3D11DeviceContext_VSSetShader(ctx, cvs2, NULL, 0);   // the twin through the copy: it must share the clump's sway flag
                ID3D11DeviceContext_DrawInstanced(ctx, 3, 1, 0, ring);
                ID3D11DeviceContext_VSSetShader(ctx, cvs, NULL, 0);
                // a chunk of two instances at view (-0.9, -0.55) and (-0.3, -0.55) that swap places in the records each frame
                // (Arma's chunks that come in another order): same shader, so it sways - but this draw must be left out
                if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)sib, 0, D3D11_MAP_WRITE_DISCARD, 0, &im))) {
                    float at[96] = {0};
                    for (int k = 0; k < 2; k++) {
                        float *q = at + (ring * 2 + k) * 12;
                        q[0] = 1; q[3] = ((k + g_fr) & 1) ? -0.3f : -0.9f; q[3]+=(g_fr&1)?HEAD_STEP:0; q[5] = 1; q[7] = -0.55f; q[10] = 1; q[11] = OBJ_Z;
                    }
                    memcpy(im.pData, at, sizeof at);
                    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)sib, 0);
                }
                ID3D11Buffer *sb2v[2] = {gvb, sib};
                ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 2, sb2v, cs2, go);
                ID3D11DeviceContext_DrawInstanced(ctx, 3, 2, 0, ring * 2);
                // Alternate the slots at x=.3 and x=.9. A small known
                // displacement verifies both identity and motion direction.
                if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)hib, 0, D3D11_MAP_WRITE_DISCARD, 0, &im))) {
                    float at[144] = {0};
                    for (int k = 0; k < 3; k++) {
                        float *q = at + (ring * 3 + k) * 12;
                        q[0] = 1; q[3] = k==2 ? 0.6f : ((k + g_fr) & 1) ? 0.3f : 0.9f; q[5] = 1; q[7] = escort?-.36f:-.63f; q[10] = 1; q[11] = OBJ_Z;
                        // Keep the original sky-dome test point (80%,80%) clear.
                        q[0]=q[5]=.25f;
                        if(k<2 && (g_fr&1))q[3]+=HEAD_STEP;
                    }
                    memcpy(im.pData, at, sizeof at);
                    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)hib, 0);
                }
                // The extra pose input isn't one of the constants replayed
                // by the bridge. Only actual prior-frame clip positions can
                // recover Y as well as the reordered instance's X.
                float morph[4]={(escort || (g_fr>=71 && g_fr<90)) && (g_fr&1)?MORPH_STEP:0};
                write_cb(ctx,morphCB,morph,sizeof morph);
                ID3D11DeviceContext_VSSetConstantBuffers(ctx,8,1,&morphCB);
                ID3D11Buffer *hb2v[2] = {gvb, hib};
                ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 2, hb2v, cs2, go);
                ID3D11DeviceContext_IASetInputLayout(ctx, hil);
                ID3D11DeviceContext_VSSetShader(ctx, hvs, NULL, 0);
                ID3D11DeviceContext_DrawInstanced(ctx, 3, 3, 0, ring * 3);
                ID3D11DeviceContext_IASetInputLayout(ctx, cil);
                ID3D11DeviceContext_VSSetShader(ctx, cvs, NULL, 0);
                // a far chunk of the clump's shader, 60 units away, swaying as the clump: a few thousandths of a pixel on
                // screen - left out (the camera's motion), while the near clump keeps its own
                if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)fib, 0, D3D11_MAP_WRITE_DISCARD, 0, &im))) {
                    float at[48] = {0}, an = 0.00015f * g_fr, *q = at + ring * 12;
                    q[0] = cosf(an); q[1] = -sinf(an); q[3] = 0.2f + OBJ_DX * g_fr;
                    q[4] = sinf(an); q[5] = cosf(an); q[7] = 0.3f;
                    q[10] = 1; q[11] = 60;
                    memcpy(im.pData, at, sizeof at);
                    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)fib, 0);
                }
                ID3D11Buffer *fb2v[2] = {gvb, fib};
                ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 2, fb2v, cs2, go);
                ID3D11DeviceContext_DrawInstanced(ctx, 3, 1, 0, ring);
                ID3D11Buffer *rb2v[2] = {gvb, rib};
                ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 2, rb2v, cs2, go);
                ID3D11DeviceContext_VSSetShader(ctx, rvs, NULL, 0);
                ID3D11DeviceContext_DrawInstanced(ctx, 3, 1, 0, ring);
                ID3D11Buffer *nb[2] = {0};
                ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 2, nb, gs, go);
                ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
            }
            ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
        }
        // a scope picture-in-picture: its own target size, a narrower perspective and another view
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &pvp);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &scopev, scopedv);
        float sproj[28] = {0};
        arma_proj(sproj, 8.0f, 8.0f);
        write_cb(ctx, cb2, sproj, 112);
        float sview[16] = {1, 0, 0, -6000, 0, 1, 0, -90, 0, 0, 1, -3000, 0, 0, 0, 1};
        object_cb4(sview, 5, cb);
        write_cb(ctx, cb4, cb, 240);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        // post (no depth), at render size
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &rvp);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &postv, NULL);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
#ifdef REAL_BRIDGE
        eye_picture(ctx, dev, upb);   // the eyepiece's sliding picture in Arma's finished picture (below native the bridge copies it)
#endif
        // one back-buffer target set: the scene copy / upscale (blue, full-screen), then the UI (red, 3 draws)
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &bbv, NULL);
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &postsrv);
#ifdef REAL_BRIDGE
        eye_picture(ctx, dev, upb);   // (at native the bridge copies the back buffer: the upscale draw with it)
        if(g_fr>1){
            CHECK((g_hud_frame==g_frame)==reconstruct,"scene handoff mismatch frame %d, need %d",g_fr,reconstruct);
            if(!reconstruct)CHECK(!g_om_nseg && !g_wm_draws,"passthrough replay %d",g_fr);
        }
#else
        ID3D11DeviceContext_Draw(ctx, 3, 0);
#endif
        {
            ID3D11ShaderResourceView *nsv = NULL;
            ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &nsv);
        }
        ID3D11DeviceContext_PSSetShader(ctx, red, NULL, 0);
        {   // the UI: a strip along the top (a full-screen opaque UI is a menu: DLSS-G recomposing the UI generates nothing)
            D3D11_VIEWPORT uvp = {0, 0, W, H / 32.0f, 0, 1};   // above the lens's reticle rows (DLSS_LOG 64)
#ifdef REAL_BRIDGE
            if(covered && g_fr>=300 && g_fr<360)uvp.Height=H;
#endif
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &uvp);
            for (int i = 0; i < 3; i++) ID3D11DeviceContext_Draw(ctx, 3, 0);
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
        }
#ifndef REAL_BRIDGE
        if (g_live_state == 1 && g_fr >= 3 && s_ui && s_ui_fr == g_fr) {   // the UI layer: the 3 red draws (opaque), not the scene copy
            D3D11_MAPPED_SUBRESOURCE um;
            ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)s_ui_st, (ID3D11Resource *)s_ui);
            if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)s_ui_st, 0, D3D11_MAP_READ, 0, &um))) {
                const unsigned char *u = (const unsigned char *)um.pData + (size_t)(H / 64) * um.RowPitch + (W / 2) * 4,
                                    *e = (const unsigned char *)um.pData + (size_t)(H / 2) * um.RowPitch + (W / 2) * 4;
                if (u[0] == 255 && u[1] == 0 && u[2] == 0 && u[3] == 255 && !e[0] && !e[1] && !e[2] && !e[3]) s_ui_ok++;
                else if (s_ui_bad++ < 3) printf("  UI layer at frame %d: strip (%d %d %d %d), centre (%d %d %d %d), want red / empty\n", g_fr, u[0], u[1], u[2], u[3], e[0], e[1], e[2], e[3]);
                ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)s_ui_st, 0);
            }
        }
#endif
#ifdef REAL_BRIDGE
        if (expect_ui && g_live_state == 1 && g_fr >= 60 && g_fr < 140 && fgb_ui_tex()) {   // the lens's reticle laid over DLSS's output (DLSS_LOG 64):
            // in the UI layer black with coverage on the reticle row, nothing on the clear lens - below the UI strip
            static ID3D11Texture2D *ust;
            ID3D11Texture2D *ut = fgb_ui_tex();
            if (!ust) {
                D3D11_TEXTURE2D_DESC kd;
                ID3D11Texture2D_GetDesc(ut, &kd);
                kd.Usage = D3D11_USAGE_STAGING; kd.BindFlags = 0; kd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; kd.MiscFlags = 0;
                ID3D11Device_CreateTexture2D(dev, &kd, NULL, &ust);
            }
            ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)ust, (ID3D11Resource *)ut);
            D3D11_MAPPED_SUBRESOURCE um;
            if (ust && SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)ust, 0, D3D11_MAP_READ, 0, &um))) {
                int x = W * 7 / 8 + W / 64 + 1, yr = H / 20 + H / 64 + 1, yc;   // inside the lens triangle (as the stub check), below the strip - the UI layer is output size
                while (yr % 16 != 8) yr++;
                yc = yr + 8;
                const unsigned char *ur = (const unsigned char *)um.pData + (size_t)yr * um.RowPitch + x * 4, *uc = (const unsigned char *)um.pData + (size_t)yc * um.RowPitch + x * 4;
                {   // the glass (bottom right) at the output size: a reticle line (x % 8 < 2) dark, covered
                    int gx = (W * 7 / 8 + W / 64 + 1 + 7) & ~7, gy = H * 8 / 10 + H / 64 + 1;   // inside its triangle (as the stub check)
                    const unsigned char *g = (const unsigned char *)um.pData + (size_t)gy * um.RowPitch + gx * 4;
                    if (g[3] >= 200 && g[0] <= 24 && g[1] <= 24 && g[2] <= 24) s_rgl_ok++;
                    else if (s_rgl_bad++ < 3) printf("  scope glass's reticle line in the UI layer at frame %d (%d, %d): %d %d %d %d - want dark, covered\n", g_fr, gx, gy, g[0], g[1], g[2], g[3]);
                }
                {   // scoped: RHS 3D's eyepiece (see-through glass) in the UI layer, covered - with its ring and reticle, frame
                    // generation pastes the lens from the same frame (interpolated under a pasted reticle, it shook); the open
                    // world left of it (no gun) stays out
                    int ex = (int)((EYE_X0 + EYE_S / 2) * W / RW), ey = (int)((EYE_Y0 + EYE_S / 2) * H / RH), wx = (int)(EYE_X0 * W / RW) - W / 20;
                    const unsigned char *e = (const unsigned char *)um.pData + (size_t)ey * um.RowPitch + ex * 4, *w = (const unsigned char *)um.pData + (size_t)ey * um.RowPitch + wx * 4;
                    if (e[3] >= 250 && w[3] <= 8) s_lp_ok++;
                    else if (s_lp_bad++ < 3) printf("  scoped eyepiece in the UI layer at frame %d: alpha %d (want 255), the world beside it %d (want 0)\n", g_fr, e[3], w[3]);
                }
                if (ur[3] >= 240 && ur[0] <= 8 && uc[3] <= 8) s_rlr_ok++;
                else if (s_rlr_bad++ < 3) printf("  lens reticle in the UI layer at frame %d: row %d (%d %d %d %d), clear row %d alpha %d - want black opaque, empty\n", g_fr, yr, ur[0], ur[1], ur[2], ur[3], yc, uc[3]);
                ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)ust, 0);
            }
        }
#endif
#ifdef TEST_LATE_NATIVE
        if(fgb_frames()==200 && !fgb_active())Sleep(750);
#endif
        HRESULT pr = IDXGISwapChain_Present(sc, 0, 0);
        CHECK(SUCCEEDED(pr), "Present 0x%08lx at frame %d", pr, g_fr);
        HRESULT rr = ID3D11Device_GetDeviceRemovedReason(dev);
        CHECK(rr == S_OK, "device removed after frame %d: 0x%08lx", g_fr, rr);
#ifdef REAL_BRIDGE
        Sleep(10);
#endif
    }
    bp_report();
#ifndef REAL_BRIDGE
    // HUD-less copies: frames 0..dead_at-1 (the helper is found gone at its Present), each right
    printf("  HUD-less copies %u, largest vp error %g\n", s_hud_n, s_max_err);
    CHECK(!s_hud_bad, "%d bad HUD-less copies", s_hud_bad);
#ifdef SAMPLING
    printf("  DLSS at %dx%d: jittered projection on the GPU in %d frames (stays on: the panel's Off at frame 150 below native)\n", s_sr_w, s_sr_h, jit_ok);
    CHECK(s_sr_w == RW && s_sr_h == RH, "DLSS not at the render size (%dx%d)", s_sr_w, s_sr_h);
    CHECK(!jit_bad && jit_ok == dead_at-1, "jitter: %d frames right (want %d: confirmed frames 2..%d), %d wrong", jit_ok, dead_at-1, dead_at, jit_bad);
#else
    printf("  DLAA: jittered projection on the GPU in %d frames, then switched off by the panel at frame 150\n", jit_ok);
    CHECK(s_sr_w == W && s_sr_h == H, "DLAA not at native size");
    CHECK(!jit_bad && jit_ok == 149, "jitter: %d frames right (want 149: frames 1..149), %d wrong", jit_ok, jit_bad);
#endif
    // the panel
    unsigned pr = s_panel_px & 0xFF, pg = s_panel_px >> 8 & 0xFF, pb = s_panel_px >> 16 & 0xFF;
    printf("  F11 panel: pixel inside it at frame 120 rgb(%u, %u, %u); SR %d, frame generation %u, Reflex limit %u us\n", pr, pg, pb,
           s_sr_on, s_fg, s_limit_us);
    CHECK(pr < 80 && pg < 80 && pb < 80, "the panel was not drawn over the back buffer (rgb %u %u %u)", pr, pg, pb);
#ifdef SAMPLING
    CHECK(s_sr_on == 1 && s_fg == fgb_fg_max() && desired_fg == 2 && s_limit_us == (unsigned)ceil(1e6 / (60.0 * (1+fgb_fg_max()))), "panel choices not applied (DLSS must stay on)");
#else
    CHECK(s_sr_on == 0 && s_fg == fgb_fg_max() && desired_fg == 2 && s_limit_us == (unsigned)ceil(1e6 / (60.0 * (1+fgb_fg_max()))), "panel choices not applied");
#endif
    // The helper disappeared while panel control was available. Terminal
    // fallback must immediately pass raw input through and void any request.
    {RAWINPUT r={0};raw_mouse(&r,11,-4,0);
     CHECK(!g_req_on && r.data.mouse.lLastX==11 && r.data.mouse.lLastY==-4,"fallback kept input");}
    swprintf(p, MAX_PATH, L"%ls\\fgbridge_on.txt", dir);
    FILE *sf = _wfopen(p, L"r");
    char saved[512] = {0};
    if (sf) { saved[fread(saved, 1, sizeof saved - 1, sf)] = 0; fclose(sf); }
    printf("  saved fgbridge_on.txt: %s", saved);
    CHECK(!strcmp(saved, "helper64.exe\nstreamline\n2\ncap60 fakeamd motioncap\n"), "choices not saved as expected");
    {   // the motion capture: capture 1's three frames with draws, constant-buffer writes and the camera; the pictures; shaders
        unsigned n[5] = {0};   // DRAW (main view), CBUF, CAMB, FRAM, DRAW (all)
        for (int fi = 0; fi < 3; fi++) {
            swprintf(p, MAX_PATH, L"%ls\\mvcap\\cap_1_f%d.bin", dir, fi);
            FILE *mf = _wfopen(p, L"rb");
            CHECK(mf, "motion capture frame %d missing", fi);
            unsigned h[2];
            static unsigned char pay[1 << 20];
            while (fread(h, 4, 2, mf) == 2 && h[1] <= sizeof pay && fread(pay, 1, h[1], mf) == h[1]) {
                if (!memcmp(h, "DRAW", 4)) { n[4]++; n[0] += ((unsigned *)pay)[6]; }
                n[1] += !memcmp(h, "CBUF", 4); n[2] += !memcmp(h, "CAMB", 4); n[3] += !memcmp(h, "FRAM", 4);
            }
            fclose(mf);
        }
        int pics = 1;
        static const wchar_t *const pn[3] = {L"depth", L"mv", L"colour_f1"};
        for (int i = 0; i < 3; i++) { swprintf(p, MAX_PATH, L"%ls\\mvcap\\cap_1_%ls.raw", dir, pn[i]); pics &= GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }
        {   // the scope probe: the gun layer (render / output size: 8 bytes a pixel), its depths, the camera-locked mask, every
            // frame's depth and vectors - whole files - and the draw list with the camera-locked draws in the gun layer
            static const wchar_t *const gp[8] = {L"glr_f1", L"glo_f1", L"gldr_f1", L"gldo_f1", L"wm_f1", L"mv_f0", L"depth_f2", L"colour_f2"};
            static const int gb[8] = {8, 8, 4, 4, 4, 4, 4, 4};
            int ok = 0;
            for (int i = 0; i < 8; i++) {
                swprintf(p, MAX_PATH, L"%ls\\mvcap\\cap_1_%ls.raw", dir, gp[i]);
                FILE *gf = _wfopen(p, L"rb"); unsigned hd[3] = {0}; long sz = -1;
                if (gf) { if (fread(hd, 4, 3, gf) == 3) { fseek(gf, 0, SEEK_END); sz = ftell(gf); } fclose(gf); }
                if (hd[0] && sz == 12 + (long)hd[0] * hd[1] * gb[i]) ok++;
                else printf("  scope probe: cap_1_%ls.raw %ux%u fmt %u, %ld bytes (want %d a pixel)\n", gp[i], hd[0], hd[1], hd[2], sz, gb[i]);
            }
            swprintf(p, MAX_PATH, L"%ls\\mvcap\\cap_1_draws_f1.txt", dir);
            FILE *dl = _wfopen(p, L"r"); char ln[1024]; int lines = 0, gun = 0;
            if (dl) { while (fgets(ln, sizeof ln, dl)) { lines++; gun += strstr(ln, "camlocked+gunlayer") != NULL; } fclose(dl); }
            printf("  scope probe: %d of 8 pictures whole, draw list %d lines (%d camera-locked in the gun layer)\n", ok, lines, gun);
            CHECK(ok == 8 && lines > 3 && gun > 0, "scope probe: %d of 8 pictures, %d draw lines, %d gun-layer draws", ok, lines, gun);
            // probe mode: capture s_pk's 4 frames, cropped to the middle (a square of the screen's height here), whole
            int pok = 0, pn = 0;
            // (and the motion vectors after each stage: the camera's, the camera-locked mask's, the objects')
            static const wchar_t *const pp[8] = {L"glo_f3", L"glr_f3", L"final_f3", L"colour_f0", L"mvcam_f2", L"mvwm_f2", L"mvom_f2", L"wdp_f2"};
            for (int i = 0; i < 8; i++) {
                swprintf(p, MAX_PATH, L"%ls\\mvcap\\cap_%d_%ls.raw", dir, s_pk, pp[i]);
                FILE *gf = _wfopen(p, L"rb"); unsigned hd[3] = {0}; long sz = -1;
                if (gf) { if (fread(hd, 4, 3, gf) == 3) { fseek(gf, 0, SEEK_END); sz = ftell(gf); } fclose(gf); }
                unsigned want = i == 1 || i >= 3 ? RH : H;
                pn++;
                if (hd[0] == want && hd[1] == want && sz == 12 + (long)hd[0] * hd[1] * (i < 2 ? 8 : 4)) pok++;
                else printf("  probe mode: cap_%d_%ls.raw %ux%u, %ld bytes (want %ux%u)\n", s_pk, pp[i], hd[0], hd[1], sz, want, want);
            }
            swprintf(p, MAX_PATH, L"%ls\\mvcap\\cap_%d_draws_f3.txt", dir, s_pk);
            int pdl = GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
            swprintf(p, MAX_PATH, L"%ls\\mvcap\\cap_%d_f0.bin", dir, s_pk);
            FILE *pb = _wfopen(p, L"rb"); unsigned ph[2]; int pdraw = 0;
            static unsigned char ppay[1 << 20];
            if (pb) { while (fread(ph, 4, 2, pb) == 2 && ph[1] <= sizeof ppay && fread(ppay, 1, ph[1], pb) == ph[1]) pdraw += !memcmp(ph, "DRAW", 4); fclose(pb); }
            if (pok != pn || !pdl) {   // what the probe's capture wrote
                WIN32_FIND_DATAW pf; swprintf(p, MAX_PATH, L"%ls\\mvcap\\cap_%d_*", dir, s_pk);
                HANDLE ph2 = FindFirstFileW(p, &pf);
                printf("  probe mode files:");
                if (ph2 != INVALID_HANDLE_VALUE) { do printf(" %ls", pf.cFileName); while (FindNextFileW(ph2, &pf)); FindClose(ph2); }
                printf("\n");
            }
            printf("  probe mode: capture %d done at frame %d, %d of %d cropped pictures whole, draw list %d, per-draw records %d, slowest frame %lu ms\n",
                   s_pk, s_pk_done, pok, pn, pdl, pdraw, s_pk_ms);
            CHECK(s_pk_done && pok == pn && pdl && !pdraw && s_pk_ms < 100, "probe mode: done %d, %d of %d pictures, draw list %d, %d draw records, %lu ms",
                  s_pk_done, pok, pn, pdl, pdraw, s_pk_ms);
        }
        WIN32_FIND_DATAW fd;
        swprintf(p, MAX_PATH, L"%ls\\mvcap\\vs_*.bin", dir);
        HANDLE fh = FindFirstFileW(p, &fd);
        int nvs = 0;
        if (fh != INVALID_HANDLE_VALUE) { do nvs++; while (FindNextFileW(fh, &fd)); FindClose(fh); }
        printf("  motion capture 1: %u draws (%u main view), %u constant-buffer writes, %u cameras, %u frames; pictures %s; %d vertex shaders\n",
               n[4], n[0], n[1], n[2], n[3], pics ? "yes" : "NO", nvs);
        CHECK(n[3] == 3 && n[0] > 0 && n[1] > 0 && n[2] == 3 && pics && nvs > 0, "motion capture incomplete");
    }
    {   // the benchmark log: one file, a header and a row a frame while bench_go.txt was there (~60 frames)
        int rows = 0, files = 0, head = 0;
        WIN32_FIND_DATAW fd;
        swprintf(p, MAX_PATH, L"%ls\\bench\\bench_*.csv", dir);
        HANDLE fh = FindFirstFileW(p, &fd);
        if (fh != INVALID_HANDLE_VALUE) {
            do {
                files++;
                swprintf(p, MAX_PATH, L"%ls\\bench\\%ls", dir, fd.cFileName);
                FILE *bf = _wfopen(p, L"r");
                char line[1024];
                while (bf && fgets(line, sizeof line, bf)) { if (!strncmp(line, "schema,frame,producer,", 22)) head++; else rows++; }
                if (bf) fclose(bf);
            } while (FindNextFileW(fh, &fd));
            FindClose(fh);
        }
        printf("  benchmark log: %d file, header %d, %d frame rows\n", files, head, rows);
        CHECK(files == 1 && head == 1 && rows >= 40 && rows <= 80, "benchmark log: %d files, %d headers, %d rows", files, head, rows);
    }
    {   // the sweep: both shots written (full size), sharpness and the per-object motion back as before
        int shots = 0;
        for (int i = 1; i <= 3; i++) {
            swprintf(p, MAX_PATH, L"%ls\\shot_%d.raw", dir, i);
            FILE *sh = _wfopen(p, L"rb");
            unsigned hd[3] = {0};
            if (sh) { shots += fread(hd, 4, 3, sh) == 3 && hd[0] == W && hd[1] == H; fclose(sh); }
        }
        printf("  sweep: %d of 3 shots, sharpness %s, per-object motion %s afterwards\n", shots, SHARP_KEYS[g_sharp], motion_names[g_motion_mode]);
        // the probe line (omdbg=3 cap): every main-view draw's clip positions for each capture frame; the moving object's
        // draw found in two frames with its x changed, a still one unchanged, the debug mode off after the sweep
        int pr_frames = 0, pr_moved = 0, pr_still = 0;
        static PrSeg ps[2][OM_MAX];
        static float pv[2][4096 * 4];
        unsigned pn[2] = {0};
        for (int fi = 0; fi < 3; fi++) {
            // (the scope probe's capture comes before the sweep's: theirs one number on)
            swprintf(p, MAX_PATH, L"%ls\\mvcap\\probe_%d_f%d.bin", dir, 3 + (s_pk ? 1 : 0), fi);
            FILE *pf = _wfopen(p, L"rb");
            unsigned h[6] = {0};
            if (!pf) continue;
            if (fread(h, 4, 6, pf) == 6 && h[0] == 0x31425250u && h[4] && h[4] <= OM_MAX) {
                pr_frames++;
                if (fi < 2) {
                    pn[fi] = h[4];
                    if (fread(ps[fi], sizeof(PrSeg), h[4], pf) != h[4]) pn[fi] = 0;
                    size_t nf = h[5] / 4 < 4096 * 4 ? h[5] / 4 : 4096 * 4;
                    if (fread(pv[fi], 4, nf, pf) != nf) pn[fi] = 0;
                }
            }
            fclose(pf);
        }
        for (unsigned i = 0; i < pn[0]; i++)
            for (unsigned j = 0; j < pn[1]; j++) {
                const PrSeg *a = &ps[0][i], *b = &ps[1][j];
                if (a->ck != b->ck || a->vb0 != b->vb0 || a->n != b->n || memcmp(a->args, b->args, 16) || a->start * 4 + 4 > 4096 * 4 || b->start * 4 + 4 > 4096 * 4) continue;
                const float *u = &pv[0][a->start * 4], *v = &pv[1][b->start * 4];
                float dx = fabsf(u[0] / u[3] - v[0] / v[3]);
                pr_moved += dx > 1e-4f; pr_still += dx < 1e-6f;
            }
        printf("  probe: %d of 3 frames written, draws %u / %u, paired draws moved %d, still %d, debug mode %d after\n", pr_frames, pn[0], pn[1], pr_moved, pr_still, g_omdbg);
        CHECK(pr_frames == 3 && pr_moved > 0 && pr_still > 0 && !g_omdbg, "probe: %d frames, %d moved, %d still, mode %d", pr_frames, pr_moved, pr_still, g_omdbg);
        int capf = 0;   // the first line's "cap": three frames of input and output pictures
        for (int i = 0; i < 3; i++) {
            swprintf(p, MAX_PATH, L"%ls\\mvcap\\cap_%d_colour_f%d.raw", dir, 2 + (s_pk ? 1 : 0), i);
            capf += GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
            swprintf(p, MAX_PATH, L"%ls\\mvcap\\cap_%d_out_f%d.raw", dir, 2 + (s_pk ? 1 : 0), i);
            capf += GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
        }
        printf("  sweep cap: %d of 6 input / output pictures of capture 2; jitter test: DLSS told x reversed %d times (%d wrong), back to %s\n",
               capf, s_told_n, s_told_bad, JTEST_KEYS[g_jtest]);
        CHECK((s_told_n > 0 || !s_sr_on) && !s_told_bad && !g_jtest, "jitter test: told %d, wrong %d, left at %d", s_told_n, s_told_bad, g_jtest);
        CHECK(capf == 6, "sweep cap: %d of 6 pictures", capf);
        {   // omdbg=4: per segment, pixels off the camera's motion, read back without a stall (omdev.csv)
            swprintf(p, MAX_PATH, L"%ls\\omdev.csv", dir);
            FILE *dv = _wfopen(p, L"r");
            char ln[512]; int rows = 0, hdr = 0;
            while (dv && fgets(ln, sizeof ln, dv)) { if (!hdr++) continue; if (rows++ < 12) printf("    omdev %s", ln); }
            if (dv) fclose(dv);
            printf("  omdbg 4: omdev.csv %s, %d rows\n", hdr ? "written" : "MISSING", rows);
            // 30 frames of the moving object, the swaying grass and the camera-locked weapon (the still ones: none)
            CHECK(hdr && rows >= 60 && g_omdbg == 0, "omdbg 4: csv %d, %d rows, mode after %d", hdr, rows, g_omdbg);
        }
        CHECK(s_far_seen == 7 && g_om_far_px == 6, "sweep omfar=: seen %.0f, after the sweep %.0f (7, 6)", s_far_seen, g_om_far_px);
        CHECK(shots == 3 && g_sharp == 2 && g_motion_mode == MOTION_FULL && g_sweep_i < 0, "sweep: %d shots, sharpness %d, motion mode %d, line %d", shots, g_sharp, g_motion_mode, g_sweep_i);
    }
    CHECK(g_pool_switch > 20 && !g_pool_miss, "alternating animation pools %u, misses %u", g_pool_switch, g_pool_miss);
    printf("  grass (instanced, skinned): its own motion right in %d frames\n", s_grass_ok);
    CHECK(s_grass_ok >= dead_at - 20 && !s_grass_bad, "grass motion: %d right, %d wrong", s_grass_ok, s_grass_bad);
    printf("  field grass (instanced, rigid): its own motion right in %d frames\n", s_clump_ok);
    // the field grass waits for the GPU's first sway verdict (read back 2-8 frames after the first comparison)
    CHECK(s_clump_ok >= dead_at - 28 && !s_clump_bad, "field grass motion: %d right, %d wrong", s_clump_ok, s_clump_bad);
    {   // the GPU's verdict per shader: the clump sways (its records rotate), the rock does not (no stream-output passes)
        int ci = om_vs_find(cvs), ri = om_vs_find(rvs), c2 = om_vs_find(cvs2);
        CHECK(ci >= 0 && c2 >= 0 && c2 != ci && g_omvs[c2].canon == g_omvs[ci].canon && g_omvs[ri].canon != g_omvs[ci].canon,
              "shader copies: clump %d / copy %d share a canon (%d / %d), rock apart (%d)", ci, c2, ci >= 0 ? g_omvs[ci].canon : -1, c2 >= 0 ? g_omvs[c2].canon : -1, ri >= 0 ? g_omvs[ri].canon : -1);
        int csw = ci >= 0 && g_om_sway[g_omvs[ci].canon] != 0, rsw = ri >= 0 && g_om_sway[g_omvs[ri].canon] != 0;
        printf("  swaying instanced shaders: clump %s, rock %s\n", csw ? "sways" : "NOT seen", rsw ? "SWAYS (wrong)" : "still");
        CHECK(csw && !rsw && ri >= 0, "sway classifier: clump %d, rock %d", csw, rsw);
        printf("  far swaying chunk: %u draws left out as under %.2f px\n", s_subpx_seen, OM_SUBPX);
        CHECK(s_subpx_seen > 100, "far chunk: %u left out", s_subpx_seen);
        // a skinned single draw (Arma's soldiers) is never skipped as still: it may start moving in any frame (DLSS_LOG 50)
        printf("  still skinned single object: %u draws skipped as still (0: never)\n", s_ownskip_seen);
        CHECK(s_ownskip_seen == 0, "still skinned object: %u skipped", s_ownskip_seen);
        printf("  shuffled chunk: correct or camera in %d frames (%u mismatched chunks seen), wrong %d, recovered %d\n",s_shuf_ok,g_om_badjobs,s_shuf_bad,s_shuf_recovered);
        CHECK(s_shuf_recovered>=14 && !s_shuf_bad && s_shuf_ok >= dead_at - 20 && g_om_badjobs > 0, "shuffled chunk: %d left out, %d drawn, %u seen", s_shuf_ok, s_shuf_bad, g_om_badjobs);
    }
    printf("  mip bias: right in %d frames (%s)\n", s_mip_ok, RW < W ? "log2(render / output) below native" : "none at native size");
    CHECK(!s_mip_bad && s_mip_ok == frames && !g_nmip, "mip bias: %d right, %d wrong", s_mip_ok, s_mip_bad);
    printf("  motion vectors: the weapon's own and the world's camera ones right in %d frames, the moving object's in %d\n", s_mask_ok, s_obj_ok);
    printf("  per-object pass: %u object draws, %u pass frames, %u new, %u over the space\n", g_om_draws, g_om_frames, g_om_nomatch, g_om_full);
    if (getenv("BL_STRESS") && g_om_frames) {
        double f = g_om_frames;
        printf("  STRESS %s objects: per-object step %.3f ms a frame on the game's thread - draws without passes %.3f, before the passes %.3f, the passes %.3f (%.1f objects a frame got passes, %.1f us each)\n",
               getenv("BL_STRESS"), g_om_cpu / f, g_om_tsec[0] / f, g_om_tsec[1] / f, g_om_tsec[2] / f, g_om_tsec[3] / f,
               g_om_tsec[3] ? (g_om_tsec[1] + g_om_tsec[2]) * 1000 / g_om_tsec[3] : 0);
    }
    CHECK(s_obj_ok >= dead_at - 20 && !s_obj_bad, "per-object motion: %d frames right, %d wrong", s_obj_ok, s_obj_bad);
    printf("  scope lens: the far camera motion in %d frames, other in %d\n", s_lens_ok, s_lens_bad);
    printf("  scope lens's reticle (over white / black): the world 0.8 through the clear lens, none through its reticle in %d frames, other in %d\n", s_lr_ok, s_lr_bad);
    CHECK(s_lr_ok >= 150 && !s_lr_bad, "lens reticle: %d right, %d wrong", s_lr_ok, s_lr_bad);
    CHECK(s_lens_ok >= 150 && !s_lens_bad, "scope lens: %d right, %d wrong", s_lens_ok, s_lens_bad);
    printf("  RHS 3D's eyepiece: the world's motion through it right in %d samples (other %d), the gun's at its solid rim in %d (other %d)\n",
           s_eye_ok, s_eye_bad, s_eye_rim_ok, s_eye_rim_bad);
    CHECK(s_eye_ok >= 150 && !s_eye_bad && s_eye_rim_ok >= 150 && !s_eye_rim_bad, "eyepiece motion: %d / %d right, %d / %d wrong",
          s_eye_ok, s_eye_rim_ok, s_eye_bad, s_eye_rim_bad);
    printf("  UI layer (frame generation): the game's UI strip red, the rest empty (the scene copy not in it) in %d frames, other in %d\n", s_ui_ok, s_ui_bad);
    CHECK(s_ui_ok >= 150 && !s_ui_bad, "UI layer: %d right, %d wrong", s_ui_ok, s_ui_bad);
    printf("  gun layer (over DLSS, out of frame generation): the weapon in its depths, its coverage 2 and the glass's reticle line 1 in %d frames, other in %d\n", s_gl_ok, s_gl_bad);
    CHECK(s_gl_ok >= 150 && !s_gl_bad, "gun layer: %d right, %d wrong", s_gl_ok, s_gl_bad);
    printf("  crates (A missing every 8th frame, B 0.2 above): A still in %d frames (%d right after a gap), wrong in %d\n", s_crate_ok, s_crate_gap_ok, s_crate_bad);
    CHECK(s_crate_ok >= 150 && s_crate_gap_ok >= 20 && !s_crate_bad, "crates: %d right (%d after a gap), %d wrong", s_crate_ok, s_crate_gap_ok, s_crate_bad);
    printf("  jumping twin (0.3 units a frame, a wrong pairing): the camera's motion in %d frames, the jump in %d\n", s_twin_ok, s_twin_bad);
    CHECK(s_twin_ok >= dead_at - 30 && !s_twin_bad, "jumping twin: %d right, %d with the jump", s_twin_ok, s_twin_bad);
    printf("  skinned shuffled chunk (heads): %d correct motion or camera fallback, %d wrong\n", s_head_ok, s_head_bad);
    printf("  stable member of shuffled batch retained in %d frames\n",s_stable_head);
    printf("  skinned shuffled motion recovered in %d World frames\n",s_remapped_head);
    printf("  pose history: %u hits (%u grouped), %u seeds, %u fallbacks, %llu vertices reused\n",poseHits,poseGroups,poseSeeds,poseFallback,poseVertices);
    CHECK(poseGroups>=18 && poseVertices>=162,"no real pose history");
    CHECK(s_remapped_head>=18,"expected recovered motion when animated slots exchange");
    CHECK(s_stable_head>=18,"stable member discarded with swapped records");
    CHECK(s_head_ok >= dead_at - 30 && !s_head_bad, "skinned shuffled chunk: %d correct, %d drawn wrong", s_head_ok, s_head_bad);
#ifdef SAMPLING
    // from frame 2 (the world's near seen in 1)
    CHECK(!s_mask_bad && s_mask_ok == dead_at - 1, "camera-locked mask: %d right, %d wrong", s_mask_ok, s_mask_bad);
#else
    CHECK(!s_mask_bad && s_mask_ok == dead_at, "camera-locked mask: %d right, %d wrong", s_mask_ok, s_mask_bad);
#endif
#ifdef SAMPLING   // frame 0 is drawn before the render size is known; then every frame from the render-sized image
    CHECK(s_hud_n == (unsigned)dead_at-1 && s_hud_render == dead_at-1 && !s_hud_native, "HUD-less copies %u (render-sized %d, native %d), expected %d from the render-sized image",
          s_hud_n, s_hud_render, s_hud_native, dead_at-1);
#else
    CHECK(s_hud_n == (unsigned)dead_at + 1 && s_hud_native == dead_at + 1 && !s_hud_render, "HUD-less copies %u (render-sized %d), expected %d", s_hud_n, s_hud_render, dead_at + 1);
#endif
    CHECK(s_present_n == dead_at, "frames handed to the helper %d, expected %d", s_present_n, dead_at);
    CHECK(s_stopped == 1 && g_live_state == 2, "helper death: stopped %d, state %d", s_stopped, g_live_state);
    CHECK(!g_om_ok && !g_om_cls_ok && !g_om_own_ok && !g_om_so[0] && !g_om_flag && !g_om_own_buf,"retired motion still available");
    CHECK(s_fallback_n == frames - dead_at, "fallback frames %d, expected %d", s_fallback_n, frames - dead_at);
    // a new swapchain after the bridge (settings change) goes to a hidden window too
    scd.OutputWindow = hwnd;
    IDXGISwapChain *sc2;
    CHECK(SUCCEEDED(IDXGIFactory_CreateSwapChain(fac, (IUnknown *)dev, &scd, &sc2)), "second swapchain");
    IDXGISwapChain_GetDesc(sc2, &got);
    CHECK(g_hid_sc == sc2 && got.OutputWindow != hwnd, "the swapchain after the bridge is not on a hidden window");
#else
    CHECK(fgb_active(), "helper gone");
#ifdef WORLD_EMBEDDED
    ProgramCounts fixed=fgb_program_counts();
    printf("  fixed shaders %ld embedded, %ld source fallback\n",fixed.hits,fixed.misses);
    CHECK(fixed.hits>10 && !fixed.misses,"unexpected compilation in gameplay");
#endif
    FrameWork actual=fgb_work();
    printf("  consumers scenes %u, UI %u, reactive %u, filtered %u, writebacks %u, menu %u, menu copies %u, glass %u direct %u fast %u split %u composed %u\n",
        actual.scenes,actual.ui,actual.react,actual.filtered,actual.writeback,actual.menu,actual.menu_copy,actual.glass,actual.direct,actual.quick,actual.split,actual.compose);
    if(!expect_ui)CHECK(!actual.ui,"unused UI was drawn");
    if(!restart && !fsr)CHECK(!actual.react,"unused reactive clear");
    if(!restart && fsr)CHECK(actual.react==actual.scenes,"reactive clears missing");
    if(!world && sr_only)CHECK(actual.filtered>0 && !actual.writeback,"filtered copy regression");
    CHECK(!actual.menu_copy,"menu copied twice");
#ifdef TEST_PROFILE
    CHECK(report.file && report.flushed>50,"no benchmark captured");
    bench_close();
#endif
    if(idle){
        CHECK(actual.scenes==120 && actual.menu==120 && g_br_hud==120 && actual.filtered==120,"passthrough transition count");
        CHECK(!g_fb_frames && fgb_frames()==240 && g_om_ok && g_motion_mode==MOTION_WORLD,"passthrough continuity");
        fgb_stop();
        puts("all bridge live tests passed");return 0;
    }
    if (world && RW == W) CHECK(fgb_sky_passes() > 0, "no sky dispatch");
    if (world) CHECK(fgb_fill_frames() > 0, "no motion repair dispatch");
#ifdef TEST_LATE_NATIVE
    CHECK(fsr_menu && fgb_filtered_frames()+1==(unsigned)frames,"expected one native frame");
#else
    if (world) CHECK(fgb_filtered_frames() == (RW == W ? (unsigned)frames : 0), "World filter count %u", fgb_filtered_frames());
#endif
    CHECK(!world || g_motion_mode == MOTION_WORLD, "World mode was not retained");
    CHECK(!g_fb_frames && fgb_frames() == (unsigned)(frames+(menu?60:0)), "frames dropped or fallback active");
    CHECK(g_fg + 1 == (unsigned)expected && fgb_sr_backend() == (fsr ? 2u : 1u), "unexpected backend or frame cap multiplier");
#ifdef SAMPLING   // Two observations confirm a size without the engine accessor.
    CHECK(g_br_hud == (unsigned)frames - 2 && g_br_novp == 0 && g_lr_draws == (unsigned)frames - 2, "HUD-less copies %u (no camera %u, render-sized %u)", g_br_hud, g_br_novp, g_lr_draws);
#else
    CHECK(g_br_hud == (unsigned)frames && g_br_novp == 0, "HUD-less copies %u (no camera %u)", g_br_hud, g_br_novp);
#endif
    fgb_stop();
    // Check the first generation phase, or the complete SR-only run.
    swprintf(p, MAX_PATH, L"%ls\\fgbridge_helper.log", dir);
    FILE *hl = _wfopen(p, L"r");
    char line[1024], *ph = NULL;
    while (hl && fgets(line, sizeof line, hl))
        if ((ph = strstr(line, sr_only ? "[bridge end]" : "[phase end]"))) break;
    if(covered && ph){
        unsigned phase=0;
        int resumed=0;
        char report[1024];
        while(fgets(report,sizeof report,hl)){
            if(strstr(report,"begins FG 2x"))resumed=1;
            const char *p=strstr(report,"] presents ");
            if(!p)continue;
            unsigned count=0,shown=0;
            CHECK(sscanf(p,"] presents %u, frames shown %u",&count,&shown)==2 &&
                strstr(p,"bad status 0 ") && strstr(p,"tag failures 0, present failures 0"),"overlay phase errors");
            if(phase==0)CHECK(count>=55 && count<=65 && shown==count,"overlay pause length %u, shown %u",count,shown);
            if(phase==1)CHECK(count>=84 && shown>=count*1.95,"overlay resume length %u, shown %u",count,shown);
            if(phase==2)CHECK(count==150 && shown==count,"explicit off after overlay");
            printf("  overlay phase %u: %u real, %u shown\n",phase,count,shown);
            phase++;
        }
        CHECK(phase==3 && resumed,"missing overlay suspend/resume phase");
    }
    if(menu && ph){
        char report[1024];
        int phase=0, resumed=0;
#ifdef TEST_LATE_NATIVE
        const unsigned expectedCount[]={1,99,60,150,150};
#else
        const unsigned expectedCount[]={60,150,150};
#endif
        while(fgets(report,sizeof report,hl)){
            if(strstr(report,"frame 360 begins FG 2x"))resumed=1;
            const char *p=strstr(report,"] presents ");
            if(!p)continue;
            unsigned count=0,shown=0;
            CHECK(phase<(int)_countof(expectedCount) && sscanf(p,"] presents %u, frames shown %u",&count,&shown)==2 &&
                count==expectedCount[phase],"unexpected menu phase %d: %s",phase,report);
            CHECK(strstr(p,"bad status 0 ") && strstr(p,"tag failures 0, present failures 0"),"menu phase errors");
            CHECK((phase&1) ? shown>=count*1.95 : shown==count,"menu phase %d shown %u",phase,shown);
            printf("  menu phase %d: %u real, %u shown\n",phase,count,shown);
            phase++;
        }
        CHECK(phase==(int)_countof(expectedCount) && resumed,"missing FG suspend/resume phase");
    }
    if (restart && ph) {
        char tail[1024];
        unsigned ends = 0, final_count = 0;
        while (fgets(tail, sizeof tail, hl)) {
            char *end = strstr(tail, "[bridge end]");
            if (end && sscanf(end, "[bridge end] presents %u", &final_count) == 1) {
                CHECK(strstr(end, "bad status 0 ") && strstr(end, "tag failures 0, present failures 0"), "restart errors");
                ends++;
            }
        }
        CHECK(ends == 2 && final_count >= 88, "incomplete restart reports: %u ends, %u final presents", ends, final_count);
    }
    if (hl) fclose(hl);
    if(compressed) CHECK(scene_range.lo==.01f && scene_range.hi==.999f,"world viewport not detected");
    if (world) CHECK(early_count >= (unsigned)frames-1,"pre-weapon scenes %u of %d",early_count,frames);
    if (world) {
        // The test process must not terminate a detached file writer.
        // Wait outside Present. Gameplay only polls without blocking.
        if(hist.writer){
            CHECK(WaitForSingleObject(hist.writer,45000)==WAIT_OBJECT_0,"capture writer timeout");
            history_tick();
        }
        CHECK(BRIDGE_PATH(p,L"%ls\\World24-%lu-%llu\\capture-status.txt",dir,GetCurrentProcessId(),hist.trigger) &&
              GetFileAttributesW(p)!=INVALID_FILE_ATTRIBUTES,"missing capture commit marker");
        CHECK(hist.saved==1 && !hist.before,"history capture did not finish");
        if(toggle){
            swprintf(p,MAX_PATH,L"%ls\\World24-%lu-%llu\\prior-mode\\timeline.csv",dir,GetCurrentProcessId(),hist.trigger);
            FILE *prior=_wfopen(p,L"rb");
            char row[2048];
            CHECK(prior && fgets(row,sizeof row,prior),"prior-mode missing");
            unsigned count=0,frame=0;
            while(fgets(row,sizeof row,prior)){
                unsigned index,prev,extra;
                int relative,ms;
                CHECK(sscanf(row,"%u,%d,%u,%d,%u",&index,&relative,&prev,&ms,&extra)==5 &&
                    index==count && relative< -HIST_PRE && ms<0 && extra==0 &&
                    (!count || frame+1==prev),"wrong prior mode or frame order");
                frame=prev;count++;
            }
            fclose(prior);
            CHECK(count==HIST_PAIR,"prior samples %u",count);
            printf("  prior-mode window: %u consecutive FG-off frames outside rolling history\n",count);
        }

        if(escort && W==2560 && RW==W){
            printf("  escort poses: %u reused draws (%u grouped), %u seeds\n",poseHits,poseGroups,poseSeeds);
            CHECK(poseGroups>550,"missing animated group history");
            // Read the actual final FG inputs from all 99 saved samples.
            // The left and right triangles trade draw indices. Only the
            // right triangle has the extra (untracked) vertical morph.
            swprintf(p,MAX_PATH,L"%ls\\World24-%lu-%llu\\decisions.bin",dir,GetCurrentProcessId(),hist.trigger);
            FILE *bits=_wfopen(p,L"rb");
            CHECK(bits,"missing escort labels");
            float prior=0;
            for(int i=0;i<99;i++){
                UINT row[448][4];BYTE labels[448];
                swprintf(p,MAX_PATH,L"%ls\\World24-%lu-%llu\\%03d.raw",dir,GetCurrentProcessId(),hist.trigger,i);
                FILE *sample=_wfopen(p,L"rb");
                CHECK(sample && fseek(sample,12+179*sizeof row,SEEK_SET)==0 &&
                      fread(row,sizeof row,1,sample)==1,"missing escort frame %d",i);
                fclose(sample);
                CHECK(fseek(bits,16+(252*i+179)*448,SEEK_SET)==0 &&
                      fread(labels,sizeof labels,1,bits)==1,"missing pose flags");
                const int pixels[]={269,313,358};
                float x[3],y[3];
                for(int k=0;k<3;k++){
                    UINT word=row[pixels[k]][3];
                    x[k]=half_f((unsigned short)word);y[k]=half_f((unsigned short)(word>>16));
                    CHECK(labels[pixels[k]]&64,"pose not on prior surface at frame %d sample %d",i,k);
                }
                CHECK(fabsf(fabsf(x[0])-HEAD_STEP/OBJ_Z*RW*.5f)<.012f && fabsf(y[0])<.012f &&
                      fabsf(x[1])+fabsf(y[1])<.012f && fabsf(x[2]-x[0])<.012f &&
                      fabsf(y[2]+x[2]*MORPH_STEP/HEAD_STEP)<.012f && (!i || prior*x[0]<0),
                      "bad final pose at frame %d",i);
                prior=x[0];
            }
            fclose(bits);
            puts("  all 99 final escort motion fields verified");
        }
        if(flight && W==2560 && RW==W){
            swprintf(p,MAX_PATH,L"%ls\\World24-%lu-%llu\\decisions.bin",
                     dir,GetCurrentProcessId(),hist.trigger);
            FILE *marks=_wfopen(p,L"rb");UINT info[4];BYTE row[448];
            CHECK(marks && fread(info,sizeof info,1,marks)==1 && info[0]==0x44313257 &&
                  info[1]==448 && info[2]==252 && info[3]==99,"missing decisions");
            int hit=0,elsewhere=0,framesHit=0,sheet=0,terrain=0;
            for(unsigned i=0;i<info[3];i++){
                unsigned n=0;
                for(int y=0;y<252;y++){
                    CHECK(fread(row,sizeof row,1,marks)==1,"short labels");
                    for(int x=0;x<448;x++)if((row[x]&7)==7){
                        if(x<259 || x>417 || y<52 || y>94)elsewhere++;
                        sheet++;
                        if(y>73 && (row[x]&8))terrain++;
                    }
                    for(int x=0;x<448;x++)if(row[x]&8){
                        if(x<259 || x>417 || y<52 || y>94)elsewhere++;
                        n++;
                    }
                }
                // Other synthetic draws occlude all but ~1950 of the
                // 6280 potential sky samples on the preceding frame.
                if(n>1400)framesHit++;
                hit+=n;
            }
            fclose(marks);
            printf("  alternating foreground over sky: %d separated samples, %d large frames, %d outside\n",hit,framesHit,elsewhere);
            if(rotorFlight){
                printf("  rotor plane: %d samples, %d lower-half splits\n",sheet,terrain);
                CHECK(sheet>60000 && terrain>5000 && !elsewhere,"rotor isolation");
            }else CHECK(framesHit>=44 && framesHit<=50 && !elsewhere && !sheet,"sky isolation");
        }
        if(compressed && W==2560 && RW==W){
            // Assert on the final saved fields, after weapon masking, object
            // replay, fill and the FG-only correction, in both directions.
            for(int frame=95;frame<=96;frame++){
                swprintf(p,MAX_PATH,L"%ls\\World24-%lu-%llu\\%03d.raw",
                         dir,GetCurrentProcessId(),hist.trigger,frame);
                FILE *sample=_wfopen(p,L"rb");
                UINT hdr[3],row[448][4];
                CHECK(sample && fread(hdr,sizeof hdr,1,sample)==1 && hdr[0]==448 && hdr[1]==252 && hdr[2]==3,
                      "missing depth test capture");
                int nearCount=0,matched=0,skyCount=0,still=0;
                for(int y=0;y<252;y++){
                    CHECK(fread(row,sizeof row,1,sample)==1,"short depth row");
                    for(int x=0;x<448;x++){
                        float z;
                        memcpy(&z,&row[x][2],sizeof z);
                        UINT packed=row[x][3];
                        if(z>.009f && z<.0099f){
                            nearCount++;
                            float vx=half_f((unsigned short)packed),vy=half_f((unsigned short)(packed>>16));
                            int dirX=(frame&1)?-1:1;
                            matched+=fabsf(vx-13*dirX)<1.2f && fabsf(vy+7*dirX)<1.2f;
                        }
                        if(z==1){skyCount++;still+=(packed&0x7fff7fffu)==0;}
                    }
                }
                fclose(sample);
                printf("  depth sample %d, foreground matches %d/%d, still sky %d/%d\n",frame,matched,nearCount,still,skyCount);
                CHECK(nearCount>4500 && matched*10>9*nearCount,"foreground motion lost");
                CHECK(skyCount>5000 && still*100<skyCount,"sky motion lost");
            }
        }
    }
    double per = 0;
    unsigned bad = 1, tagf = 1, presf = 1;
    const char *q = ph ? strstr(ph, "(") : NULL;
    if (q) per = atof(q + 1);
    if (ph && (q = strstr(ph, "bad status "))) bad = (unsigned)atoi(q + 11);
    if (ph && (q = strstr(ph, "tag failures "))) tagf = (unsigned)atoi(q + 13);
    if (ph && (q = strstr(ph, "present failures "))) presf = (unsigned)atoi(q + 17);
    printf("  helper, frame generation %s: %.2f frames shown per present, bad status %u, tag failures %u, present failures %u\n", sr_only ? "off" : multi == 4 ? "4x" : multi == 3 ? "3x" : "2x", per, bad, tagf, presf);
    const char *gpu = ph ? strstr(ph, "SR GPU ") : NULL;
    unsigned samples = 0;
    CHECK(gpu && sscanf(gpu, "SR GPU %*f ms (%u)", &samples) == 1 && (samples>=100 || strstr(ph,"timing unavailable")) && !bad && !tagf && !presf,
          "helper report missing, too few SR measurements, or failed");
    CHECK(!fgb_pace_timeouts(), "pacing timeouts: %u", fgb_pace_timeouts());
    if (sr_only) CHECK(fabs(per - 1.0) < 0.05, "SR without frame generation");
#endif
#ifndef REAL_BRIDGE
    {   // pairing (DLSS_LOG 51): three soldiers of one model in a row 0.9 apart, last frame drawn A B C, this frame B A C -
        // each must pair with himself (with the 1-unit fast path B took A's place, A took B's)
        OmObj *prev = g_om_obj[0];
        const float xs[3] = {0, 0.9f, 1.8f};
        for (int i = 0; i < 3; i++) {
            memset(&prev[i], 0, sizeof prev[i]);
            prev[i].vs = (const void *)0x1234; prev[i].t[0] = xs[i]; prev[i].next = i < 2 ? i + 1 : -1; prev[i].id = 100 + i;
        }
        g_om_head[0][7] = g_om_cur[0][7] = 0;
        const int order[3] = {1, 0, 2};
        int right = 0;
        for (int n = 0; n < 3; n++) {
            OmObj o = prev[order[n]];
            o.used = 0; o.t[0] += 0.01f;   // a centimetre on
            OmObj *p = om_pair(&o, 0, 7);
            right += p == &prev[order[n]];
            if (p) p->used = 1;
        }
        printf("  pairing: soldiers of one model in a row, draw order swapped: %d of 3 with themselves\n", right);
        CHECK(right == 3, "pairing in a row of one model: %d of 3 right", right);
    }
    {   // the stream-out space: instanced draws (grass) at most half, so the soldiers and weapons drawn after them still fit
        UINT su = g_om_used, si = g_om_used_inst, chunk = g_so_bytes / 16, ni = 0, ns = 0;
        g_om_used = g_om_used_inst = 0;
        while (om_space(1, chunk)) { g_om_used += chunk; g_om_used_inst += chunk; ni++; }
        while (om_space(0, chunk)) { g_om_used += chunk; ns++; }
        printf("  stream-out space: instanced draws got %u of 16 chunks, the others the remaining %u\n", ni, ns);
        CHECK(ni == 8 && ns == 8 && !om_space(0, 16), "stream-out space: instanced %u, others %u (8, 8)", ni, ns);
        g_om_used = g_om_used_inst = 0;
        CHECK(om_space(0, g_so_bytes) && !om_space(1, g_so_bytes / 2 + 16), "stream-out space: all to one single draw, half to an instanced one");
        g_om_used = su; g_om_used_inst = si;
    }
    {   // the release package: no fgbridge_on.txt, FrameBridge\helper64.exe next to the DLL - armed with the package's
        // paths, defaults (no settings.txt yet), the choices saved to FrameBridge\settings.txt without paths
        wchar_t rd[MAX_PATH], q[MAX_PATH];
        swprintf(rd, MAX_PATH, L"%ls\\release", dir);
        CreateDirectoryW(rd, NULL);
        swprintf(q, MAX_PATH, L"%ls\\FrameBridge", rd); CreateDirectoryW(q, NULL);
        swprintf(q, MAX_PATH, L"%ls\\FrameBridge\\helper64.exe", rd); FILE *hf = _wfopen(q, L"w"); fclose(hf);
        g_live = 0; g_fg = 7; g_sharp = 2; g_mc = 1; g_sr_mode = 0;
        CHECK(install_bridgeprobe(GetModuleHandleW(NULL), rd, tlog) && g_live && g_fg == 0 && !g_mc && g_sr_mode == 2,
              "release: armed from FrameBridge, a new install at Quality (live %d, fg %u, motioncap %d, mode %d)", g_live, g_fg, g_mc, g_sr_mode);
        swprintf(q, MAX_PATH, L"%ls\\FrameBridge\\helper64.exe", rd);
        CHECK(!wcscmp(g_helper, q), "release: helper %ls", g_helper);
        swprintf(q, MAX_PATH, L"%ls\\FrameBridge", rd);
        CHECK(!wcscmp(g_sl, q), "release: NVIDIA / AMD files from %ls", g_sl);
        CHECK(g_motion_mode == MOTION_FULL, "fresh install should use Full");
        g_sr_mode = 0; g_tech = 2;   // explicit NVIDIA backend with SR disabled
        g_motion_mode = MOTION_WORLD;
        g_fg=0;desired_fg=1;g_sharp=3;   // clamped to off, requested 2x
        settings_save();
        swprintf(q, MAX_PATH, L"%ls\\FrameBridge\\settings.txt", rd);
        char sv[4][MAX_PATH] = {{0}};
        FILE *sf = _wfopen(q, L"r");
        CHECK(sf, "release: settings.txt written");
        for (int i = 0; i < 4 && fgets(sv[i], MAX_PATH, sf); i++) sv[i][strcspn(sv[i], "\r\n")] = 0;
        fclose(sf);
        printf("  release package: armed from FrameBridge, choices saved to FrameBridge\\settings.txt: \"%s\" \"%s\" \"%s\" \"%s\"\n", sv[0], sv[1], sv[2], sv[3]);
        CHECK(!sv[0][0] && !sv[1][0] && !strcmp(sv[2], "1") && strstr(sv[3], "sharphigh") && strstr(sv[3], "worldmotion"), "release: settings.txt lines");
        g_motion_mode = MOTION_FAST;
        g_fg = 0; g_sharp = 2;
        CHECK(install_bridgeprobe(GetModuleHandleW(NULL), rd, tlog) && g_fg == 1 && g_sharp == 3 && g_motion_mode == MOTION_WORLD, "release: choices read back (fg %u, sharp %d)", g_fg, g_sharp);
        CHECK(g_tech == 2 && !g_sr_mode && !g_dlaa, "techdlss enabled DLAA despite saved Off");
        g_motion_mode = MOTION_FAST; g_sr_mode = 1;
        settings_save();
        g_motion_mode = MOTION_FULL; g_sr_mode = 0;
        CHECK(install_bridgeprobe(GetModuleHandleW(NULL), rd, tlog) && g_motion_mode == MOTION_FAST && g_sr_mode == 1,
              "Fast and DLAA did not survive restart");
    }
#endif
#ifdef REAL_BRIDGE
    if(expect_ui){
    printf("  lens reticle through the real helper (UI layer): black on its row, the clear lens empty in %d frames, other in %d\n", s_rlr_ok, s_rlr_bad);
    CHECK(s_rlr_ok >= 40 && !s_rlr_bad, "lens reticle (real helper): %d right, %d wrong", s_rlr_ok, s_rlr_bad);
    printf("  scope glass's reticle line through the real helper (UI layer): dark and covered in %d frames, other in %d\n", s_rgl_ok, s_rgl_bad);
    CHECK(s_rgl_ok >= 40 && !s_rgl_bad, "glass reticle (real helper): %d right, %d wrong", s_rgl_ok, s_rgl_bad);
    printf("  scoped eyepiece through the real helper (UI layer): the lens pasted, the world beside it not in %d frames, other in %d\n", s_lp_ok, s_lp_bad);
    CHECK(s_lp_ok >= 40 && !s_lp_bad, "scoped lens in the UI layer (real helper): %d right, %d wrong", s_lp_ok, s_lp_bad);
    }
    if (!sr_only) CHECK(fabs(per - expected) < 0.05, "Requested generation missing. Check focus and sl.log in %ls", dir);

#endif
    printf("all bridge live tests passed\n");
    return 0;
}
