// Developer-only settings sweeps and screenshot export.

// ---- Screenshots and the settings sweep (Rome 2's / Attila's, dev: tools/sweep_list.py, tools/shot_sheet.py).
// shot_go.txt in the game folder: the next frame's picture at its HUD-less point - DLSS's / FSR's output (or the game's
// scene at Off), before Arma draws its UI and pause menu over it - to shot_<n>.raw (u32 width, height, DXGI format, then
// the rows) with a "screenshot" log line of the settings. sweep.txt: one combination per line, keys left out keep the
// current value: tech=dlss|fsr sr=off|dlaa|quality|performance sharp=off|low|medium|high preset=default|j|k|l|m
// fg=off|2x|3x|4x motion=on|off|world (per-object motion), jtest=normal|zero|flipx|flipy|prev|next|flipxy (what DLSS is told
// of the jitter - Rome 2's Jitter Test; back to normal after),
// jsx= / jsy= +1|-1 (the applied jitter's sign per axis), joff= -1|0|1 (of the frame before / this / after), wait=<frames> (to settle, default 90; 400 after a DLSS / FSR
// switch; a Super Resolution change waits for Arma's new render size too), noshot (a timed line: fps and the per-object
// pass per frame logged, no picture), cap [capn=N: N frames] (after the shot, a motion capture of three frames: every frame's input and
// DLSS output, its jitter, depth, motion vectors - tools/diag.py; needs "motioncap" on fgbridge_on.txt line 4). Each line goes through the F11 panel's own functions; at the end the settings from
// before come back. Pause the game first (Esc) when the shots should compare the same picture.
static int g_shots;
static const char *const JTEST_KEYS[7] = {"normal", "zero", "flipx", "flipy", "prev", "next", "flipxy"};
static void shot_log(int n) {
    static const char *const FGW[4] = {"off", "2x", "3x", "4x"};
    g_log("screenshot %d: shot_%d.raw - super resolution %s (%s), render %ux%u, sharpness %s, preset %s, frame generation %s, motion %s, "
          "jitter told x %+d y %+d frame %+d", n, n,
          SR_KEYS[g_sr_mode], !g_sr_on ? "-" : fgb_sr_backend() == 2 ? "AMD FSR" : "NVIDIA DLSS", g_rw, g_rh, SHARP_KEYS[g_sharp],
          PRESET_KEYS[g_preset], FGW[g_fg < 4 ? g_fg : 0], motion_names[g_motion_mode], g_jsx, g_jsy, g_joff);
}
static void shot_take(ID3D11Resource *bb) {   // at the HUD-less point, after the bridge put the upscaled picture in
    g_shot_armed = 0;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)bb, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc.Count = 1; d.SampleDesc.Quality = 0;
    ID3D11Texture2D *stg = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &stg))) return;
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)stg, bb);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ORIG(map_fn, S_MAP, g_ctx)(g_ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &m))) {
        wchar_t p[MAX_PATH];
        BRIDGE_PATH(p, L"%ls\\shot_%d.raw", g_dir, ++g_shots);
        FILE *f = _wfopen(p, L"wb");
        if (f) {
            unsigned hdr[3] = {d.Width, d.Height, d.Format};
            fwrite(hdr, 4, 3, f);
            for (UINT y = 0; y < d.Height; y++) fwrite((const unsigned char *)m.pData + (size_t)y * m.RowPitch, 4, d.Width, f);
            fclose(f);
            shot_log(g_shots);
        }
        ORIG(unmap_fn, S_UNMAP, g_ctx)(g_ctx, (ID3D11Resource *)stg, 0);
    }
    ID3D11Texture2D_Release(stg);
}
static char g_sweep[96][128];
static int g_sweep_n, g_sweep_wait, g_sweep_waited, g_sweep_shot, g_sweep_cap, g_sweep_old[6], g_sweep_fcap;
static UINT g_sweep_w, g_sweep_h;    // the render size the line's mode wants (0: any)
static LARGE_INTEGER g_sweep_t0;
static unsigned g_sweep_f0, g_sweep_om0;
typedef struct {
    BenchTotals base;
    unsigned begin,last,calls,jobs,sway,jump,gl,hand,lens;
    double so,part[3],section[4],ms[3];
    unsigned measured[3];
} SweepCosts;
static SweepCosts scope_cost;
static void begin_sweep_costs(void){
    scope_cost=(SweepCosts){
        .base=bench_totals(),.begin=fgb_frames(),.last=UINT32_MAX,
        .calls=g_om_calls,.jobs=g_om_jobs,.sway=g_om_swayjobs,.jump=g_om_jumpjobs,
        .gl=g_gl_draws,.hand=g_gl_handed,.lens=g_lm_draws,.so=g_om_sov
    };
    memcpy(scope_cost.part,g_om_tpart,sizeof scope_cost.part);
    memcpy(scope_cost.section,g_om_tsec,sizeof scope_cost.section);
}
static void sweep_costs(void){
    unsigned n=fgb_frames();
    if(n<7 || n-7<scope_cost.begin || n-7==scope_cost.last)return;
    scope_cost.last=n-7;
    Sample v;
    if(!fgb_sample(n-7,&v))return;
    double ms[]={v.frame_gpu_ms,v.hud_gpu_ms,v.motion_gpu_ms};
    for(int i=0;i<3;i++)if(ms[i]>=0 && (i || n-7>scope_cost.begin)){
        scope_cost.ms[i]+=ms[i];scope_cost.measured[i]++;
    }
}
static int sweep_key(const char *l, const char *key, const char *const *names, int n) {
    const char *v = strstr(l, key);
    if (!v) return -1;
    v += strlen(key);
    for (int i = n; i-- > 0;)
        if (!strncmp(v, names[i], strlen(names[i])) && (!v[strlen(names[i])] || strchr(" \t\r\n", v[strlen(names[i])]))) return i;
    return -1;
}
static void sweep_set(int tech, int sr, int sharp, int preset, int fg, int motion) {   // through the panel's functions; -1 keeps it
    if (motion >= 0 && motion != g_motion_mode) panel_motion(motion);   // first: the saves below keep it
    if (tech >= 0 && tech != g_tech) { panel_tech(tech == 1, tech == 1 || tech == 3); g_tech = tech; }   // the exact pick back
    if (sr >= 0 && sr != g_sr_mode) { panel_sr(sr); fgp_set_sr(sr); }
    if (sharp >= 0 && sharp != g_sharp) { panel_sharp(sharp); fgp_set_sharp(sharp); }
    if (preset >= 0 && preset != g_preset) { panel_preset(preset); fgp_set_preset(preset); }
    if (fg >= 0 && (unsigned)fg != g_fg && (unsigned)fg <= fgb_fg_max()) { panel_fg(fg); fgp_set_fg(fg); }
}
static void sweep_apply(const char *l) {
    static const char *const TECH_W[2] = {"dlss", "fsr"}, *const MOTION_W[MOTION_COUNT] = {"on", "off", "world"}, *const FGW[4] = {"off", "2x", "3x", "4x"};
    int t = sweep_key(l, "tech=", TECH_W, 2), sr = sweep_key(l, "sr=", SR_KEYS, 6), jt = sweep_key(l, "jtest=", JTEST_KEYS, 7);
    if (jt >= 0 && jt != g_jtest) { g_jtest = jt; g_log("sweep: DLSS told %s jitter", JTEST_KEYS[jt]); }
    const char *od = strstr(l, "omdbg=");
    g_omdbg = od ? atoi(od + 6) : 0;   // dev: back to normal on lines without it
    const char *oc = strstr(l, "omcost=");
    g_omcost = oc ? atoi(oc + 7) : 0;
    const char *os_ = strstr(l, "omsubpx=");
    if (os_) g_om_subpx_th = (float)atof(os_ + 8);   // dev: kept for the following lines; back to 0.03 after the sweep
    const char *of_ = strstr(l, "omfar=");
    g_om_far_px = of_ ? (float)atof(of_ + 6) : 6;   // dev: per line (A / B lines alternate)
    g_om_timing = 1;
    begin_sweep_costs();
    static const char *const LR_W[4] = {"auto", "redraw", "point", "load"};
    int lm = sweep_key(l, "lr=", LR_W, 4);
    if (lm >= 0) g_lr_mode = lm;
    const char *jv;
    if ((jv = strstr(l, "jsx="))) g_jsx = atoi(jv + 4) < 0 ? -1 : 1;
    if ((jv = strstr(l, "jsy="))) g_jsy = atoi(jv + 4) < 0 ? -1 : 1;
    if ((jv = strstr(l, "joff="))) g_joff = atoi(jv + 5) < -1 ? -1 : atoi(jv + 5) > 1 ? 1 : atoi(jv + 5);
    if (sr >= 0 && SR_RATIO[sr] <= 0) { g_log("sweep: %s is not one of Arma's render sizes - kept %s", SR_KEYS[sr], SR_KEYS[g_sr_mode]); sr = -1; }
    int old_tech = g_tech, old_sr = g_sr_mode;
    sweep_set(t < 0 ? -1 : t ? 1 : 2, sr, sweep_key(l, "sharp=", SHARP_KEYS, 4), sweep_key(l, "preset=", PRESET_KEYS, 5), sweep_key(l, "fg=", FGW, 4),
              sweep_key(l, "motion=", MOTION_W, MOTION_COUNT));
    const char *fc = strstr(l, "fcap=");   // dev: this line's rendered-frame cap (0 none); the panel's choice back after
    if (fc) {
        unsigned v = (unsigned)atoi(fc + 5), per = g_fg + 1;
        g_cap_fps = v; g_sweep_fcap = 1;
        fgb_set_limit_auto(0);
        fgb_set_frame_limit(v ? (unsigned)ceil(1e6 / ((double)v * per)) : 0);
        g_log("sweep: frame cap %u rendered fps (%u shown)", v, v * per);
    } else if (g_sweep_fcap) { g_sweep_fcap = 0; cap_apply(); }
    g_sweep_wait = g_tech != old_tech ? 400 : 90;
    const char *w = strstr(l, "wait=");
    if (w && atoi(w + 5) > 0) g_sweep_wait = atoi(w + 5);
    g_sweep_w = g_sweep_h = 0;
    // a new mode: Arma's new size first
    if (g_ar_ok && g_sr_mode != old_sr && SR_RATIO[g_sr_mode] > 0) { g_sweep_w = (UINT)(g_live_w * SR_RATIO[g_sr_mode] + 0.5f); g_sweep_h = (UINT)(g_live_h * SR_RATIO[g_sr_mode] + 0.5f); }
    g_sweep_waited = 0;
    g_sweep_shot = 0;
    g_sweep_cap = 0;
    QueryPerformanceCounter(&g_sweep_t0);
    g_sweep_f0 = g_frame;
    g_sweep_om0 = g_om_draws;
}
static void sweep_poll(void) {   // every 32 frames while no sweep runs
    if (g_sweep_i >= 0 || g_live_state != 1 || (g_frame & 31)) return;
    wchar_t p[MAX_PATH];
    BRIDGE_PATH(p, L"%ls\\shot_go.txt", g_dir);
    if (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES && DeleteFileW(p)) g_shot_armed = 1;
    BRIDGE_PATH(p, L"%ls\\sweep.txt", g_dir);
    FILE *f = GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES ? _wfopen(p, L"r") : NULL;
    if (!f) return;
    g_sweep_n = 0;
    while (g_sweep_n < 96 && fgets(g_sweep[g_sweep_n], sizeof g_sweep[0], f))
        if (g_sweep[g_sweep_n][0] != '#' && strchr(g_sweep[g_sweep_n], '=')) g_sweep[g_sweep_n][strcspn(g_sweep[g_sweep_n], "\r\n")] = 0, g_sweep_n++;
    fclose(f);
    DeleteFileW(p);
    if (!g_sweep_n) return;
    int old[6] = {g_tech, g_sr_mode, g_sharp, g_preset, (int)g_fg, g_motion_mode};
    memcpy(g_sweep_old, old, sizeof old);
    g_log("sweep: %d combinations from sweep.txt (shots from shot_%d.raw on)", g_sweep_n, g_shots + 1);
    g_sweep_i = 0;
    temporary_settings=1;
    sweep_apply(g_sweep[0]);
}
static void sweep_step(void) {   // once per frame, after it went to the helper
    sweep_poll();
    if (g_sweep_i < 0 || g_switch) return;
    sweep_costs();
    if (g_sweep_cap) {   // the line's capture (three frames) runs: on when it is written
        if ((g_mc_force || g_mc_left) && g_sweep_cap++ < 600) return;
        g_log("sweep %d: motion capture %d - %s", g_sweep_i + 1, g_mc_k, g_sweep[g_sweep_i]);
    } else if (g_sweep_shot) {   // the shot was asked for this frame: taken at its HUD-less point (or none came: on anyway)
        if (g_shot_armed && g_sweep_shot++ < 30) return;
        g_shot_armed = 0;
        if (strstr(g_sweep[g_sweep_i], " cap") || !strncmp(g_sweep[g_sweep_i], "cap", 3)) {   // then everything of three frames
            if (!g_mc) g_log("sweep %d: cap needs the motioncap word on fgbridge_on.txt line 4 - no capture", g_sweep_i + 1);
            else {
                const char *cn = strstr(g_sweep[g_sweep_i], "capn=");
                g_mc_frames = cn && atoi(cn + 5) >= 2 ? (atoi(cn + 5) > 24 ? 24 : atoi(cn + 5)) : 3;   // consecutive frames
                g_mc_force = 1; g_sweep_cap = 1; return;
            }
        }
    } else {
        int sized = !g_sweep_w || (g_rw == g_sweep_w && g_rh == g_sweep_h);   // Arma renders at the mode's size
        if (++g_sweep_waited < g_sweep_wait || (!sized && g_sweep_waited < 1200)) return;
        LARGE_INTEGER t, qf;
        QueryPerformanceCounter(&t); QueryPerformanceFrequency(&qf);
        double s = (double)(t.QuadPart - g_sweep_t0.QuadPart) / qf.QuadPart;
        unsigned fr = g_frame - g_sweep_f0;
        int nsw = 0, top[4] = {-1, -1, -1, -1};
        for (int i = 0; i < 8192; i++) {
            nsw += g_om_sway[i] > g_frame && g_om_jump[i] <= g_frame;
            if (!canonical_sum(i) || !(g_om_rmax[i] > 0 || g_om_mmax[i] > 0)) continue;
            for (int k = 0; k < 4; k++)
                if (top[k] < 0 || g_om_rmax[i] + g_om_mmax[i] > g_om_rmax[top[k]] + g_om_mmax[top[k]]) { for (int q = 3; q > k; q--) top[q] = top[q - 1]; top[k] = i; break; }
        }
        for (int k = 0; k < 4 && top[k] >= 0; k++)
            g_log("  instanced records changed most: VS %016llx rotation %.6f, place beyond the camera's move %.5f m (%s)", canonical_sum(top[k]),
                  g_om_rmax[top[k]], g_om_mmax[top[k]], g_om_sway[top[k]] > g_frame ? "sways" : "still");
        memset(g_om_rmax, 0, sizeof g_om_rmax); memset(g_om_mmax, 0, sizeof g_om_mmax);
        g_log("sweep %d of %d: %s (%.1f fps over %.1f s, render %ux%u%s; per-object motion %.1f draws a frame, %d swaying instanced shaders, %u flag readbacks, %u mismatched chunks left out)",
              g_sweep_i + 1, g_sweep_n, g_sweep[g_sweep_i], s > 0 ? fr / s : 0, s, g_rw, g_rh, sized ? "" : " - NOT the mode's size",
              fr ? (double)(g_om_draws - g_sweep_om0) / fr : 0, nsw, g_om_reads, g_om_badjobs);
        {   // where the time went (per frame): the GPU's whole frame, the motion pass on the GPU / CPU, om_draw on the game's thread
            const double *g=scope_cost.ms;
            const unsigned *gn=scope_cost.measured;
            BenchTotals b=bench_totals();
            unsigned cpus=counter_diff(b.mp_count,scope_cost.base.mp_count);
            g_log("  sweep producer IDs %u to %u, measured intervals %u, motion samples %u, missing intervals %u",
                  scope_cost.begin,fgb_frames()?fgb_frames()-1:0,gn[0],gn[2],fr>gn[0]?fr-gn[0]:0);
            g_log("  cost a frame: frame %.2f ms (GPU busy-to-busy %.2f ms), motion pass GPU %.3f ms / CPU %.3f ms, per-object draws on the game's thread %.3f ms, stream-out %.2f M vertices (omcost %d)",
                  fr && s > 0 ? s * 1000 / fr : 0, gn[0] ? g[0] / gn[0] : 0, gn[2] ? g[2] / gn[2] : 0, cpus?(b.mp_cpu-scope_cost.base.mp_cpu)/cpus:0,
                  fr ? (b.om_cpu-scope_cost.base.om_cpu) / fr : 0, fr ? (g_om_sov-scope_cost.so) / fr / 1e6 : 0, g_omcost);
            if (fr) g_log("  per-object draws a frame: %.0f calls; ms without a pass %.3f, before the passes %.3f, the passes %.3f; of all: unseen check %.3f, instanced lookup %.3f, pairing %.3f",
                          (double)(g_om_calls-scope_cost.calls) / fr, (g_om_tsec[0]-scope_cost.section[0]) / fr, (g_om_tsec[1]-scope_cost.section[1]) / fr, (g_om_tsec[2]-scope_cost.section[2]) / fr, (g_om_tpart[0]-scope_cost.part[0]) / fr, (g_om_tpart[1]-scope_cost.part[1]) / fr, (g_om_tpart[2]-scope_cost.part[2]) / fr);
        }
        g_log("  instanced records compared: %u jobs (%.1f a frame), GPU threads seeing sway %u, a jump %u; largest camera move given %.4f m; %.1f draws a frame left out under %.2f px",
              g_om_jobs-scope_cost.jobs, fr ? (double)(g_om_jobs-scope_cost.jobs) / fr : 0, g_om_swayjobs-scope_cost.sway, g_om_jumpjobs-scope_cost.jump, g_om_dcam_max, fr ? (double)counter_diff(g_om_subpx,scope_cost.base.far_skips) / fr : 0, OM_SUBPX);
        g_log("  still objects skipped (own motion under %.2f px): %.1f draws a frame; draw hooks found swapped back by d3d11 %.1f times a frame", OM_SUBPX, fr ? (double)counter_diff(g_om_ownskip,scope_cost.base.still) / fr : 0, fr ? (double)counter_diff(g_rehooks,scope_cost.base.repair) / fr : 0);
        g_log("  gun layer: %s, %.1f redraws a frame, handed over in %u frames, laid over the output in %u", gun_size.ready ? "on" : "inactive", fr ? (double)(g_gl_draws-scope_cost.gl) / fr : 0, g_gl_handed-scope_cost.hand, fgb_gun_layer_frames());
        g_log("  scope optics: %s, %.1f white/black sets per frame", lens_size.ready ? "on" : "inactive", fr ? (double)(g_lm_draws-scope_cost.lens) / LENS_PASSES / fr : 0);
        g_om_dcam_max = 0;
        if (!strstr(g_sweep[g_sweep_i], "noshot")) { g_shot_armed = 1; g_sweep_shot = 1; return; }
    }
    if (++g_sweep_i < g_sweep_n) { sweep_apply(g_sweep[g_sweep_i]); return; }
    g_sweep_i = -1;   // the settings from before the sweep
    g_jtest = 0; g_jsx = g_jsy = 1; g_joff = 0; g_lr_mode = 0; g_omdbg = 0; g_omcost = 0; g_om_timing = report.file!=NULL; g_om_subpx_th = 0.03f; g_om_far_px = 6;
    sweep_set(g_sweep_old[0], g_sweep_old[1], g_sweep_old[2], g_sweep_old[3], g_sweep_old[4], g_sweep_old[5]);
    temporary_settings=0;
    if (g_sweep_fcap) { g_sweep_fcap = 0; cap_apply(); }
    g_log("sweep done: %d lines, shots up to shot_%d.raw; the settings from before are back", g_sweep_n, g_shots);
}
