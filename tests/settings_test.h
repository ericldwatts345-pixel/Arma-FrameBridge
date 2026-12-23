// Exercise re-entrant main-thread requests and F11 callbacks with the
// engine replaced by a controlled, delayed change of size.
static HANDLE sampling_in,sampling_out;
static int delayed_mode, request_calls;
static UINT requested[2];
int fixture_sampling(UINT w,UINT h,UINT old_w,UINT old_h){
    (void)old_w;(void)old_h;
    if(!delayed_mode)return 0;
    requested[0]=w;requested[1]=h;request_calls++;
    render_request(); // a nested pump must not make a second call
    if(delayed_mode==1)return 1;
    SetEvent(sampling_in);
    return WaitForSingleObject(sampling_out,3000)==WAIT_OBJECT_0;
}
static DWORD WINAPI post_sampling(void *action){
    if(WaitForSingleObject(sampling_in,2000)!=WAIT_OBJECT_0)return 1;
    if(action)cancel_request();
    else request_size(W/2,H/2);
    SetEvent(sampling_out);
    return 0;
}
static size_t snapshot_settings(unsigned char buf[1024]){
    FILE *fp=_wfopen(g_set_path,L"rb");
    if(!fp)return 0;
    size_t n=fread(buf,1,1024,fp);
    fclose(fp);return n;
}
static int settings_fixture(void){
    sampling_in=CreateEventW(NULL,FALSE,FALSE,NULL);
    sampling_out=CreateEventW(NULL,FALSE,FALSE,NULL);
    CHECK(sampling_in && sampling_out,"request test events");
    for(int cancel=0;cancel<=1;cancel++){
        request_size((W*2+1)/3,(H*2+1)/3);
        delayed_mode=2;
        HANDLE poster=CreateThread(NULL,0,post_sampling,(void*)(uintptr_t)cancel,0,NULL);
        CHECK(poster,"request test sender");
        render_request();
        DWORD result;
        CHECK(WaitForSingleObject(poster,3000)==WAIT_OBJECT_0 &&
              GetExitCodeThread(poster,&result) && !result,"request lock held across engine work");
        CloseHandle(poster);
        CHECK(!request_busy && requested[0]==(W*2+1)/3 && requested[1]==(H*2+1)/3 &&
              !!g_req_on==!cancel,"returning engine call erased a newer request");
        delayed_mode=1;
        render_request();
        CHECK(request_calls==2+cancel && !g_req_on,"cancelled request ran or new request was dropped");
        if(!cancel)CHECK(requested[0]==W/2 && requested[1]==H/2,"mixed request dimensions");
    }
    CloseHandle(sampling_in);CloseHandle(sampling_out);
    request_size(W/2,H/2);request_deadline=GetTickCount64();
    render_request();render_request_age();
    CHECK(!g_req_on && request_calls==3,"expired request ran");
    request_size(W/2,H/2);g_live_state=2;
    render_request();cancel_request();g_live_state=1;
    CHECK(!g_req_on && request_calls==3,"request ran during fallback");
    delayed_mode=0;
    puts("Delayed and re-entrant Sampling replacement, cancellation, expiry and stop passed");

    unsigned initial_hz=g_refresh;
    g_refresh=144;cap_apply();CHECK(g_cap_fps==72 && s_limit_us==6945,"144 Hz cap");
    g_refresh=60;cap_apply();CHECK(g_cap_fps==30 && s_limit_us==16667,"60 Hz cap");
    g_refresh=0;cap_apply();CHECK(!g_cap_fps && !s_limit_us,"unknown refresh");
    g_refresh=initial_hz;cap_apply();
    CHECK(measured_mode(1280,720,2560,1440,1)==4 && measured_mode(1707,960,2560,1440,1)==2 &&
          measured_mode(1707,945,2560,1440,1)<0 && measured_mode(1920,1080,2560,1440,1)<0 &&
          measured_mode(2048,1152,2560,1440,1)<0 && measured_mode(2560,1440,2560,1440,0)==0 &&
          measured_mode(2560,1440,2560,1440,1)==1 && measured_mode(2560,1441,2560,1440,1)<0,
          "two-axis measured preset policy");
    // Simulate a committed action and ensure that the file cannot change
    // during collection, in a temporary sweep or before a live switch.
    unsigned written=committed_files;
    batching=1;
    fgp_test_choose(0,4);fgp_test_choose(1,0);fgp_test_choose(2,MOTION_WORLD);
    fgp_test_choose(3,2);fgp_test_choose(4,2);fgp_test_choose(5,0);
    fgp_test_choose(6,1);fgp_test_choose(7,0);
    batching=0;CHECK(committed_files==written,"saved a partial edit");
    panel_commit();CHECK(committed_files==written+1 && record_enabled && g_sr_mode==4,"batched edit");
    batching=1;fgp_test_choose(20,0);batching=0;
    CHECK(committed_files==written+1 && g_motion_mode==MOTION_WORLD,"Auto changed in-flight frame");
    panel_commit();
    CHECK(committed_files==written+2 && !record_enabled && g_motion_mode==MOTION_FULL &&
          g_preset==0 && g_sharp==2 && g_fcap==1 && g_sr_mode==1 && g_fg==1,"Auto did not commit once");
    unsigned char before[1024],after[1024];
    size_t n=snapshot_settings(before);
    CHECK(n && n<1024,"options snapshot");
    temporary_settings=1;
    sweep_set(1,-1,-1,-1,-1,-1);
    CHECK(n==snapshot_settings(after) && !memcmp(before,after,n),"temporary FSR leaked");
    sweep_set(0,-1,-1,-1,-1,-1);
    temporary_settings=0;
    CHECK(n==snapshot_settings(after) && !memcmp(before,after,n) && !g_tech,"Auto was not restored");
    can_restart=1;
    batching=1;fgp_test_choose(9,1);batching=0;panel_commit();
    CHECK(save_after_switch && g_switch && committed_files==written+2 &&
          n==snapshot_settings(after) && !memcmp(before,after,n),"unconfirmed switch changed settings");
    g_switch=save_after_switch=g_tech=can_restart=0;
    fgp_set_tech(0,0);
    cancel_request();
    puts("144/60/unknown refresh, preset pairs, atomic Auto, temporary sweep and unconfirmed switch passed");
    return 0;
}
