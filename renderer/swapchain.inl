// Choose the game swapchain, preflight compatibility and preserve a presentable fallback.

// The helper's flip swapchain needs the game's window to itself (Attila: "Access is denied" next to the game's), so the
// bridge starts before the game's swapchain exists and the game's swapchain goes to a hidden window of the same size.
static HWND hidden_window(UINT w, UINT h) {
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"fgb_hidden";
    RegisterClassW(&wc);
    return CreateWindowExW(0, L"fgb_hidden", L"", WS_POPUP, 0, 0, w, h, NULL, NULL, wc.hInstance, NULL);
}
// Exclusive fullscreen on the hidden window would cover the screen with a picture nobody draws (Attila 6.3.1): the game's
// swapchain stays windowed; its fullscreen requests are answered without switching, and it is told the state it asked for.
static BOOL g_fs_wanted;
static HRESULT(STDMETHODCALLTYPE *r_setfs)(IDXGISwapChain *, BOOL, IDXGIOutput *);
static HRESULT(STDMETHODCALLTYPE *r_getfs)(IDXGISwapChain *, BOOL *, IDXGIOutput **);
static HRESULT STDMETHODCALLTYPE w_setfs(IDXGISwapChain *sc, BOOL fs, IDXGIOutput *target) {
    if (sc != g_hid_sc) return r_setfs(sc, fs, target);
    if (fs != g_fs_wanted) g_log("frame bridge: the game switches to %s - kept as a borderless window", fs ? "fullscreen" : "windowed");
    g_fs_wanted = fs;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE w_getfs(IDXGISwapChain *sc, BOOL *fs, IDXGIOutput **target) {
    if (sc != g_hid_sc) return r_getfs(sc, fs, target);
    if (fs) *fs = g_fs_wanted;
    if (target) {
        *target = NULL;
        if (g_fs_wanted && FAILED(IDXGISwapChain_GetContainingOutput(sc, target))) *target = NULL;
    }
    return S_OK;
}

static void take_swapchain(IDXGISwapChain *sc) {
    if (g_sc == sc) return;   // D3D11CreateDeviceAndSwapChain's swapchain came through the factory's CreateSwapChain already
    g_sc = sc; // commit only after the factory has succeeded
    if (g_staging) { ID3D11Texture2D_Release(g_staging); g_staging = NULL; }
    void **vt = *(void ***)sc;
    void **sl = &vt[offsetof(IDXGISwapChainVtbl, Present) / sizeof(void *)];
    // DXGI slots are hooked once (all swapchains share the vtable): a mod hooked on top of ours calls ours as its
    // original, so hooking again would make ours call it back forever (Attila 6.3, a new swapchain in game)
    if (!r_present) {
        r_present = *sl;
        patch_slot(sl, (void *)w_present);
        g_present_real = dxgi_own(vt, offsetof(IDXGISwapChainVtbl, Present) / sizeof(void *), (void *)r_present, "Present");
    }
    if (sc == g_hid_sc && !r_setfs) {
        sl = &vt[offsetof(IDXGISwapChainVtbl, SetFullscreenState) / sizeof(void *)];
        r_setfs = *sl;
        patch_slot(sl, (void *)w_setfs);
        sl = &vt[offsetof(IDXGISwapChainVtbl, GetFullscreenState) / sizeof(void *)];
        r_getfs = *sl;
        patch_slot(sl, (void *)w_getfs);
    }
}
static void log_sc_desc(const char *what, const DXGI_SWAP_CHAIN_DESC *d, HRESULT hr) {
    g_log("bridge probe: %s %ux%u format %u buffers %u swap effect %u windowed %d flags 0x%x sample count %u -> 0x%08lx%s", what,
          d->BufferDesc.Width, d->BufferDesc.Height, d->BufferDesc.Format, d->BufferCount, d->SwapEffect, d->Windowed, d->Flags,
          d->SampleDesc.Count, hr, g_sc ? " (a later swapchain: the probe follows it)" : "");
}
static void forget_game_window(HWND h){
    if(!h || !IsWindow(h))return;
    if(GetWindowThreadProcessId(h,NULL)==GetCurrentThreadId())DestroyWindow(h);
    else PostMessageW(h,WM_CLOSE,0,0);
}
static int same_device(IUnknown *candidate){
    ID3D11Device *d=NULL;
    if(!candidate || FAILED(IUnknown_QueryInterface(candidate,&iid_device,(void**)&d)))return 0;
    int same=d==g_dev;
    ID3D11Device_Release(d);
    return same;
}
// Validate the actual format and factory path on a private, non-visible
// child before taking the application's display away. No retained buffers.
static int redirect_ready(IDXGIFactory *f,IUnknown *dev,HWND parent,UINT w,UINT h){
    static const DXGI_FORMAT formats[]={DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R16G16_FLOAT,DXGI_FORMAT_R32_FLOAT};
    UINT required=D3D11_FORMAT_SUPPORT_TEXTURE2D|D3D11_FORMAT_SUPPORT_SHADER_LOAD|D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW;
    for(unsigned i=0;i<_countof(formats);i++){
        UINT mask=0;
        if(FAILED(ID3D11Device_CheckFormatSupport(g_dev,formats[i],&mask)) || (mask&required)!=required)return 0;
    }
    HWND child=CreateWindowExW(WS_EX_NOPARENTNOTIFY,L"STATIC",L"",WS_CHILD,0,0,w,h,parent,NULL,GetModuleHandleW(NULL),NULL);
    if(!child)return 0;
    DXGI_SWAP_CHAIN_DESC probe={{w,h,{0,1},DXGI_FORMAT_R8G8B8A8_UNORM,0,0},{1,0},DXGI_USAGE_RENDER_TARGET_OUTPUT,
        2,child,TRUE,DXGI_SWAP_EFFECT_FLIP_DISCARD,0};
    IDXGISwapChain *sc=NULL;
    HRESULT hr=dxgi_create_sc(f,dev,&probe,&sc);
    if(FAILED(hr)){
        probe.BufferCount=1;probe.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;
        hr=dxgi_create_sc(f,dev,&probe,&sc);
    }
    ID3D11Resource *target=NULL;
    int ok=SUCCEEDED(hr) && sc && SUCCEEDED(IDXGISwapChain_GetBuffer(sc,0,&iid_resource,(void**)&target));
    if(target)ID3D11Resource_Release(target);
    if(sc)IDXGISwapChain_Release(sc);
    DestroyWindow(child);
    return ok;
}
static HRESULT STDMETHODCALLTYPE w_create_sc(IDXGIFactory *f, IUnknown *dev, DXGI_SWAP_CHAIN_DESC *d, IDXGISwapChain **out) {
    if(!d || !dev || !out || !d->OutputWindow)return r_create_sc(f,dev,d,out);
    DXGI_SWAP_CHAIN_DESC dd=*d;
    int replacing=g_out_hwnd && g_hid_sc && g_live_state!=0;
    if(replacing && (d->OutputWindow!=g_out_hwnd || !same_device(dev)))return r_create_sc(f,dev,d,out);
    RECT target={0};
    GetClientRect(d->OutputWindow,&target);
    UINT width=d->BufferDesc.Width?d->BufferDesc.Width:(UINT)target.right;
    UINT height=d->BufferDesc.Height?d->BufferDesc.Height:(UINT)target.bottom;
    if(g_live && !replacing && (!bridge_descriptor(d,width,height) ||
       GetAncestor(d->OutputWindow,GA_ROOT)!=d->OutputWindow)){
        g_log("frame bridge: original output retained (%ux%u format %u samples %u)",width,height,d->BufferDesc.Format,d->SampleDesc.Count);
        return r_create_sc(f,dev,d,out);
    }
    if (g_live && g_live_state == 0) {
        // the swapchain's device is the game's (here inside D3D11CreateDeviceAndSwapChain: the device is made already)
        ID3D11Device *nd = NULL;
        if(FAILED(IUnknown_QueryInterface(dev,&iid_device,(void**)&nd)))return r_create_sc(f,dev,d,out);
        if(nd!=g_dev){
            if (g_ctx) ID3D11DeviceContext_Release(g_ctx);
            if (g_dev) ID3D11Device_Release(g_dev);
            g_dev = nd;
            nd = NULL;
            ID3D11Device_GetImmediateContext(g_dev, &g_ctx);
            hook_context();
        }
        if (nd) ID3D11Device_Release(nd);
        RECT rc = {0};
        GetClientRect(d->OutputWindow, &rc);
        g_live_w = d->BufferDesc.Width ? d->BufferDesc.Width : (UINT)rc.right;
        g_live_h = d->BufferDesc.Height ? d->BufferDesc.Height : (UINT)rc.bottom;
        HWND hid = NULL;
        if(!g_ctx || !redirect_ready(f,dev,d->OutputWindow,g_live_w,g_live_h)){
            g_log("frame bridge: required formats or fallback failed preflight; using original output");
            return r_create_sc(f,dev,d,out);
        }
        g_live_state = g_ctx && (hid = hidden_window(g_live_w, g_live_h)) &&
                               fgb_start(g_dev, g_ctx, d->OutputWindow, g_live_w, g_live_h, d->BufferDesc.Format, g_helper, g_sl, g_dir, g_fg, g_log)
                           ? 1 : 2;
        if (g_live_state == 1) {
            history_enable(record_enabled);
            g_rw = g_live_w; g_rh = g_live_h;
            g_sr_want = g_sr_mode != 0;
            g_log("frame bridge: DLSS %s (%s; projection jittered)", SR_KEYS[g_sr_mode],
                  g_ar_ok ? "the modes set Arma's render size" : "render size from Arma's Sampling: 100% = DLAA, below = DLSS upscaling");
            // The helper clamps unsupported multipliers. Use its effective
            // value for both the Reflex limit and the F11 readout.
            desired_fg=g_fg;
            if (g_fg > fgb_fg_max()) g_fg = fgb_fg_max();
            g_refresh = refresh_hz(d->OutputWindow);
            fgp_set_refresh(g_refresh);
            g_out_hwnd = d->OutputWindow;
            cap_apply();
            FgpApply ap={
                .sr=panel_sr,.fg=panel_fg,.motion=panel_motion,.cap=panel_cap,
                .preset=panel_preset,.sharp=panel_sharp,.record=panel_record,
                .vsync=panel_vsync,.fps=panel_fps,.tech=panel_tech
            };
            fgb_set_preset(PRESET_NGX[g_preset]);
            fgb_set_sharpness(SHARP_CON[g_sharp]);
            fgb_set_vsync(g_vsync);
            // motion: MotionMode, -1 when the pass could not be made
            int pok = fgp_init(g_dev, g_ctx, g_live_w, g_live_h, d->BufferDesc.Format, g_sr_mode, (int)g_fg, g_motion_mode, ap);
            fgp_motion_state(g_motion_mode,motion_fallback);
            fgp_set_key(VK_F11, L"F11");   // Arma: F1..F10 pick squad members
            fgp_set_sr_mask(g_ar_ok ? 0x17 : 0x03);   // Off, DLAA, Quality, Performance (with Arma's render size reachable)
            fgp_set_preset(g_preset);
            fgp_set_sharp(g_sharp);
            fgp_set_presets_available(fgb_helper_has_presets());
            fgp_set_vsync(g_vsync);
            fgp_set_vsync_available(fgb_helper_has_vsync());
            fgp_set_vsync_driver(fgb_driver_vsync());
            fgp_set_fps_counter(g_fpsc);
            {   // the drop-downs show the pick; auto shows what runs
                int tsr = g_tech == 1, tfg = g_tech == 1 || g_tech == 3;
                if (g_tech == 0) { tsr = fgb_sr_backend() == 2; tfg = fgb_fg_backend() == 2; }
                fgp_set_tech(tsr, tfg);
            }
            sr_set(g_sr_mode);   // the saved mode: Arma is asked for its size once the first frame is out
            plan_passes();
            fgp_set_cap(g_fcap, g_cap_fps);
            g_log("F11 panel: %s (F11 opens it; arrow keys or the mouse change it; choices are saved)", pok ? "ready" : "NOT available");
            dd.OutputWindow = hid; dd.BufferDesc.Width = g_live_w; dd.BufferDesc.Height = g_live_h;
            if (!dd.Windowed) {
                dd.Windowed = TRUE;
                g_fs_wanted = TRUE;
                g_log("frame bridge: the game asked for exclusive fullscreen - it runs as a borderless window while the bridge is on");
            }
            g_out_hwnd = d->OutputWindow;
        }else{
            forget_game_window(hid);
            fgp_deactivate();cancel_request();release_passes();
        }
    }
    if(replacing && bridge_descriptor(d,width,height) && redirect_ready(f,dev,d->OutputWindow,width,height)){
        HWND hid=hidden_window(width,height);
        if(hid){
            dd.OutputWindow=hid;
            dd.BufferDesc.Width=width;dd.BufferDesc.Height=height;
            dd.Windowed=TRUE;
        }
    }
    HWND candidate=dd.OutputWindow!=d->OutputWindow?dd.OutputWindow:NULL;
    HRESULT hr=r_create_sc(f,dev,&dd,out);
    if(candidate && (FAILED(hr) || !*out)){
        forget_game_window(candidate);
        if(replacing){
            g_log("frame bridge: replacement failed %08lx; existing output unchanged",hr);
            return FAILED(hr)?hr:E_FAIL;
        }
        bridge_off();candidate=NULL;
        hr=r_create_sc(f,dev,d,out);
    }
    if(FAILED(hr) || !*out)return FAILED(hr)?hr:E_FAIL;
    if(replacing && g_live_state!=2)bridge_off();
    if(replacing)fgb_fallback_close();
    HWND old=game_hidden;
    game_hidden=candidate;
    g_hid_sc=candidate?*out:NULL;
    g_fs_wanted=candidate && !d->Windowed;
    take_swapchain(*out);
    if(old && old!=candidate)forget_game_window(old);
    log_sc_desc(candidate?"CreateSwapChain (on the bridge's hidden window)":"CreateSwapChain",d,hr);
    return hr;
}

typedef HRESULT(WINAPI *factory_fn)(REFIID, void **);
static factory_fn r_factory;
static HRESULT WINAPI w_factory(REFIID r, void **out) {
    HRESULT hr = r_factory(r, out);
    if (SUCCEEDED(hr) && out && *out) {
        void **vt = *(void ***)*out;
        void **sl = &vt[offsetof(IDXGIFactoryVtbl, CreateSwapChain) / sizeof(void *)];
        if (!r_create_sc) {
            r_create_sc = *sl;
            patch_slot(sl, (void *)w_create_sc);
            g_create_real = dxgi_own(vt, offsetof(IDXGIFactoryVtbl, CreateSwapChain) / sizeof(void *), (void *)r_create_sc, "CreateSwapChain");
        }
    }
    return hr;
}
