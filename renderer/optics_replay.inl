// Capture the scene at render resolution and redraw the gun and lens for their consumers.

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
static int lr_unavailable;
static int lr_load(ID3D11DeviceContext *c, ID3D11ShaderResourceView *src) {
    if(lr_unavailable || !g_lr_rtv)return 0;   // src's texels into g_lr, 1:1
    if (!g_lrl_vs) {
        pD3DCompile comp=fgb_compile;
        ID3D11VertexShader *vertex=NULL;
        ID3D11PixelShader *pixel=NULL;
        ID3DBlob *vb = NULL, *pb = NULL;
        if (comp && SUCCEEDED(comp(scaled_src, sizeof scaled_src - 1, "lr", NULL, NULL, "vs", "vs_5_0", 0, 0, &vb, NULL)) &&
            SUCCEEDED(comp(scaled_src, sizeof scaled_src - 1, "lr", NULL, NULL, "ps", "ps_5_0", 0, 0, &pb, NULL))) {
            ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &vertex);
            ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &pixel);
        }
        if (vb) ID3D10Blob_Release(vb);
        if (pb) ID3D10Blob_Release(pb);
        if(!vertex || !pixel){
            if(vertex)ID3D11VertexShader_Release(vertex);
            if(pixel)ID3D11PixelShader_Release(pixel);
            lr_unavailable=1;
            g_log("frame bridge: color conversion unavailable, using point-sampled redraw");
            return 0;
        }
        g_lrl_vs=vertex;g_lrl_ps=pixel;
    }
    ID3D11RenderTargetView *rtv[8] = {0}; ID3D11DepthStencilView *dsv = NULL;
    D3D11_VIEWPORT vp[16]; UINT nvp = 16;
    ID3D11VertexShader *vs = NULL; ID3D11PixelShader *ps = NULL; ID3D11InputLayout *il = NULL; D3D11_PRIMITIVE_TOPOLOGY topo;
    ID3D11ShaderResourceView *sv0 = NULL; ID3D11BlendState *bs = NULL; FLOAT bf[4]; UINT bm; ID3D11DepthStencilState *dss = NULL; UINT sref;
    ID3D11RasterizerState *rs = NULL; ID3D11GeometryShader *gs = NULL;
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, rtv, &dsv);
    ID3D11DeviceContext_RSGetViewports(c, &nvp, vp);
    ShaderLinks links;
    GET_LINKS(c,VS,vs);
    GET_LINKS(c,PS,ps);
    GET_LINKS(c,GS,gs);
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
    ORIG(vsset_fn, S_VSSET, c)(c, vs, LINKS(vs));DROP_LINKS(vs);
    c->lpVtbl->PSSetShader(c, ps, LINKS(ps));DROP_LINKS(ps);
    c->lpVtbl->GSSetShader(c, gs, LINKS(gs));DROP_LINKS(gs);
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
    return SUCCEEDED(ID3D11Device_GetDeviceRemovedReason(g_dev));
}
static int lr_copy_source(ID3D11DeviceContext *c) {   // 1: g_lr filled from the upscale draw's source
    ID3D11ShaderResourceView *sv[8] = {0};
    ID3D11DeviceContext_PSGetShaderResources(c, 0, 8, sv);
    D3D11_TEXTURE2D_DESC ld;
    ID3D11Texture2D_GetDesc(g_lr, &ld);
    int done = 0;
    struct {UINT w,h,fmt;} textures[8]={0};
    int loaded=0;
    for (int i = 0; i < 8; i++) {
        if (!sv[i]) continue;
        ID3D11Resource *r = NULL;
        D3D11_RESOURCE_DIMENSION dim;
        ID3D11ShaderResourceView_GetResource(sv[i], &r);
        ID3D11Resource_GetType(r, &dim);
        if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
            D3D11_TEXTURE2D_DESC d;
            ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r, &d);
            textures[i].w=d.Width;textures[i].h=d.Height;textures[i].fmt=d.Format;
            D3D11_SHADER_RESOURCE_VIEW_DESC v;
            ID3D11ShaderResourceView_GetDesc(sv[i],&v);
            UINT mip=v.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D?v.Texture2D.MostDetailedMip:UINT_MAX;
            int valid=mip<d.MipLevels && mip<32 && d.ArraySize==1 && d.SampleDesc.Count==1 &&
                (d.Width>>mip)==g_rw && (d.Height>>mip)==g_rh && g_rw==ld.Width && g_rh==ld.Height &&
                (fmt_family(v.Format) || v.Format==DXGI_FORMAT_R16G16B16A16_FLOAT ||
                 v.Format==DXGI_FORMAT_R11G11B10_FLOAT || v.Format==DXGI_FORMAT_R32G32B32A32_FLOAT);
            if(!done && valid && !g_lr_mode && fmt_family(d.Format) && fmt_family(d.Format)==fmt_family(ld.Format)){
                ID3D11DeviceContext_CopySubresourceRegion(c,(ID3D11Resource*)g_lr,0,0,0,0,r,mip,NULL);
                done=SUCCEEDED(ID3D11Device_GetDeviceRemovedReason(g_dev));
            }else if(!done && valid && (!g_lr_mode || g_lr_mode==3)){
                done=lr_load(c,sv[i]);
                loaded=done;
            }
        }
        ID3D11Resource_Release(r);
        ID3D11ShaderResourceView_Release(sv[i]);
    }
    if (g_lr_logged != g_lr_mode + 1 + 4 * (done+loaded)) {
        g_lr_logged = g_lr_mode + 1 + 4 * (done+loaded);
        char seen[400]="";
        for(int i=0;i<8;i++)if(textures[i].w)
            snprintf(seen+strlen(seen),sizeof seen-strlen(seen)," t%d %ux%u f%u",i,textures[i].w,textures[i].h,textures[i].fmt);
        g_log("frame bridge: below native, the upscale draw reads%s - the HUD-less input %s", seen[0] ? seen : " nothing",
              done ? (loaded ? "loaded 1:1 from its source" : "copied from its source") : g_lr_mode == 1 ? "drawn again (as before)"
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
    if (g_gl_frame != g_frame) {   // Clear only the targets used by this frame.
        g_gl_shared=g_motion_mode==MOTION_WORLD && g_lm_frame!=g_frame && fgb_share_near_replay();
        static const FLOAT zero[4] = {0};
        for (int i = 0; i < (g_gl_shared?1:2); i++) {
            ID3D11DeviceContext_ClearRenderTargetView(c, gun[i].rtv, zero);
            ID3D11DeviceContext_ClearDepthStencilView(c, gun[i].dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
        }
        g_gl_frame = g_frame;
    }
    if(which && g_gl_shared)return 0;
    s->nci = _countof(s->ci);
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, s->rtv, &s->dsv);
    ID3D11DeviceContext_PSGetShader(c, &s->ps, s->ci, &s->nci);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &s->dss, &s->sref);
    ID3D11DeviceContext_OMGetBlendState(c, &s->bs, s->bf, &s->bm);
    if (!gl_blend(c, s)) { wm_end(c, s); return 0; }
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, 1, &gun[which].rtv, gun[which].dsv, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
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
// Render and unjittered output white/black pairs for glass and reticle.
static void lm_end(ID3D11DeviceContext *c, WmSaved *s);
static int lm_begin(ID3D11DeviceContext *c, WmSaved *s, int which) {
    if (!g_lm_now) return 0;
    if(which==RENDER_WHITE && !optics_prepare(1)){g_lm_now=0;return 0;}
    if(which==OUTPUT_BLACK)g_lm_now=0;
    if (g_lm_frame != g_frame) {   // the frame's first: cleared (alpha 0: not drawn)
        static const FLOAT none[4] = {0};
        for (int i = 0; i < LENS_PASSES; i++) ID3D11DeviceContext_ClearRenderTargetView(c,lens_out[i].rtv,none);
        g_lm_frame = g_frame;
    }
    s->nci = _countof(s->ci);
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, s->rtv, &s->dsv);
    ID3D11DeviceContext_PSGetShader(c, &s->ps, s->ci, &s->nci);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &s->dss, &s->sref);
    ID3D11DeviceContext_OMGetBlendState(c, &s->bs, s->bf, &s->bm);
    ID3D11DeviceContext_PSGetShaderResources(c, (UINT)g_lens_slot, 1, &g_lm_saved);
    ID3D11DeviceContext_PSSetShaderResources(c, (UINT)g_lens_slot, 1, &lens_in[which&1].read);
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, 1, &lens_out[which].rtv, NULL, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetDepthStencilState(c, g_wm_dss, 0);
    // blended as the game blends (the reticle glass over the lens view: through white and black it leaves the world's
    // share; drawn unblended it overwrote the view - the reticle lost, the lens map wrong)
    g_lm_nvp = 0;
    if (!gl_blend(c, s)) { lm_end(c, s); return 0; }
    if (which >= OUTPUT_WHITE) {   // the output size, unjittered (as the gun layer's)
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
