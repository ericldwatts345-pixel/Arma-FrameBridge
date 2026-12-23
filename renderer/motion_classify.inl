// Classify instances, accumulate pixel ownership and retire bounded delayed feedback.

// fgbridge.c's motion pass: the camera-locked mask, then the objects' own motion
static int wm_apply(ID3D11ShaderResourceView *depth, float jx, float jy);
static void om_classify(void) {
    if (!g_om_cls_ok) return;
    ID3D11DeviceContext *c = g_ctx;
    int me = g_frame & 1;
    if (g_om_njob) {
        UINT zero[4] = {0};
        ID3D11DeviceContext_ClearUnorderedAccessViewUint(c, g_om_prefix, zero);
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
        int w=feedback_take(&flag_samples,g_frame);
        if(w>=0){
            D3D11_BOX prefix={0,0,0,OM_FLN*4,1,1};
            ID3D11DeviceContext_CopySubresourceRegion(c,(ID3D11Resource*)g_om_flst[w],0,0,0,0,(ID3D11Resource*)g_om_flag,0,&prefix);
            for(int i=0;i<g_om_njob;i++)g_om_records[w][i]=g_om_job[i].n;
            memcpy(g_om_flst_jid[w],g_om_jid,(size_t)g_om_njob*sizeof(unsigned));
            g_om_flst_njob[w]=(unsigned)g_om_njob;
            feedback_snapshot(&sample_shaders[w],g_om_njob);
        }
        g_om_njob=0;
    }
    for(int k=0;k<OM_FLST;k++){
        if(!feedback_ready(&flag_samples,k,g_frame))continue;
        D3D11_MAPPED_SUBRESOURCE m;
        if(FAILED(ID3D11DeviceContext_Map(c,(ID3D11Resource*)g_om_flst[k],0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m))){
            flag_samples.busy++;continue;
        }
        g_om_reads++;
        const UINT *f=m.pData;
        unsigned issued=flag_samples.issued[k];
        feedback_flags(&sample_shaders[k],f,issued);
        g_om_repaired+=f[OM_RECOVERED];
        g_om_occupants+=f[OM_NEAR_RECOVERED];
        for(unsigned i=0;i<g_om_flst_njob[k];i++)g_om_badjobs+=f[OM_BAD+i]!=0;
        for (unsigned i = 0; i < g_om_flst_njob[k]; i++) {   // each job's draw: its sway on screen
            unsigned id = g_om_flst_jid[k][i], ix = id & 65535;
            if (!id) continue;   // a skinned draw's job (only the left-out check)
            unsigned bad=f[OM_BAD+i],n=g_om_records[k][i];
            if(bad && bad<n)g_partial_jobs++;
            if(g_frame-g_reject_frame[ix]>=g_frame-issued){
                g_reject_id[ix]=bad && bad==n ? id : 0;
                g_reject_frame[ix]=issued;
            }
            float px;
            memcpy(&px, &f[OM_PIX+i], 4);
            // A rejected batch is unknown, never evidence for zero motion.
            feedback_motion(id,issued,bad==n?1.e10f:px);
        }
        g_om_swayjobs += f[OM_STATS]; g_om_jumpjobs += f[OM_STATS+1];
        ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)g_om_flst[k], 0);
        flag_samples.active&=~(1u<<k);
    }
}
static int om_cls_init(void) {   // the compute pass of om_classify (off if anything fails: rigid instanced draws keep the camera's vectors)
    pD3DCompile comp=fgb_compile;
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
             (uv.Buffer.NumElements=OM_FLN, SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev, (ID3D11Resource *)g_om_flag, &uv, &g_om_prefix))) &&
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
    int w=feedback_take(&own_samples,g_frame);
    if(w<0)return;
    ID3D11DeviceContext *c = g_ctx;
    static struct { UINT start, n, locked, pad; } sg[OM_MAX];
    // Rigid instance jobs already have a camera-corrected, remapped
    // per-record measurement. Comparing unremapped streams a second time
    // can attribute a different instance's displacement to that job.
    for(int i=0;i<g_om_nseg;i++){
        const OmSeg *s=&g_om_seg[i];
        sg[i].start=s->start;sg[i].n=s->n;
        sg[i].locked=s->locked || !s->id || (s->job>=0 && !s->skinned) || (g_omdbg && g_omdbg!=4);
        sg[i].pad=s->oldPose?s->oldPose:s->start;
    }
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
    D3D11_BOX extent={0,0,0,(UINT)g_om_nseg*4,1,1};
    ID3D11DeviceContext_CopySubresourceRegion(c,(ID3D11Resource*)g_om_own_st[w],0,0,0,0,(ID3D11Resource*)g_om_own_buf,0,&extent);
    for (int i = 0; i < g_om_nseg; i++) g_om_own_id[w][i] = sg[i].locked ? 0 : g_om_seg[i].id;
    g_om_own_n[w] = (unsigned)g_om_nseg;
}
static void om_own_read(void) {   // earlier frames' measures (2+ frames old) into the verdict table, without waiting
    if (!g_om_own_ok) return;
    for (int k = 0; k < 8; k++) {
        if(!feedback_ready(&own_samples,k,g_frame))continue;
        D3D11_MAPPED_SUBRESOURCE m;
        if(FAILED(ID3D11DeviceContext_Map(g_ctx,(ID3D11Resource*)g_om_own_st[k],0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m))){
            own_samples.busy++;continue;
        }
        const UINT *f=m.pData;
        for(unsigned i=0;i<g_om_own_n[k];i++){
            float px;
            memcpy(&px,&f[i],4);
            feedback_motion(g_om_own_id[k][i],own_samples.issued[k],px);
        }
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_om_own_st[k], 0);
        own_samples.active&=~(1u<<k);
    }
}
static int om_own_init(void) {
    pD3DCompile comp=fgb_compile;
    ID3DBlob *cb = NULL;
    D3D11_BUFFER_DESC sd = {OM_MAX * 16, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16};
    D3D11_BUFFER_DESC ob = {OM_MAX * 4, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
    D3D11_BUFFER_DESC st = {OM_MAX * 4, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
    D3D11_BUFFER_DESC kd = {80, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    D3D11_SHADER_RESOURCE_VIEW_DESC sv = {DXGI_FORMAT_UNKNOWN, D3D11_SRV_DIMENSION_BUFFER, {{0}}};
    sv.Buffer.FirstElement = 0; sv.Buffer.NumElements = OM_MAX;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uv = {DXGI_FORMAT_R32_TYPELESS, D3D11_UAV_DIMENSION_BUFFER, {{0}}};
    uv.Buffer.FirstElement = 0; uv.Buffer.NumElements = OM_MAX; uv.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    int ok = comp && SUCCEEDED(comp(owner_src, sizeof owner_src - 1, "omown", NULL, NULL, "cs", "cs_5_0", 0, 0, &cb, NULL)) &&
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
    BRIDGE_PATH(p, L"%ls\\mvcap\\so_%d_f%d.bin", g_dir, g_mc_k, g_mc_fi);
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
