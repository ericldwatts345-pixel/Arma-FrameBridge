// Reticle fill, foreground restoration and scene recovery on the game device.

// The gun layer (DLSS_LOG 63): DLSS and frame generation leave the gun alone. bridgeprobe.c redraws every camera-locked
// draw but the lens and the glass at the render size (as the game, jittered) and at the output size (unjittered), HDR.
// Laid over DLSS's output and into the UI layer (frame generation pastes it as it is): where the output-size gun is,
// Arma's own finished gun (the HUD-less input at the render size, its jitter undone, only the gun's pixels, the same
// surface as the output pixel) times the detail the output size adds over its own 3x3 average, through Arma's local
// tone curve (measured from its finished gun against the render-size HDR). Arma's post-processing stays Arma's.
static ID3D11ShaderResourceView *g_gl_in[4], *g_gl_hud_srv;
static unsigned g_gl_frame = ~0u, g_gl_frames;
// the scope lens over white and black (bridgeprobe.c): [0] [1] render size, [2] [3] output size
static ID3D11ShaderResourceView *g_lr_in[4]; static unsigned g_lr_frame = ~0u;
static ID3D11PixelShader *g_lr_ps; static ID3D11BlendState *g_lr_bs_mul, *g_lr_bs_ui;
static int g_gl_fail;
static ID3D11VertexShader *g_gl_vs; static ID3D11PixelShader *g_gl_ps; static ID3D11Buffer *g_gl_cb;
static ID3D11BlendState *g_gl_bs; static ID3D11RasterizerState *g_gl_rs; static ID3D11DepthStencilState *g_gl_dss;
static ID3D11ComputeShader *g_gli_cs,*g_single_cs; static ID3D11Texture2D *g_gli_tmp; static unsigned g_gl_react_frames; static ID3D11UnorderedAccessView *g_gli_uav;
static ID3D11Texture2D *g_gl_orig; static ID3D11ShaderResourceView *g_gl_orig_srv; static unsigned g_gl_orig_n = ~0u;   // Arma's picture before the fill
// while scoped, the lens (a see-through glass of the gun layer: its alpha up to 1) in the UI layer too, as the finished
// picture shows it: frame generation pastes the UI layer over its in-between frames as the next real frame has it, and
// the scope's ring and reticle were in it while the world through the lens was interpolated - half a frame behind: with
// the rifle's sway (0.7-1 px a frame, the probe) they shook against each other (in game, only with frame generation)
static ID3D11PixelShader *g_lp_ps; static ID3D11Texture2D *g_lp_bb; static ID3D11ShaderResourceView *g_lp_srv; static int g_lp_fail;
static int gl_init(void) {
    pD3DCompile comp=fgb_compile;
    ID3DBlob *vb = NULL, *pb = NULL;
    D3D11_BLEND_DESC bd = {0};   // premultiplied over: the gun (alpha 1) replaces, a glass by its coverage (the UI layer's alpha too)
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_RASTERIZER_DESC rsd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, FALSE};
    D3D11_DEPTH_STENCIL_DESC dd = {0};
    D3D11_BUFFER_DESC kd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    int ok = comp && SUCCEEDED(comp(gl_src, strlen(gl_src), "fgbgl", NULL, NULL, "vs", "vs_5_0", 0, 0, &vb, NULL)) &&
             SUCCEEDED(comp(gl_src, strlen(gl_src), "fgbgl", NULL, NULL, "ps", "ps_5_0", 0, 0, &pb, NULL)) &&
             SUCCEEDED(ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &g_gl_vs)) &&
             SUCCEEDED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_gl_ps)) &&
             SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &kd, NULL, &g_gl_cb)) &&
             SUCCEEDED(ID3D11Device_CreateBlendState(g_dev, &bd, &g_gl_bs)) &&
             SUCCEEDED(ID3D11Device_CreateRasterizerState(g_dev, &rsd, &g_gl_rs)) &&
             SUCCEEDED(ID3D11Device_CreateDepthStencilState(g_dev, &dd, &g_gl_dss)) &&
             SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_hud, NULL, &g_gl_hud_srv)) &&
             scene_depth_view();
    if (pb) { ID3D10Blob_Release(pb); pb = NULL; }
    if (ok) {   // the lens's reticle: the output multiplied (colour x src), the UI layer black with coverage
        D3D11_BLEND_DESC m = {0}, u = {0};
        m.RenderTarget[0].BlendEnable = TRUE;
        m.RenderTarget[0].SrcBlend = D3D11_BLEND_ZERO; m.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_COLOR; m.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        m.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO; m.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; m.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        m.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        u = m;
        u.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        u.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; u.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        if (!(SUCCEEDED(comp(lr_src, strlen(lr_src), "fgblr", NULL, NULL, "ps", "ps_5_0", 0, 0, &pb, NULL)) &&
              SUCCEEDED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_lr_ps)) &&
              SUCCEEDED(ID3D11Device_CreateBlendState(g_dev, &m, &g_lr_bs_mul)) && SUCCEEDED(ID3D11Device_CreateBlendState(g_dev, &u, &g_lr_bs_ui)))) {
            g_lr_ps = NULL;
            g_log("frame bridge: a scope lens's reticle over DLSS NOT built");
        }
    }
    if (vb) ID3D10Blob_Release(vb);
    if (pb) ID3D10Blob_Release(pb);
    if (ok) {   // the fill (a typed UAV of the HUD-less format; without one the glass stays in what DLSS gets)
        D3D11_TEXTURE2D_DESC hd;
        ID3D11Texture2D_GetDesc(g_hud, &hd);
        UINT fs = 0;
        ID3D11Device_CheckFormatSupport(g_dev, hd.Format, &fs);
        D3D11_TEXTURE2D_DESC td = {hd.Width, hd.Height, 1, 1, hd.Format, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, 0},
                             od = {hd.Width, hd.Height, 1, 1, hd.Format, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        // Keep the original available to the weapon composite. If the
        // shared color cannot be a UAV, use a private destination instead.
        if((fs&D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) &&
           world_compute("fgbgli",gli_src,"cs",0,&g_gli_cs) &&
           SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&od,NULL,&g_gl_orig)) &&
           SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)g_gl_orig,NULL,&g_gl_orig_srv))){
            if(!(hd.BindFlags&D3D11_BIND_UNORDERED_ACCESS) ||
               FAILED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)g_hud,NULL,&g_gli_uav))){
                if(SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&td,NULL,&g_gli_tmp)))
                    ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)g_gli_tmp,NULL,&g_gli_uav);
            }
        }
        if(!g_gli_uav){
            FGB_DROP(g_gli_cs);FGB_DROP(g_gl_orig_srv);FGB_DROP(g_gl_orig);FGB_DROP(g_gli_tmp);
            g_log("frame bridge: scope fill unavailable, preserving original color (format %u)",hd.Format);
        }else world_compute("fgbgli",gli_src,"singleFrame",0,&g_single_cs);
    }
    g_log("frame bridge: gun layer composite %s", ok ? "ready" : "NOT built");
    return ok;
}
void fgb_gun_layer(ID3D11ShaderResourceView *cr, ID3D11ShaderResourceView *dr, ID3D11ShaderResourceView *co, ID3D11ShaderResourceView *dout) {
    g_gl_in[0] = cr; g_gl_in[1] = dr; g_gl_in[2] = co; g_gl_in[3] = dout; g_gl_frame = g_n;
}
unsigned fgb_gun_layer_frames(void) { unsigned n = g_gl_frames; g_gl_frames = 0; return n; }
void fgb_lens_layer(ID3D11ShaderResourceView *w1r, ID3D11ShaderResourceView *w0r, ID3D11ShaderResourceView *w1o, ID3D11ShaderResourceView *w0o) {
    g_lr_in[0] = w1r; g_lr_in[1] = w0r; g_lr_in[2] = w1o; g_lr_in[3] = w0o; g_lr_frame = g_n;
}
// aiming through a scope (bridgeprobe.c's scope_tick). The lens's motion was measured from its picture while scoped
// (block matching, DLSS_LOG 66): removed - it cost frame rate and the scope still swam under DLSS
static int g_scoped;
void fgb_set_scoped(int on) { g_scoped = on; }
void fgb_set_fill_mode(int m) { g_fill_mode = m < 0 || m > 2 ? 2 : m; }
// before DLSS / FSR: the glass's opaque part out of the HUD-less input (the game's compute bindings put back)
static unsigned g_sky_passes;
unsigned fgb_sky_passes(void) { return g_sky_passes; }
static ID3D11ShaderResourceView *early_rgb, *early_z;
static unsigned early_n = ~0u, separated_n = ~0u;
void fgb_background(ID3D11ShaderResourceView *rgb, ID3D11ShaderResourceView *z) {
    early_rgb=rgb; early_z=z; early_n=g_n;
}
static ID3D11Texture2D *gun_history;
static ID3D11ShaderResourceView *gun_history_srv;
static unsigned gun_history_n;
static int gun_history_valid;
static ID3D11Resource *gun_history_source(void) {
    ID3D11Resource *src=NULL;
    ID3D11ShaderResourceView_GetResource(g_gl_in[2],&src);
    if (!src) return NULL;
    static int failed;
    if (!gun_history && !failed) {
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src,&d);
        d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&gun_history)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource *)gun_history,NULL,&gun_history_srv))) {
            failed=1;
            if (gun_history) { ID3D11Texture2D_Release(gun_history); gun_history=NULL; }
            g_log("World: weapon history unavailable, keeping opaque motion stationary");
        }
    }
    return src;
}
#include "sight.inl"
// The vector callback decides which layers are current. Choose the
// destination only after that decision. The shared handle stays stable.
static void scene_color(ID3D11Resource *input,UINT rw,UINT rh,float jx,float jy){
    sight.valid=0;
    int fill=(g_gl_frame==g_n || g_lr_frame==g_n) && !g_gl_fail;
    if(fill && !g_gl_ps && !gl_init())g_gl_fail=1;
    fill=fill && !g_gl_fail && g_gli_cs;
    int direct=fill && !g_gli_tmp;
    ID3D11Resource *first=(ID3D11Resource*)(direct?g_gl_orig:g_hud);
    D3D11_BOX box={0,0,0,rw,rh,1};
    if(input!=first){
        ID3D11DeviceContext_CopySubresourceRegion(g_ctx,first,0,0,0,0,input,0,&box);
        jit_edge_fill(g_ctx,first,input,rw,rh,jx,jy);
    }
    if(!fill)return;
    work.glass++;work.direct+=direct;
    ID3D11DeviceContext *c = g_ctx;
    int rm = g_sr && g_react_uav && fgb_sr_backend() == 2 && g_gl_frame == g_n;   // FSR: the scope glass in its reactive mask
    float k[4] = {(float)rw, (float)rh, rm ? 1.0f : 0.0f, (float)g_fill_mode};
    ID3D11DeviceContext_UpdateSubresource(c, (ID3D11Resource *)g_gl_cb, 0, NULL, k, 0, 0);
    ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
    ID3D11ShaderResourceView *osrv[14] = {0}; ID3D11UnorderedAccessView *ouav[4] = {0}; ID3D11Buffer *ocb[2] = {0};
    ID3D11DeviceContext_CSGetShader(c, &ocs, oci, &onci);
    ID3D11DeviceContext_CSGetShaderResources(c, 0, 14, osrv);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(c, 0, 4, ouav);
    ID3D11DeviceContext_CSGetConstantBuffers(c, 0, 2, ocb);
    int gl = g_gl_frame == g_n, lr = g_lr_frame == g_n;
    int sky = gl && g_world_filter && rw == g_w && rh == g_h && g_gl_in[2] && g_gl_in[3];
    if (sky) g_sky_passes++;
    int use = sky && invalid_depth_frame!=g_n && g_dcopy_srv && g_cb && g_mv_uav && g_d32_uav;
    if (use) separated_n=g_n;
    int background=use && early_n==g_n && early_z;
    ID3D11Resource *source=use && !cabin_camera() ? gun_history_source() : NULL;
    ID3D11ShaderResourceView *field=use && prior_valid && hand.valid && hand.frame==g_n && !g_reset_next && !discontinuity ? hand.view : NULL;
    ID3D11ShaderResourceView *in[14] = {direct?g_gl_orig_srv:g_gl_hud_srv, gl ? g_gl_in[0] : NULL, gl ? g_gl_in[1] : NULL, use ? g_dcopy_srv : g_gl_d32_srv, lr ? g_lr_in[0] : NULL, lr ? g_lr_in[1] : NULL,
        sky ? g_gl_in[2] : NULL, sky ? g_gl_in[3] : NULL, background ? early_rgb : NULL, background ? early_z : NULL,
        source && !g_reset_next && !discontinuity && gun_history_valid && gun_history_n+1==g_n ? gun_history_srv : NULL,field,use && prior_valid ? prior_depth_srv : NULL,
        use?cabin_fit():NULL};
    // Missing reference -> retain geometry fallback, omit all three
    // barriers and both group searches. Never match unseeded history.
    int single=(!in[6] || !in[10]) && g_single_cs;
    work.quick+=single;
    ID3D11DeviceContext_CSSetShader(c,single?g_single_cs:g_gli_cs,NULL,0);
    ID3D11DeviceContext_CSSetShaderResources(c, 0, 14, in);
    ID3D11UnorderedAccessView *uv[4] = {g_gli_uav, rm ? g_react_uav : NULL, use ? g_d32_uav : NULL, use ? g_mv_uav : NULL};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c, 0, 4, uv, NULL);
    ID3D11Buffer *cb[2]={g_gl_cb,use ? g_cb : NULL};
    ID3D11DeviceContext_CSSetConstantBuffers(c, 0, 2, cb);
    ID3D11DeviceContext_Dispatch(c, (rw + 7) / 8, (rh + 7) / 8, 1);
    if (rm) { g_react_frame = g_n; g_gl_react_frames++; }   // the mask holds this frame's glass (kept for the helper)
    ID3D11ShaderResourceView *nsrv[14] = {0}; ID3D11UnorderedAccessView *nuav[4] = {0};
    ID3D11DeviceContext_CSSetShaderResources(c, 0, 14, nsrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c, 0, 4, nuav, NULL);
    if(sky && g_sr && !lr && !cabin_camera() && g_h>=720 && g_h<=3600 && g_w>=g_h && g_gl_in[0])
        sight_extract(in[0],rm);
    if (source) {
        if (gun_history) {
            ID3D11DeviceContext_CopyResource(c,(ID3D11Resource *)gun_history,source);
            gun_history_n=g_n; gun_history_valid=1;
        }
        ID3D11Resource_Release(source);
    }
    if(!direct){
        ID3D11DeviceContext_CopySubresourceRegion(c,(ID3D11Resource*)g_gl_orig,0,0,0,0,(ID3D11Resource*)g_hud,0,&box);
        ID3D11DeviceContext_CopySubresourceRegion(c,(ID3D11Resource*)g_hud,0,0,0,0,(ID3D11Resource*)g_gli_tmp,0,&box);
    }
    g_gl_orig_n=g_n;
    ID3D11DeviceContext_CSSetShader(c, ocs, onci ? oci : NULL, onci);
    ID3D11DeviceContext_CSSetShaderResources(c, 0, 14, osrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c, 0, 4, ouav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(c, 0, 2, ocb);
    if (ocs) ID3D11ComputeShader_Release(ocs);
    for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
    for (int i = 0; i < 14; i++) if (osrv[i]) ID3D11ShaderResourceView_Release(osrv[i]);
    for (int i = 0; i < 4; i++) if (ouav[i]) ID3D11UnorderedAccessView_Release(ouav[i]);
    for (int i=0;i<2;i++) if (ocb[i]) ID3D11Buffer_Release(ocb[i]);
}
// a full-screen draw of ps into each target with its blend state (inputs t0.., constants k); the game's state put back
static void fs_draw(ID3D11RenderTargetView *const *t, ID3D11BlendState *const *tb, int nt, ID3D11PixelShader *pso,
                    ID3D11ShaderResourceView *const *in, int nin, const float k[4]) {
    ID3D11DeviceContext *c = g_ctx;
    ID3D11DeviceContext_UpdateSubresource(c, (ID3D11Resource *)g_gl_cb, 0, NULL, k, 0, 0);
    ID3D11RenderTargetView *rtv[8] = {0}; ID3D11DepthStencilView *dsv = NULL;
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, rtv, &dsv);
    D3D11_VIEWPORT vp[16]; UINT nvp = 16;
    ID3D11DeviceContext_RSGetViewports(c, &nvp, vp);
    ID3D11RasterizerState *rs = NULL; ID3D11DepthStencilState *dss = NULL; UINT sref = 0; ID3D11BlendState *bs = NULL; FLOAT bf[4]; UINT bm;
    ID3D11VertexShader *vs = NULL; ID3D11PixelShader *ps = NULL; ID3D11GeometryShader *gs = NULL; ID3D11HullShader *hs = NULL; ID3D11DomainShader *ds = NULL;
    ID3D11InputLayout *il = NULL; D3D11_PRIMITIVE_TOPOLOGY topo; ID3D11ShaderResourceView *srv[9] = {0}; ID3D11Buffer *pcb = NULL;
    ID3D11DeviceContext_RSGetState(c, &rs);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &dss, &sref);
    ID3D11DeviceContext_OMGetBlendState(c, &bs, bf, &bm);
    ShaderLinks links;
    OutputPrefix prefix=save_outputs(c,rtv,1);
    GET_LINKS(c,VS,vs);
    GET_LINKS(c,PS,ps);
    GET_LINKS(c,GS,gs);
    GET_LINKS(c,HS,hs);
    GET_LINKS(c,DS,ds);
    ID3D11DeviceContext_IAGetInputLayout(c, &il);
    ID3D11DeviceContext_IAGetPrimitiveTopology(c, &topo);
    ID3D11DeviceContext_PSGetShaderResources(c, 0, 9, srv);
    ID3D11DeviceContext_PSGetConstantBuffers(c, 0, 1, &pcb);

    D3D11_VIEWPORT full = {0, 0, (float)g_w, (float)g_h, 0, 1};
    ID3D11ShaderResourceView *ns[9] = {0};
    for (int i = 0; i < nin && i < 9; i++) ns[i] = in[i];
    g_own_draw = 1;
    ID3D11DeviceContext_RSSetViewports(c, 1, &full);
    ID3D11DeviceContext_RSSetState(c, g_gl_rs);
    ID3D11DeviceContext_OMSetDepthStencilState(c, g_gl_dss, 0);
    ID3D11DeviceContext_VSSetShader(c, g_gl_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, pso, NULL, 0);
    ID3D11DeviceContext_GSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_HSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(c, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 9, ns);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 1, &g_gl_cb);
    for (int i = 0; i < nt; i++) {
        ID3D11DeviceContext_OMSetBlendState(c, tb[i], NULL, 0xFFFFFFFF);
        ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(c, 1, &t[i], NULL, D3D11_KEEP_UNORDERED_ACCESS_VIEWS,0,NULL,NULL);
        ID3D11DeviceContext_Draw(c, 3, 0);
    }
    g_own_draw = 0;

    UINT nrt = 0;
    for (UINT i = 0; i < 8; i++) if (rtv[i]) nrt = i + 1;
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(c, nrt, rtv, dsv, D3D11_KEEP_UNORDERED_ACCESS_VIEWS,0,NULL,NULL);
    ID3D11DeviceContext_RSSetViewports(c, nvp, vp);
    ID3D11DeviceContext_RSSetState(c, rs);
    ID3D11DeviceContext_OMSetDepthStencilState(c, dss, sref);
    ID3D11DeviceContext_OMSetBlendState(c, bs, bf, bm);
    restore_outputs(c,&prefix);
    c->lpVtbl->VSSetShader(c,vs,LINKS(vs));DROP_LINKS(vs);
    c->lpVtbl->PSSetShader(c,ps,LINKS(ps));DROP_LINKS(ps);
    c->lpVtbl->GSSetShader(c,gs,LINKS(gs));DROP_LINKS(gs);
    c->lpVtbl->HSSetShader(c,hs,LINKS(hs));DROP_LINKS(hs);
    c->lpVtbl->DSSetShader(c,ds,LINKS(ds));DROP_LINKS(ds);
    ID3D11DeviceContext_IASetInputLayout(c, il);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, topo);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 9, srv);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 1, &pcb);
#define REL(x) if (x) (x)->lpVtbl->Release(x)
    for (int i = 0; i < 8; i++) REL(rtv[i]);
    REL(dsv); REL(rs); REL(dss); REL(bs); REL(vs); REL(ps); REL(gs); REL(hs); REL(ds); REL(il); REL(pcb);
    for (int i = 0; i < 9; i++) REL(srv[i]);
#undef REL
}
static int gl_targets(ID3D11RenderTargetView *backbuffer,ID3D11RenderTargetView **t){
    int n=0;
    if(backbuffer)t[n++]=backbuffer;
    if(frame_ui)t[n++]=frame_ui;
    return n;
}
// this frame's gun layer over the back buffer (SR: DLSS's output there; NULL natively - the game drew the gun itself) and
// into the UI layer
static void gun_composite(ID3D11RenderTargetView *backbuffer, UINT rw, UINT rh, float jx, float jy) {
    if (g_gl_frame != g_n || g_gl_fail) return;
    if (!g_gl_ps && !gl_init()) { g_gl_fail = 1; return; }
    ID3D11RenderTargetView *t[2];
    int nt = gl_targets(backbuffer, t);
    if (!nt) return;
    ID3D11BlendState *tb[2] = {g_gl_bs, g_gl_bs};
    float k[4] = {(float)rw / g_w, (float)rh / g_h, jx, jy};
    // shortcut: without the fill (no typed UAV of the HUD-less format) both pictures are the one DLSS got - the glass
    // laid over the glass still in it (darker); every D3D11.0 GPU has typed UAVs of Arma's formats
    ID3D11ShaderResourceView *in[9] = {g_gl_orig_n == g_n ? g_gl_orig_srv : g_gl_hud_srv, g_gl_in[0], g_gl_in[1], g_gl_in[2], g_gl_in[3], separated_n == g_n ? g_dcopy_srv : g_gl_d32_srv, g_gl_hud_srv,
        backbuffer && sight.valid && sight.frame==g_n ? sight.light : NULL,cabin_pose()};
    fs_draw(t, tb, nt, g_gl_ps, in, 9, k);
    g_gl_frames++;
}
// a scope lens's reticle (DLSS_LOG 64), from the lens drawn over white and over black at the output size: how much of the
// world shows through each pixel against the most in its 9x9 (the lens's own shading cancels) - the output multiplied by
// it (the world DLSS made, darkened where the reticle is), the UI layer given black with the rest as coverage (frame
// generation pastes it)
static void lens_reticle(ID3D11RenderTargetView *backbuffer) {
    if (g_lr_frame != g_n || g_gl_fail) return;
    if (!g_gl_ps && !gl_init()) { g_gl_fail = 1; return; }
    if (!g_lr_ps) return;
    ID3D11RenderTargetView *t[2];
    int nt = gl_targets(backbuffer, t);
    if (!nt) return;
    ID3D11BlendState *tb[2] = {backbuffer ? g_lr_bs_mul : g_lr_bs_ui, g_lr_bs_ui};
    float k[4] = {0};
    fs_draw(t, tb, nt, g_lr_ps, g_lr_in + 2, 2, k);
}

static void weapon_layers(ID3D11Resource *backbuffer,UINT rw,UINT rh,float jx,float jy){
    // Share the view for just these two draws. fs_draw restores the game's
    // outputs; a view retained beyond this operation prevents ResizeBuffers.
    ID3D11RenderTargetView *target=NULL;
    if((g_gl_frame==g_n || g_lr_frame==g_n) && !g_gl_fail &&
       FAILED(ID3D11Device_CreateRenderTargetView(g_dev,backbuffer,NULL,&target)))target=NULL;
    gun_composite(target,rw,rh,jx,jy);
    lens_reticle(target);
    FGB_DROP(target);
}
static void lens_paste(ID3D11Resource *backbuffer) {
    if (!g_scoped || !backbuffer || !frame_ui || g_gl_frame != g_n || g_gl_fail || g_lp_fail || !g_gl_in[2]) return;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)backbuffer, &d);
    if (g_lp_bb) {
        D3D11_TEXTURE2D_DESC e;
        ID3D11Texture2D_GetDesc(g_lp_bb, &e);
        if (e.Width != d.Width || e.Height != d.Height || e.Format != d.Format) {
            ID3D11ShaderResourceView_Release(g_lp_srv); ID3D11Texture2D_Release(g_lp_bb); g_lp_srv = NULL; g_lp_bb = NULL;
        }
    }
    if (!g_lp_ps) {
        pD3DCompile comp=fgb_compile;
        ID3DBlob *pb = NULL;
        if (!comp || FAILED(comp(lp_src, strlen(lp_src), "fgblp", NULL, NULL, "ps", "ps_5_0", 0, 0, &pb, NULL)) ||
            FAILED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_lp_ps))) {
            g_lp_ps = NULL; g_lp_fail = 1; g_log("frame bridge: the scope lens in the UI layer NOT built");
        }
        if (pb) ID3D10Blob_Release(pb);
        if (g_lp_fail) return;
    }
    if (!g_lp_bb) {
        d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc.Count = 1; d.SampleDesc.Quality = 0; d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.CPUAccessFlags = 0; d.MiscFlags = 0;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &g_lp_bb)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_lp_bb, NULL, &g_lp_srv))) {
            if (g_lp_bb) ID3D11Texture2D_Release(g_lp_bb);
            g_lp_bb = NULL; g_lp_srv = NULL; g_lp_fail = 1; g_log("frame bridge: the scope lens in the UI layer: no copy of the back buffer"); return;
        }
    }
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_lp_bb, backbuffer);
    ID3D11RenderTargetView *t[1] = {frame_ui}; ID3D11BlendState *tb[1] = {g_gl_bs};
    ID3D11ShaderResourceView *in[3] = {g_gl_in[2], g_lp_srv, cabin_pose()};
    float k[4] = {0};
    fs_draw(t, tb, 1, g_lp_ps, in, 3, k);
}

static ID3D11ShaderResourceView *rider_labels(void);
static void recover_scene(UINT rw,UINT rh,float jx,float jy,int filter,int scale_fallback,int fallback) {
    float k[4] = {g_sharpness, jx, jy, (float)filter};
    if(scale_fallback){k[0]=0;k[1]=(float)rw;k[2]=(float)rh;k[3]=-1;}
    int track=filter && g_motion_srv && g_dcopy_srv && prior_valid && !fallback && sky_init();
    if(track){
        k[3]=(sky.valid && sky.frame+1==g_n && !discontinuity && !g_reset_next)?3:2;
        sky.frame=g_n;
    }
    sky.valid=track;
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)g_sharp_cb, 0, NULL, k, 0, 0);
    ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
    ID3D11ShaderResourceView *osrv[10] = {0}; ID3D11UnorderedAccessView *ouav[2] = {0}; ID3D11Buffer *ocb[2] = {0};
    ID3D11DeviceContext_CSGetShader(g_ctx, &ocs, oci, &onci);
    ID3D11DeviceContext_CSGetShaderResources(g_ctx, 0, 10, osrv);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(g_ctx, 0, 2, ouav);
    ID3D11DeviceContext_CSGetConstantBuffers(g_ctx, 0, 2, ocb);
    ID3D11ShaderResourceView *bias=filter && prior_valid && !fallback && g_dcopy_srv ? phase_measure() : NULL;
    ID3D11DeviceContext_CSSetShader(g_ctx, g_sharp_cs, NULL, 0);
    ID3D11ShaderResourceView *inputs[10] = {g_srout_srv[g_n % 2], (filter || scale_fallback) ? g_scene_srv : NULL,
        filter && g_gl_frame == g_n && !g_gl_fail ? g_gl_in[2] : NULL, filter ? g_motion_srv : NULL,
        track ? g_dcopy_srv : NULL, k[3]==3 ? sky.read[1-(g_n&1)] : NULL,bias,
        filter && prior_valid && !fallback?rider_labels():NULL,filter?cabin_pose():NULL,track?prior_depth_srv:NULL};
    ID3D11UnorderedAccessView *outputs[2]={g_sharp_uav,track?sky.write[g_n&1]:NULL};
    ID3D11Buffer *constants[2]={g_sharp_cb,track?g_cb:NULL};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 10, inputs);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, outputs, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 2, constants);
    ID3D11DeviceContext_Dispatch(g_ctx, (g_w + 7) / 8, (g_h + 7) / 8, 1);
    ID3D11ShaderResourceView *nsrv[10] = {0};
    ID3D11UnorderedAccessView *nuav[2] = {0};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 10, nsrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, nuav, NULL);
    ID3D11DeviceContext_CSSetShader(g_ctx, ocs, onci ? oci : NULL, onci);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 10, osrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, ouav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 2, ocb);
    if (ocs) ID3D11ComputeShader_Release(ocs);
    for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
    for (int i = 0; i < 10; i++) if (osrv[i]) ID3D11ShaderResourceView_Release(osrv[i]);
    for (int i=0;i<2;i++) {
        if(ouav[i])ID3D11UnorderedAccessView_Release(ouav[i]);
        if(ocb[i])ID3D11Buffer_Release(ocb[i]);
    }
}
