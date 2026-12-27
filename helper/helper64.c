// Live Arma 3 helper. FGB_REPLAY also builds the historical command stream harness.
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <shellapi.h>
#include <d3d12.h>
#include <d3d11.h>
#include <d3d11on12.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifdef FGB_REPLAY
#include "proto.h"
#endif
#include "bridge_path.h"
#include "present12.h"
#include "profile_shared.h"
#include "fgb_proto.h"
#include "view_history.h"

static LARGE_INTEGER qpf;
#ifdef FGB_REPLAY
#include "legacy_replay.h"
#endif

/* ---- frame bridge (plan B): no command replay; the game shares its finished textures and a fence by name ---- */
static int inverse4(const float *m, float *out)   /* Gauss-Jordan, row-major */
{
    float a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 8; c++) a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r);
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++) if (fabsf(a[r][c]) > fabsf(a[p][c])) p = r;
        if (fabsf(a[p][c]) < 1e-12f) return 0;
        for (int k = 0; k < 8; k++) { float t = a[c][k]; a[c][k] = a[p][k]; a[p][k] = t; }
        float d = a[c][c];
        for (int k = 0; k < 8; k++) a[c][k] /= d;
        for (int r = 0; r < 4; r++) {
            if (r == c) continue;
            float f = a[r][c];
            for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k];
        }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) out[r * 4 + c] = a[r][c + 4];
    return 1;
}

/* the game's matrices are column-vector (clip = M x p); SL wants row vectors: clipToPrevClip = (prev_vp x inv(vp))^T */
static int bridge_camera(const float *vp, const float *prev_vp, int check, float *jump)
{
    float iv[16], ip[16], c2p[16], p2c[16], t1[16], t2[16];
    p12_set_view(vp);
    if (!inverse4(vp, iv) || !inverse4(prev_vp, ip)) goto invalid;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            float a = 0, b = 0;
            for (int k = 0; k < 4; k++) { a += prev_vp[i * 4 + k] * iv[k * 4 + j]; b += vp[i * 4 + k] * ip[k * 4 + j]; }
            if (!isfinite(a) || !isfinite(b)) goto invalid;
            t1[i * 4 + j] = a; t2[i * 4 + j] = b;
        }
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) { c2p[i * 4 + j] = t1[j * 4 + i]; p2c[i * 4 + j] = t2[j * 4 + i]; }
    *jump=view_jump(t1);
    p12_set_camera(c2p, p2c);
    if (check) {   /* self-check: a world point's clip position, as a row vector times clipToPrevClip, lands on its previous clip position */
        const float w[4] = { 3.5f, -1, 27, 1 };
        float c[4], p[4], q[4] = { 0, 0, 0, 0 };
        for (int i = 0; i < 4; i++) {
            c[i] = vp[i * 4] * w[0] + vp[i * 4 + 1] * w[1] + vp[i * 4 + 2] * w[2] + vp[i * 4 + 3];
            p[i] = prev_vp[i * 4] * w[0] + prev_vp[i * 4 + 1] * w[1] + prev_vp[i * 4 + 2] * w[2] + prev_vp[i * 4 + 3];
        }
        for (int j = 0; j < 4; j++) for (int k = 0; k < 4; k++) q[j] += c[k] * c2p[k * 4 + j];
        fprintf(stderr, "  bridge camera check: previous clip (%.4f %.4f %.4f %.4f), via clipToPrevClip (%.4f %.4f %.4f %.4f)\n",
                p[0], p[1], p[2], p[3], q[0], q[1], q[2], q[3]);
    }
    return 1;
invalid:
    {
        static const float id[16]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
        p12_set_camera(id,id);
        return 0;
    }
}

/* bridge: two threads. The SR thread (main) starts every frame as soon as the game publishes it (mid-frame SR inputs, or
   the final image when the frame has no HUD-less point) and runs DLSS SR on its own queue; the present thread does frame
   generation and Present, which can block on display pacing without delaying the next frame's SR (AGENT_LOG 96). */
static FgbShared *bsh;
static HANDLE bwake, bwake2, bgame;   /* auto-reset events: one per thread, the game sets both */
static HANDLE back_signal;
static HANDLE bstarted;   /* auto-reset, the helper's own: the SR thread sets it with b_started. Without it the present thread
                             waiting for a frame the SR thread had not started slept a whole timer tick (WaitForSingleObject's
                             1 ms is ~15.6 ms at the default resolution): with AMD FSR's slower submit the frames went to the
                             screen in pairs (Arma DLSS_LOG 77) */
static volatile uint32_t b_started;   /* SR thread: frames started (p12_bridge_frame done for frame n when > n) */
static uint32_t b_n0;   /* the first frame: 0, or where the helper before this one stopped (F11 switch, FGB_CAP_RESTART) */
static volatile uint32_t b_quit;
static FgbDisplay b_frame_display[8];
static uint8_t b_frame_suspended[8];
static uint8_t b_frame_reset[8];
static uint8_t b_frame_sr[8];         /* frame n had DLSS SR (index n % 8) */
static uint32_t b_frame_iw[8], b_frame_ih[8];   /* frame n's depth / motion vector size (render size with SR on) */
static FgbProfileMap *profile;
static double b_sleep_ms[8];
static double b_submit_ms[8];   /* SR thread publishes with b_started */

static void display_sample(uint32_t n,PresentCost cost,double cpu){
    if(!wants_profile(profile,n))return;
    FrameReceipt v={
        cost,b_submit_ms[n%8],b_sleep_ms[n%8],cpu,
        bsh->sr_backend,bsh->fg_backend,b_frame_suspended[n%8],b_frame_sr[n%8]
    };
    publish_receipt(profile,n,v);
}
static DWORD WINAPI bridge_present_thread(void *arg)
{
    (void)arg;
    uint32_t fg = 0xFFFFFFFF, limit = 0, vsync_off = 0, suspended=0;
    LARGE_INTEGER last_report = { 0 };
    double b_sr_cpu_ms=0;
    unsigned b_sr_cpu_n=0;
    for (uint32_t n = b_n0;; n++) {
        uint32_t f;
        for (int i = 0; __atomic_load_n(&b_started, __ATOMIC_ACQUIRE) <= n || (f = __atomic_load_n(&bsh->frames, __ATOMIC_ACQUIRE)) <= n ||
                        f == FGB_QUIT; i++) {
            if(__atomic_load_n(&b_quit,__ATOMIC_ACQUIRE))return 0;
            if(i<128){__builtin_ia32_pause();continue;}
            HANDLE w[]={bwake2,bstarted,bgame};
            DWORD rc=WaitForMultipleObjects(3,w,FALSE,50);
            if(rc==WAIT_OBJECT_0+2 || rc==WAIT_FAILED)return 0;
        }
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        FgbDisplay display=b_frame_display[n%8];
        if((bsh->helper_caps&FGB_CAP_LATE_NATIVE) &&
           ((FgbExtended*)bsh)->frame[n%4].failed==FGB_LATE_NATIVE){
            // The game kept its native color. Use the existing single-frame
            // SR fallback and resume the requested mode on the next frame.
            display.fg=0;
            b_frame_suspended[n%8]=3;
            b_frame_reset[n%8]=1;
            b_frame_sr[n%8]=0;
            fprintf(stderr,"  late native frame %u: skipping interpolation\n",n);
        }
        if (display.fg == fg && now.QuadPart - last_report.QuadPart > 30 * qpf.QuadPart) {
            char st[512];
            p12_stats(st, sizeof st, 1);
            fprintf(stderr, "  [30 s] %s, SR submit %.3f ms CPU (%u)\n", st, b_sr_cpu_n ? b_sr_cpu_ms / b_sr_cpu_n : 0, b_sr_cpu_n);
            b_sr_cpu_ms = 0; b_sr_cpu_n = 0;
            last_report = now;
        }
        if (display.fg != fg || suspended!=b_frame_suspended[n%8]) {
            if (fg != 0xFFFFFFFF) {
                char st[512];
                p12_stats(st, sizeof st, 1);
                fprintf(stderr, "  [phase end] %s, SR submit %.3f ms CPU (%u)\n", st, b_sr_cpu_n ? b_sr_cpu_ms / b_sr_cpu_n : 0, b_sr_cpu_n);
                b_sr_cpu_ms = 0; b_sr_cpu_n = 0;
            }
            QueryPerformanceCounter(&last_report);
            unsigned pause=b_frame_suspended[n%8];
            if(!(pause?p12_suspend_fg():p12_set_mode(display.fg))){
                display_sample(n,(PresentCost){COUNT_FAILED,0,0,1,-1},-1);
                bsh->error=1;
                __atomic_store_n(&b_quit,1,__ATOMIC_RELEASE);
                SetEvent(bstarted);
                return 4;
            }
            fg=display.fg;suspended=pause;
        }
        if (n == 0) {   /* G-Sync on the game's display, for bug reports only: once, the NVAPI call stalls this thread ~20 ms
                           (asked every second it cost a frame each second, AGENT_LOG 156) */
            int v = p12_vrr_flags();
            fprintf(stderr, "  display: %s (NVAPI VRR flags %d; the helper's frames do not get windowed G-Sync, AGENT_LOG 140)\n",
                    v < 0 ? "unknown" : v & 16 ? "G-Sync / VRR on" : "fixed refresh", v);
        }
        if (display.vsync_off != vsync_off) {   /* the player's V-Sync choice */
            vsync_off = display.vsync_off;
            p12_set_vsync_off((int)vsync_off);
            fprintf(stderr, "  V-Sync: %s\n", vsync_off ? "off (the player's choice: no cap at the refresh rate, frames may tear)" : "on");
        }
        if (display.limit_us != limit) {   /* the game's frame cap (NVIDIA Reflex limiter) */
            limit = display.limit_us;
            fprintf(stderr, "  frame limit: %s%u us per shown frame (%.1f fps)\n", limit ? "" : "none, ", limit, limit ? 1e6 / limit : 0.0);
        }
        if(b_frame_sr[n%8]){b_sr_cpu_ms+=b_submit_ms[n%8];b_sr_cpu_n++;}
        LARGE_INTEGER before={0},after;
        if(wants_profile(profile,n))QueryPerformanceCounter(&before);
        int ok=p12_bridge_present(n,b_frame_reset[n%8],b_frame_sr[n%8],b_frame_iw[n%8],
                                  b_frame_ih[n%8],(bsh->hud_post>>(n%32))&1);
        if(before.QuadPart){
            QueryPerformanceCounter(&after);
            PresentCost c=p12_present_cost();
            if(!ok){c.kind=COUNT_FAILED;c.count=0;}
            display_sample(n,c,(double)(after.QuadPart-before.QuadPart)*1000/qpf.QuadPart);
        }
        if(!ok){bsh->error=1;__atomic_store_n(&b_quit,1,__ATOMIC_RELEASE);return 4;}
        bsh->shown = p12_shown_total();
        __atomic_store_n(&bsh->done, n + 1, __ATOMIC_RELEASE);
        if(back_signal)SetEvent(back_signal);
    }
}

static int bridge_main(int argc, char **argv)
{
    if (argc < 5) { fprintf(stderr, "usage: helper64 bridge <game pid> <streamline dir> <log dir>\n"); return 1; }
    QueryPerformanceFrequency(&qpf);
    DWORD pid = (DWORD)strtoul(argv[2], NULL, 10);
    enum { NN = 11 };
    wchar_t names[NN][64], sl_dir[MAX_PATH], log_dir[MAX_PATH];
    static const wchar_t *const what[NN] = { L"map", L"wake", L"fence", L"fsr", L"fdone", L"final", L"hudless", L"depth", L"mvec",
                                             L"srout0", L"srout1" };
    for(int i=0;i<NN;i++)if(!BRIDGE_PATH(names[i],L"Local\\fgb_%lu_%ls",pid,what[i]))return 1;
    /* the paths from the wide command line: argv is its ANSI code page copy, '?' for other characters (a folder named in
       Japanese on a code page 1252 PC: no log, no Streamline) */
    int wn = 0;
    wchar_t **wa = CommandLineToArgvW(GetCommandLineW(), &wn);
    if (!wa || wn < 5) { fprintf(stderr, "helper64 bridge: command line not readable\n"); return 1; }
    if(!BRIDGE_PATH(sl_dir,L"%ls",wa[3]) || !BRIDGE_PATH(log_dir,L"%ls",wa[4])){
        LocalFree(wa);fprintf(stderr,"helper64: path too long\n");return 1;
    }
    int append=wn>5 && !wcscmp(wa[5],L"append");
    LocalFree(wa);
    wchar_t lp[MAX_PATH];
    if(log_dir[0] && BRIDGE_PATH(lp,L"%ls\\fgbridge_helper.log",log_dir)){
        DWORD ft=GetFileType(GetStdHandle(STD_ERROR_HANDLE));
        if(ft!=FILE_TYPE_DISK && ft!=FILE_TYPE_PIPE && _wfreopen(lp,append?L"a":L"w",stderr))
            setvbuf(stderr,NULL,_IONBF,0);
    }
    HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, names[0]);
    bwake = OpenEventW(SYNCHRONIZE, FALSE, names[1]);
    wchar_t w2[72];
    if(!BRIDGE_PATH(w2,L"%ls2",names[1]))return 1;
    bwake2 = OpenEventW(SYNCHRONIZE, FALSE, w2);
    if(!BRIDGE_PATH(w2,L"%ls_ack",names[1]))return 1;
    back_signal=OpenEventW(EVENT_MODIFY_STATE,FALSE,w2);
    bgame = OpenProcess(SYNCHRONIZE, FALSE, pid);
    bstarted = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!map || !bwake || !bwake2 || !bgame || !bstarted) { fprintf(stderr, "helper64 bridge: cannot open the game's shared objects (%lu)\n", GetLastError()); return 2; }
    FgbProfileMap *extended=MapViewOfFile(map,FILE_MAP_ALL_ACCESS,0,0,sizeof(FgbProfileMap));
    FgbDisplayMap *full=extended?&extended->prefix:MapViewOfFile(map,FILE_MAP_ALL_ACCESS,0,0,sizeof(FgbDisplayMap));
    FgbExtended *ext=full ? &full->ext : MapViewOfFile(map,FILE_MAP_ALL_ACCESS,0,0,sizeof(FgbExtended));
    FgbShared *sh=bsh=ext ? &ext->base : MapViewOfFile(map,FILE_MAP_ALL_ACCESS,0,0,sizeof(FgbShared));
    if(ext && ext->magic!=FGB_SNAPSHOT_MAGIC)ext=NULL;
    if (!sh || sh->proto != FGB_PROTO) { fprintf(stderr, "helper64 bridge: protocol mismatch\n"); return 2; }
    const wchar_t *objs[9];
    for (int i = 0; i < 9; i++) objs[i] = names[2 + i];
    p12_set_fg_test_limit(sh->fg_test_limit);
    p12_set_tech(sh->tech);
    if (!p12_bridge_init(sh->luid_lo, sh->luid_hi, (HWND)(uintptr_t)sh->hwnd, sh->width, sh->height, objs, sl_dir,
                         log_dir[0] ? log_dir : NULL)) { sh->error = 1; return 3; }
    sh->fg_max = p12_fg_max();   /* the game reads it once helper_ok is set */
    b_n0 = b_started = sh->done;   /* a helper started after another one goes on from its last frame */
    if (b_n0) fprintf(stderr, "  started after another helper: from frame %u\n", b_n0);
    int dv = p12_driver_vsync();
    sh->driver_vsync = (uint32_t)(dv + 1);
    fprintf(stderr, "  NVIDIA driver Vertical sync: %s\n", dv == 0 ? "the application decides" : dv == 1 ? "forced on" : dv == 2 ? "forced off"
                                                         : dv == 3 ? "Fast Sync" : "unknown");
    if(ext && full && full->display_magic==FGB_DISPLAY_MAGIC &&
       extended && extended->profile_magic==FGB_PROFILE_MAGIC)profile=extended;
    HANDLE pt = CreateThread(NULL, 0, bridge_present_thread, NULL, 0, NULL);
    if (!pt) { sh->error = 1; return 3; }
    sh->helper_caps = FGB_CAP_PRESET | FGB_CAP_HUD_POST | FGB_CAP_VSYNC | FGB_CAP_RESTART;
    if(back_signal)sh->helper_caps|=FGB_CAP_ACK;
    if(profile)sh->helper_caps|=FGB_CAP_PROFILE;
    p12_backends((uint32_t *)&sh->sr_backend, (uint32_t *)&sh->fg_backend);
    sh->helper_caps |= FGB_CAP_FSR | FGB_CAP_RESET_RING;
    int nv_sr,nv_fg;
    p12_nvidia_support(&nv_sr,&nv_fg);
    if(nv_sr>=0 && nv_fg>=0)
        sh->helper_caps|=FGB_CAP_NV_QUERIED | (nv_sr?FGB_CAP_NV_SR:0) | (nv_fg?FGB_CAP_NV_FG:0);
    if(ext){
        sh->helper_caps|=FGB_CAP_SNAPSHOT;
        if(full && full->display_magic==FGB_DISPLAY_MAGIC){
            sh->helper_caps|=FGB_CAP_DISPLAY|FGB_CAP_OVERLAY|FGB_CAP_LATE_NATIVE;
            fprintf(stderr,"  World 24 per-frame FG, V-Sync and limit enabled\n");
        }
        fprintf(stderr,"  World 24 per-frame metadata enabled\n");
    }
    __atomic_store_n(&sh->helper_ok, 1, __ATOMIC_RELEASE);
    uint32_t sr_cfg[4] = { 0, 0, 0, 0 }, sr_prev = 0, scene_prev = 0, b_cuts = 0, b_stalls = 0;
    uint32_t previous_fg=UINT32_MAX;
    uint32_t paced=0;
    int64_t sleep_total=0,sleep_peak=0;
    LARGE_INTEGER b_frame_t = { 0 };
    for (uint32_t n = b_n0;; n++) {
        uint32_t f, s = 0;
        /* frame n starts with its SR inputs (mid-frame) or its final image (Present), whichever comes first */
        for (int i = 0;; i++) {
            f = __atomic_load_n(&sh->frames, __ATOMIC_ACQUIRE);
            if(f==FGB_QUIT || __atomic_load_n(&b_quit,__ATOMIC_ACQUIRE) || sh->error)goto end;
            // Check SR independently even if final color has caught up.
            s=__atomic_load_n(&sh->sr_frames,__ATOMIC_ACQUIRE)>n;
            if(f>n || s)break;
            if(i<128){__builtin_ia32_pause();continue;}
            HANDLE w[]={bwake,bgame};
            DWORD rc=WaitForMultipleObjects(2,w,FALSE,50);
            if(rc==WAIT_OBJECT_0+1 || rc==WAIT_FAILED)goto end;
        }
        float vp[16], prev_vp[16];
        FgbSnapshot *snap=ext ? &ext->frame[n%4] : NULL;
        memcpy(vp,snap?snap->vp:sh->vp,sizeof vp);
        memcpy(prev_vp,snap?snap->prev_vp:sh->prev_vp,sizeof prev_vp);
        int game_reset=snap ? snap->reset : fgb_reset_get(sh->reset,n,s);
        uint32_t rw=snap?snap->rw:sh->render_w,rh=snap?snap->rh:sh->render_h;
        uint32_t on=snap?snap->on:sh->sr_on,preset=snap?snap->preset:sh->sr_preset;
        FgbDisplay display=fgb_display(sh,n);
        // 1 no world camera, 2 the rendered scene is obscured by the UI.
        // Consume the same immutable classification that accompanied SR.
        unsigned pause=snap && !snap->scene?1u:
            snap && (sh->helper_caps&FGB_CAP_OVERLAY) && snap->scene==FGB_COVERED?2u:0;
        b_frame_suspended[n%8]=display.fg && sh->fg_backend!=0?pause:0;
        if(b_frame_suspended[n%8])display.fg=0;
        b_frame_display[n%8]=display;
        if(previous_fg!=display.fg){
            game_reset=1;
            previous_fg=display.fg;
            fprintf(stderr,"  frame %u begins FG %ux%s, resetting history\n",n,display.fg+1,
                b_frame_suspended[n%8]==2?" (full-screen overlay)":b_frame_suspended[n%8]?" (no scene)":"");
        }
        p12_set_jitter(s?(snap?snap->jx:sh->jitter_x):0,s?(snap?snap->jy:sh->jitter_y):0);
        /* SR on / off and the render size, every frame: with SR switched off no frame has s, and the old render size
           would stay on the frame generation inputs (and their motion vector scale) */
        if (!rw || rw > sh->width || !rh || rh > sh->height) { rw = sh->width; rh = sh->height; }
        if (on != sr_cfg[0] || rw != sr_cfg[1] || rh != sr_cfg[2] || preset != sr_cfg[3]) {
            p12_set_sr_preset(preset);
            if(!p12_set_sr(on,rw,rh,1)){sh->error=1;break;}
            sr_cfg[0]=on;sr_cfg[1]=rw;sr_cfg[2]=rh;sr_cfg[3]=preset;
            sr_prev = 0;
        }
        float jump=0;
        int camera_ok = bridge_camera(vp, prev_vp, n == 100, &jump);
        /* no history: the first frame, a frame without the scene (menu, loading) and the first one with it again, SR just
           switched on or changed, a camera cut, a frame long after the previous one (end turn: the game stalls on a frame
           while the AI moves, then the picture changes with the camera still; a generated frame between the two is a
           ghost of the old picture). The reset and configuration were sampled before acknowledging SR. */
        LARGE_INTEGER ft;
        QueryPerformanceCounter(&ft);
        double gap_ms = b_frame_t.QuadPart ? (double)(ft.QuadPart - b_frame_t.QuadPart) * 1000 / qpf.QuadPart : 0;
        b_frame_t = ft;
        int scene = snap ? !!snap->scene : (s || (!sr_cfg[0] && !game_reset));
        int cut=scene && scene_prev && camera_ok && history_break(jump,0);
        if(cut && b_cuts++<50)
            fprintf(stderr,"  camera cut at frame %u: %s (history cleared)\n",n,
                    jump>=100 ? "projection discontinuity" : "large view change");
        int stall = history_break(0,gap_ms);   /* Streamline resets its frame timer there too */
        if (stall && !cut && b_stalls++ < 50)
            fprintf(stderr, "  frame %u came %.0f ms after the previous one (no DLSS history)\n", n, gap_ms);
        int reset = game_reset || n == 0 || !camera_ok || !scene || !scene_prev || (s && !sr_prev) || cut || stall;
        scene_prev = scene;
        LARGE_INTEGER s0, s1;
        QueryPerformanceCounter(&s0);
        // Acknowledge after queue submission, without waiting for GPU completion.
        // Never queue a game-side wait for an unsubmitted fence.
        int64_t slept;
#ifdef TEST_LATE_NATIVE
        if(n==200 && s)Sleep(3200);
#endif
        int result=p12_bridge_frame(n,reset,s,display.limit_us,&slept);
        if(!result || (result==2 && !snap)){sh->error=1;break;}
        if(profile){
            uint32_t owner;
            double gpu=p12_read_sr_cost(n,&owner);
            publish_sr_cost(profile,n,owner,gpu);
        }
        b_submit_ms[n%8]=-1;
        b_sleep_ms[n%8]=slept>=0?(double)slept*1000/qpf.QuadPart:-1;
        if(result==2){
            snap->failed=1;reset=1;scene_prev=0;
            b_frame_suspended[n%8]=3;
            b_frame_display[n%8].fg=0;
        }
        if(s)QueryPerformanceCounter(&s1);
        if(s)__atomic_store_n(&sh->sr_done,n+1,__ATOMIC_RELEASE);
        if(s && back_signal)SetEvent(back_signal);
        if (s) {
            b_submit_ms[n%8]=(double)(s1.QuadPart-s0.QuadPart-(slept>0?slept:0))*1000/qpf.QuadPart;
        }
        if(slept>=0){
            paced++;sleep_total+=slept;
            if(slept>sleep_peak)sleep_peak=slept;
        }
        // Publish the reset with the frame it describes. The game can
        // already be writing the next frame when the present thread wakes.
        b_frame_reset[n % 8] = (uint8_t)reset;
        b_frame_sr[n % 8] = (uint8_t)(s && result==1);
        b_frame_iw[n % 8] = sr_cfg[0] ? sr_cfg[1] : sh->width;
        b_frame_ih[n % 8] = sr_cfg[0] ? sr_cfg[2] : sh->height;
        __atomic_store_n(&b_started, n + 1, __ATOMIC_RELEASE);
        SetEvent(bstarted);
        sr_prev = s;
    }
end:
    __atomic_store_n(&b_quit,1,__ATOMIC_RELEASE);
    SetEvent(bstarted);
    if(back_signal)SetEvent(back_signal);
    if (WaitForSingleObject(pt, 5000) != WAIT_OBJECT_0) {
        // The presenter still owns D3D12 resources. Let process exit reclaim them.
        fprintf(stderr, "  presenter did not stop, skipping concurrent teardown\n");
        fflush(stderr);
        ExitProcess(1);
    }
    CloseHandle(pt);
    if(paced)fprintf(stderr,"  World 24 Reflex: %u frames paced, mean %.3f ms, peak %.3f ms\n",
        paced,(double)sleep_total*1000/qpf.QuadPart/paced,(double)sleep_peak*1000/qpf.QuadPart);
    char st[512];
    p12_stats(st, sizeof st, 1);
    fprintf(stderr, "  [bridge end] %s\n", st);
    p12_shutdown();
    return sh->error?4:0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "bridge")) return bridge_main(argc, argv);
#ifdef FGB_REPLAY
    return legacy_main(argc,argv);
#else
    return 1;
#endif
}
