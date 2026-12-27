// Exercise the bridge process lifecycle without a GPU or the vendor runtimes.
#include "../fgbridge.c"
#include <stdarg.h>

static void test_log(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    putchar('\n');
}
#define CHECK(c) do { if (!(c)) { printf("FAILED at %d: %s\n", __LINE__, #c); return 1; } } while (0)

static DWORD WINAPI delayed_present(void *unused) {
    (void)unused;
    Sleep(350);
    __atomic_store_n(&g_sh->done, 41, __ATOMIC_RELEASE);
    return 0;
}

// A deliberately inert queue. No real GPU waits are armed by this fixture.
static UINT64 counter;
static int waits,signals,flushes;
static HRESULT wait_rc,signal_rc,device_rc;
static UINT64 STDMETHODCALLTYPE read_value(ID3D11Fence *f){(void)f;return counter;}
static HRESULT STDMETHODCALLTYPE mock_wait(ID3D11DeviceContext4 *c,ID3D11Fence *f,UINT64 n){
    (void)c;(void)f;(void)n;waits++;return wait_rc;
}
static HRESULT STDMETHODCALLTYPE mock_signal(ID3D11DeviceContext4 *c,ID3D11Fence *f,UINT64 n){
    (void)c;(void)f;(void)n;signals++;return signal_rc;
}
static void STDMETHODCALLTYPE mock_flush(ID3D11DeviceContext *c){(void)c;flushes++;}
static HRESULT STDMETHODCALLTYPE removed(ID3D11Device *d){(void)d;return device_rc;}
static ID3D11FenceVtbl counter_functions={.GetCompletedValue=read_value};
static ID3D11Fence sensor={&counter_functions};
static UINT64 STDMETHODCALLTYPE late_counter(ID3D11Fence *f){
    if(f==g_fence)return 2ull*g_n+1;
    return f==g_fsr?counter:g_n;
}
static int late_test(void){
    ID3D11DeviceVtbl dev_ops={.GetDeviceRemovedReason=removed};
    ID3D11Device device={&dev_ops};
    ID3D11FenceVtbl ops={.GetCompletedValue=late_counter};
    ID3D11Fence game={&ops},sr={&ops},display={&ops};
    FgbShared *saved=g_sh;
    FgbExtended map={0};g_sh=&map.base;
    g_dev=&device;g_fence=&game;g_fsr=&sr;g_fdone=&display;
    g_w=g_rw=2560;g_h=g_rh=1440;
    g_live=0;g_hud_done=1;
    submitted_sr=g_n=g_sh->frames=g_sh->done=129712;
    g_sh->sr_frames=g_n+1;
    g_sh->sr_backend=g_sh->fg_backend=2;
    g_sh->helper_caps=FGB_CAP_SNAPSHOT|FGB_CAP_HUD_POST;
    __atomic_store_n(&waits_closed,0,__ATOMIC_RELEASE);
    CHECK(!late_sr_eligible());
    g_sh->helper_caps|=FGB_CAP_LATE_NATIVE;
    CHECK(late_sr_eligible());
    g_rw=1280;CHECK(!late_sr_eligible());g_rw=g_w;
    g_sh->error=1;CHECK(!late_sr_eligible());g_sh->error=0;
    close_waits();CHECK(!late_sr_eligible());
    __atomic_store_n(&waits_closed,0,__ATOMIC_RELEASE);
    counter=g_sh->sr_done=g_n+1;late_sr_pending=1;
    fgb_check_late_sr();
    CHECK(g_live && !late_sr_pending && g_reset_next && ui_incomplete_n==g_n);
    CHECK(map.frame[g_n%4].failed==FGB_LATE_NATIVE && !waits);
    g_live=0;counter=g_n;late_sr_pending=1;
    fgb_check_late_sr();
    CHECK(!g_live && !late_sr_pending && !waits);
    CHECK(WaitForSingleObject(g_helper,1000)==WAIT_OBJECT_0);
    g_dev=NULL;g_fence=g_fsr=g_fdone=NULL;g_sh=saved;g_n=g_hud_done=0;g_live=1;
    puts("Late SR: native resume, incompatible peer, scaled input, error, closed waits and incomplete GPU passed");
    return 0;
}
static int failure_test(void){
    ID3D11DeviceContext4Vtbl ops={.Signal=mock_signal,.Wait=mock_wait};
    ID3D11DeviceContext4 queue={&ops};
    ID3D11DeviceContextVtbl flush_ops={.Flush=mock_flush};
    ID3D11DeviceContext flush={&flush_ops};
    ID3D11DeviceVtbl dev_ops={.GetDeviceRemovedReason=removed};
    ID3D11Device device={&dev_ops};
    g_dev=&device;g_ctx4=&queue;g_ctx=&flush;
    g_live=1;g_fsr=g_fdone=g_fence=&sensor;
    __atomic_store_n(&waits_closed,0,__ATOMIC_RELEASE);
    counter=UINT64_MAX;
    CHECK(fgb_fences_lost() && !depend_on(&sensor,13,&sr_wait) && !waits);
    counter=13;
    CHECK(depend_on(&sensor,13,&sr_wait) && !waits);
    counter=12;
    wait_rc=E_FAIL;
    CHECK(!depend_on(&sensor,13,&sr_wait) && waits==1 && !g_live && sr_wait==13);
    wait_rc=S_OK;g_live=1;
    CHECK(depend_on(&sensor,13,&previous_wait) && waits==2 && previous_wait==13);
    close_waits();
    CHECK(!depend_on(&sensor,14,&sr_wait) && waits==2);
    CHECK(!signal_inputs(42) && !signals);
    __atomic_store_n(&waits_closed,0,__ATOMIC_RELEASE);
    signal_rc=E_FAIL;
    CHECK(!signal_inputs(42) && !g_live && signals==1 && !flushes);
    g_live=1;signal_rc=S_OK;device_rc=DXGI_ERROR_DEVICE_REMOVED;
    CHECK(!signal_inputs(42) && !g_live && signals==2 && flushes==1);
    g_live=1;device_rc=S_OK;
    CHECK(signal_inputs(42) && signals==3 && flushes==2);
    g_dev=NULL;g_ctx=NULL;g_ctx4=NULL;
    g_fsr=g_fdone=g_fence=NULL;
    sr_wait=previous_wait=0;
    puts("Producer: sentinel, failed Wait, closed wait, failed Signal, removal on flush and clean submission passed");
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2) {
        if (!strcmp(argv[1], "sleep")) Sleep(10000);
        if (!strcmp(argv[1], "short")) Sleep(100);
        return 0;
    }
    wchar_t exe[MAX_PATH];
    DWORD len = GetModuleFileNameW(NULL, exe, MAX_PATH);
    CHECK(len && len < MAX_PATH);
    FgbShared shared = {0};
    g_log = test_log;
    g_sh = &shared;
    g_live = 1;
    shared.shown = 4700;
    restart_counter();
    CHECK(!shared.shown && fgb_shown() == 4700);
    shared.shown = 5;
    restart_counter();
    CHECK(fgb_shown() == 4705);
    // Exit before signalling ready, then fail to launch at all.
    swprintf(g_cmd, _countof(g_cmd), L"\"%ls\" exit", exe);
    CHECK(!launch_helper(0) && !g_helper && !g_helper_job);
    swprintf(g_cmd, _countof(g_cmd), L"\"%ls.missing\"", exe);
    CHECK(!launch_helper(0) && !g_helper && !g_helper_job);
    swprintf(g_cmd, _countof(g_cmd), L"\"%ls\" short", exe);
    shared.helper_ok = 1;
    CHECK(launch_helper(0));
    start_watchdog();
    CHECK(!pace_previous(1));   // child exits before publishing
    CHECK(retire_helper(2000) && !g_helper && !g_watchdog && !g_helper_job);
    // A helper that reports ready but never finishes its last frame must
    // not reach fence replacement (there is deliberately no GPU here).
    swprintf(g_cmd, _countof(g_cmd), L"\"%ls\" sleep", exe);
    shared.helper_caps = FGB_CAP_RESTART;
    shared.frames = 1;
    CHECK(launch_helper(0));
    CHECK(fgb_restart(1) == -1);
    CHECK(retire_helper(0));
    shared.done = shared.frames = 40;
    CHECK(launch_helper(1));
    CHECK(stall_limit_ms(40) == 15000 && stall_limit_ms(41) == 3000);
    note_first_sr(75);
    note_first_sr(76);
    CHECK(stall_limit_ms(75) == 15000 && stall_limit_ms(76) == 3000);
    Dependency gpu={0};
    for(int i=0;i<200;i++)CHECK(!stalled(&gpu,0,0));
    for(int i=0;i<60;i++)CHECK(!stalled(&gpu,76,75));
    CHECK(stalled(&gpu,76,75));
    CHECK(!stalled(&gpu,76,76));
    for(int i=0;i<12;i++)CHECK(!stalled(&gpu,77,76));
    CHECK(stalled(&gpu,77,76));
    CHECK(!stalled(&gpu,77,UINT64_MAX));
    for(int i=0;i<12;i++)CHECK(!stalled(&gpu,77+i,76));
    CHECK(stalled(&gpu,89,76) && gpu.target==77);
    CHECK(!stalled(&gpu,90,77) && !gpu.stale);
    CHECK(!stalled(&gpu,90,90) && !gpu.target);
    CHECK(!stalled(&gpu,97,90) && !gpu.stale);
    close_waits();
    CHECK(!arm_wait(&sr_wait,500));
    __atomic_store_n(&waits_closed,0,__ATOMIC_RELEASE);
    CHECK(arm_wait(&previous_wait,501));
    close_waits();
    CHECK(waits_pending() && !arm_wait(&sr_wait,502));
    sr_wait=previous_wait=0;
    puts("Closed admission, rising targets without GPU progress and idle dependency tests passed");
    CHECK(fgb_paused_limit(8334,1,0)==16668 && fgb_paused_limit(8334,1,1)==0);
    CHECK(fgb_paused_limit(4167,3,0)==16668 && !fgb_paused_limit(UINT32_MAX,3,0));
    g_ack=CreateEventW(NULL,FALSE,FALSE,NULL);
    CHECK(g_ack);
    shared.helper_caps|=FGB_CAP_ACK;
    HANDLE delayed = CreateThread(NULL, 0, delayed_present, NULL, 0, NULL);
    CHECK(delayed && pace_previous(41) && shared.done == 41);
    CHECK(WaitForSingleObject(delayed, 1000) == WAIT_OBJECT_0);
    CloseHandle(delayed);
    CHECK(!late_test());
    CHECK(retire_helper(0) && !clean_exit);
    FGB_CLOSE(g_ack);
    shared.done = shared.frames = 0;
    DWORD before = 0, after = 0;
    for (int i = 0; i < 13; i++) {
        swprintf(g_cmd, _countof(g_cmd), L"\"%ls\" sleep", exe);
        shared.helper_ok = 1;
        CHECK(launch_helper(1));
        CHECK(!wcsstr(g_cmd, L" append"));
        start_watchdog();
        CHECK(g_watchdog && fgb_active());
        Sleep(10);
        CHECK(retire_helper(0));
        CHECK(!g_helper && !g_helper_job && !g_watchdog);
        if (!i) CHECK(GetProcessHandleCount(GetCurrentProcess(), &before));
    }
    CHECK(GetProcessHandleCount(GetCurrentProcess(), &after));
    printf("Handles after warmup: %lu, after 12 restarts: %lu\n", before, after);
    CHECK(after <= before);
    CHECK(!failure_test());
    int sr_ok,fg_ok;
    g_gpu_vendor=0x10DE;
    wcscpy(g_gpu_name,L"GeForce RTX 5090");
    shared.sr_backend=shared.fg_backend=2;
    remember_support();fgb_gpu_caps(&sr_ok,&fg_ok);CHECK(sr_ok==-1 && fg_ok==-1);
    shared.helper_caps=FGB_CAP_NV_QUERIED;
    remember_support();fgb_gpu_caps(&sr_ok,&fg_ok);CHECK(!sr_ok && !fg_ok);
    shared.sr_backend=1;
    shared.helper_caps|=FGB_CAP_NV_SR|FGB_CAP_NV_FG;
    remember_support();fgb_gpu_caps(&sr_ok,&fg_ok);CHECK(sr_ok && fg_ok);
    shared.helper_caps=0;shared.sr_backend=2;
    remember_support();fgb_gpu_caps(&sr_ok,&fg_ok);CHECK(sr_ok && fg_ok);
    g_gpu_vendor=0x1002;
    fgb_gpu_caps(&sr_ok,&fg_ok);CHECK(!sr_ok && !fg_ok);
    puts("SDK features over GPU name, mixed and forced-FSR capability history passed");
    fb_failed(E_OUTOFMEMORY,S_OK,100);
    CHECK(fb_status==DXGI_STATUS_OCCLUDED && fb_retry>fb_first_error);
    fb_first_error-=3100;
    fb_failed(E_OUTOFMEMORY,S_OK,100);
    CHECK(fb_status==E_OUTOFMEMORY);
    fb_failures=0;
    fb_failed(E_FAIL,DXGI_ERROR_DEVICE_REMOVED,100);
    CHECK(fb_status==DXGI_ERROR_DEVICE_REMOVED);
    shared.frames=shared.done=8;
    counter=9;g_fsr=&sensor;
    CHECK(launch_helper(1));
    shared.frames=shared.done=9;shared.sr_frames=shared.sr_done=10;
    CHECK(stall_limit_ms(9)==3000 && start_watchdog());
    CHECK(WaitForSingleObject(g_helper,300)==WAIT_TIMEOUT && !shared.error);
    CHECK(arm_wait(&sr_wait,10));
    CHECK(WaitForSingleObject(g_helper,5500)==WAIT_OBJECT_0);
    CHECK(retire_helper(0) && !clean_exit && shared.error && waits_closed && !arm_wait(&sr_wait,11));
    g_fsr=NULL;
    puts("GPU-only SR dependency retired with frames==done and sr_frames==sr_done");
    return 0;
}
