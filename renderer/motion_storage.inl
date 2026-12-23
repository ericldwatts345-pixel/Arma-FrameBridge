// Object banks, ring copies, per-frame budgets, bone pools and development counters.

// ---- Per-object motion vectors (DLSS_LOG 22 / 23). What moves on its own - soldiers and every skinned model, vehicles
// and objects whose object-to-world (cb4 rows 0-2) changed, the first-person weapon and hands (camera-locked) - gets its
// own motion: at its main-view draw the game's own vertex shader runs twice more with stream output (no rasterizing):
// once as the game set it up (this frame, jittered as the GPU got it), once with that object's previous-frame cb2 / cb4
// (projection, object-to-view: they hold the previous camera; cb4 row 13 the previous bone offset) and the previous
// frame's copy of the bone texture (t15). For nearby animated draws in World, a matching previous stream instead
// supplies the old clip positions, including animation inputs that aren't in cb2, cb4 or the bone texture.
// At the motion pass (after the camera's vectors) those triangles are drawn into the motion vectors: current clip
// position as SV_Position, previous one interpolated; kept where the pixel's scene depth is the triangle's (the visible
// surface, camera-locked ones too, drawn last). Objects are paired with last frame's by vertex shader,
// index / vertex buffer and draw arguments, the nearest object-to-world position (20 units at most). New objects keep
// the camera's vectors.
#define OM_MAX_BYTES (128u << 20)
static UINT g_so_bytes = OM_MAX_BYTES;
static unsigned long long g_rejected_bytes;
static unsigned g_total_full, g_instance_full, g_segments_full, g_records_full, g_rotation_draws;
// Pairing records include static and unmatched draws. They can run out
// even when the GPU replay queue has ample room. Keep its ABI unchanged.
#define OM_RECORDS 16384
#include "../instance_motion.h"
#include "../pose_stream.h"
typedef struct { const void *vs, *ib, *vb; UINT args[5]; float t[3], jx, jy; const float *cb2;float *cb4;uint64_t shaderSerial;int affine;UINT meshSlot; int next, used;
                 unsigned kind, stride, offset, indexOffset; int islot; UINT ioff, istride, ibytes; unsigned id; float mv, pending[3]; unsigned bone; PoseKey pose; } OmObj;   // mv: how far it moved from its pair (0: new)   // id: the same draw frame after frame (carried by pairing)   // jx / jy: the jitter in its cb2; i*: its instance records' copy
// Instanced skinned draws (Arma's grass and bushes: 80-byte instance records with the plant's transform and its bone
// offset into the bone texture, the wind bending it through the bones): their instance records are copied by the GPU at
// the draw into g_om_inst[frame & 1], so last frame's pass reads last frame's records - this frame's offsets point at
// other bones in last frame's bone texture (the pool is filled anew each frame: random vectors on every blade).
#define OM_INST_BYTES (16u << 20)
static ID3D11Buffer *g_om_inst[2];
static UINT g_om_iused[2];
static unsigned g_om_icopies, g_om_ifull;
// Arma's instance records come from a ring it fills with NO_OVERWRITE and wraps with DISCARD 1-2 times a frame. A GPU
// copy per instanced draw cost ~2.5 ms a frame once every draw was hooked (DLSS_LOG 40: hundreds of copies out of a
// CPU-written buffer); now each ring's generation (one DISCARD to the next) is copied once - right before the DISCARD
// (w_map) and at the motion pass - into g_om_inst[frame & 1] at a base it got at its first draw this frame. A draw's
// records sit at base + its offset in the ring.
typedef struct {ID3D11Resource *r;UINT size,base,first,end;unsigned frame;} OmRing;
static OmRing g_om_ring[16];
static int g_om_nring;
static void om_ring_finish(OmRing *g,int copy){
    if(!g->r)return;
    if(copy && g->frame==g_frame && g->first<g->end && g_om_inst[g_frame&1]){
        D3D11_BOX box={g->first,0,0,g->end,1,1};
        ID3D11DeviceContext_CopySubresourceRegion(g_ctx,(ID3D11Resource*)g_om_inst[g_frame&1],0,
            g->base+g->first,0,0,g->r,0,&box);
        g_om_icopies++;
    }
    ID3D11Resource_Release(g->r);
    memset(g,0,sizeof *g);
}
static void om_ring_flush(OmRing *g){om_ring_finish(g,1);}
static void om_ring_cancel(void){
    for(int i=0;i<g_om_nring;i++)om_ring_finish(&g_om_ring[i],0);
    g_om_nring=0;
}
static int om_ring_track(ID3D11Buffer *buffer,UINT offset,UINT step,UINT first,UINT count,OmObj *obj){
    if(!buffer || !step || !count || !g_om_inst[g_frame&1])return 0;
    uint64_t bytes=(uint64_t)step*count,begin=(uint64_t)first*step+offset;
    if(bytes>OM_INST_BYTES || begin>OM_INST_BYTES || bytes+begin>OM_INST_BYTES)return 0;
    OmRing *g=NULL,*free_slot=NULL;
    for(int i=0;i<g_om_nring;i++){
        OmRing *cur=&g_om_ring[i];
        if(cur->r && cur->frame!=g_frame)om_ring_finish(cur,0);
        if(cur->r==(ID3D11Resource*)buffer){g=cur;break;}
        if(!cur->r)free_slot=cur;
    }
    if(!g){
        D3D11_BUFFER_DESC d;
        ID3D11Buffer_GetDesc(buffer,&d);
        UINT *used=g_om_iused+(g_frame&1);
        uint64_t need=((uint64_t)d.ByteWidth+15)&~15ull;
        if(begin+bytes>d.ByteWidth || need+*used>OM_INST_BYTES){g_om_ifull++;return 0;}
        if(!free_slot && g_om_nring<(int)_countof(g_om_ring))free_slot=g_om_ring+g_om_nring++;
        if(!free_slot){
            // A seventeenth *simultaneously dirty* ring can safely reuse
            // the slot once its predecessor's copy has been recorded.
            free_slot=&g_om_ring[g_om_icopies%_countof(g_om_ring)];
            om_ring_flush(free_slot);
        }
        g=free_slot;
        ID3D11Buffer_AddRef(buffer);
        *g=(OmRing){(ID3D11Resource*)buffer,d.ByteWidth,*used,d.ByteWidth,0,g_frame};
        *used+=(UINT)need;
    }
    if(begin+bytes>g->size)return 0;
    obj->ioff=g->base+(UINT)begin;obj->istride=step;obj->ibytes=(UINT)bytes;
    if(begin<g->first)g->first=(UINT)begin;
    if(begin+bytes>g->end)g->end=(UINT)(begin+bytes);
    return 1;
}
static void om_ring_discard(ID3D11Resource *r){
    for(int i=0;i<g_om_nring;i++)if(g_om_ring[i].r==r){om_ring_flush(g_om_ring+i);break;}
}
static OmObj g_om_obj[2][OM_RECORDS];  // [frame & 1]: this frame's objects; the other: last frame's
// chains per hash bucket in draw order (head = earliest, tail = latest); cur: the bucket's first object not paired yet
#define OM_HASH 8192
static int g_om_n[2], g_om_head[2][OM_HASH], g_om_tail[2][OM_HASH], g_om_cur[2][OM_HASH];
static int g_om_ok;
// g_omdbg: dev (the sweep's omdbg=): 1 the motion vectors hold each object's VS checksum bits (depth-tested), 2 the same untested
static int g_jtest;   // dev: what DLSS is told of the jitter (JTEST_KEYS; 0: the default, the applied jitter reversed)
static int g_jsx = 1, g_jsy = 1, g_joff;   // what DLSS is told: the applied jitter's sign per axis, of the frame + g_joff (dev)
static ID3D11Buffer *g_om_so[2];   // stream output: this frame's clip positions, the previous frame's
static UINT g_om_used;             // bytes of each used this frame
// Instanced draws (grass, rocks, bushes) come first in Arma's frame and are big: they filled the space by mid-frame and
// the soldiers, their weapons and the player's own weapon and hands drawn later kept the camera's motion - ghosting
// (DLSS_LOG 48). World can adjust this split after measuring single draws.
static UINT g_om_used_inst;        // bytes of g_om_used taken by instanced draws
static unsigned g_om_full_inst;    // passes left out for space: instanced ones (of g_om_full)
// Keep the original split until instances hit pressure. Borrow up to one quarter
// from unused space only when recent single-draw demand leaves headroom.
static UINT g_single_reserve = OM_MAX_BYTES / 2, g_inst_limit = OM_MAX_BYTES / 2;
static unsigned g_pressure, g_borrowed_frames, g_budget_frames, g_reacquired, g_rechecking;
static void om_budget(void) {
    UINT single = g_om_used - g_om_used_inst;
    if (g_om_used_inst > g_so_bytes / 2) g_borrowed_frames++;
    if (g_om_used) {
        UINT need = single + (8u << 20);
        if (need < g_so_bytes / 4) need = g_so_bytes / 4;
        if (need > g_so_bytes / 2) need = g_so_bytes / 2;
        if (need >= g_single_reserve) g_single_reserve = need;
        else g_single_reserve -= (g_single_reserve - need + 15) / 16;
    }
    if (g_pressure) g_pressure--;
    g_inst_limit = g_pressure ? g_so_bytes - g_single_reserve : g_so_bytes / 2;
}
static int om_space(int instanced, UINT bytes) {
    UINT limit = g_motion_mode == MOTION_WORLD ? g_inst_limit : g_so_bytes / 2;
    return bytes <= g_so_bytes - g_om_used && (!instanced ||
        (g_om_used_inst <= limit && bytes <= limit - g_om_used_inst));
}
// A foliage batch can reach the instance limit early. Let a small,
// matched animated group use up to 1/16 of the existing stream above
// that limit. Keep at least 3/16 of a stream reserved for single draws
// even under pressure. pose_plan still enforces both physical limits.
static int om_pose_space(int eligible,UINT bytes){
    if(!eligible || g_motion_mode!=MOTION_WORLD || !bytes || bytes>g_so_bytes/16 ||
       g_om_used>g_so_bytes || bytes>g_so_bytes-g_om_used)return 0;
    UINT limit=g_inst_limit+g_so_bytes/16;
    return g_om_used_inst<=limit && bytes<=limit-g_om_used_inst;
}
typedef struct { UINT start, n, oldPose, poseHit; int locked, rotation; UINT vertices_per_instance; float jx, jy, pjx, pjy; D3D11_VIEWPORT vp; unsigned long long ck; int job; unsigned id; unsigned long long vsum; int skinned, inst; float pd, bo, pbo; int cands; float pt[3]; unsigned h; int oi, taken; } OmSeg;   // pt / h / oi: last frame's place it took, its bucket, its object (om_taken)   // vsum / skinned / inst: for the capture dump (om_so_dump)   // id: its draw's (own-motion verdicts)   // job: its g_om_job (records compared this frame), -1 none   // ck: its VS checksum (omdbg)   // vp: the game's at the draw
static OmSeg g_om_seg[OM_MAX];
static int g_om_nseg;
static unsigned g_om_draws, g_om_frames, g_om_nomatch, g_om_full, g_om_far;
#include "../projection_store.h"
static ID3D11Buffer *g_om_cb4, *g_om_pcb;   // the previous constants (our copies), the pass's own constants
// The game can rotate animation textures or use separate pools for different
// draws. A pair needs the exact previous draw's pool, even if t15 changed.
typedef struct {
    ID3D11ShaderResourceView *source, *view;
    ID3D11Texture2D *copy;
    unsigned seen, copied;
} BonePool;
static BonePool g_pools[4];
static unsigned g_pool_miss, g_pool_switch, g_pool_peak, g_pool_copies;
static unsigned om_pool(ID3D11ShaderResourceView *srv) {
    if (!srv) return 0;
    BonePool *slot = NULL;
    for (unsigned i=0; i<_countof(g_pools); i++) {
        BonePool *b = g_pools+i;
        if (b->source == srv) { b->seen = g_frame; return i+1; }
        if (!b->source && !slot) slot = b;
    }
    if (!slot) return 0;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd;
    ID3D11ShaderResourceView_GetDesc(srv,&sd);
    if (sd.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) return 0;
    ID3D11Resource *src = NULL;
    ID3D11ShaderResourceView_GetResource(srv,&src);
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src,&td);
    ID3D11Resource_Release(src);
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = td.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev,&td,NULL,&slot->copy))) return 0;
    if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource *)slot->copy,&sd,&slot->view))) {
        ID3D11Texture2D_Release(slot->copy);
        slot->copy = NULL;
        return 0;
    }
    ID3D11ShaderResourceView_AddRef(srv);
    slot->source = srv;
    slot->seen = g_frame;
    slot->copied = ~0u;
    return (unsigned)(slot-g_pools)+1;
}
static void om_save_pools(void) {
    unsigned active = 0;
    for (unsigned i=0; i<_countof(g_pools); i++) {
        BonePool *b = g_pools+i;
        if (!b->source) continue;
        if (b->seen + 1 == g_frame) {
            ID3D11Resource *src = NULL;
            ID3D11ShaderResourceView_GetResource(b->source,&src);
            ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource *)b->copy,src);
            ID3D11Resource_Release(src);
            b->copied = g_frame;
            g_pool_copies++;
            active++;
        } else if (g_frame - b->seen > 2) {
            ID3D11ShaderResourceView_Release(b->source);
            ID3D11ShaderResourceView_Release(b->view);
            ID3D11Texture2D_Release(b->copy);
            *b = (BonePool){0};
        }
    }
    if (active > g_pool_peak) g_pool_peak = active;
}
// Which rigid instanced shaders sway (DLSS_LOG 36). Arma's instance records hold each instance's rotation and its place
// relative to the camera: a still rock's record moves by exactly minus the camera's move and never rotates; the field
// grass and bushes rotate / move beyond it (the wind); a few shaders' instances come in another order each frame (big
// jumps: pairing them by index would give wrong vectors). Each frame a compute pass compares every paired rigid instanced
// draw's records with last frame's and ORs a flag per shader (1 sways, 2 jumps); read back two frames later. Only shaders
// that swayed and did not jump in the last 240 frames get the stream-output passes - not every building.
static UINT g_om_mapped, g_om_map_full, g_om_repaired, g_om_occupants;
static OmJob g_om_job[OM_MAX];
static int g_om_njob;
// A swaying chunk far away moves a few hundredths of a pixel: no use to DLSS, and Arma's grass reaches far (DLAA: 485
// draws, 5.6 M vertices a frame). The compute pass also gives each job its largest sway on screen (rotation change x 1 m
// + place change beyond the camera's, over the distance, in render pixels); a draw whose last verdict (under 120 frames
// old) is under OM_SUBPX keeps the camera's motion - its job still runs, so the verdict follows the wind.
static float g_om_subpx_th = 0.03f;   // the threshold (the sweep's omsubpx= for a line)
#define OM_SUBPX g_om_subpx_th
static unsigned g_om_taken;   // draws left out for a place another of their kind has (om_taken)
static unsigned g_om_jid[OM_MAX], g_om_nextid;   // this frame's jobs' draw ids
static unsigned g_reject_id[65536], g_reject_frame[65536];
static unsigned g_om_pxid[65536], g_om_pxf[65536];   // by draw id: the id, the frame of its verdict
static float g_om_px[65536];
static unsigned g_om_subpx;   // draws left out as under OM_SUBPX
// Own motion of every drawn object (DLSS_LOG 39): after the pass, a compute step compares each segment's previous clip
// positions with where the camera alone would have put its current ones (the camera pass's reprojection, rebuilt here
// from the vp handed over: last frame's x inverse(this frame's)) and gives its largest difference in render pixels.
// A draw measured under OM_SUBPX keeps the camera's motion for OM_OWN_FRAMES frames, then is drawn and measured again
// (a soldier who starts walking is picked up within ~0.1 s).
#define OM_OWN_FRAMES 15
static int g_om_own_ok;
static unsigned g_om_ownskip;   // draws skipped as still
static float g_om_reproj[16];   // row-major: prev clip = reproj x (ndc, z, 1)
static double g_om_vp_prev[16];
static unsigned g_om_vp_frame = ~0u;
static ID3D11ComputeShader *g_om_own_cs;
static ID3D11Buffer *g_om_own_sb, *g_om_own_buf, *g_om_own_cb, *g_om_own_st[8];
static ID3D11ShaderResourceView *g_om_own_ssrv, *g_om_so_srv[2];
static ID3D11UnorderedAccessView *g_om_own_uav;
static unsigned g_om_own_n[8], g_om_own_id[8][OM_MAX];
static unsigned g_om_sway[8192], g_om_jump[8192];
static float g_om_rmax[8192], g_om_mmax[8192];
static unsigned g_om_badjobs, g_om_jobs, g_om_swayjobs, g_om_jumpjobs;   // jobs made; of them seen swaying / jumping (GPU counts)
static float g_om_dcam_max;   // the largest camera move given to a job (the sweep line)   // draws left out because their records did not pair (another order: compared on the GPU)
static ID3D11ShaderResourceView *g_om_fsrv;   // the flags for the final pass (per job: 1 = left out)   // the largest rotation / place change seen per shader (the sweep log)   // frame until which the shader counts as swaying / jumping
static ID3D11ComputeShader *g_om_cs;
#define OM_FLST 8

static ID3D11Buffer *g_om_jb, *g_om_flag, *g_om_flst[OM_FLST];
static ID3D11ShaderResourceView *g_om_jsrv, *g_om_isrv[2];
static ID3D11UnorderedAccessView *g_om_fuav,*g_om_prefix;
static unsigned g_om_reads;
#include "../motion_feedback.h"
static unsigned g_om_records[OM_FLST][OM_MAX], g_partial_jobs;
static unsigned g_om_flst_jid[OM_FLST][OM_MAX], g_om_flst_njob[OM_FLST];   // per readback buffer: its frame's job draw ids
static int g_om_cls_ok;
static ID3D11VertexShader *g_om_vs;
static ID3D11PixelShader *g_om_ps;
static ID3D11InputLayout *g_om_il;
static ID3D11RasterizerState *g_om_rs;
static ID3D11DepthStencilState *g_om_dss;
static ID3D11BlendState *g_om_bs;
static ID3D11RenderTargetView *g_om_rtv;
static ID3D11Texture2D *g_om_dep;  // this frame's scene depth, copied (the game's has no shader view)
static ID3D11ShaderResourceView *g_om_dep_srv;
// the constant buffers' bytes as the GPU got them (the projection with its jitter): main-view 112 / 240-byte writes
static struct { const void *b; UINT size; float f[60], jx, jy; } g_om_cbs[32];   // f: the game's bytes (no jitter); jx / jy: the jitter jit_patch put in on the GPU
static unsigned g_om_ncbs;
static float g_om_njx, g_om_njy;   // the jitter of the note being taken
static void om_cb_note(const void *b, const void *data, UINT size) {
    unsigned i = 0;
    while (i < g_om_ncbs && g_om_cbs[i].b != b) i++;
    if (i == g_om_ncbs) { if (g_om_ncbs == 32) i = (unsigned)(UINT_PTR)b >> 4 & 31; else g_om_ncbs++; }   // shortcut: 32 buffers
    if(g_om_cbs[i].b!=b){
        IUnknown_AddRef((IUnknown*)b);
        if(g_om_cbs[i].b)IUnknown_Release((IUnknown*)g_om_cbs[i].b);
    }
    g_om_cbs[i].b = b; g_om_cbs[i].size = size;
    memcpy(g_om_cbs[i].f, data, size);
    g_om_cbs[i].jx = g_om_njx; g_om_cbs[i].jy = g_om_njy;
}
static int om_cb_find(const void *b, UINT size) {
    for (unsigned i = 0; b && i < g_om_ncbs; i++) if (g_om_cbs[i].b == b) return g_om_cbs[i].size == size ? (int)i : -1;
    return -1;
}
// the game's vertex shaders' bytecode (w_cvs) and their stream-output versions (made at first need)
// canon: the first slot with the same bytecode (Arma makes several copies of the field grass's shader, DLSS_LOG 37: the
// sway flags are kept per canon, so what one copy's draws show counts for all)
static unsigned om_hash(const void *vs, const void *ib, const void *vb, const UINT *a) {
    UINT_PTR h = (UINT_PTR)vs * 31 + (UINT_PTR)ib * 17 + (UINT_PTR)vb * 7;
    for (int i = 0; i < 5; i++) h = h * 131 + a[i];
    return (unsigned)(h ^ h >> 13 ^ h >> 29) & (OM_HASH - 1);
}
// why skinned draws (plants, soldiers) got their own motion or not, per vertex shader: logged with the totals
static const char *const OMR_WHY[9] = {"drawn", "no pair", "still", "far", "no records", "GS / topology", "bones", "full", "no constants"};
static struct { const void *vs; unsigned n[9]; } g_omr[48];
static void om_reason(const void *vs, int skinned, int why) {
    if (!skinned) return;
    for (int i = 0; i < 48; i++)
        if (g_omr[i].vs == vs || !g_omr[i].vs) { g_omr[i].vs = vs; g_omr[i].n[why]++; return; }   // shortcut: 48 shaders, the rest not counted
}
// the game's draw again (kind as mc_draw's), through the original function
static void om_redraw(ID3D11DeviceContext *c, unsigned kind, const UINT *a) {
    switch (kind) {
    case 0: ORIG(dip_fn, S_DIP, c)(c, a[0], a[2], (INT)a[3]); break;
    case 1: ORIG(d_fn, S_D, c)(c, a[0], a[2]); break;
    case 2: ORIG(dii_fn, S_DII, c)(c, a[0], a[1], a[2], (INT)a[3], a[4]); break;
    default: ORIG(di_fn, S_DI, c)(c, a[0], a[1], a[2], a[4]); break;
    }
}
// at every draw of the game's context, before it. The shader and constant buffers are the tracked ones (w_vsset /
// w_vscb): asking d3d11 at each of ~1,500 draws a frame cost Rome 2 0.5 ms (its AGENT_LOG); only an object that gets its
// own motion asks for more.
// dev (omdbg=3, the one-run probe): every main-view draw as the game has it bound (its jittered projection, no pairing)
// streamed out into g_pr_so; the pass then writes each pixel's vertex shader checksum bits (which draw painted it), and
// during a motion capture every frame's positions go to mvcap\probe_<k>_f<i>.bin (tools/probe.py: which draws move on
// their own, by how much, and which of their inputs changed)
#define PR_SO_BYTES (256u << 20)
static ID3D11Buffer *g_pr_so, *g_pr_st;
typedef struct { unsigned long long ck, vb0, vb1; unsigned kind, args[5], locked, start, n; float vp[4]; } PrSeg;
static PrSeg g_pr_seg[OM_MAX];
static int game_stream_output(ID3D11DeviceContext *c){
    ID3D11Buffer *out[D3D11_SO_BUFFER_SLOT_COUNT];
    ID3D11DeviceContext_SOGetTargets(c,_countof(out),out);
    int active=0;
    for(unsigned i=0;i<_countof(out);i++)if(out[i]){active=1;ID3D11Buffer_Release(out[i]);}
    return active;
}
static void om_dbg_all(ID3D11DeviceContext *c, unsigned kind, const UINT *a, int vi) {
    D3D11_PRIMITIVE_TOPOLOGY topo;
    ID3D11DeviceContext_IAGetPrimitiveTopology(c, &topo);
    ID3D11GeometryShader *ggs = NULL;
    ID3D11DeviceContext_GSGetShader(c, &ggs, NULL, NULL);
    if (ggs) { ID3D11GeometryShader_Release(ggs); return; }
    if(game_stream_output(c))return;
    if (topo != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && topo != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) return;
    UINT verts = (topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST ? a[0] : a[0] >= 3 ? (a[0] - 2) * 3 : 0) * a[1];
    ID3D11GeometryShader *gs = om_gs(vi);
    if (!g_pr_so) {
        D3D11_BUFFER_DESC bd = {PR_SO_BYTES, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
        if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_pr_so))) { g_pr_so = NULL; g_omdbg = 0; g_log("probe: stream-output buffer not made"); return; }
    }
    // shortcut: 16 M vertices a frame, a draw over 1 M left out (none seen in Arma's main view)
    if (!verts || verts > (1u << 20) || !gs || g_om_used + verts * 16 > PR_SO_BYTES || g_om_nseg == OM_MAX) return;
    UINT so_off = g_om_used;
    ID3D11DeviceContext_GSSetShader(c, gs, NULL, 0);
    ID3D11DeviceContext_SOSetTargets(c, 1, &g_pr_so, &so_off);
    om_redraw(c, kind, a);
    ID3D11Buffer *none = NULL;
    ID3D11DeviceContext_SOSetTargets(c, 1, &none, &so_off);
    ID3D11DeviceContext_GSSetShader(c, NULL, NULL, 0);
    hook_context();
    OmSeg *sg = &g_om_seg[g_om_nseg++];
    memset(sg, 0, sizeof *sg);
    sg->job = -1;
    sg->start = so_off / 16; sg->n = verts; sg->locked = g_cam_locked;
    UINT nv = 1;
    D3D11_VIEWPORT gv = {0, 0, (FLOAT)g_rw, (FLOAT)g_rh, 0, 1};
    ID3D11DeviceContext_RSGetViewports(c, &nv, &gv);
    sg->vp = gv;
    sg->ck=current_vs.sum;
    PrSeg *ps = &g_pr_seg[g_om_nseg - 1];
    ID3D11Buffer *vbs[2] = {0}; UINT vst[2], vof[2];
    ID3D11DeviceContext_IAGetVertexBuffers(c, 0, 2, vbs, vst, vof);
    ps->ck = sg->ck; ps->vb0 = (UINT_PTR)vbs[0]; ps->vb1 = (UINT_PTR)vbs[1]; ps->kind = kind; memcpy(ps->args, a, 20);
    ps->locked = (unsigned)sg->locked; ps->start = sg->start; ps->n = verts;
    ps->vp[0] = gv.TopLeftX; ps->vp[1] = gv.TopLeftY; ps->vp[2] = gv.Width; ps->vp[3] = gv.Height;
    for (int i = 0; i < 2; i++) if (vbs[i]) ID3D11Buffer_Release(vbs[i]);
    g_om_used += verts * 16;
}
// the probe's frame: its draws' clip positions (u32 'PRB1', frame, render w, h, segments, bytes; the PrSeg table; the
// positions as float4)
static void pr_dump(int k, int fi) {
    if (!g_pr_so || !g_om_nseg || !g_om_used) return;
    if (!g_pr_st) {
        D3D11_BUFFER_DESC bd = {PR_SO_BYTES, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
        if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_pr_st))) { g_pr_st = NULL; g_log("probe: readback buffer not made"); return; }
    }
    D3D11_BOX box = {0, 0, 0, g_om_used, 1, 1};
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)g_pr_st, 0, 0, 0, 0, (ID3D11Resource *)g_pr_so, 0, &box);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_pr_st, 0, D3D11_MAP_READ, 0, &m))) return;
    wchar_t p[MAX_PATH];
    BRIDGE_PATH(p, L"%ls\\mvcap\\probe_%d_f%d.bin", g_dir, k, fi);
    FILE *f = _wfopen(p, L"wb");
    if (f) {
        unsigned h[6] = {0x31425250u, g_frame, g_rw, g_rh, (unsigned)g_om_nseg, g_om_used};
        fwrite(h, sizeof h, 1, f);
        fwrite(g_pr_seg, sizeof(PrSeg), (size_t)g_om_nseg, f);
        fwrite(m.pData, 1, g_om_used, f);
        fclose(f);
    }
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_pr_st, 0);
    g_log("probe: frame %u, %d draws, %.1f M vertices -> probe_%d_f%d.bin", g_frame, g_om_nseg, g_om_used / 16e6, k, fi);
}
// dev (the sweep's omcost=, a sum): 1 no stream-output passes, 2 no swaying instanced plants, 4 no skinned models, 8 no
// instance record copies - what each part of the pass costs (fps and the times in the sweep log)
static int g_omcost;
static float g_om_far_px = 6;   // a model under this many pixels for 2 units keeps the camera's motion (the sweep's omfar= for a line)
static double g_om_cpu;  // ms in om_draw on the game's thread while a sweep times it (g_om_timing)
static int g_om_timing;
// while timing: [0] ms in draws that got no passes, [1] the bookkeeping before the passes of those that did, [2] the
// passes (state, uploads, the two stream-out draws, putting the game's state back), [3] the draws that got passes
static double g_om_tsec[4];
// while timing: om_draw_ calls, and ms in its parts on every draw (unseen check, instanced record lookup, pairing)
static unsigned g_om_calls;
static double g_om_tpart[3];
static double om_now(void) { LARGE_INTEGER q; QueryPerformanceCounter(&q); static double ms; if (!ms) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); ms = 1000.0 / f.QuadPart; } return q.QuadPart * ms; }
#define OM_T0 double om_t0_ = g_om_timing ? om_now() : 0
#define OM_T1(k) do { if (g_om_timing) g_om_tpart[k] += om_now() - om_t0_; } while (0)
