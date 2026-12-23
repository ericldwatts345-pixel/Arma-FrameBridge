// Create the shared session, pin the helper, and verify the handshake before activating it.

// one fence per signaller (a fence's value must only grow): this context, the helper's SR queue, its present queue; made
// again for a helper started by an F11 switch: when the old helper's D3D12 device goes, Windows completes its shared fences
// for good (UINT64_MAX), and every GPU wait between the game and the new helper would pass at once (AGENT_LOG 166). f: the
// frame the new helper starts at (game fence 2f, helper fences f)
static wchar_t g_fence_names[3][64];
static int make_fences(uint32_t f) {
    ID3D11Device5 *d5 = NULL;
    if (FAILED(ID3D11Device_QueryInterface(g_dev, &iid_device5, (void **)&d5))) return 0;
    ID3D11Fence **fences[3] = {&g_fence, &g_fsr, &g_fdone};
    int ok = 1;
    for (int i = 0; i < 3 && ok; i++) {
        if (*fences[i]) { ID3D11Fence_Release(*fences[i]); *fences[i] = NULL; }
        if (g_handles[i]) { CloseHandle(g_handles[i]); g_handles[i] = NULL; }
        ok = SUCCEEDED(ID3D11Device5_CreateFence(d5, i ? f : 2ull * f, D3D11_FENCE_FLAG_SHARED, &iid_fence, (void **)fences[i])) &&
             SUCCEEDED(ID3D11Fence_CreateSharedHandle(*fences[i], NULL, GENERIC_ALL, g_fence_names[i], &g_handles[i]));
    }
    ID3D11Device5_Release(d5);
    return ok;
}

static ID3D11Texture2D *shared_tex(UINT w, UINT h, DXGI_FORMAT f, UINT bind, const wchar_t *name, HANDLE *keep) {
    D3D11_TEXTURE2D_DESC d = {w, h, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, bind, 0,
                              D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE};
    ID3D11Texture2D *t = NULL;
    IDXGIResource1 *r1 = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &t))) return NULL;
    if (FAILED(ID3D11Texture2D_QueryInterface(t, &iid_dxgi_resource1, (void **)&r1)) ||
        FAILED(IDXGIResource1_CreateSharedHandle(r1, NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, name, keep))) {
        if (r1) IDXGIResource1_Release(r1);
        ID3D11Texture2D_Release(t);
        return NULL;
    }
    IDXGIResource1_Release(r1);
    return t;
}

// dev test (fgbridge_on.txt "fakegpu20" / "fakegpu40"): the helper treats the GPU as allowing limit - 1 generated frames
#ifdef FGB_DEV
static uint32_t g_fg_test_limit;
void fgb_set_fg_test_limit(uint32_t limit) { g_fg_test_limit = limit; }
// dev test (fgbridge_on.txt "fakeamd"): the game's GPU is treated as not NVIDIA
static int g_test_not_nvidia;
void fgb_set_test_not_nvidia(int on) { g_test_not_nvidia = on; }
#else
static const uint32_t g_fg_test_limit=0;
static const int g_test_not_nvidia=0;
#endif
// AMD FSR (FSR_PLAN F5): FgbShared::tech, 0 NVIDIA only, 1 auto (DLSS / DLSS-G where the GPU has them, AMD FSR for the
// rest), 2 AMD FSR for both (settings.txt technology=fsr, fgbridge_on.txt forcefsr; any GPU that is not NVIDIA)
static uint32_t g_tech = 1;
void fgb_set_tech(unsigned tech) { g_tech = tech; }
// what runs: 0 none, 1 NVIDIA, 2 AMD FSR (a helper without FGB_CAP_FSR leaves 0 there: NVIDIA's)
unsigned fgb_sr_backend(void) { return g_sh && g_sh->helper_ok ? (g_sh->sr_backend ? g_sh->sr_backend : 1) : 0; }
unsigned fgb_fg_backend(void) { return g_sh && g_sh->helper_ok && g_sh->fg_max ? (g_sh->fg_backend ? g_sh->fg_backend : 1) : 0; }
// AMD's files in the add-on (the helper's folder): without them the bridge stays NVIDIA only
static int amd_files(const wchar_t *helper_exe) {
    wchar_t p[MAX_PATH];
    const wchar_t *s = wcsrchr(helper_exe, L'\\');
    int n = s ? (int)(s - helper_exe) : 0;
    if (!BRIDGE_PATH(p,L"%.*ls%lsamd_fidelityfx_loader_dx12.dll", n, helper_exe, n ? L"\\" : L"")) return 0;
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

static int start_watchdog(void) {
    previous_wait=sr_wait=0;
    __atomic_store_n(&waits_closed,0,__ATOMIC_RELEASE);
    g_watchdog = CreateThread(NULL, 0, watchdog, g_helper, 0, NULL);
    if (!g_watchdog) g_log("frame bridge: watchdog unavailable (%lu)", GetLastError());
    return g_watchdog!=NULL;
}

// Called after requesting quit, or after a failed launch. Do not close a
// handle under a pending wait, or let an old watchdog touch new fences.
static int retire_helper(DWORD grace_ms) {
    int exited = 1,forced=0;
    clean_exit=0;
    if (g_helper && WaitForSingleObject(g_helper, grace_ms) != WAIT_OBJECT_0) {
        forced=1;
        TerminateProcess(g_helper, 1);
        exited = WaitForSingleObject(g_helper, 1000) == WAIT_OBJECT_0;
    }
    if(!exited){g_log("frame bridge: helper still alive, resources quarantined");return 0;}
    DWORD code=0;
    clean_exit=g_helper && !forced && GetExitCodeProcess(g_helper,&code) && code==0;
    if(g_helper && !clean_exit)g_log("frame bridge: abnormal helper exit %lu%s",code,forced?" (forced)":"");
    if (g_watchdog) {
        if (WaitForSingleObject(g_watchdog, 2000) != WAIT_OBJECT_0) {
            g_log("frame bridge: watchdog still busy - keeping its handles, restart cancelled");
            return 0;
        }
        CloseHandle(g_watchdog);
        g_watchdog = NULL;
    }
    if (g_helper) { CloseHandle(g_helper); g_helper = NULL; }
    if (g_helper_job) { CloseHandle(g_helper_job); g_helper_job = NULL; }
    return exited;
}

// the helper: helper64.exe bridge <pid> <streamline dir> <log dir>, killed with this process (job object); waits up to
// 30 s for it to be ready (fgb_start, fgb_restart), as the Total War add-ons: a first start on a new GPU / driver (NGX
// cache, DLSS models from a slow disk) took over 10 s on an RTX 5070, the old limit, and the bridge stayed off with no
// F11 panel (Discord "No F11 menu")
static int launch_helper(int append) {
    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {0};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job && !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li)) {
        CloseHandle(job);
        job = NULL;
    }
    STARTUPINFOW si = {.cb = sizeof si};
    PROCESS_INFORMATION pi;
    // CreateProcessW may modify its command line. Keep the original for F11 restarts.
    wchar_t cmd[_countof(g_cmd) + 8];
    if(!BRIDGE_PATH(cmd,L"%ls%ls",g_cmd,append?L" append":L"")){
        if(job)CloseHandle(job);
        return 0;
    }
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        g_log("frame bridge: helper not started (%lu) - off", GetLastError());
        if (job) CloseHandle(job);
        return 0;
    }
    if (job && !AssignProcessToJobObject(job, pi.hProcess)) {
        CloseHandle(job);
        job = NULL;
    }
    if (!job) g_log("frame bridge: helper job unavailable, automatic cleanup on game crash unavailable");
    g_helper_job = job;
    g_helper = pi.hProcess;
    DWORD resumed = ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    if (resumed == (DWORD)-1) {
        g_log("frame bridge: could not resume helper");
        retire_helper(0);
        return 0;
    }
    // by the clock (Sleep(1) lasts 15.6 ms at Windows' default timer, so counting sleeps would take far longer)
    ULONGLONG t0 = GetTickCount64();
    while (!switch_cancel && !g_sh->helper_ok && !g_sh->error && GetTickCount64() - t0 < 30000 && WaitForSingleObject(g_helper, 0) == WAIT_TIMEOUT)
        Sleep(1);
    unsigned ms = (unsigned)(GetTickCount64() - t0);
    if (switch_cancel || !g_sh->helper_ok || g_sh->error || WaitForSingleObject(g_helper, 0) != WAIT_TIMEOUT) {
        retire_helper(0);
        g_log("frame bridge: helper did not start Streamline in %u ms - off (see its log)", ms);
        return 0;
    }
    __atomic_store_n(&g_first_sr, UINT32_MAX, __ATOMIC_RELEASE);
    g_first_frame = __atomic_load_n(&g_sh->done, __ATOMIC_ACQUIRE);
    g_log("frame bridge: helper ready in %u ms", ms);
    return 1;
}

static int start_session(ID3D11Device *dev, ID3D11DeviceContext *ctx, HWND hwnd, UINT w, UINT h, DXGI_FORMAT fmt, const wchar_t *helper_exe,
              const wchar_t *sl_dir, const wchar_t *log_dir, uint32_t fg_frames, void (*log)(const char *fmt, ...)) {
    g_log = log;
    // NVIDIA only (DLSS runs on NVIDIA RTX GPUs): the game's own adapter is checked before anything is made or started, so
    // on an AMD or Intel GPU (or a laptop whose game runs on the integrated GPU) the game runs exactly as without the bridge
    IDXGIDevice *xd = NULL; IDXGIAdapter *ad = NULL; DXGI_ADAPTER_DESC adesc;
    static const GUID iid_dxgi_device = {0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}};
    HRESULT ahr = ID3D11Device_QueryInterface(dev, &iid_dxgi_device, (void **)&xd);
    if (SUCCEEDED(ahr)) ahr = IDXGIDevice_GetAdapter(xd, &ad);
    if (SUCCEEDED(ahr)) ahr = IDXGIAdapter_GetDesc(ad, &adesc);
    if (ad) IDXGIAdapter_Release(ad);
    if (xd) IDXGIDevice_Release(xd);
    if (FAILED(ahr)) { log("frame bridge: the game's GPU could not be identified - off"); return 0; }
    g_gpu_vendor = adesc.VendorId;
    gpu_nv_sr=gpu_nv_fg=-1;
    lstrcpynW(g_gpu_name, adesc.Description, 128);
    if ((adesc.VendorId != 0x10DE || g_test_not_nvidia) && g_tech && amd_files(helper_exe)) {
        log("frame bridge: the game runs on a GPU that is not NVIDIA (vendor 0x%04X%s) - AMD FSR for upscaling and frame generation",
            adesc.VendorId, g_test_not_nvidia ? ", test" : "");
        g_tech = 2;
    } else
    if (adesc.VendorId != 0x10DE || g_test_not_nvidia) {
        log("frame bridge: the game runs on a GPU that is not NVIDIA (vendor 0x%04X%s) - off, the game renders as usual", adesc.VendorId,
            g_test_not_nvidia ? ", test" : "");
        return 0;
    }
#ifdef FGB_RELEASE
    if(!(g_helper_pin=pair_open(helper_exe,log)))return 0;
#endif
    g_dev = dev; g_ctx = ctx; g_w = w; g_h = h;
    ID3D11Device_AddRef(dev);
    ID3D11DeviceContext_AddRef(ctx);
    ID3D11Device5 *d5 = NULL;
    if (FAILED(ID3D11DeviceContext_QueryInterface(ctx, &iid_context4, (void **)&g_ctx4)) ||
        FAILED(ID3D11Device_QueryInterface(dev, &iid_device5, (void **)&d5))) { log("frame bridge: no D3D11.4 device - off"); return 0; }
    DWORD pid = GetCurrentProcessId();
    wchar_t n[11][64];
    static const wchar_t *const what[11] = {L"map", L"wake", L"fence", L"fsr", L"fdone", L"final", L"hudless", L"depth", L"mvec",
                                            L"srout0", L"srout1"};
    ID3D11Device5_Release(d5);
    for(int i=0;i<11;i++)if(!BRIDGE_PATH(n[i],L"Local\\fgb_%lu_%ls",pid,what[i]))return 0;
    for (int i = 0; i < 3; i++) lstrcpynW(g_fence_names[i], n[2 + i], 64);
    int ok = make_fences(0);
    UINT ro = D3D11_BIND_SHADER_RESOURCE, rw = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    ok = ok && (g_final = shared_tex(w, h, fmt, ro, n[5], &g_handles[3])) && ((g_hud=shared_tex(w,h,fmt,rw,n[6],&g_handles[4])) ||
         (g_hud=shared_tex(w,h,fmt,ro,n[6],&g_handles[4]))) &&
         (g_d32 = shared_tex(w, h, DXGI_FORMAT_R32_FLOAT, rw, n[7], &g_handles[5])) &&
         (g_mv = shared_tex(w, h, DXGI_FORMAT_R16G16_FLOAT, rw | D3D11_BIND_RENDER_TARGET, n[8], &g_handles[6])) &&   // + the motion pass
         (g_srout[0] = shared_tex(w, h, fmt, rw, n[9], &g_handles[7])) && (g_srout[1] = shared_tex(w, h, fmt, rw, n[10], &g_handles[8])) &&
         SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)g_d32, NULL, &g_d32_uav)) &&
         SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)g_mv, NULL, &g_mv_uav));
    if (!ok) { log("frame bridge: shared fence / textures not created - off"); return 0; }
    pD3DCompile comp=fgb_compile;
    ID3DBlob *b = NULL, *err = NULL;
    if (!comp || FAILED(comp(cs_src, strlen(cs_src), "fgb", NULL, NULL, "cs", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err)) ||
        FAILED(ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g_cs))) {
        log("frame bridge: compute shader not built - off");
        return 0;
    }
    ID3D10Blob_Release(b);
    g_rw = w; g_rh = h;
    hand_init(comp);
    phase_init(comp);
    // FG motion must also work in a vehicle before the first gun redraw.
    if(!scene_depth_view())log("World 24 scene depth view unavailable");
    D3D11_BUFFER_DESC cbd = {144, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    if (FAILED(ID3D11Device_CreateBuffer(dev, &cbd, NULL, &g_cb))) return 0;
    {   // the sharpening pass: without it the output goes out as DLSS made it
        D3D11_TEXTURE2D_DESC sd = {w, h, 1, 1, fmt, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, 0};
        D3D11_BUFFER_DESC sbd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        int sok = world_compute("fgbsharp",sharp_src,"cs",D3DCOMPILE_OPTIMIZATION_LEVEL3,&g_sharp_cs) &&
                  SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &sd, NULL, &g_sharp)) &&
                  SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)g_sharp, NULL, &g_sharp_uav)) &&
                  SUCCEEDED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_srout[0], NULL, &g_srout_srv[0])) &&
                  SUCCEEDED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_srout[1], NULL, &g_srout_srv[1])) &&
                  SUCCEEDED(ID3D11Device_CreateBuffer(dev, &sbd, NULL, &g_sharp_cb));
        if (sok && FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_hud, NULL, &g_scene_srv)))
            log("frame bridge: World scene comparison unavailable");
        if (sok && FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_mv, NULL, &g_motion_srv)))
            log("frame bridge: motion edge correction unavailable");
        if (!sok) { FGB_DROP(g_sharp_cs); log("frame bridge: sharpening not available (back buffer format %u)", fmt); }
    }
    {   // the hole fill after the per-object pass (fill_src): the two copies of the vectors it reads
        D3D11_BUFFER_DESC fbd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        ID3DBlob *fb = NULL;
        int fok = SUCCEEDED(comp(fill_src, strlen(fill_src), "fgbfill", NULL, NULL, "cs", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &fb, NULL)) &&
                  SUCCEEDED(ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(fb), ID3D10Blob_GetBufferSize(fb), NULL, &g_fill_cs)) &&
                  SUCCEEDED(ID3D11Device_CreateBuffer(dev, &fbd, NULL, &g_fill_cb));
        if (fb) ID3D10Blob_Release(fb);
        if (!fok) { FGB_DROP(g_fill_cs); FGB_DROP(g_mvcam_srv); FGB_DROP(g_mvobj_srv); FGB_DROP(g_mvcam); FGB_DROP(g_mvobj); FGB_DROP(g_fill_cb); log("frame bridge: motion vector hole fill not available"); }
    }

    {   // the reactive mask for AMD FSR (react_src): shared as "react"; an older helper does not open it
        wchar_t rn[64];
        if(!BRIDGE_PATH(rn,L"Local\\fgb_%lu_react",pid))return 0;
        D3D11_BUFFER_DESC rbd = {32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        HANDLE handle=NULL;
        ID3D11Texture2D *tex=shared_tex(w,h,DXGI_FORMAT_R8_UNORM,rw|D3D11_BIND_RENDER_TARGET,rn,&handle);
        ID3D11UnorderedAccessView *uav=NULL;
        float zero[4]={0};
        if(!tex || FAILED(ID3D11Device_CreateUnorderedAccessView(dev,(ID3D11Resource*)tex,NULL,&uav))){
            FGB_DROP(uav);FGB_CLOSE(handle);FGB_DROP(tex);
            log("frame bridge: reactive texture unavailable; no mask published");
        }else{
            ID3D11DeviceContext_ClearUnorderedAccessViewFloat(ctx,uav,zero);
            g_react=tex;g_react_handle=handle;g_react_uav=uav;
#ifndef FGB_RELEASE
            ID3D11Device_CreateRenderTargetView(dev,(ID3D11Resource*)tex,NULL,&g_react_rtv);
#endif
            ID3DBlob *rb=NULL;
            int rok=SUCCEEDED(comp(react_src,strlen(react_src),"fgbreact",NULL,NULL,"cs","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&rb,NULL)) &&
                SUCCEEDED(ID3D11Device_CreateComputeShader(dev,ID3D10Blob_GetBufferPointer(rb),ID3D10Blob_GetBufferSize(rb),NULL,&g_react_cs)) &&
                SUCCEEDED(ID3D11Device_CreateBuffer(dev,&rbd,NULL,&g_react_cb));
            FGB_DROP(rb);
            if(!rok){FGB_DROP(g_react_cb);FGB_DROP(g_react_cs);log("frame bridge: reactive effects unavailable, using initialized mask");}
        }
    }
    {
        wchar_t un[64];
        BRIDGE_PATH(un,L"Local\\fgb_%lu_ui",(unsigned long)pid);
        HANDLE handle=NULL;
        UINT flags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
        ID3D11Texture2D *tex=shared_tex(w,h,DXGI_FORMAT_R8G8B8A8_UNORM,flags|D3D11_BIND_UNORDERED_ACCESS,un,&handle);
        if(!tex)tex=shared_tex(w,h,DXGI_FORMAT_R8G8B8A8_UNORM,flags,un,&handle);
        ID3D11RenderTargetView *view=NULL;
        if(!tex || FAILED(ID3D11Device_CreateRenderTargetView(dev,(ID3D11Resource*)tex,NULL,&view))){
            FGB_DROP(view);FGB_CLOSE(handle);FGB_DROP(tex);
            log("frame bridge: UI layer for frame generation not available");
        }else{
            float zero[4]={0};
            ID3D11DeviceContext_ClearRenderTargetView(ctx,view,zero);
            g_ui=tex;g_ui_handle=handle;g_ui_rtv=view;
        }
    }
    // each named object must be new: one made first by another process under our name would be read and written by us
    int taken = 0;
    g_map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(FgbProfileMap), n[0]);
    taken |= GetLastError() == ERROR_ALREADY_EXISTS;
    g_sh = g_map && !taken ? MapViewOfFile(g_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(FgbProfileMap)) : NULL;
    g_wake = CreateEventW(NULL, FALSE, FALSE, n[1]);
    taken |= GetLastError() == ERROR_ALREADY_EXISTS;
    wchar_t n2[72];
    if(!BRIDGE_PATH(n2,L"%ls2",n[1]))return 0;
    g_wake2 = CreateEventW(NULL, FALSE, FALSE, n2);
    taken |= GetLastError() == ERROR_ALREADY_EXISTS;
    if(!BRIDGE_PATH(n2,L"%ls_ack",n[1]))return 0;
    g_ack=CreateEventW(NULL,FALSE,FALSE,n2);
    if(!g_ack || GetLastError()==ERROR_ALREADY_EXISTS)return 0;
    if (taken) { log("frame bridge: a shared object with the bridge's name already exists - off"); return 0; }
    if (!g_sh || !g_wake || !g_wake2) return 0;
    memset(g_sh, 0, sizeof(FgbProfileMap));
    ((FgbExtended*)g_sh)->magic=FGB_SNAPSHOT_MAGIC;
    ((FgbDisplayMap*)g_sh)->display_magic=FGB_DISPLAY_MAGIC;
    ((FgbProfileMap*)g_sh)->profile_magic=FGB_PROFILE_MAGIC;
    g_sh->width = w; g_sh->height = h; g_sh->format = fmt; g_sh->hwnd = (uint32_t)(UINT_PTR)hwnd;
    g_hwnd = hwnd;
    g_sh->luid_lo = adesc.AdapterLuid.LowPart; g_sh->luid_hi = adesc.AdapterLuid.HighPart;
    g_sh->fg_frames = fg_frames;
    g_sh->render_w = g_rw; g_sh->render_h = g_rh; g_sh->sr_on = g_sr; g_sh->sr_preset = g_preset; g_sh->vsync_off = g_vsync_off;
    g_sh->fg_test_limit = g_fg_test_limit;
    g_sh->tech = g_tech;
    g_sh->proto = FGB_PROTO;

    // the helper (launch_helper)
    if (!BRIDGE_PATH(g_cmd, L"\"%ls\" bridge %lu \"%ls\" \"%ls\"", helper_exe, (unsigned long)pid, sl_dir, log_dir)) return 0;
    if (!launch_helper(0)) return 0;
    if(!start_watchdog()){retire_helper(0);return 0;}
    remember_support();
    g_live = 1;
    if (fg_frames > g_sh->fg_max) {   // NVIDIA's rules for this GPU (the helper asked Streamline)
        log("frame bridge: frame generation %ux asked, this GPU allows %ux at most - using that", fg_frames + 1, g_sh->fg_max + 1);
        g_sh->fg_frames = g_sh->fg_max;
    }
    log("frame bridge on: %ux%u format %u, frame generation %ux (this GPU allows %s)", w, h, fmt, g_sh->fg_frames + 1,
        !g_sh->fg_max ? "none" : g_sh->fg_max == 1 ? "2x" : g_sh->fg_max == 2 ? "up to 3x" : "up to 4x");
    static const char *const be[3] = {"none", "NVIDIA DLSS", "AMD FSR"};
    log("frame bridge: upscaling %s, frame generation %s%s", be[fgb_sr_backend() % 3], be[fgb_fg_backend() % 3],
        g_tech && !(g_sh->helper_caps & FGB_CAP_FSR) ? " (the add-on's helper is older and has no AMD FSR)" : "");
    return 1;
}
int fgb_start(ID3D11Device *dev, ID3D11DeviceContext *ctx, HWND hwnd, UINT w, UINT h, DXGI_FORMAT fmt, const wchar_t *helper_exe,
              const wchar_t *sl_dir, const wchar_t *log_dir, uint32_t fg_frames, void (*log)(const char *fmt, ...)) {
    if(start_session(dev,ctx,hwnd,w,h,fmt,helper_exe,sl_dir,log_dir,fg_frames,log))return 1;
    fgb_stop();
    return 0;
}
