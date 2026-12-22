// Test for bridgeprobe.c: the test exe stands in for arma3_x64.exe (its own d3d11 / dxgi imports are hooked, its
// code is the "game" caller). It renders frames like the game (offscreen scene with an R24G8 depth, a camera constant
// buffer written with Map, a deferred command list, the scene copied into the back buffer, UI drawn on top, Present),
// creates bridge_go.txt and checks the capture: target changes with the back buffer and the depth, back-buffer dumps,
// the constant-buffer writes with the test's view-projection, ExecuteCommandList, and the game callers. A probe that
// misses the camera or the targets fails it.
// usage: bridgeprobe_test.exe
#include "../bridgeprobe.c"
#include <stdarg.h>
#include <stdlib.h>

static int saw_left;
static void tlog(const char *fmt, ...) {
    if (strstr(fmt, "left to it")) saw_left = 1;
    va_list a;
    va_start(a, fmt);
    vprintf(fmt, a);
    va_end(a);
    putchar('\n');
}

static const GUID iid_factory = {0x7b7166ec, 0x21c7, 0x44ae, {0xb2, 0x1a, 0xc9, 0xae, 0x32, 0x1a, 0xe3, 0x69}};
static const GUID iid_tex2d = {0x6f15aaf2, 0xd208, 0x4e89, {0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c}};
// another mod's hooks put on top of the probe's (like the Steam overlay's): each calls what the slot held as its original
static d_fn f_d_orig;
static unsigned f_d_calls;
static void STDMETHODCALLTYPE f_d(ID3D11DeviceContext *c, UINT a, UINT b) { f_d_calls++; f_d_orig(c, a, b); }
static HRESULT(STDMETHODCALLTYPE *f_present_orig)(IDXGISwapChain *, UINT, UINT);
static HRESULT STDMETHODCALLTYPE f_present(IDXGISwapChain *sc, UINT s, UINT fl) { return f_present_orig(sc, s, fl); }
// what the probe took for DXGI's Present leads back into the hooks once (Attila: overlay -> UI mod -> probe)
static HRESULT(STDMETHODCALLTYPE *real_present)(IDXGISwapChain *, UINT, UINT);
static HRESULT STDMETHODCALLTYPE loop_present(IDXGISwapChain *sc, UINT s, UINT fl) { IDXGISwapChain_Present(sc, s, fl); return real_present(sc, s, fl); }

#define CHECK(c, ...) do { if (!(c)) { printf("FAILED: " __VA_ARGS__); putchar('\n'); return 1; } } while (0)

void fgb_gun_vp(const D3D11_VIEWPORT *in, float jx, float jy, float sx, float sy, D3D11_VIEWPORT *out);
void fgb_camera_rel(const double *vp, const double *prev, float *vp_out, float *prev_out);
// the helper's clipToPrevClip as it makes it (helper64.c bridge_camera: float Gauss-Jordan, prev x inv(vp))
static int inv32(const float *m, float *out) {
    float a[4][8];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 8; c++) a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r);
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++) if (fabsf(a[r][c]) > fabsf(a[p][c])) p = r;
        if (fabsf(a[p][c]) < 1e-30f) return 0;
        for (int k = 0; k < 8; k++) { float t = a[c][k]; a[c][k] = a[p][k]; a[p][k] = t; }
        float d = a[c][c];
        for (int k = 0; k < 8; k++) a[c][k] /= d;
        for (int r = 0; r < 4; r++) if (r != c) { float f = a[r][c]; for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k]; }
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) out[r * 4 + c] = a[r][c + 4];
    return 1;
}
static int inverse4d(const double *m, double *out) {
    double a[4][8];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 8; c++) a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r);
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++) if (fabs(a[r][c]) > fabs(a[p][c])) p = r;
        if (fabs(a[p][c]) < 1e-300) return 0;
        for (int k = 0; k < 8; k++) { double t = a[c][k]; a[c][k] = a[p][k]; a[p][k] = t; }
        double d = a[c][c];
        for (int k = 0; k < 8; k++) a[c][k] /= d;
        for (int r = 0; r < 4; r++) if (r != c) { double f = a[r][c]; for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k]; }
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) out[r * 4 + c] = a[r][c + 4];
    return 1;
}
static void cam_pv(double x, double y, double z, double yaw, double P[4][4], double V[4][4]) {   // Arma-like: 4K, 50 deg, near 0.1, far 4000
    double t = 1 / tan(0.4363), f = 4000, n = 0.1, cy = cos(yaw), sy = sin(yaw);
    double R[3][3] = {{cy, 0, -sy}, {0, 1, 0}, {sy, 0, cy}}, p[4][4] = {{t * 2160 / 3840, 0, 0, 0}, {0, t, 0, 0}, {0, 0, f / (f - n), -n * f / (f - n)}, {0, 0, 1, 0}}, e[3] = {x, y, z};
    memcpy(P, p, sizeof p); memset(V, 0, 16 * sizeof(double));
    for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) V[i][j] = R[i][j]; V[i][3] = -(R[i][0] * e[0] + R[i][1] * e[1] + R[i][2] * e[2]); }
    V[3][3] = 1;
}
// what Arma hands the probe for that camera: the stored projection (row-vector: P transposed) and cb4's rows of a still
// object at ~6,500 units - object-to-world and object-to-view, in float
static void cam_cb4(double P[4][4], double V[4][4], float proj[16], float v28[28]) {
    static const double Wo[3][4] = {{1, 0, 0, 6560.25}, {0, 1, 0, 87.5}, {0, 0, 1, 3815.75}};
    for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) proj[k * 4 + i] = (float)P[i][k];
    memset(v28, 0, 28 * sizeof(float));
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 4; j++) {
            v28[i * 4 + j] = (float)Wo[i][j];
            double t = V[i][3] * (j == 3);
            for (int k = 0; k < 3; k++) t += V[i][k] * Wo[k][j];
            v28[16 + i * 4 + j] = (float)t;
        }
}
static double c2p_err(const float *vp, const float *pv, const double *c64) {   // worst screen px over points 2-200 m out
    float iv[16], c[16];
    if (!inv32(vp, iv)) return 1e9;
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { float t = 0; for (int k = 0; k < 4; k++) t += pv[i * 4 + k] * iv[k * 4 + j]; c[i * 4 + j] = t; }
    double worst = 0, ds[4] = {2, 5, 20, 200}, xs[3] = {0, 0.5, -0.6};
    for (int d = 0; d < 4; d++) for (int s = 0; s < 3; s++) {
        double w = ds[d], zc = 4000 / 3999.9 * w - 0.1 * 4000 / 3999.9, p[4] = {xs[s] * w, 0.3 * w, zc, w}, q[2][4];
        for (int i = 0; i < 4; i++) { q[0][i] = q[1][i] = 0; for (int k = 0; k < 4; k++) { q[0][i] += c64[i * 4 + k] * p[k]; q[1][i] += c[i * 4 + k] * p[k]; } }
        double ex = (q[0][0] / q[0][3] - q[1][0] / q[1][3]) * 1920, ey = (q[0][1] / q[0][3] - q[1][1] / q[1][3]) * 1080, e = sqrt(ex * ex + ey * ey);
        if (e > worst) worst = e;
    }
    return worst;
}
int main(void) {
    {   // frame generation's camera motion from the helper's float maths (DLSS_LOG 70): Arma's camera ~6,500 units out -
        // the world-space matrices pixels off, about the eye under 0.01 px
        double P0[4][4], V0[4][4], P1[4][4], V1[4][4], m0[16], m1[16], c64[16], inv[16], d0[16], d1[16];
        cam_pv(6557.9, 87.2, 3811.2, 0.80, P0, V0);
        cam_pv(6558.0, 87.25, 3811.3, 0.806, P1, V1);   // a running step
        for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) {
            m0[i * 4 + j] = m1[i * 4 + j] = 0;
            for (int k = 0; k < 4; k++) { m0[i * 4 + j] += P0[i][k] * V0[k][j]; m1[i * 4 + j] += P1[i][k] * V1[k][j]; }
        }
        CHECK(inverse4d(m1, inv), "camera inverse");
        for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { c64[i * 4 + j] = 0; for (int k = 0; k < 4; k++) c64[i * 4 + j] += m0[i * 4 + k] * inv[k * 4 + j]; }
        float pj[16], v28[28], f0[16], f1[16], r1[16], r0[16];
        cam_cb4(P0, V0, pj, v28); CHECK(arma_vp(pj, v28, f0), "arma_vp 0"); memcpy(d0, g_vpd, sizeof d0);
        cam_cb4(P1, V1, pj, v28); CHECK(arma_vp(pj, v28, f1), "arma_vp 1"); memcpy(d1, g_vpd, sizeof d1);
        double ew = c2p_err(f1, f0, c64);   // as before: the world-space float matrices
        fgb_camera_rel(d1, d0, r1, r0);
        double er = c2p_err(r1, r0, c64);
        printf("  frame generation's camera motion (the helper's float maths): world-space %.2f px off, about the eye %.4f px\n", ew, er);
        CHECK(ew > 1 && er < 0.01, "camera-relative matrices: world %.3f px, about the eye %.4f px (want over 1 / under 0.01)", ew, er);
        // the per-object pass's camera reprojection (om_vp_note, DLSS_LOG 72): a still object must measure under OM_SUBPX,
        // or it is drawn again every frame - from the float vp it was 0.3-0.5 px
        double fe[2];
        for (int t = 0; t < 2; t++) {
            double a0[16], a1[16];
            for (int i = 0; i < 16; i++) { a0[i] = t ? d0[i] : f0[i]; a1[i] = t ? d1[i] : f1[i]; }
            g_frame = 10; om_vp_note(a0); g_frame = 11; om_vp_note(a1);
            fe[t] = 0;
            double ds[4] = {2, 5, 20, 200}, xs[3] = {0, 0.5, -0.6};
            for (int d = 0; d < 4; d++) for (int s = 0; s < 3; s++) {
                double w = ds[d], p[4] = {xs[s], 0.3, (4000 / 3999.9 * w - 0.1 * 4000 / 3999.9) / w, 1}, q[2][4];
                for (int i = 0; i < 4; i++) { q[0][i] = q[1][i] = 0; for (int k = 0; k < 4; k++) { q[0][i] += c64[i * 4 + k] * p[k]; q[1][i] += g_om_reproj[i * 4 + k] * p[k]; } }
                double ex = (q[0][0] / q[0][3] - q[1][0] / q[1][3]) * 1920, ey = (q[0][1] / q[0][3] - q[1][1] / q[1][3]) * 1080;
                if (sqrt(ex * ex + ey * ey) > fe[t]) fe[t] = sqrt(ex * ex + ey * ey);
            }
        }
        g_frame = 0; g_om_vp_frame = ~0u;
        printf("  per-object pass's camera reprojection, still object: from the float vp %.3f px, from the double %.5f px (OM_SUBPX %.2f)\n", fe[0], fe[1], OM_SUBPX);
        CHECK(fe[1] < OM_SUBPX / 10, "per-object reprojection %.4f px off for a still object (want under %.3f)", fe[1], OM_SUBPX / 10);
    }
    {   // the gun layer's viewport (DLSS_LOG 63): render (0, 0, 2560 x 1440), jitter (0.25, -0.3), drawn at 3840 x 2160: moved
        // back by the jitter, scaled 1.5
        D3D11_VIEWPORT v = {0, 0, 2560, 1440, 0, 1}, o;
        fgb_gun_vp(&v, 0.25f, -0.3f, 1.5f, 1.5f, &o);
        printf("  gun layer viewport: (%.3f %.3f) %.1f x %.1f, want (-0.375 0.450) 3840.0 x 2160.0\n", o.TopLeftX, o.TopLeftY, o.Width, o.Height);
        CHECK(fabsf(o.TopLeftX + 0.375f) < 1e-4f && fabsf(o.TopLeftY - 0.45f) < 1e-4f && o.Width == 3840 && o.Height == 2160 && o.MaxDepth == 1, "gun layer viewport");
    }
    wchar_t dir[MAX_PATH];
    GetTempPathW(MAX_PATH, dir);
    swprintf(dir + wcslen(dir), MAX_PATH - wcslen(dir), L"bridgeprobe_test_%lu", GetCurrentProcessId());
    CreateDirectoryW(dir, NULL);
#ifndef NOPROBE
    CHECK(install_bridgeprobe(GetModuleHandleW(NULL), dir, tlog), "install");
#endif

    // the game's way: the exe's own imports (now hooked in its import table)
#ifndef NOPROBE
    CHECK(r_create && r_createsc && r_factory, "imports not wrapped");
#endif
    {   // scoped (DLSS_LOG 66): hip zoom 1.0, aimed through a scope 1.25 (RHS 3D), back to the hip - DLSS's mode kept
        g_sr_mode = 2; g_sr_want = 1; g_live_w = 3840; g_live_h = 2160; g_rw = 2560; g_rh = 1440;
        int in_at = -1, out_at = -1, mode_in = -1;
        for (int f = 0; f < 60; f++) {
            float fx = f < 10 ? 1.0f : f < 30 ? 1.25f : 1.0f;
            int was = g_scoped;
            scope_tick(fx);
            if (!was && g_scoped) { in_at = f; mode_in = g_sr_mode; }
            if (was && !g_scoped) out_at = f;
        }
        // a short jump (3 frames over) must not switch
        int blip = 0; for (int f = 0; f < 20; f++) { scope_tick(f >= 5 && f < 8 ? 1.3f : 1.0f); blip |= g_scoped; }
        printf("  scoped: in at frame %d (DLSS %s), out at %d (DLSS %s), a 3-frame jump %s\n", in_at,
               mode_in >= 0 ? SR_KEYS[mode_in] : "-", out_at, SR_KEYS[g_sr_mode], blip ? "switched" : "kept");
        CHECK(in_at == 15 && mode_in == 2 && out_at == 44 && g_sr_mode == 2 && !blip, "scoped");
        g_sr_mode = 0; g_sr_want = 0; g_fx_min = 1e9f;
    }
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    CHECK(SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, NULL, &ctx)), "device");
    IDXGIFactory *fac;
    CHECK(SUCCEEDED(CreateDXGIFactory(&iid_factory, (void **)&fac)), "factory");
    ID3D11DeviceContext *def;   // a worker thread's deferred context (one empty command list per frame)
    CHECK(SUCCEEDED(ID3D11Device_CreateDeferredContext(dev, 0, &def)), "deferred context");
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"bptest";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, L"bptest", L"", WS_POPUP, 0, 0, 320, 180, NULL, NULL, wc.hInstance, NULL);
    DXGI_SWAP_CHAIN_DESC scd = {{320, 180, {0, 1}, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0}, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, 1,
                                hwnd, TRUE, DXGI_SWAP_EFFECT_DISCARD, 0};
    IDXGISwapChain *sc;
    CHECK(SUCCEEDED(IDXGIFactory_CreateSwapChain(fac, (IUnknown *)dev, &scd, &sc)), "swapchain");
#ifndef NOPROBE
    CHECK(g_sc == sc, "swapchain not seen");
#endif
    ID3D11Texture2D *bb, *scene, *ds;
    IDXGISwapChain_GetBuffer(sc, 0, &iid_tex2d, (void **)&bb);
    D3D11_TEXTURE2D_DESC td = {320, 180, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &scene);
    td.Format = DXGI_FORMAT_R24G8_TYPELESS; td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &ds);
    ID3D11RenderTargetView *bbv, *scv;
    ID3D11DepthStencilView *dsv;
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)bb, NULL, &bbv);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)scene, NULL, &scv);
    D3D11_DEPTH_STENCIL_VIEW_DESC dvd = {DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_DSV_DIMENSION_TEXTURE2D, 0, {{0}}};
    ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)ds, &dvd, &dsv);
    D3D11_BUFFER_DESC bd = {560, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    ID3D11Buffer *cam, *other, *vb;
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &cam);
    bd.ByteWidth = 64;
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &other);
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &vb);
    // real shaders and an index buffer: draws with nothing bound hung the GPU on the test PC (device hung after a few frames)
    static const char hlsl[] = "float4 vs(uint i : SV_VertexID) : SV_Position { return float4(0.2 + 0.1 * (i & 1), 0.2 + 0.1 * (i >> 1), 0.5, 1); }\n"
                               "float4 ps() : SV_Target { return float4(0, 1, 0, 1); }\n";
    typedef HRESULT(WINAPI * comp_fn)(LPCVOID, SIZE_T, LPCSTR, const void *, void *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
    comp_fn comp = (comp_fn)(void *)GetProcAddress(LoadLibraryExA("d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32), "D3DCompile");
    ID3DBlob *vsb, *psb;
    CHECK(comp && SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "vs", "vs_5_0", 0, 0, &vsb, NULL)) &&
          SUCCEEDED(comp(hlsl, sizeof hlsl - 1, "t", NULL, NULL, "ps", "ps_5_0", 0, 0, &psb, NULL)), "shader compile");
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &vs);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &ps);
    unsigned short idx[3] = {0, 1, 2};
    D3D11_BUFFER_DESC ibd = {sizeof idx, D3D11_USAGE_IMMUTABLE, D3D11_BIND_INDEX_BUFFER, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA isd = {idx, 0, 0};
    ID3D11Buffer *ib;
    ID3D11Device_CreateBuffer(dev, &ibd, &isd, &ib);
    D3D11_VIEWPORT vp = {0, 0, 320, 180, 0, 1};

    for (int fr = 0; fr < 80; fr++) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);   // like the game's window
        if (fr == 10) {   // the user says "ready"
            wchar_t p[MAX_PATH];
            swprintf(p, MAX_PATH, L"%ls\\bridge_go.txt", dir);
            FILE *g = _wfopen(p, L"w");
            if (g) fclose(g);
        }
#ifndef NOPROBE
        if (fr == 5) {   // another mod hooks Draw and Present after the probe
            void **vt = *(void ***)ctx;
            f_d_orig = (d_fn)vt[SLOT(Draw)];
            patch_slot(&vt[SLOT(Draw)], (void *)f_d);
            vt = *(void ***)sc;
            void **sl = &vt[offsetof(IDXGISwapChainVtbl, Present) / sizeof(void *)];
            f_present_orig = *sl;
            patch_slot(sl, (void *)f_present);
        }
#endif
        D3D11_MAPPED_SUBRESOURCE m;
        float c[140] = {0};
        for (int i = 0; i < 16; i++) c[36 + i] = (float)(fr * 100 + i);   // view_projection at 144
        c[108] = 320; c[109] = 180;
        ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)cam, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
        memcpy(m.pData, c, sizeof c);
        D3D11_MAPPED_SUBRESOURCE vm;   // a vertex buffer mapped inside the camera's Map (Arma: 0-byte camera records)
        ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &vm);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)vb, 0);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)cam, 0);
        ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)other, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)other, 0);
        ID3D11CommandList *cl;
        if (SUCCEEDED(ID3D11DeviceContext_FinishCommandList(def, FALSE, &cl))) {
            ID3D11DeviceContext_ExecuteCommandList(ctx, cl, FALSE);
            ID3D11CommandList_Release(cl);
        }
        ID3D11Buffer *cbs[2] = {other, cam};   // the camera in slot 1: Arma's slot is unknown, so every slot is logged
        ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 2, cbs);
        ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
        ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_IASetIndexBuffer(ctx, ib, DXGI_FORMAT_R16_UINT, 0);
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &scv, dsv);   // the 3D scene
        ID3D11DeviceContext_ClearDepthStencilView(ctx, dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        ID3D11DeviceContext_DrawIndexed(ctx, 3, 0, 0);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &bbv, NULL);   // the scene into the back buffer
        float red[4] = {1, 0, 0, 1};
        ID3D11DeviceContext_ClearRenderTargetView(ctx, bbv, red);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &bbv, dsv);   // the UI on top
        ID3D11DeviceContext_DrawInstanced(ctx, 3, 1, 0, 0);
        IDXGISwapChain_Present(sc, 0, 0);
        HRESULT rr = ID3D11Device_GetDeviceRemovedReason(dev);
        CHECK(rr == S_OK, "device removed after frame %d: 0x%08lx", fr, rr);
    }

#ifndef NOPROBE
    // other mods' hooks: without the guards each of these recursed until the stack overflowed
    CHECK(f_d_calls && saw_left, "the other mod's Draw hook was not left alone (%u calls)", f_d_calls);
    real_present = r_present;
    r_present = loop_present;
    IDXGISwapChain_Present(sc, 0, 0);
    r_present = real_present;
    CHECK(g_nested == 1, "nested Present not skipped (%u)", g_nested);
    HWND h2 = CreateWindowExW(0, L"bptest", L"", WS_POPUP, 0, 0, 320, 180, NULL, NULL, wc.hInstance, NULL);
    scd.OutputWindow = h2;
    IDXGISwapChain *sc2;   // a settings change: a new swapchain must not make the probe hook Present again
    CHECK(SUCCEEDED(IDXGIFactory_CreateSwapChain(fac, (IUnknown *)dev, &scd, &sc2)) && g_sc == sc2, "second swapchain");
    unsigned before = g_presents;
    CHECK(SUCCEEDED(IDXGISwapChain_Present(sc2, 0, 0)) && g_presents == before + 1 && g_nested == 1,
          "Present after the second swapchain (nested %u: hooked again over the other mod's, every frame dropped)", g_nested);
    // the other creation path: D3D11CreateDeviceAndSwapChain hands its swapchain to the probe; the first device stays
    HWND h3 = CreateWindowExW(0, L"bptest", L"", WS_POPUP, 0, 0, 320, 180, NULL, NULL, wc.hInstance, NULL);
    scd.OutputWindow = h3;
    IDXGISwapChain *sc3;
    ID3D11Device *dev3;
    CHECK(SUCCEEDED(D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &scd, &sc3, &dev3,
                                                  NULL, NULL)) && g_sc == sc3 && g_creates == 2 && g_dev == dev,
          "D3D11CreateDeviceAndSwapChain (swapchain %d, creates %d)", g_sc == sc3, g_creates);
    before = g_presents;
    CHECK(SUCCEEDED(IDXGISwapChain_Present(sc3, 0, 0)) && g_presents == before + 1, "Present on the third swapchain not seen");
#endif

    // the capture
    wchar_t p[MAX_PATH];
    swprintf(p, MAX_PATH, L"%ls\\bridge_capture_1.txt", dir);
    FILE *f = _wfopen(p, L"r");
    CHECK(f, "no capture file");
    static char txt[1 << 16];
    size_t n = fread(txt, 1, sizeof txt - 1, f);
    txt[n] = 0;
    fclose(f);
    fputs(txt, stdout);
    CHECK(strstr(txt, "swapchain 320x180 format 28 buffers 1 swap effect 0"), "swapchain description");
    CHECK(strstr(txt, "rt0 [BACKBUFFER 320x180 f28"), "back buffer target");
    CHECK(strstr(txt, "depth [320x180 f44"), "R24G8 depth");
    CHECK(strstr(txt, "clear depth [320x180 f44"), "depth clear");
    CHECK(strstr(txt, "back buffer dump 00 (after draw 1 into the back buffer, draws so far 3)"), "dump after the scene copy");
    CHECK(strstr(txt, "back buffer dump 01 (after draw 1 into the back buffer, draws so far 4)"), "dump after the UI draw");
    CHECK(strstr(txt, "back buffer dump 02 (at Present)"), "dump at Present");
    CHECK(strstr(txt, "cb write map") && strstr(txt, " 560 bytes (game +0x") && strstr(txt, " 64 bytes (game +0x"), "camera write");
    CHECK(strstr(txt, "VS cb0 = @") && strstr(txt, "(64 bytes)") && strstr(txt, "VS cb1 = @") && strstr(txt, "(560 bytes)"), "VS cb binds");
    CHECK(strstr(txt, "ExecuteCommandList (game +0x"), "ExecuteCommandList");
    CHECK(strstr(txt, "end of captured frame: 4 draws, 3 target changes"), "draw / target counts");
    CHECK(strstr(txt, "(game +0x") && !strstr(txt, "(game +0x0 +0x0 +0x0)"), "game callers");
    swprintf(p, MAX_PATH, L"%ls\\bridge_bb_1_00.raw", dir);
    f = _wfopen(p, L"rb");
    CHECK(f, "no dump file");
    unsigned hdr[3], px;
    fread(hdr, 4, 3, f);
    fread(&px, 4, 1, f);
    fclose(f);
    CHECK(hdr[0] == 160 && hdr[1] == 90 && hdr[2] == 28 && px == 0xFF0000FFu, "dump content (%u %u %u %08x)", hdr[0], hdr[1], hdr[2], px);
    // constant-buffer records: 4 frames x (camera 560 + other 64), the camera's with this frame's matrix
    swprintf(p, MAX_PATH, L"%ls\\bridge_camera_1.bin", dir);
    f = _wfopen(p, L"rb");
    CHECK(f, "no camera file");
    unsigned rec[8], nrec = 0, ncam = 0, bad = 0;
    float data[1024];
    while (fread(rec, 4, 8, f) == 8 && rec[4] <= sizeof data && fread(data, 1, rec[4], f) == rec[4]) {
        nrec++;
        if (rec[0] != 0x43414D32u || rec[5] == 0) bad++;
        if (rec[4] == 560) {
            ncam++;
            if (data[36] != (float)(rec[1] * 100) || data[51] != data[36] + 15) bad++;
        } else if (rec[4] != 64) bad++;
    }
    fclose(f);
    CHECK(nrec == 8 && ncam == 4 && !bad, "cb records %u, camera %u, bad %u", nrec, ncam, bad);
    bp_report();
    printf("all bridge probe tests passed\n");
    return 0;
}
