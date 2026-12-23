// Frame-boundary policy for panel requests and the main-thread engine Sampling path.

// ---- the panel's choices
// each mode's render size / output size (0: not one of Arma's ratios, greyed out)
static const float SR_RATIO[6] = {1, 1, 2.0f / 3, 0, 0.5f, 0};
static const unsigned CAP_FPS[5] = {0, 0, 60, 90, 120};
// the shared helper's options, as Rome 2's: DLSS preset (NVIDIA's model: default = K for DLAA / Quality, M Performance),
// sharpening of the upscaled picture (AMD's RCAS con), V-Sync of the shown frames, the frame-rate counter's corner, and the
// technology (auto: NVIDIA DLSS where the GPU has it, AMD FSR for the rest; fsr; dlss; mixed: DLSS + AMD FSR frame generation)
static const unsigned PRESET_NGX[5] = {0, 10, 11, 12, 13};
static const float SHARP_CON[4] = {0, 0.42f, 0.66f, 0.87f};
static unsigned tech_helper(void) { return g_tech == 1 ? 2 : g_tech == 3 ? 3 : 1; }   // fgbridge.c's: auto and dlss both 1
// A chosen preset is persistent. These dimensions belong to the game
// and may have come from a different menu or from a previous selection.
static int measured_mode(UINT w,UINT h,UINT ow,UINT oh,int want){
    if(!w || !h || !ow || !oh || w>ow || h>oh)return -1;
    if(w==ow && h==oh)return want?1:0;
    if(abs((int)(3*w)-(int)(2*ow))<=3 && abs((int)(3*h)-(int)(2*oh))<=3)return 2;
    if(abs((int)(2*w)-(int)ow)<=2 && abs((int)(2*h)-(int)oh)<=2)return 4;
    return -1;
}
static void sr_apply(void) {   // DLSS on when chosen, and always below native (see g_rw)
    int below=g_rw<g_live_w || g_rh<g_live_h;
    int valid=g_rw && g_rh && g_rw<=g_live_w && g_rh<=g_live_h;
    if(mip_device && (mip_device!=g_dev || mip_w!=g_rw || mip_output!=g_live_w))mip_reset();
    g_sr_on=(g_sr_want || below) && valid;
    fgp_set_effective(g_sr_on);   // Sampling above 100%: no DLSS (it cannot scale down)
    if (!g_sr_on) g_jx = g_jy = 0;
    fgb_set_sr(g_sr_on, g_rw, g_rh);
    fgp_requested(g_sr_mode,(int)desired_fg);
    fgp_set_sr(measured_mode(g_rw,g_rh,g_live_w,g_live_h,g_sr_want));
    fgp_set_note(!valid ? L"Sampling above 100% disables reconstruction. Set it to 100% or below."
                 : !g_sr_want && below ? L"Below 100% Sampling, upscaling stays on. Set Arma to 100% to turn it off."
                 : !g_ar_ok ? L"Automatic Sampling unavailable for this game build. Use Arma's Sampling setting."
                 : NULL);
    fgp_set_sr_choices(6);   // all six drawn; fgp_set_sr_mask says which take a click (the caption shows the render size)
}
static void sr_set(int mode) {   // 0 off, 1 DLAA, 2 Quality, 4 Performance
    __atomic_store_n(&g_sr_mode,mode>=0 && mode<6?mode:0,__ATOMIC_RELEASE);
    g_sr_want = g_sr_mode != 0;
    float r = SR_RATIO[g_sr_mode];
    if (g_ar_ok && r > 0) {   // Arma renders at the mode's size (asked once the frame is out)
        UINT w = (UINT)(g_live_w * r + 0.5f), h = (UINT)(g_live_h * r + 0.5f);
        request_size(w,h);
    }else cancel_request();
    sr_apply();
}
// Scoped (DLSS_LOG 66): the world camera's zoom (its projection's x scale) over 1.12x the least seen (hip: 1.0 at the
// default field of view; RHS 3D aimed 1.25, zoomed 3-6, RHS 2D 8.6, a red dot 1.0) for 6 frames; out after 15 below.
// Only the lens's motion pass (fgbridge.c) runs then. Switching to native while scoped was tried: each render-size change
// froze Arma 0.6-0.7 s (it rebuilds its targets), every time the scope went up or down.
static float g_fx_min = 1e9f; static int g_scoped, g_scope_run;
static void scope_tick(float fx) {
    if (!(fx > 0.05f)) return;
    if (fx < g_fx_min) g_fx_min = fx;
    int want = fx > g_fx_min * 1.12f;
    if (want == g_scoped) { g_scope_run = 0; return; }
    if (++g_scope_run < (want ? 6 : 15)) return;
    g_scope_run = 0;
    g_scoped = want;
    fgb_set_scoped(want);
    g_log(want ? "frame bridge: scoped (zoom %.2f, hip %.2f) - the lens's motion measured" : "frame bridge: scope down (zoom %.2f, hip %.2f)", fx, g_fx_min);
}
// after the frame went to the helper: the render size asked of Arma (its own set-render-size method; armarender.c)
static void render_request(void) {   // Arma's main thread only (input_tick)
    if(!InterlockedCompareExchange(&g_req_on,0,0))return;
    AcquireSRWLockExclusive(&request_lock);
    if(!g_req_on || request_busy || g_live_state!=1 || GetTickCount64()>=request_deadline){
        ReleaseSRWLockExclusive(&request_lock);return;
    }
    uint64_t generation=request_generation;
    UINT w=g_req_w,h=g_req_h,rw=g_rw,rh=g_rh;
    request_busy=1;g_req_tries++;
    ReleaseSRWLockExclusive(&request_lock);
    // Engine work may itself pump messages or publish a newer selection.
    int applied=ar_set(w,h,rw,rh);
    AcquireSRWLockExclusive(&request_lock);
    request_busy=0;
    int current=generation==request_generation && g_live_state==1;
    if(current && applied)InterlockedExchange(&g_req_on,0);
    ReleaseSRWLockExclusive(&request_lock);
    if(applied && current)g_log("presets: requested %ux%u from %ux%u",w,h,rw,rh);
}
// the render size the panel's mode wants, for Arma's own settings changes (armarender.c's set-settings hook: a mission
// load no longer puts the stored Sampling back); none before the bridge runs or without the presets
static int panel_want(UINT *w, UINT *h) {
    int mode=__atomic_load_n(&g_sr_mode,__ATOMIC_ACQUIRE);
    if(mode<0 || mode>=6)return 0;
    float r = SR_RATIO[mode];
    if (!g_ar_ok || g_live_state != 1 || r <= 0) return 0;
    *w = (UINT)(g_live_w * r + 0.5f);
    *h = (UINT)(g_live_h * r + 0.5f);
    return 1;
}
static void input_tick(void) {   // after each message-pump call of the game
    DWORD t = GetCurrentThreadId();
    g_poll_tid = t;
    if (t == g_load_tid && !g_present_depth) render_request();
}
// Arma's message pump (main thread, once or more per loop, outside rendering) and its Raw Input (mouse / keyboard)
static BOOL(WINAPI *r_peek)(LPMSG, HWND, UINT, UINT, UINT);
static BOOL WINAPI w_peek(LPMSG m, HWND w, UINT a, UINT b, UINT rm) {
    BOOL r = r_peek(m, w, a, b, rm);
    input_tick();
    return r;
}
static UINT(WINAPI *r_rawdata)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
static UINT WINAPI w_rawdata(HRAWINPUT h, UINT cmd, LPVOID data, PUINT size, UINT hdr) {
    UINT r = r_rawdata(h, cmd, data, size, hdr);
    if (cmd == RID_INPUT && data && r != (UINT)-1 && r >= sizeof(RAWINPUTHEADER)) fgp_raw_input((RAWINPUT *)data);
    return r;
}
static void render_request_age(void){
    if(!InterlockedCompareExchange(&g_req_on,0,0))return;
    AcquireSRWLockExclusive(&request_lock);
    int expired=g_req_on && GetTickCount64()>=request_deadline;
    UINT w=g_req_w,h=g_req_h,tries=g_req_tries;
    if(expired){request_generation++;InterlockedExchange(&g_req_on,0);}
    ReleaseSRWLockExclusive(&request_lock);
    if(expired)g_log("presets: %ux%u request expired after 5 seconds (%u tries, pump %lu); use Arma's Sampling",w,h,tries,g_poll_tid);
}
// once per frame, after the helper took it: the render size Arma used this frame applies from the next one
static void render_size_frame(void) {
    static UINT trial_w,trial_h,consecutive;
    static int unresolved;
    UINT ew=0,eh=0,w=0,h=0,best=0;
    int tie=0;
    if(candidate_count && g_ar_ok)ar_current(&ew,&eh);
    for(unsigned i=0;i<candidate_count;i++){
        RenderCandidate d=candidates[i];
        unsigned score=(d.views>15?15:d.views)+(d.matched?32:0);
        if(d.w==g_rw && d.h==g_rh && g_scene_frame==g_frame)score+=64;
        if(d.w==ew && d.h==eh)score+=128;
        if(score>best){best=score;w=d.w;h=d.h;tie=0;}
        else if(score==best)tie=1;
    }
    candidate_count=0;
    if(!best){consecutive=0;return;}
    if(!tie && w==g_rw && h==g_rh){
        consecutive=0;
        if(unresolved){unresolved=0;sr_apply();}
        return;
    }
    consecutive=tie?0:(trial_w==w && trial_h==h)?consecutive+1:1;
    trial_w=w;trial_h=h;
    if(tie || (consecutive<2 && (w!=ew || h!=eh))){
        // Don't jitter a frame at an unverified size.
        unresolved=1;g_sr_on=0;g_jx=g_jy=0;
        fgb_set_sr(0,g_rw,g_rh);fgp_set_effective(0);
        return;
    }
    unresolved=0;consecutive=0;
    AcquireSRWLockExclusive(&request_lock);
    g_rw = w; g_rh = h;
    ReleaseSRWLockExclusive(&request_lock);
    float r = (float)w / g_live_w;
    int mode=measured_mode(w,h,g_live_w,g_live_h,g_sr_want);
    g_log("Sampling %ux%u at %.1f%%. Measured %s, requested %s",w,h,r*100,
          mode<0?"custom":mode==1?"native AA":SR_KEYS[mode],SR_KEYS[g_sr_mode]);
    sr_apply();
}
// dev runs: fgbridge_on.txt holds the choices (line 3 frames to generate, line 4 words: "dlaa", "cap<choice>" unless
// auto, "preset<key>" unless default, "sharp<key>" unless low, "vsyncoff", "fps<corner>", "tech<key>" unless auto, and the
// test words kept)
static void panel_record(int on);
static void settings_save(void) {
    if(batching || temporary_settings || g_sweep_i>=0 || !g_set_path[0])return;
    if(g_switch==1){save_after_switch=1;return;}
    char l4[192];
    PlayerOptions options={g_sr_mode,(int)desired_fg,motion_fallback?motion_intent:g_motion_mode,g_fcap,g_preset,g_sharp,g_vsync,g_fpsc,g_tech,record_enabled,benchmark_requested};
    if(!format_options(options,g_on_test,l4,sizeof l4)){
        g_log("F11 panel: invalid settings, keeping previous file");
        return;
    }
    wchar_t temp[MAX_PATH];
    if(!BRIDGE_PATH(temp,L"%ls.%lu.tmp",g_set_path,GetCurrentProcessId())){
        g_log("panel settings path too long");g_set_path[0]=0;return;
    }
    FILE *f = _wfopen(temp, L"wx");
    if (!f) { g_log("F11 panel: %ls not writable - choices not saved", g_set_path); return; }
    int written = fprintf(f, "%s\n%s\n%u\n%s\n", g_on_lines[0], g_on_lines[1], desired_fg, l4);
    if (fclose(f) || written < 0 || !MoveFileExW(temp,g_set_path,MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(temp);
        g_log("panel settings save failed, keeping previous file");
    }
#ifdef FGB_DEV
    else committed_files++;
#endif
}
// The frame cap on rendered frames, through NVIDIA Reflex's limiter in the helper (Rome 2). Auto (the default): with frame
// generation on, the screen's refresh rate / the frames shown per rendered frame, so every rendered frame gets its
// generated frames; no cap without frame generation. Reflex counts shown frames.
static unsigned g_refresh, g_cap_fps;
static unsigned refresh_hz(HWND w) {
    MONITORINFOEXW mi;
    DEVMODEW dm;
    memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi;
    memset(&dm, 0, sizeof dm); dm.dmSize = sizeof dm;
    HMONITOR m = MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST);
    if (!m || !GetMonitorInfoW(m, (MONITORINFO *)&mi) || !EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) return 0;
    return dm.dmDisplayFrequency > 1 ? dm.dmDisplayFrequency : 0;
}
static void cap_apply(void) {
    unsigned per = g_fg + 1;
    g_cap_fps = g_fcap == 1 ? (g_fg && g_refresh ? g_refresh / per : 0) : CAP_FPS[g_fcap];
    // microseconds per shown frame, rounded up: never above the screen's rate
    fgb_set_limit_auto(g_fcap==1);
    fgb_set_frame_limit(g_cap_fps ? (unsigned)ceil(1e6 / ((double)g_cap_fps * per)) : 0);
    fgp_set_cap(g_fcap, g_cap_fps);
    if (g_cap_fps) g_log("frame cap %s: %u rendered fps, %u shown (screen %u Hz, frame generation %ux)", CAP_KEYS[g_fcap], g_cap_fps,
                         g_cap_fps * per, g_refresh, per);
    else g_log("frame cap %s: none%s", CAP_KEYS[g_fcap], g_fcap == 1 ? (g_refresh ? " (frame generation off)" : " (screen rate unknown)") : "");
}
static void panel_sr(int mode) {
    if(queued(0,mode))return;
    sr_set(mode);
    g_log("F11 panel: requested %s, reconstruction %s at %ux%u",
          g_sr_mode==1?"native AA":SR_KEYS[g_sr_mode],g_sr_on?"on":"off",g_rw,g_rh);
    settings_save();
}
static void panel_fg(int n) {
    if(queued(1,n))return;
    if(n<0 || n>3)return;
    if(!temporary_settings && g_sweep_i<0)desired_fg=(unsigned)n;
    g_fg=(unsigned)n>fgb_fg_max()?fgb_fg_max():(unsigned)n;
    fgp_requested(g_sr_mode,(int)desired_fg);
    fgb_set_fg(g_fg);
    g_log("F11 panel: frame generation %s", n ? (n == 1 ? "2x" : n == 2 ? "3x" : "4x") : "off");
    cap_apply();   // Auto and the fixed caps depend on the frames shown per rendered frame
    settings_save();
}
static void panel_cap(int choice) {
    if(queued(2,choice))return;
    g_fcap = choice >= 0 && choice < 5 ? choice : 1;
    cap_apply();
    settings_save();
}
static const char *const motion_names[MOTION_COUNT] = {"full", "fast", "world"};
static void panel_motion(int mode) {
    if(queued(3,mode))return;
    if (mode < 0 || mode >= MOTION_COUNT) return;
    select_motion(mode);
    fgp_motion_state(g_motion_mode,motion_fallback);
    g_log("F11 panel: motion vectors %s",motion_names[g_motion_mode]);
    settings_save();
}
static void panel_preset(int choice) {
    if(queued(4,choice))return;
    g_preset = choice >= 0 && choice < 5 ? choice : 0;
    fgb_set_preset(PRESET_NGX[g_preset]);
    g_log("F11 panel: DLSS preset %s", PRESET_KEYS[g_preset]);
    settings_save();
}
static void panel_sharp(int choice) {
    if(queued(5,choice))return;
    g_sharp = choice >= 0 && choice < 4 ? choice : 2;
    fgb_set_sharpness(SHARP_CON[g_sharp]);
    g_log("F11 panel: sharpness %s", SHARP_KEYS[g_sharp]);
    settings_save();
}
static void panel_vsync(int on) {
    if(queued(6,on))return;
    g_vsync = on != 0;
    fgb_set_vsync(g_vsync);
    g_log("F11 panel: V-Sync %s", g_vsync ? "on" : "off");
    settings_save();
}
static void panel_fps(int corner) {
    if(queued(7,corner))return;
    g_fpsc = corner >= 0 && corner < 5 ? corner : 0;
    g_log("F11 panel: frame-rate counter %s", FPSC_KEYS[g_fpsc]);
    settings_save();
}
static void panel_tech(int sr, int fg) {   // the panel's drop-downs: AMD FSR upscaling (both FSR), else DLSS with / without FSR frame generation
    if(queued(8,(sr?2:0)|(fg?1:0)))return;
    g_tech = sr ? 1 : fg ? 3 : 2;
    int same=(fgb_sr_backend()==2)==!!sr && (fgb_fg_backend()==2)==!!(sr||fg);
    g_switch=!same && fgb_can_restart();   // a helper that can be replaced: now; otherwise from the next start
    g_log("F11 panel: technology %s (%s)", TECH_KEYS[g_tech], g_switch ? "switching now" : "from the next game start");
    settings_save();
}
// All actions from one poll (including Defaults) become visible together
// after publishing n. Even the fourth slot of the SR ring is immutable.
static void panel_record(int on){
    if(queued(9,on))return;
    history_enable(on!=0);
    settings_save();
}
static void panel_commit(void){
    unsigned mask=pending_mask;
    pending_mask=0;
    if(!mask || g_live_state!=1 || g_sweep_i>=0)return;
    batching=2;
    void (*apply[])(int)={panel_sr,panel_fg,panel_cap,panel_motion,panel_preset,panel_sharp,panel_vsync,panel_fps};
    for(unsigned i=0;i<_countof(apply);i++)if(mask&(1u<<i))apply[i](pending[i]);
    if(mask&256)panel_tech(pending[8]>>1,pending[8]&1);
    if(mask&512)panel_record(pending[9]);
    batching=0;
    settings_save();
}
// a new helper (with the picked technology) after this frame's Present, then every setting again (Rome 2's switch_now)
static void switch_now(ID3D11Resource *bb){
    int recovery=g_switch==2;
    g_switch=0;
    if(!recovery){
        // Test actual presentation before taking the current display down.
        IDXGISwapChain *visible=fgb_fallback_frame(bb,dxgi_create_sc);
        if(visible && dxgi_present(visible,0,0)==S_OK && fgb_switch_begin(tech_helper())){
            g_live_state=3;
            cancel_request();
            g_jx=g_jy=0;
            fgp_transition(bb);
            return;
        }
        fgb_fallback_close();
        g_log("frame bridge: no visible transition surface; applying on next launch");
        if(save_after_switch){save_after_switch=0;settings_save();}
        return;
    }
    if(fgb_restart(tech_helper())!=1){bridge_off();return;}
    apply_backend();
}
static void apply_backend(void){
    if(g_sweep_i<0)g_fg=desired_fg;
    if (g_fg > fgb_fg_max()) g_fg = fgb_fg_max();
    fgb_set_fg(g_fg);
    sr_set(g_sr_mode);
    fgb_set_preset(PRESET_NGX[g_preset]);
    fgb_set_sharpness(SHARP_CON[g_sharp]);
    fgb_set_vsync(g_vsync);
    cap_apply();
    fgp_set_fg((int)g_fg);
    fgp_set_presets_available(fgb_helper_has_presets());
    fgp_set_vsync_available(fgb_helper_has_vsync());
    fgp_set_vsync_driver(fgb_driver_vsync());
    fgp_set_tech(fgb_sr_backend() == 2, fgb_fg_backend() == 2);
    if(save_after_switch){save_after_switch=0;settings_save();}
}
