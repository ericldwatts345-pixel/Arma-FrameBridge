// A presentable child swapchain while replacing the helper or after a permanent stop.

// ---- After the bridge, while the game's swapchain sits on a hidden window (the helper died, the back buffer changed
// size, or a new swapchain after a settings change): each frame is copied into a swapchain of our own, so the game does
// not look frozen. It is on a child window covering the game's client area: a swapchain on the game's window itself
// after the helper's is never shown (bridgetest killhelper / stophelper: flip or blit, presents succeed, the window keeps
// the helper's last frame). create: the factory's original CreateSwapChain (the game's factory slot is hooked), NULL =
// the factory's own.
static IDXGISwapChain *g_fb_sc;
static HWND g_fb_wnd;
static RECT g_fb_rc;
static D3D11_TEXTURE2D_DESC g_fb_src;
static ULONGLONG fb_retry,fb_first_error,fb_next_notice;
static unsigned fb_failures;
static HRESULT fb_status=DXGI_STATUS_OCCLUDED;
HRESULT fgb_fallback_status(void){return fb_status;}
// the device of the frames shown: the game's back buffer's (a settings change may come with a new D3D11 device; copying
// its back buffer with the first device's context removed the device, 6.3.2 test: 7204 of 7205 presents 0x887A0005)
static ID3D11Device *g_fb_dev;
static ID3D11DeviceContext *g_fb_ctx;
IDXGISwapChain *fgb_fallback_sc(void) { return g_fb_sc; }
HWND fgb_fallback_window(void) { return g_fb_wnd; }
void fgb_fallback_close(void) {
    fb_retry=0;
    if (g_fb_sc) IDXGISwapChain_Release(g_fb_sc);
    if(g_fb_wnd){
        if(GetWindowThreadProcessId(g_fb_wnd,NULL)==GetCurrentThreadId())DestroyWindow(g_fb_wnd);
        else{ShowWindowAsync(g_fb_wnd,SW_HIDE);PostMessageW(g_fb_wnd,WM_CLOSE,0,0);}
    }
    if (g_fb_ctx) ID3D11DeviceContext_Release(g_fb_ctx);
    if (g_fb_dev) ID3D11Device_Release(g_fb_dev);
    g_fb_sc = NULL;
    g_fb_wnd = NULL;
    g_fb_ctx = NULL;
    g_fb_dev = NULL;
}
static LRESULT CALLBACK fb_child_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    return m == WM_NCHITTEST ? HTTRANSPARENT : DefWindowProcW(h, m, w, l);   // the mouse goes to the game's window under it
}
static void fb_failed(HRESULT hr,HRESULT reason,DWORD cooldown){
    ULONGLONG now=GetTickCount64();
    if(!fb_failures++)fb_first_error=now;
    fb_retry=now+cooldown;
    // Don't claim a visible frame while retrying. A device loss is final
    // immediately. Also surface a persistent creation failure to the game.
    fb_status=FAILED(reason)?reason:now-fb_first_error<3000?DXGI_STATUS_OCCLUDED:
              FAILED(hr)?hr:DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
    if(now>=fb_next_notice || fb_failures==1){
        g_log("frame bridge: fallback unavailable (%08lx, device %08lx, %u attempts, status %08lx)",
              hr,reason,fb_failures,fb_status);
        fb_next_notice=now+3000;
    }
}
static IDXGISwapChain *fb_create(const D3D11_TEXTURE2D_DESC *s, fgb_create_sc_fn create) {
    static const GUID iid_dxgi_device = {0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}};
    static const GUID iid_factory = {0x7b7166ec, 0x21c7, 0x44ae, {0xb2, 0x1a, 0xc9, 0xae, 0x32, 0x1a, 0xe3, 0x69}};
    IDXGIDevice *xd = NULL; IDXGIAdapter *ad = NULL; IDXGIFactory *f = NULL; IDXGISwapChain *sc = NULL;
    HRESULT hr = ID3D11Device_QueryInterface(g_fb_dev, &iid_dxgi_device, (void **)&xd);
    if (SUCCEEDED(hr)) hr = IDXGIDevice_GetAdapter(xd, &ad);
    if (SUCCEEDED(hr)) hr = IDXGIAdapter_GetParent(ad, &iid_factory, (void **)&f);
    if (SUCCEEDED(hr)) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = fb_child_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"fgb_fallback";
        RegisterClassW(&wc);
        GetClientRect(g_hwnd, &g_fb_rc);
        g_fb_wnd = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"fgb_fallback", L"", WS_CHILD | WS_VISIBLE, 0, 0, g_fb_rc.right, g_fb_rc.bottom,
                                   g_hwnd, NULL, wc.hInstance, NULL);
        if (!g_fb_wnd) hr = HRESULT_FROM_WIN32(GetLastError());
    }
    if (SUCCEEDED(hr)) {
        if (!create) create = f->lpVtbl->CreateSwapChain;
        // flip model (the window's other swapchain, the helper's, was flip too); its buffers take no _SRGB format
        DXGI_FORMAT ff = s->Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? DXGI_FORMAT_R8G8B8A8_UNORM
                       : s->Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ? DXGI_FORMAT_B8G8R8A8_UNORM : s->Format;
        DXGI_SWAP_CHAIN_DESC d = {{s->Width, s->Height, {0, 1}, ff, 0, 0}, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, 2, g_fb_wnd, TRUE,
                                  DXGI_SWAP_EFFECT_FLIP_DISCARD, 0};
        hr = create(f, (IUnknown *)g_fb_dev, &d, &sc);
        if (FAILED(hr)) {   // a format flip model does not take: a blit swapchain
            d.BufferDesc.Format = s->Format; d.BufferCount = 1; d.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            hr = create(f, (IUnknown *)g_fb_dev, &d, &sc);
        }
        if (SUCCEEDED(hr)) IDXGIFactory_MakeWindowAssociation(f, g_fb_wnd, DXGI_MWA_NO_WINDOW_CHANGES);   // the game runs its window
    }
    if (FAILED(hr)) {
        sc = NULL;
        if (g_fb_wnd) DestroyWindow(g_fb_wnd);
        g_fb_wnd = NULL;
        fb_failed(hr,ID3D11Device_GetDeviceRemovedReason(g_fb_dev),250);
    }
    if (f) IDXGIFactory_Release(f);
    if (ad) IDXGIAdapter_Release(ad);
    if (xd) IDXGIDevice_Release(xd);
    return sc;
}
// src: the game's back buffer. Returns the swapchain to present (the caller presents it), or NULL: not this frame.
IDXGISwapChain *fgb_fallback_frame(ID3D11Resource *src, fgb_create_sc_fn create) {
    retire_poll();
    static const GUID iid_resource = {0xdc8e63f3, 0xd12b, 0x4952, {0xb4, 0x7b, 0x5e, 0x45, 0x02, 0x6a, 0x86, 0x2d}};
    D3D11_TEXTURE2D_DESC s;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src, &s);
    ID3D11Device *dev = NULL;
    ID3D11Resource_GetDevice(src, &dev);
    UINT support=0;
    if(!dev || !s.Width || !s.Height || s.ArraySize!=1 || s.MipLevels!=1 || !s.SampleDesc.Count ||
       (s.SampleDesc.Count>1 && (FAILED(ID3D11Device_CheckFormatSupport(dev,s.Format,&support)) ||
                                !(support&D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE)))){
        fb_status=DXGI_ERROR_UNSUPPORTED;
        if (dev) ID3D11Device_Release(dev);
        return NULL;
    }
    if (g_fb_sc && (s.Width != g_fb_src.Width || s.Height != g_fb_src.Height || s.Format != g_fb_src.Format || dev != g_fb_dev)) {
        if (dev != g_fb_dev) g_log("frame bridge: the game's frames come from another D3D11 device now - the mod's swapchain follows");
        fgb_fallback_close();
    }
    if (!g_fb_sc) {
        if(GetTickCount64()<fb_retry){ID3D11Device_Release(dev);return NULL;}
        if (g_fb_dev) ID3D11Device_Release(g_fb_dev);
        if (g_fb_ctx) ID3D11DeviceContext_Release(g_fb_ctx);
        g_fb_dev = dev;   // the reference GetDevice gave
        ID3D11Device_GetImmediateContext(dev, &g_fb_ctx);
        dev = NULL;
        if(!(g_fb_sc=fb_create(&s,create)))return NULL;
        g_fb_src = s;
        fb_retry=0;
        g_log("frame bridge: the game's frames now go to its window through the mod's own swapchain (%ux%u)", s.Width, s.Height);
    }
    if (dev) ID3D11Device_Release(dev);
    RECT rc={0};
    fb_status=DXGI_STATUS_OCCLUDED;
    if(!GetClientRect(g_hwnd,&rc) || rc.right<=0 || rc.bottom<=0 || IsIconic(g_hwnd))return NULL;
    if (rc.right != g_fb_rc.right || rc.bottom != g_fb_rc.bottom) {   // the game resized its window: the child follows
        g_fb_rc = rc;
        MoveWindow(g_fb_wnd, 0, 0, rc.right, rc.bottom, FALSE);
    }
    ID3D11Resource *bb = NULL;
    HRESULT hr=IDXGISwapChain_GetBuffer(g_fb_sc,0,&iid_resource,(void**)&bb);
    if(FAILED(hr) || !bb){
        HRESULT reason=ID3D11Device_GetDeviceRemovedReason(g_fb_dev);
        fgb_fallback_close();
        fb_failed(hr,reason,100);
        return NULL;
    }
    if(s.SampleDesc.Count>1)ID3D11DeviceContext_ResolveSubresource(g_fb_ctx,bb,0,src,0,s.Format);
    else ID3D11DeviceContext_CopyResource(g_fb_ctx,bb,src);
    ID3D11Resource_Release(bb);
    fb_status=S_OK;fb_failures=0;
    return g_fb_sc;
}
