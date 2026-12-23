// Motion recording, detail requests and history capture. No recording is necessary for rendering.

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
typedef HRESULT(STDMETHODCALLTYPE *cvs_fn)(ID3D11Device *, const void *, SIZE_T, ID3D11ClassLinkage *, ID3D11VertexShader **);
typedef HRESULT(STDMETHODCALLTYPE *cil_fn)(ID3D11Device *, const D3D11_INPUT_ELEMENT_DESC *, UINT, const void *, SIZE_T, ID3D11InputLayout **);
static cvs_fn r_cvs;
static cil_fn r_cil;
#include "../instance_layout.h"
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
static HRESULT STDMETHODCALLTYPE w_cvs(ID3D11Device *d, const void *bc, SIZE_T len, ID3D11ClassLinkage *cl, ID3D11VertexShader **out) {
    HRESULT hr = r_cvs(d, bc, len, cl, out);
    if (SUCCEEDED(hr) && out && *out && bc) {   // loader threads too
        unsigned long long sum = mc_sum(bc, len);
        om_vs_add(*out,bc,len,sum);
        wchar_t p[MAX_PATH];
        BRIDGE_PATH(p, L"%ls\\mvcap\\vs_%016llx.bin", g_dir, sum);
        if (g_mc && GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES) {
            FILE *f = _wfopen(p, L"wb");
            if (f) { fwrite(bc, 1, len, f); fclose(f); }
        }
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE w_cil(ID3D11Device *d, const D3D11_INPUT_ELEMENT_DESC *e, UINT n, const void *bc, SIZE_T len, ID3D11InputLayout **out) {
    HRESULT hr = r_cil(d, e, n, bc, len, out);
    if(SUCCEEDED(hr) && out && *out)publish_layout(*out,e,n);
    return hr;
}
// shortcut: hooked on the first device's table only (devices of one driver share it); hook each table if a capture shows no shaders
static void mc_device_hooks(ID3D11Device *dev) {   // the game's device, before it makes its shaders
    if (!(g_mc || g_live) || !dev || r_cvs) return;   // the per-object motion needs the shaders' bytecode too
    wchar_t p[MAX_PATH];
    BRIDGE_PATH(p, L"%ls\\mvcap", g_dir);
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
    McIl layout;
    McIl *l=lookup_layout(il,NULL,&layout)?&layout:NULL;
    if (g_lv_main) {   // the main view's: layouts, instance ranges, meshes, buffers its VS reads
        if (l && !mc_seen(il)) {   // LAYT
            unsigned char b[12 + 32 * 48];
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
static float g_om_reproj[16];
static int quick_left, quick_count, quick_frames;
#include "../capture_budget.h"
static int detail_active(void);
#include "../scene_history.h"
#include "../detail_capture.h"
static void quick_scene(ID3D11Resource *out);
static void mc_tex(ID3D11Resource *r, const wchar_t *name) {
    if(quick_left)detail_requested++;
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
    if(quick_left && !detail_room(&d))return;
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0; d.MipLevels = 1; d.ArraySize = 1;
    ID3D11Texture2D *st = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &st))) return;
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)st, 0, 0, 0, 0, r, 0, &box);
    wchar_t p[MAX_PATH];
    if(quick_left){
        if(!detail_enqueue(st,&d,name))ID3D11Texture2D_Release(st);
        return;
    }
    if(!BRIDGE_PATH(p,L"%ls\\mvcap\\cap_%d_%ls.raw",g_dir,g_mc_k,name)){
        ID3D11Texture2D_Release(st);return;
    }
    if(g_mc_probe && g_mc_npend<512){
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
    BRIDGE_PATH(cn, L"colour_f%d", g_mc_fi);
    mc_tex(input, cn);
}
static void mc_hudless(ID3D11Resource *out, const ProjKey *k, const float vp[16]) {   // out: the back buffer, DLSS's output in it
    if(record_enabled)history_scene(out,k);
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
    BRIDGE_PATH(on, L"out_f%d", g_mc_fi);
    if (out) mc_tex(out, on);
    ID3D11Texture2D *mv = fgb_mv_texture();
    { wchar_t dn[16], vn[16]; BRIDGE_PATH(dn, L"depth_f%d", g_mc_fi); BRIDGE_PATH(vn, L"mv_f%d", g_mc_fi);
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
        BRIDGE_PATH(fp, L"%ls\\scope_fill.txt", g_dir); FILE *ff = _wfopen(fp, L"r");
        if (ff) { if (fscanf(ff, "%d", &fm) != 1) fm = 2; fclose(ff); }
        static int fill_last = -1; if (fm != fill_last) { fill_last = fm; fgb_set_fill_mode(fm); g_log("reticle fill outline: mode %d", fm); } } }
}
static void mc_frame(void) {
    if (!g_mc) return;
    if (g_mcf) {
        // the final picture at Present (with Arma's UI): what frame generation gets next to the HUD-less one (out_f<i>) -
        // anything but the UI that differs between them is laid over its in-between frames unmoved (DLSS_LOG 53)
        ID3D11Resource *bb = backbuffer();
        if (bb) { wchar_t fn[16]; BRIDGE_PATH(fn, L"final_f%d", g_mc_fi); mc_tex(bb, fn); ID3D11Resource_Release(bb); }
        {   // the gun layer at the render and output sizes (colour, alpha = coverage) and what DLSS got (the glass filled)
            static const wchar_t *gn[2] = {L"glr", L"glo"};
            for (int i = 0; i < 2; i++) if (gun[i].color && g_gl_frame + 1 == g_frame) { wchar_t gf[16]; BRIDGE_PATH(gf, L"%ls_f%d", gn[i], g_mc_fi); mc_tex((ID3D11Resource *)gun[i].color, gf); }
            static const wchar_t *dn2[2] = {L"gldr", L"gldo"};
            for (int i = 0; i < 2; i++) if (gun[i].depth && g_gl_frame + 1 == g_frame) { wchar_t gf[16]; BRIDGE_PATH(gf, L"%ls_f%d", dn2[i], g_mc_fi); mc_tex((ID3D11Resource *)gun[i].depth, gf); }
            if (g_wm && g_wm_draws) { wchar_t wf[16]; BRIDGE_PATH(wf, L"wm_f%d", g_mc_fi); mc_tex((ID3D11Resource *)g_wm, wf); }
            // the world's depth before the gun (behind a scope's glass: the world it shows - RHS 3D moves the camera onto the scope)
            if (g_wdp && g_wdp_frame + 1 == g_frame) { wchar_t df[16]; BRIDGE_PATH(df, L"wdp_f%d", g_mc_fi); mc_tex((ID3D11Resource *)g_wdp, df); }
            ID3D11Texture2D *so = fgb_previous_sr();
            if (so) { wchar_t sf[16]; BRIDGE_PATH(sf, L"sr_f%d", g_mc_fi); mc_tex((ID3D11Resource *)so, sf); }
            ID3D11Texture2D *dzt = fgb_depth_tex();   // the depth DLSS got (behind a scope glass: the world's)
            if (dzt) { wchar_t zf[16]; BRIDGE_PATH(zf, L"dz_f%d", g_mc_fi); mc_tex((ID3D11Resource *)dzt, zf); }
            ID3D11Texture2D *rx = fgb_react_tex();   // FSR's reactive mask (the scope glass at 0.9 under FSR)
            if (rx) { wchar_t rf[16]; BRIDGE_PATH(rf, L"react_f%d", g_mc_fi); mc_tex((ID3D11Resource *)rx, rf); }
            ID3D11Texture2D *di = fgb_dlss_in();
            if (di) { wchar_t dn[16]; BRIDGE_PATH(dn, L"din_f%d", g_mc_fi); mc_tex((ID3D11Resource *)di, dn); }
        }
        ID3D11Texture2D *ut = fgb_ui_tex();   // frame generation's UI layer (DLSS_LOG 60)
        if (ut) { wchar_t un[16]; BRIDGE_PATH(un, L"ui_f%d", g_mc_fi); mc_tex((ID3D11Resource *)ut, un); }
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
        BRIDGE_PATH(p, L"%ls\\motioncap_run.txt", g_dir);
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
                BRIDGE_PATH(p, L"%ls\\mvcap\\mesh.bin", g_dir);
                g_mcmesh = _wfopen(p, L"wb");
            }
        }
    }
    if (g_mc_left) {
        wchar_t p[MAX_PATH];
        BRIDGE_PATH(p, L"%ls\\mvcap\\cap_%d_f%d.bin", g_dir, g_mc_k, ++g_mc_fi);
        g_mcf = _wfopen(p, L"wb");
        g_mc_nwf = 0;
        BRIDGE_PATH(p, L"%ls\\mvcap\\cap_%d_draws_f%d.txt", g_dir, g_mc_k, g_mc_fi);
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
