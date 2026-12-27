// GPU synchronization, producer receipts and terminal submission status.

// Streamline reports ready before it builds the first network. Both waits
// must allow this work, including on F11 restarts at a nonzero frame number.
static uint32_t g_first_frame, g_first_sr = UINT32_MAX;
static void note_first_sr(uint32_t n) {
    // Arma may present menus before the first 3D scene.
    if (__atomic_load_n(&g_first_sr, __ATOMIC_RELAXED) == UINT32_MAX)
        __atomic_store_n(&g_first_sr, n, __ATOMIC_RELEASE);
}
static unsigned stall_limit_ms(uint32_t done) {
    return (done == g_first_frame || done == __atomic_load_n(&g_first_sr, __ATOMIC_ACQUIRE)) ? 15000u : 3000u;
}

static wchar_t g_cmd[3 * MAX_PATH + 64];   // the helper's command line (kept for a restart)
static uint32_t previous_wait, sr_wait;
// The render thread and watchdog use a store/load handshake. If exit wins
// admission, no new Wait may be queued. If admission wins, the watchdog
// must observe that target before deciding whether to free a stranded wait.
static uint32_t waits_closed;
static void close_waits(void){
    __atomic_store_n(&waits_closed,1,__ATOMIC_SEQ_CST);
}
static int arm_wait(uint32_t *tracked,uint32_t target){
    __atomic_store_n(tracked,target,__ATOMIC_SEQ_CST);
    return !__atomic_load_n(&waits_closed,__ATOMIC_SEQ_CST);
}
#ifdef FGB_DEV
static int simulate_loss;
void fgb_test_loss(int mode){simulate_loss=mode;}
#endif
static UINT64 completion(ID3D11Fence *f){
#ifdef FGB_DEV
    // Test the removal branch without changing an actual shared GPU counter.
    if(simulate_loss && f==g_fsr)return UINT64_MAX;
#endif
    return ID3D11Fence_GetCompletedValue(f);
}
static volatile LONG switch_cancel;
static int clean_exit;
static int g_limit_auto;
static int late_sr_pending;
static uint32_t submitted_sr=UINT32_MAX, output_sr=UINT32_MAX;
static int signal_inputs(uint64_t value){
    if(__atomic_load_n(&waits_closed,__ATOMIC_ACQUIRE))return 0;
    HRESULT hr=ID3D11DeviceContext4_Signal(g_ctx4,g_fence,value);
    if(SUCCEEDED(hr)){
        ID3D11DeviceContext_Flush(g_ctx);
        hr=ID3D11Device_GetDeviceRemovedReason(g_dev);
    }
    if(SUCCEEDED(hr))return 1;
    g_log("D3D11 signal/flush frame %u SR/FG %u/%u hr %08lx removal %08lx; stopping",g_n,
          g_sh->sr_backend,g_sh->fg_backend,hr,ID3D11Device_GetDeviceRemovedReason(g_dev));
    g_live=0;
    return 0;
}
static int depend_on(ID3D11Fence *fence,uint32_t target,uint32_t *tracked){
    UINT64 value=completion(fence);
    if(value==UINT64_MAX || __atomic_load_n(&waits_closed,__ATOMIC_ACQUIRE))return 0;
    if(value>=target)return 1;
    // Record first. The immediate context itself can stall during Wait.
    if(!arm_wait(tracked,target))return 0;
    HRESULT hr=ID3D11DeviceContext4_Wait(g_ctx4,fence,target);
    if(SUCCEEDED(hr))return 1;
    g_log("D3D11 wait %s frame %u SR/FG %u/%u hr %08lx removal %08lx; stopping",
          tracked==&sr_wait?"SR":"previous",g_n,g_sh->sr_backend,g_sh->fg_backend,hr,
          ID3D11Device_GetDeviceRemovedReason(g_dev));
    g_live=0;
    return 0;
}
static FrameUses need;
static Sample sample_ring[FGB_SAMPLES];
int fgb_sample(uint32_t frame,Sample *out){
    if(frame>=g_n || g_n-frame>=FGB_SAMPLES || !out)return 0;
    const Sample *s=&sample_ring[frame%FGB_SAMPLES];
    if(s->id!=frame+1)return 0;
    *out=*s;
    if(g_sh && (g_sh->helper_caps&FGB_CAP_PROFILE))
        collect_profile((FgbProfileMap*)g_sh,frame,out);
    return 1;
}
static void publish_frame(uint32_t n,int scene,int reset){
    fgb_snapshot(g_sh,n,scene,reset);
    if(g_sh->helper_caps&FGB_CAP_PROFILE)request_profile((FgbProfileMap*)g_sh,n,need.profile);
    if(need.profile){
        Sample *p=&sample_ring[n%FGB_SAMPLES];
        *p=empty_sample(n);
        p->scene=scene;p->game_reset=reset;
        p->requested=g_sh->fg_frames;p->vsync_off=g_sh->vsync_off;
    }
    if(scene!=FGB_SCENE && (g_sh->helper_caps&FGB_CAP_DISPLAY)){
        FgbDisplay *d=&((FgbDisplayMap*)g_sh)->display[n%4];
        d->limit_us=fgb_paused_limit(d->limit_us,d->fg,g_limit_auto);
    }
    if(need.profile)sample_ring[n%FGB_SAMPLES].limit_us=fgb_display(g_sh,n).limit_us;
}
// Counters are the authority. One auto-reset event is sufficient because
// there is only one game-side waiter. Completion before Wait is harmless.
static int await_submission(volatile uint32_t *counter,uint32_t target,unsigned limit){
    if(__atomic_load_n(counter,__ATOMIC_ACQUIRE)>=target)return 1;
    ULONGLONG start=GetTickCount64();
    for(unsigned i=0;;i++){
        if(__atomic_load_n(counter,__ATOMIC_ACQUIRE)>=target)return 1;
        if(g_sh->error)return 0;
        if(i<128){YieldProcessor();continue;}
        ULONGLONG elapsed=GetTickCount64()-start;
        if(elapsed>=limit)return __atomic_load_n(counter,__ATOMIC_ACQUIRE)>=target;
        DWORD rc;
        if(g_ack && (g_sh->helper_caps&FGB_CAP_ACK)){
            HANDLE handles[]={g_helper,g_ack};
            unsigned left=limit-(unsigned)elapsed;
            rc=WaitForMultipleObjects(2,handles,FALSE,left>32?32:left);
        }else rc=WaitForSingleObject(g_helper,1);
        if(rc==WAIT_OBJECT_0 || rc==WAIT_FAILED)return __atomic_load_n(counter,__ATOMIC_ACQUIRE)>=target;
    }
}

int fgb_active(void) { return g_live && g_sh && !g_sh->error && WaitForSingleObject(g_helper, 0) == WAIT_TIMEOUT; }
