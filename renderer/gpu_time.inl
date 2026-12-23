// Independent timestamp queries and optional measurement.

// GPU time per frame (AGENT_LOG 109: 120-135 fps without the add-on, ~75 with it, zoomed in on a clump of soldiers, with
// per-object motion on or off): timestamps around the wait for the helper, the HUD-less step, the Present step and the
// frame end, read back 6 frames later without waiting (not ready = counted as not read).
enum { TQ_DIS, TQ_W0, TQ_W1, TQ_H1, TQ_P0, TQ_END, TQ_M0, TQ_MW, TQ_M1, TQ_N };   // M0 / M1: around the per-object motion pass, MW: after its trees and plants
static ID3D11Query *g_tq[8][TQ_N];
static int g_tq_set[8], g_tq_failed;
static UINT64 g_tq_prev_end;
static UINT64 g_tq_prev_hz;
static uint32_t g_tq_prev_f = (uint32_t)-2;
static double g_gpu_ms[4];   // frame interval, stalled waiting for the helper, HUD-less step, Present step
static double g_gpu_cum[4];  // the same, totals since the start (fgb_gpu_totals: callers take differences)
static unsigned g_gpu_cumn[4];
static unsigned g_gpu_n[4], g_gpu_lost;
static double g_mp_gpu, g_mp_cpu;   // the motion pass with its hole fill, totals since the start (ms; fgb_motion_cost)
static unsigned g_mp_gpu_n, g_mp_cpu_n;
static double g_mp_wind;   // of g_mp_gpu: the trees and plants (M0..MW; the rest is the models and the hole fill)
static unsigned g_mp_wind_n;
static unsigned g_wait_queued, g_wait_frames;   // wait_previous: GPU waits queued, frames

static unsigned disjoint_active;
static void tq_close(void){
    if(!disjoint_active)return;
    ID3D11DeviceContext_End(g_ctx,(ID3D11Asynchronous*)g_tq[disjoint_active-1][TQ_DIS]);
    disjoint_active=0;
}
static void tq(int k) {
    unsigned s = g_n % 8;
    if (g_tq_failed) return;
    // Pair timestamps to retain a low-rate interval sample during play.
    if(k==TQ_DIS){
        tq_close();
        g_tq_set[s]=0;
        if(!need.profile && g_n%240>=2)return;
    }else if(disjoint_active!=s+1)return;
    if (!g_tq[s][k]) {
        D3D11_QUERY_DESC d = {k == TQ_DIS ? D3D11_QUERY_TIMESTAMP_DISJOINT : D3D11_QUERY_TIMESTAMP, 0};
        if (FAILED(ID3D11Device_CreateQuery(g_dev, &d, &g_tq[s][k]))) { tq_close();g_tq_failed = 1; return; }
    }
    if (k == TQ_DIS) { disjoint_active=s+1;ID3D11DeviceContext_Begin(g_ctx, (ID3D11Asynchronous *)g_tq[s][k]); g_tq_set[s] = 0; }
    else ID3D11DeviceContext_End(g_ctx, (ID3D11Asynchronous *)g_tq[s][k]);
    g_tq_set[s] |= 1 << k;
}

static void tq_read(uint32_t f) {
    unsigned s = f % 8;
    int set = g_tq_set[s];
    g_tq_set[s] = 0;
    if ((set & 1 << TQ_DIS) == 0 || (set & 1 << TQ_END) == 0) return;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
    UINT64 t[TQ_N] = {0};
    int ok = ID3D11DeviceContext_GetData(g_ctx, (ID3D11Asynchronous *)g_tq[s][TQ_DIS], &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
             !dj.Disjoint && dj.Frequency;
    for (int k = 1; k < TQ_N && ok; k++)
        if (set & 1 << k) ok = ID3D11DeviceContext_GetData(g_ctx, (ID3D11Asynchronous *)g_tq[s][k], &t[k], 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
    if (!ok) { g_gpu_lost++; return; }
    double ms = 1000.0 / (double)dj.Frequency;
    Sample *p=sample_ring[f%FGB_SAMPLES].id==f+1?&sample_ring[f%FGB_SAMPLES]:NULL;
    if(g_tq_prev_f==f-1 && g_tq_prev_hz==dj.Frequency && t[TQ_END]>=g_tq_prev_end){
        double interval=(double)(t[TQ_END]-g_tq_prev_end)*ms;
        g_gpu_ms[0]+=interval;g_gpu_n[0]++;
        g_gpu_cum[0]+=interval;g_gpu_cumn[0]++;
        if(p)p->frame_gpu_ms=interval;
    }
    g_tq_prev_end=t[TQ_END];g_tq_prev_hz=dj.Frequency;g_tq_prev_f=f;
#define HAS(a,b) ((set&(1<<(a))) && (set&(1<<(b))) && t[b]>=t[a])
#define SPAN(a,b) ((double)(t[b]-t[a])*ms)
    if(HAS(TQ_W0,TQ_W1)){g_gpu_ms[1]+=SPAN(TQ_W0,TQ_W1);g_gpu_n[1]++;}
    if(HAS(TQ_W1,TQ_H1)){
        double hud=SPAN(TQ_W1,TQ_H1);
        g_gpu_ms[2]+=hud;g_gpu_n[2]++;g_gpu_cum[2]+=hud;g_gpu_cumn[2]++;
        if(p)p->hud_gpu_ms=hud;
    }
    if(HAS(TQ_P0,TQ_END)){g_gpu_ms[3]+=SPAN(TQ_P0,TQ_END);g_gpu_n[3]++;}
    if(HAS(TQ_M0,TQ_M1)){
        double gpu=SPAN(TQ_M0,TQ_M1);
        g_mp_gpu+=gpu;g_mp_gpu_n++;
        if(p)p->motion_gpu_ms=gpu;
    }
    if(HAS(TQ_M0,TQ_MW)){g_mp_wind+=SPAN(TQ_M0,TQ_MW);g_mp_wind_n++;}
#undef SPAN
#undef HAS
}
void fgb_motion_wind_cost(double *gpu_ms, unsigned *n) { *gpu_ms = g_mp_wind; *n = g_mp_wind_n; }   // totals, as fgb_motion_cost
void fgb_gpu_totals(double *interval_ms, unsigned *intervals, double *hud_ms, unsigned *huds) {   // totals: GPU frame interval, HUD-less step
    *interval_ms = g_gpu_cum[0]; *intervals = g_gpu_cumn[0]; *hud_ms = g_gpu_cum[2]; *huds = g_gpu_cumn[2];
}
// the per-object motion pass: GPU ms (frames timed), main-thread ms (frames), totals since the start - callers take differences
void fgb_motion_cost(double *gpu_ms, unsigned *gpu_n, double *cpu_ms, unsigned *cpu_n) {
    *gpu_ms = g_mp_gpu; *gpu_n = g_mp_gpu_n; *cpu_ms = g_mp_cpu; *cpu_n = g_mp_cpu_n;
}

// per frame averages since the last call: GPU frame interval, stall on the helper, HUD-less step, Present step (ms)
void fgb_gpu_stats(double ms[4], unsigned *frames, unsigned *lost) {
    for (int i = 0; i < 4; i++) { ms[i] = g_gpu_n[i] ? g_gpu_ms[i] / g_gpu_n[i] : 0; g_gpu_ms[i] = 0; }
    *frames = g_gpu_n[0]; *lost = g_gpu_lost;
    memset(g_gpu_n, 0, sizeof g_gpu_n); g_gpu_lost = 0;
}
void fgb_wait_stats(unsigned *queued, unsigned *frames) {   // GPU waits for the helper queued / frames (wait_previous)
    *queued = g_wait_queued; *frames = g_wait_frames;
    g_wait_queued = g_wait_frames = 0;
}
