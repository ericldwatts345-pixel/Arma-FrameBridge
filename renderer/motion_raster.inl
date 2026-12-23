// Allocate and rasterize the replay streams, then advance to the next frame bank.

// Allocate current and prior positions as one unit. A partially created
// large pair must not consume the memory needed for a smaller retry.
static int om_streams(D3D11_BUFFER_DESC *d) {
    wchar_t path[MAX_PATH];
    int limited=0;
    for(int version=24;version>=20 && !limited;--version)
        limited=BRIDGE_PATH(path,L"%ls\\World%d-motion64.txt",g_dir,version) &&
            GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES;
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
            g_log("World 24 motion buffers: 2 x %u MiB",mb);
            return 1;
        }
        g_log("World 24 motion allocation %u MiB failed: %08lx",mb,hr);
        for(int i=0;i<2;i++){
            if(g_om_so_srv[i])ID3D11ShaderResourceView_Release(g_om_so_srv[i]);
            if(g_om_so[i])ID3D11Buffer_Release(g_om_so[i]);
            g_om_so_srv[i]=NULL;g_om_so[i]=NULL;
        }
    }
    return 0;
}
static int om_init(void) {
    pD3DCompile comp=fgb_compile;
    ID3DBlob *vb = NULL, *pb = NULL;
    D3D11_INPUT_ELEMENT_DESC ie[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                      {"POSITION", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    D3D11_BUFFER_DESC sod = {g_so_bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_SHADER_RESOURCE, 0, 0, 0};
    D3D11_BUFFER_DESC cd = {sizeof(Projection), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, FALSE, FALSE, FALSE, FALSE};
    D3D11_DEPTH_STENCIL_DESC dd = {0};
    D3D11_BLEND_DESC bd = {0};
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN;
    ID3D11Texture2D *mv = fgb_mv_texture();
    g_om_ok = comp && mv && SUCCEEDED(comp(object_src, sizeof object_src - 1, "om", NULL, NULL, "vs", "vs_5_0", 0, 0, &vb, NULL)) &&
              SUCCEEDED(comp(object_src, sizeof object_src - 1, "om", NULL, NULL, "ps", "ps_5_0", 0, 0, &pb, NULL)) &&
              SUCCEEDED(ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &g_om_vs)) &&
              SUCCEEDED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_om_ps)) &&
              SUCCEEDED(ID3D11Device_CreateInputLayout(g_dev, ie, 2, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), &g_om_il)) &&
              om_streams(&sod) &&
              (sod.ByteWidth = OM_INST_BYTES, sod.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_SHADER_RESOURCE,
               sod.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS,
               SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &sod, NULL, &g_om_inst[0])) && SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &sod, NULL, &g_om_inst[1]))) &&
              SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &cd, NULL, &projection_cb[0])) &&
              SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &cd, NULL, &projection_cb[1])) &&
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
static OmSeg (*g_dv_seg)[OM_MAX];
static int g_dv_n[DV_RING];
static unsigned g_dv_fr[DV_RING], g_dv_pending, g_dv_rows;
static FILE *g_dv_csv;
static float g_dv_px = 8;   // px off the camera's vector counted (the test: 0.02)
// shortcut: the summed offset (1/16 px, under 1,000 px each) wraps past ~270k such pixels in one segment; fine for a probe
static int dv_failed;
#ifdef FGB_CAPTURE_TEST
static int dv_test_fail=-1;
#endif
static void dv_release(void){
    if(g_dv_csv){fclose(g_dv_csv);g_dv_csv=NULL;}
    if(g_dv_uav){ID3D11UnorderedAccessView_Release(g_dv_uav);g_dv_uav=NULL;}
    if(g_dv_buf){ID3D11Buffer_Release(g_dv_buf);g_dv_buf=NULL;}
    for(unsigned i=0;i<DV_RING;i++)if(g_dv_st[i]){
        ID3D11Buffer_Release(g_dv_st[i]);g_dv_st[i]=NULL;
    }
    free(g_dv_seg);g_dv_seg=NULL;g_dv_pending=0;
}
static int dv_ready(void) {
    if(dv_failed || g_dv_rows>=200000)return 0;
    if(g_dv_uav)return 1;
    ID3D11UnorderedAccessView *view=NULL;
    D3D11_BUFFER_DESC bd = {OM_MAX * 16, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {DXGI_FORMAT_R32_TYPELESS, D3D11_UAV_DIMENSION_BUFFER, {{0}}};
    ud.Buffer.NumElements = OM_MAX * 4; ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    g_dv_seg=malloc(DV_RING*sizeof *g_dv_seg);
    int ok=g_dv_seg && SUCCEEDED(ID3D11Device_CreateBuffer(g_dev,&bd,NULL,&g_dv_buf)) &&
           SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)g_dv_buf,&ud,&view));
    bd.Usage=D3D11_USAGE_STAGING;bd.BindFlags=0;bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;bd.MiscFlags=0;
    for(int i=0;ok && i<DV_RING;i++){
#ifdef FGB_CAPTURE_TEST
        if(i==dv_test_fail){ok=0;break;}
#endif
        ok=SUCCEEDED(ID3D11Device_CreateBuffer(g_dev,&bd,NULL,&g_dv_st[i]));
    }
    if(!ok){
        if(view)ID3D11UnorderedAccessView_Release(view);
        dv_failed=1;dv_release();g_log("omdbg 4: counter buffers unavailable");return 0;
    }
    g_dv_uav=view;
    return 1;
}
static void dv_read(ID3D11DeviceContext *c, int w) {
    D3D11_MAPPED_SUBRESOURCE m;
    HRESULT hr=ID3D11DeviceContext_Map(c,(ID3D11Resource*)g_dv_st[w],0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
    if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return;
    if(FAILED(hr)){dv_failed=1;dv_release();return;}
    g_dv_pending &= ~(1u << w);
    if (!g_dv_csv) {
        wchar_t p[MAX_PATH];
        if(BRIDGE_PATH(p,L"%ls\\omdev.csv",g_dir) && (g_dv_csv=_wfopen(p,g_dv_rows?L"a":L"w")) && !g_dv_rows)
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
    if(!g_dv_csv || ferror(g_dv_csv))dv_failed=1;
    if(dv_failed || g_dv_rows>=200000)dv_release();
}
static void dv_frame_end(ID3D11DeviceContext *c) {
    int w = g_frame % DV_RING;
    if(g_dv_pending & (1u<<w))dv_read(c,w);
    if(!g_dv_uav || (g_dv_pending & (1u<<w)))return;
    ID3D11DeviceContext_CopyResource(c, (ID3D11Resource *)g_dv_st[w], (ID3D11Resource *)g_dv_buf);
    memcpy(g_dv_seg[w], g_om_seg, g_om_nseg * sizeof *g_om_seg);
    g_dv_n[w] = g_om_nseg; g_dv_fr[w] = g_frame; g_dv_pending |= 1u << w;
    int r = (g_frame + 1) % DV_RING;   // 3 frames old
    if (g_dv_pending & 1u << r) dv_read(c,r);
}
static void om_apply(ID3D11ShaderResourceView *raw) {
    if (!g_om_ok || !g_om_nseg || !raw) return;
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
    ShaderLinks links;
    OutputPrefix prefix=save_outputs(c,rtv,3);
    GET_LINKS(c,VS,vs);
    GET_LINKS(c,PS,ps);
    GET_LINKS(c,GS,gs);
    GET_LINKS(c,HS,hs);
    GET_LINKS(c,DS,ds);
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
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &raw);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 1, &g_om_pcb);
    ORIG(cbs_fn, S_VSCB, c)(c, 0, 1, &g_om_pcb);   // the VS places the current position with the jitter and size
    float k[36] = {0, 0, 0, 0, -1, 2.0f / 16777215, (float)g_rw, (float)g_rh, -1, -1, -1, -1, -2, 0, 0, 0};
    k[15] = g_gl_frame == g_frame && gun[0].read;   // the gun layer this frame (its glass keeps the world's motion)
    ID3D11ShaderResourceView *ogl = NULL, *ngl = k[15] > 0 ? gun[0].read : NULL;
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
    restore_outputs(c,&prefix);
    c->lpVtbl->VSSetShader(c,vs,LINKS(vs));DROP_LINKS(vs);
    c->lpVtbl->PSSetShader(c,ps,LINKS(ps));DROP_LINKS(ps);
    c->lpVtbl->GSSetShader(c,gs,LINKS(gs));DROP_LINKS(gs);
    c->lpVtbl->HSSetShader(c,hs,LINKS(hs));DROP_LINKS(hs);
    c->lpVtbl->DSSetShader(c,ds,LINKS(ds));DROP_LINKS(ds);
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
    if(g_dv_seg && g_omdbg!=4)dv_release();
    if(g_live_state==1)shader_collect(0);
    om_ring_cancel();  // a skipped pass must not retain the game buffer
    if (!reconstruct || !g_om_ok || g_motion_mode==MOTION_FAST) return;
    om_save_pools();
    if ((g_frame & 4095) == 0 && g_frame)
        g_log("  animation pools: peak %u, %u copies, %u cross-pool draws, %u unavailable", g_pool_peak, g_pool_copies, g_pool_switch, g_pool_miss);
    int next = g_frame & 1;   // bp_frame has counted the next frame already
    static UINT lw, lh;
    if ((lw && lw != g_rw) || (lh && lh != g_rh)) {   // a new render size: last frame's positions are in other pixels - the camera's motion once
        g_om_n[!next] = 0;
        spatial_clear(!next);
        memset(g_om_head[!next], 0xFF, sizeof g_om_head[!next]);
        memset(g_om_tail[!next], 0xFF, sizeof g_om_tail[!next]);
        memset(g_om_cur[!next], 0xFF, sizeof g_om_cur[!next]);
    }
    lw = g_rw; lh = g_rh;
    g_om_n[next] = 0;
    projection_reset(next);
    spatial_clear(next);
    g_om_iused[next] = 0;
    memset(g_om_head[next], 0xFF, sizeof g_om_head[next]);
    memset(g_om_tail[next], 0xFF, sizeof g_om_tail[next]);
    memcpy(g_om_cur[!next], g_om_head[!next], sizeof g_om_head[!next]);   // last frame's chains, scanned from their start
    g_om_sov += g_om_used / 16.0 * 2 - poseBypassed;
    poseBypassed=seed_bytes=0;
    // The GPU sees ordered draws and no readback or inter-frame memcpy.
    if(poses.current){
        ID3D11Buffer *tmp=g_om_so[0];g_om_so[0]=g_om_so[1];g_om_so[1]=tmp;
        ID3D11ShaderResourceView *srv=g_om_so_srv[0];g_om_so_srv[0]=g_om_so_srv[1];g_om_so_srv[1]=srv;
    }
    poses=pose_next(&poses,g_so_bytes,g_om_used);
    if(g_frame && !(g_frame&4095))
        g_log("World 24 pose history: %u reused draws (%u instanced), %u seeded, %u ordinary fallbacks, %llu vertices reused, peak %u KiB, %u saved at instance limit, %u extended poses, %u extended hits",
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
        g_log("World 24 replay totals: full %u, instance cap %u, segments %u, records %u, rejected %llu MiB per stream, rotation candidates %u, partial instance masks %u, re-paired records %u, nearby animated %u, table fallbacks %u",
            g_total_full,g_instance_full,g_segments_full,g_records_full,g_rejected_bytes>>20,g_rotation_draws,g_partial_jobs,g_om_repaired,g_om_occupants,g_om_map_full);
    if ((g_frame & 4095) == 0 && g_frame && g_om_cls_ok) {
        int ns = 0, nj = 0;
        for (int i = 0; i < 8192; i++) { ns += g_om_sway[i] > g_frame; nj += g_om_jump[i] > g_frame; }
        g_log("  swaying instanced shaders: %d swaying, %d jumping (left out); flag readbacks %u (nonblocking)",ns,nj,g_om_reads);
        g_log("  motion feedback: dropped %u/%u, expired %u/%u, busy %u/%u",flag_samples.dropped,own_samples.dropped,
              flag_samples.expired,own_samples.expired,flag_samples.busy,own_samples.busy);
    }
    if ((g_frame & 4095) == 0 && g_frame)
        for (int i = 0; i < 48 && g_omr[i].vs; i++) {
            char t[300] = "";
            int len = 0;
            for (int r = 0; r < 9; r++) if (g_omr[i].n[r]) len += snprintf(t + len, sizeof t - len, ", %s %u", OMR_WHY[r], g_omr[i].n[r]);
            int vi = om_vs_find(g_omr[i].vs);   // named by its checksum, as the capture's vs_<checksum> files
            g_log("  skinned VS %016llx%s", vi>=0?mc_vs_sum(g_omr[i].vs):0ull, t);
        }
}
