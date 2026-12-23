// Snapshot and restore the immediate context around mask and HUD draws.

static int wm_init(void) {
    pD3DCompile comp=fgb_compile;
    ID3DBlob *pb = NULL, *cb = NULL;
    D3D11_TEXTURE2D_DESC td = {g_live_w, g_live_h, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                               D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_DEPTH_STENCIL_DESC dsd = {0};   // depth and stencil off
    D3D11_BUFFER_DESC wcb = {96, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ID3D11Texture2D *mv = fgb_mv_texture();
    g_wm_ok = comp && mv && SUCCEEDED(comp(weapon_src, sizeof weapon_src - 1, "wm", NULL, NULL, "mask", "ps_5_0", 0, 0, &pb, NULL)) &&
              SUCCEEDED(comp(weapon_src, sizeof weapon_src - 1, "wm", NULL, NULL, "apply", "cs_5_0", 0, 0, &cb, NULL)) &&
              SUCCEEDED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_wm_ps)) &&
              (ID3D10Blob_Release(pb), pb = NULL, SUCCEEDED(comp(weapon_src, sizeof weapon_src - 1, "wm", NULL, NULL, "lensmask", "ps_5_0", 0, 0, &pb, NULL))) &&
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
    if (pb) ID3D10Blob_Release(pb);
    if (cb) ID3D10Blob_Release(cb);
    select_motion(g_motion_mode);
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
    g_lens_draws+=lens;
    g_gl_now=!lens && optics_prepare(0);
    g_lm_now=lens;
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
static struct {
    ID3D11Texture2D *copy;
    ID3D11DepthStencilView *view;
    DXGI_FORMAT texture,format;
    UINT w,h,flags;
    unsigned copies;
} ui_depth;
static void ui_depth_release(void){
    if(ui_depth.view)ID3D11DepthStencilView_Release(ui_depth.view);
    if(ui_depth.copy)ID3D11Texture2D_Release(ui_depth.copy);
    ui_depth.copy=NULL;ui_depth.view=NULL;
}
static int stencil_writes(D3D11_DEPTH_STENCILOP_DESC op){
    return op.StencilPassOp!=D3D11_STENCIL_OP_KEEP || op.StencilFailOp!=D3D11_STENCIL_OP_KEEP ||
           op.StencilDepthFailOp!=D3D11_STENCIL_OP_KEEP;
}
// Replay *before* the application draw. A private snapshot is needed only
// if a test can change depth or stencil. It preserves strict tests, stencil
// operations and order within the draw, even for self-overlapping geometry.
static int ui_replay_depth(ID3D11DeviceContext *c,const WmSaved *s,ID3D11DepthStencilView **replay){
    *replay=s->dsv;
    if(!s->dsv)return 1;
    D3D11_DEPTH_STENCIL_DESC state={.DepthEnable=TRUE,.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL};
    if(s->dss)ID3D11DepthStencilState_GetDesc(s->dss,&state);
    D3D11_DEPTH_STENCIL_VIEW_DESC v;
    ID3D11DepthStencilView_GetDesc(s->dsv,&v);
    int wz=state.DepthEnable && state.DepthWriteMask && !(v.Flags&D3D11_DSV_READ_ONLY_DEPTH);
    int ws=state.StencilEnable && state.StencilWriteMask && !(v.Flags&D3D11_DSV_READ_ONLY_STENCIL) &&
           (stencil_writes(state.FrontFace) || stencil_writes(state.BackFace));
    if(!wz && !ws)return 1;
    if(v.ViewDimension!=D3D11_DSV_DIMENSION_TEXTURE2D || v.Texture2D.MipSlice)return 0;
    ID3D11Resource *res=NULL;
    ID3D11DepthStencilView_GetResource(s->dsv,&res);
    if(!res)return 0;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D*)res,&d);
    int ok=d.SampleDesc.Count==1 && d.ArraySize==1 && d.MipLevels==1 &&
           d.Width==g_live_w && d.Height==g_live_h;
    if(ok && (!ui_depth.view || d.Width!=ui_depth.w || d.Height!=ui_depth.h ||
              d.Format!=ui_depth.texture || v.Format!=ui_depth.format || v.Flags!=ui_depth.flags)){
        ui_depth_release();
        d.Usage=D3D11_USAGE_DEFAULT;
        d.BindFlags=D3D11_BIND_DEPTH_STENCIL;
        d.MiscFlags=d.CPUAccessFlags=0;
        ok=SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&ui_depth.copy)) &&
           SUCCEEDED(ID3D11Device_CreateDepthStencilView(g_dev,(ID3D11Resource*)ui_depth.copy,&v,&ui_depth.view));
        if(ok){
            ui_depth.w=d.Width;ui_depth.h=d.Height;ui_depth.texture=d.Format;
            ui_depth.format=v.Format;ui_depth.flags=v.Flags;
        }else ui_depth_release();
    }
    if(ok){
        ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)ui_depth.copy,res);
        *replay=ui_depth.view;
        ui_depth.copies++;
    }
    ID3D11Resource_Release(res);
    return ok;
}
// Pixel-shader writes to arbitrary UAVs or another render target must not
// run twice. The helper will see the original complete color for this frame.
static int ui_other_outputs(ID3D11DeviceContext *c,const WmSaved *s){
    for(int i=1;i<8;i++)if(s->rtv[i])return 1;
    ID3D11UnorderedAccessView *uav[8];
    ID3D11DeviceContext_OMGetRenderTargetsAndUnorderedAccessViews(c,0,NULL,NULL,0,8,uav);
    int active=0;
    for(int i=0;i<8;i++)if(uav[i]){active=1;ID3D11UnorderedAccessView_Release(uav[i]);}
    return active;
}
static int ui_begin(ID3D11DeviceContext *c, WmSaved *s) {
    if (c != g_ctx || g_live_state != 1 || g_hud_frame != g_frame || !g_lv_bb) return 0;
    ID3D11RenderTargetView *ur = fgb_ui_rtv();
    if (!ur) return 0;
    s->nci = _countof(s->ci);
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, s->rtv, &s->dsv);
    ID3D11DeviceContext_PSGetShader(c, &s->ps, s->ci, &s->nci);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &s->dss, &s->sref);
    ID3D11DeviceContext_OMGetBlendState(c, &s->bs, s->bf, &s->bm);
    ID3D11DepthStencilView *replay=NULL;
    if(game_stream_output(c) || ui_other_outputs(c,s) || !ui_replay_depth(c,s,&replay)){
        fgb_ui_incomplete();wm_end(c,s);return 0;
    }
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
        if (k == 32 || FAILED(ID3D11Device_CreateBlendState(g_dev, &d, &ub))) { fgb_ui_incomplete();wm_end(c, s); return 0; }   // shortcut: 32 UI blend states
        g_uib[k].game = s->bs; g_uib[k].ui = ub; g_uib[k].opaque = opaque; g_nuib++;
        if (s->bs) ID3D11BlendState_AddRef(s->bs);   // held: the cache key must not be freed and reused
    }
    static const FLOAT one[4] = {1, 1, 1, 1};
    ORIG(omrtuav_fn, S_OMRTUAV, c)(c, 1, &ur, replay, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetBlendState(c, g_uib[k].ui, g_uib[k].opaque ? one : s->bf, s->bm);
    return 1;
}
