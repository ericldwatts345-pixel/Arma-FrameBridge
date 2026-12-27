// Watchdog, replacement helper, owner-thread recovery and final resource teardown.

// The game's GPU waits on the helper's fences (wait_previous, the DLSS pickup in fgb_hudless) end only when the helper
// signals them. With the helper gone (quit mid-frame, crashed) they would hang the game's GPU (driver reset): the fences
// are signalled past any frame here, through a D3D12 device on the game's GPU (a D3D11 fence has no CPU Signal).
static int waits_pending(void){
    UINT64 done=g_fdone?ID3D11Fence_GetCompletedValue(g_fdone):0;
    UINT64 sr=g_fsr?ID3D11Fence_GetCompletedValue(g_fsr):0;
    return done<__atomic_load_n(&previous_wait,__ATOMIC_SEQ_CST) || sr<__atomic_load_n(&sr_wait,__ATOMIC_SEQ_CST);
}
static void release_gpu_waits(void) {
    if(!g_dev || !waits_pending())return;
    static const GUID iid_dxgi_device = {0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}};
    static const GUID iid_d3d12_device = {0x189819f1, 0x1db6, 0x4b57, {0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7}};
    static const GUID iid_d3d12_fence = {0x0a753dcf, 0xc4d8, 0x4b91, {0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76}};
    HMODULE m = LoadLibraryExA("d3d12.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    PFN_D3D12_CREATE_DEVICE create = m ? (PFN_D3D12_CREATE_DEVICE)(void *)GetProcAddress(m, "D3D12CreateDevice") : NULL;
    IDXGIDevice *xd = NULL; IDXGIAdapter *ad = NULL; ID3D12Device *d = NULL;
    int n = 0;
    if (create && SUCCEEDED(ID3D11Device_QueryInterface(g_dev, &iid_dxgi_device, (void **)&xd)) && SUCCEEDED(IDXGIDevice_GetAdapter(xd, &ad)) &&
        SUCCEEDED(create((IUnknown *)ad, D3D_FEATURE_LEVEL_11_0, &iid_d3d12_device, (void **)&d))) {
        HANDLE fences[2] = {g_handles[1], g_handles[2]};   // fsr, fdone
        for (int i = 0; i < 2; i++) {
            ID3D12Fence *f = NULL;
            if (fences[i] && SUCCEEDED(ID3D12Device_OpenSharedHandle(d, fences[i], &iid_d3d12_fence, (void **)&f))) {
                n += SUCCEEDED(ID3D12Fence_Signal(f, 1ull << 62));
                ID3D12Fence_Release(f);
            }
        }
        ID3D12Device_Release(d);
    }
    if (ad) IDXGIAdapter_Release(ad);
    if (xd) IDXGIDevice_Release(xd);
    if (m) FreeLibrary(m);
    g_log("frame bridge: %d of 2 helper fences released for the game's GPU", n);
}

// CPU acknowledgement and both D3D11 dependencies progress independently.
// Count polls, not wall time across system sleep. A paused game with no
// outstanding work can wait indefinitely. Never suspend the game thread.
typedef struct {UINT64 last; uint32_t target,stale;} Dependency;
static int stalled(Dependency *d,uint32_t target,UINT64 completed){
    // New CPU submissions can keep advancing the tail while the GPU has
    // made no progress. Keep the oldest unsatisfied dependency in that case.
    if(!target || completed==UINT64_MAX || completed>=target){
        d->target=d->stale=0;
    }else if(!d->target || target<d->target || completed!=d->last){
        d->target=target;d->stale=0;
    }else d->stale++;
    d->last=completed;
    return d->target && d->stale>=stall_limit_ms(d->target-1)/250;
}
static int stuck_wait(Dependency *d,uint32_t *watch,ID3D11Fence *f){
    uint32_t n=__atomic_load_n(watch,__ATOMIC_ACQUIRE);
    return n && f && stalled(d,n,ID3D11Fence_GetCompletedValue(f));
}
static DWORD WINAPI watchdog(void *arg){
    HANDLE process=(HANDLE)arg;
    Dependency host={0},sr={0},present={0};
    for(;;){
        DWORD rc=WaitForSingleObject(process,250);
        uint32_t f=__atomic_load_n(&g_sh->frames,__ATOMIC_ACQUIRE);
        if(f==FGB_QUIT)break; // join and emergency release now belong to fgb_stop
        if(rc==WAIT_OBJECT_0){
            close_waits();
            if(g_dev){release_gpu_waits();g_log("frame bridge watchdog: unexpected helper exit");}
            break;
        }
        uint32_t d=__atomic_load_n(&g_sh->done,__ATOMIC_ACQUIRE);
        if(rc==WAIT_FAILED || stalled(&host,f>d?d+1:0,d) ||
           stuck_wait(&sr,&sr_wait,g_fsr) || stuck_wait(&present,&previous_wait,g_fdone)){
            __atomic_store_n(&g_sh->error,1,__ATOMIC_RELEASE);
            close_waits();
            TerminateProcess(process,1);
            if(WaitForSingleObject(process,1000)==WAIT_OBJECT_0){
                if(g_dev)release_gpu_waits();
                g_log("watchdog: helper stopped, CPU %u/%u SR GPU %llu/%u present GPU %llu/%u",
                      d,f,(unsigned long long)sr.last,sr.target,(unsigned long long)present.last,present.target);
                break;
            }
            g_log("watchdog: helper exit unconfirmed, retaining fences");
        }
    }
    return 0;
}

// Each replacement needs a fresh child window for its swapchain.
static HWND g_sw_wnd;   // the window of a helper started by an F11 switch (fgb_restart)
static LRESULT CALLBACK fb_child_proc(HWND h, UINT m, WPARAM w, LPARAM l);
static RECT switch_size;
static int switch_hidden;
static void retire_window(void){
    HWND h=g_sw_wnd;
    g_sw_wnd=NULL;
    if(!h || !IsWindow(h))return;
    if(GetWindowThreadProcessId(h,NULL)==GetCurrentThreadId()){
        ShowWindow(h,SW_HIDE);DestroyWindow(h);
    }else{
        ShowWindowAsync(h,SW_HIDE);PostMessageW(h,WM_CLOSE,0,0);
    }
}
static void resize_window(void){
    RECT rc;
    if(!g_sw_wnd || GetWindowThreadProcessId(g_sw_wnd,NULL)!=GetCurrentThreadId() ||
       !GetClientRect(g_hwnd,&rc))return;
    if(rc.right<=0 || rc.bottom<=0 || IsIconic(g_hwnd)){
        if(!switch_hidden)ShowWindow(g_sw_wnd,SW_HIDE);
        switch_hidden=1;
        return;
    }
    if(!EqualRect(&rc,&switch_size) && MoveWindow(g_sw_wnd,0,0,rc.right,rc.bottom,FALSE))switch_size=rc;
    if(switch_hidden){ShowWindow(g_sw_wnd,SW_SHOWNOACTIVATE);switch_hidden=0;}
}
int fgb_can_restart(void) {
#ifdef FGB_DEV
    if(simulate_loss==2)return 0;
#endif
    return fgb_active() && (g_sh->helper_caps & FGB_CAP_RESTART);
}
// the helper's fences at all ones: Windows completes a lost D3D12 device's shared fences for good (a GPU reset of the
// helper, AGENT_LOG 166 / 173; RenoDX hit it too); every wait between game and helper would pass, frames out of order
int fgb_fences_lost(void) {
    return g_live && g_fsr && g_fdone &&
           (completion(g_fsr)==UINT64_MAX || completion(g_fdone)==UINT64_MAX ||
            (g_fence && completion(g_fence)==UINT64_MAX));
}
// Draining and starting a helper can take seconds. The owner thread
// alone touches its windows and immediate context. It renders the game
// through the fallback child while process waits run on a worker.
enum SwitchPhase { SW_NONE, SW_DRAIN, SW_EXIT, SW_START };
static struct {
    enum SwitchPhase phase;
    uint32_t frame,tech;
    ULONGLONG start;
    HANDLE worker;
    DWORD owner;
} switching;
static void quit_child(void){
    __atomic_store_n(&g_sh->frames,FGB_QUIT,__ATOMIC_RELEASE);
    SetEvent(g_wake);SetEvent(g_wake2);
}
static int prepare_replacement(uint32_t f,unsigned tech,int covered){
    if(!clean_exit || waits_pending() || FAILED(ID3D11Device_GetDeviceRemovedReason(g_dev))){
        g_log("frame bridge: cannot verify GPU retirement, discarding the session");
        return -1;
    }
    retire_window();
    {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = fb_child_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"fgb_switch";
        RegisterClassW(&wc);
        RECT rc = {0};
        GetClientRect(g_hwnd, &rc);
        g_sw_wnd = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"fgb_switch", L"", WS_CHILD | (covered?0:WS_VISIBLE), 0, 0, rc.right, rc.bottom, g_hwnd, NULL,
                                   wc.hInstance, NULL);
        if (!g_sw_wnd) { g_log("frame bridge: switch window not made (%lu)", GetLastError()); g_live = 0; release_gpu_waits(); return -1; }
        switch_size=rc;switch_hidden=covered;
        g_sh->hwnd = (uint32_t)(UINT_PTR)g_sw_wnd;
    }
    restart_counter();
    g_sh->helper_ok = 0; g_sh->error = 0; g_sh->helper_caps = 0; g_sh->fg_max = 0; g_sh->driver_vsync = 0;
    g_sh->sr_backend = g_sh->fg_backend = 0;
    g_tech = tech; g_sh->tech = tech;
    if (!make_fences(f)) { retire_window();g_log("frame bridge: switch fences not made - off"); g_live = 0; return -1; }
#ifdef FGB_DEV
    simulate_loss=0;
#endif
    g_sh->done=f;
    g_sh->sr_frames=g_sh->sr_done=f;
    submitted_sr=output_sr=UINT32_MAX;
    frame_ui=NULL;frame_coverage=NULL;projection_clean=0;
    g_waited=g_hud_done=g_hud_post=0;
    g_have_prev=prior_seeded=prior_valid=gun_history_valid=compose.valid=sky.valid=0;
    cabin.valid=cabin.queued=cabin.relative=cabin.enter=0;cabin.streak=0;
    g_mv_frame=~0u;
    __atomic_store_n(&g_sh->frames, f, __ATOMIC_RELEASE);
    g_reset_next = 1;   // no DLSS / FSR history across the switch
    return 1;
}
static int replacement_ready(void){
    if(!start_watchdog()){
        g_live=0;retire_helper(0);retire_window();return -1;
    }
    resize_window();
    remember_support();
    if (g_sh->fg_frames > g_sh->fg_max) g_sh->fg_frames = g_sh->fg_max;
    static const char *const be[3] = {"none", "NVIDIA DLSS", "AMD FSR"};
    g_log("frame bridge: switched - upscaling %s, frame generation %s (frame generation up to %ux)", be[fgb_sr_backend() % 3],
          be[fgb_fg_backend() % 3], g_sh->fg_max + 1);
    return 1;
}

static DWORD WINAPI replace_worker(void *stage){
    if((UINT_PTR)stage==SW_EXIT)return retire_helper(5000) && clean_exit;
    return !switch_cancel && launch_helper(1);
}
static int switch_job(enum SwitchPhase phase){
    switching.phase=phase;
    switching.worker=CreateThread(NULL,0,replace_worker,(void*)(UINT_PTR)phase,0,NULL);
    return switching.worker!=NULL;
}
int fgb_switch_begin(unsigned tech){
    if(switching.phase!=SW_NONE || !fgb_can_restart() || fgb_fences_lost())return 0;
    ID3D11DeviceContext_Flush(g_ctx);
    InterlockedExchange(&switch_cancel,0);
    switching.phase=SW_DRAIN;
    switching.frame=__atomic_load_n(&g_sh->frames,__ATOMIC_ACQUIRE);
    switching.tech=tech;
    switching.start=GetTickCount64();
    switching.owner=GetCurrentThreadId();
    return 1;
}
// Return 0 for pending, -1 for terminal fallback, 1 for switched.
int fgb_switch_poll(void){
    if(switching.owner!=GetCurrentThreadId() || switching.phase==SW_NONE)return -1;
    uint32_t f=switching.frame;
    if(switching.phase==SW_DRAIN){
        if(!fgb_active() || fgb_fences_lost() || !g_fdone)return -1;
        UINT64 value=ID3D11Fence_GetCompletedValue(g_fdone);
        if(value==UINT64_MAX)return -1;
        if(__atomic_load_n(&g_sh->done,__ATOMIC_ACQUIRE)<f || value<f){
            if(GetTickCount64()-switching.start>=stall_limit_ms(f?f-1:0))return -1;
            return 0;
        }
        quit_child();
        return switch_job(SW_EXIT)?0:-1;
    }
    DWORD rc=WaitForSingleObject(switching.worker,0),success=0;
    if(rc==WAIT_TIMEOUT)return GetTickCount64()-switching.start>53000?-1:0;
    if(rc!=WAIT_OBJECT_0)return -1;
    GetExitCodeThread(switching.worker,&success);
    FGB_CLOSE(switching.worker);
    if(!success)return -1;
    if(switching.phase==SW_EXIT){
        if(prepare_replacement(f,switching.tech,1)<0)return -1;
        return switch_job(SW_START)?0:-1;
    }
    switching.phase=SW_NONE;
    return replacement_ready();
}
static int cancel_switch(void){
    if(switching.phase==SW_NONE)return 1;
    InterlockedExchange(&switch_cancel,1);
    if(switching.worker && WaitForSingleObject(switching.worker,9000)!=WAIT_OBJECT_0){
        g_log("frame bridge: replacement worker still owns resources; quarantining them");return 0;
    }
    FGB_CLOSE(switching.worker);
    switching.phase=SW_NONE;
    return 1;
}

// Emergency recovery and the offline harness have no guaranteed visible
// transition surface. Reuse only after both queues and the child retire.
int fgb_restart(unsigned tech){
    if(!fgb_can_restart() || switching.phase!=SW_NONE)return 0;
    uint32_t f=__atomic_load_n(&g_sh->frames,__ATOMIC_ACQUIRE);
    if(!await_submission(&g_sh->done,f,2000))return -1;
    if(!g_fdone || !g_ctx)return -1;
    ID3D11DeviceContext_Flush(g_ctx);
    ULONGLONG start=GetTickCount64();
    while(f){
        UINT64 value=ID3D11Fence_GetCompletedValue(g_fdone);
        // On loss require the helper's independent queue drain proof.
        if(value==UINT64_MAX || value>=f)break;
        if(!fgb_active() || GetTickCount64()-start>=stall_limit_ms(f-1))return -1;
        Sleep(1);
    }
    quit_child();
    if(!retire_helper(5000) || prepare_replacement(f,tech,0)<0 || !launch_helper(1)){
        g_live=0;retire_window();return -1;
    }
    return replacement_ready();
}

// Session resources are independent of the fallback swapchain and its
// device/context references. The helper may still own GPU work until joined.
static void release_session(void){
    tq_close();
    pack_history=NULL;g_sr_last=NULL;frame_ui=NULL;frame_coverage=NULL;
    early_rgb=early_z=NULL;
    sight_release();
    cabin_release();
    memset(g_gl_in,0,sizeof g_gl_in);
    memset(g_lr_in,0,sizeof g_lr_in);
    for(unsigned i=0;i<_countof(g_tq);i++)
        for(unsigned j=0;j<TQ_N;j++)FGB_DROP(g_tq[i][j]);
    for(int i=0;i<4;i++)FGB_DROP(overlayGuard.read[i]);
    for(int i=0;i<2;i++){
        FGB_DROP(sky.read[i]);FGB_DROP(sky.write[i]);
        FGB_DROP(rotor.model[i]);FGB_DROP(rotor.write[i]);
        FGB_DROP(g_srout_srv[i]);FGB_DROP(g_srout[i]);
    }
    compose_release();
    FGB_DROP(overlayGuard.cs);FGB_DROP(overlayGuard.out);FGB_DROP(overlayGuard.counts);FGB_DROP(overlayGuard.final);
    FGB_DROP(overlayGuard.layer);FGB_DROP(rider.estimate);FGB_DROP(rider.refine);FGB_DROP(rider.patches);
    FGB_DROP(rider.decision);FGB_DROP(rider.priorDecision);FGB_DROP(rider.field);FGB_DROP(rider.label);
    FGB_DROP(rider.priorLabel);FGB_DROP(rider.color);FGB_DROP(rider.previous);FGB_DROP(rotor.cs);
    FGB_DROP(hand.cs);FGB_DROP(hand.verify);FGB_DROP(hand.view);FGB_DROP(hand.seed);
    FGB_DROP(hand.out);FGB_DROP(hand.scratch);FGB_DROP(g_up_vs);FGB_DROP(g_up_ps);
    FGB_DROP(up_size);    FGB_DROP(g_up_dss);FGB_DROP(g_up_rs);FGB_DROP(gun_history_srv);FGB_DROP(gun_history);
    FGB_DROP(g_lp_srv);FGB_DROP(g_lp_bb);FGB_DROP(g_lp_ps);FGB_DROP(g_gl_orig_srv);
    FGB_DROP(g_gl_orig);FGB_DROP(g_gli_uav);FGB_DROP(g_gli_tmp);FGB_DROP(g_gli_cs);FGB_DROP(g_single_cs);
    FGB_DROP(g_gl_dss);FGB_DROP(g_gl_rs);FGB_DROP(g_gl_bs);FGB_DROP(g_gl_cb);
    FGB_DROP(g_gl_vs);FGB_DROP(g_gl_ps);FGB_DROP(g_lr_bs_ui);FGB_DROP(g_lr_bs_mul);
    FGB_DROP(g_lr_ps);FGB_DROP(g_gl_hud_srv);FGB_DROP(g_react_hdr);FGB_DROP(g_react_cb);
    FGB_DROP(g_react_cs);FGB_DROP(g_cur_srv);FGB_DROP(g_opq_srv);FGB_DROP(g_cur);
    FGB_DROP(g_opq);FGB_DROP(g_ui_rtv);FGB_DROP(g_ui);FGB_DROP(g_react_rtv);
    FGB_DROP(g_react_uav);FGB_DROP(g_react);FGB_DROP(g_fill_cb);FGB_DROP(g_mvobj_srv);
    if(g_log)g_log("World: motion snapshot copies %llu KiB",snapshot_bytes>>10);
    snapshots_tried=prior_failed=prior_valid=prior_seeded=0;
    FGB_DROP(g_mvcam_srv);FGB_DROP(g_mvcam);FGB_DROP(g_mvobj);FGB_DROP(g_fill_cs);
    FGB_DROP(rotation_srv);FGB_DROP(rotation_rtv);FGB_DROP(g_gl_d32_srv);FGB_DROP(g_motion_srv);
    FGB_DROP(g_scene_srv);FGB_DROP(g_sharp_cb);FGB_DROP(g_sharp_uav);FGB_DROP(g_sharp);
    FGB_DROP(g_sharp_cs);FGB_DROP(g_cb);FGB_DROP(g_cs);FGB_DROP(prior_depth_srv);
    FGB_DROP(prior_depth);FGB_DROP(g_dcopy_srv);FGB_DROP(g_dcopy);FGB_DROP(g_mv_uav);
    FGB_DROP(g_d32_uav);FGB_DROP(g_mv);FGB_DROP(g_d32);FGB_DROP(g_hud);
    FGB_DROP(g_final);FGB_DROP(g_fdone);FGB_DROP(g_fsr);FGB_DROP(g_fence);
    FGB_CLOSE(g_ui_handle);FGB_CLOSE(g_react_handle);
    for(unsigned i=0;i<_countof(g_handles);i++)FGB_CLOSE(g_handles[i]);
    FGB_CLOSE(g_lat_ev);FGB_CLOSE(g_ack);FGB_CLOSE(g_wake2);FGB_CLOSE(g_wake);
    if(g_sh && g_map)UnmapViewOfFile(g_sh);
    g_sh=NULL;FGB_CLOSE(g_map);
#ifdef FGB_RELEASE
    FGB_CLOSE(g_helper_pin);
#endif
    FGB_DROP(g_ctx4);FGB_DROP(g_ctx);FGB_DROP(g_dev);
}
static int retirement_pending;
void fgb_stop(void){
    late_sr_pending=0;
    retirement_pending=1;
    if(!cancel_switch())return;
    close_waits();
    g_live=0;
    retire_window();
    if(g_helper && g_sh)quit_child();
    if(!retire_helper(5000))return;
    release_gpu_waits();
    release_session();
    retirement_pending=0;
}
// Keep an unresponsive child isolated, then reclaim the held session
// on the window owner when all three users are positively gone.
static void retire_poll(void){
    if(!retirement_pending)return;
    if(switching.worker && WaitForSingleObject(switching.worker,0)!=WAIT_OBJECT_0)return;
    if(g_helper && WaitForSingleObject(g_helper,0)!=WAIT_OBJECT_0){
        if(g_sh && g_sh->frames!=FGB_QUIT)quit_child();
        return;
    }
    if(g_watchdog && WaitForSingleObject(g_watchdog,0)!=WAIT_OBJECT_0)return;
    fgb_stop();
}
