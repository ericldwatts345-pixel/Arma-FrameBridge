// Pair mesh observations and submit owned stream output for successful matches.

static LARGE_INTEGER g_om_tmid;   // set where the passes start
static double g_om_sov;   // stream-output vertices made (both passes), summed per frame
static void om_draw_(ID3D11DeviceContext *c, unsigned kind, UINT count, UINT inst, UINT start, INT base, UINT sinst);
static void om_draw(ID3D11DeviceContext *c, unsigned kind, UINT count, UINT inst, UINT start, INT base, UINT sinst) {
    if (!reconstruct || !g_om_ok || g_motion_mode == MOTION_FAST || c != g_ctx || g_live_state != 1 || !g_lv_main || g_om_vi < 0 || ui_projection()) return;
    // World keeps wm_apply's camera-locked mask and lens reprojection. Skip
    // first-person draws before pairing or allocating stream-output space.
    if (g_motion_mode == MOTION_WORLD && g_cam_locked) return;
    if (!g_om_timing) { om_draw_(c, kind, count, inst, start, base, sinst); return; }
    LARGE_INTEGER q0, q1;
    static double ms;   // per tick (the frequency is fixed at boot)
    if (!ms) { LARGE_INTEGER qf; QueryPerformanceFrequency(&qf); ms = 1000.0 / qf.QuadPart; }
    QueryPerformanceCounter(&q0);
    g_om_tmid.QuadPart = 0;
    om_draw_(c, kind, count, inst, start, base, sinst);
    QueryPerformanceCounter(&q1);
    g_om_cpu += (q1.QuadPart - q0.QuadPart) * ms;
    if (g_om_tmid.QuadPart) { g_om_tsec[1] += (g_om_tmid.QuadPart - q0.QuadPart) * ms; g_om_tsec[2] += (q1.QuadPart - g_om_tmid.QuadPart) * ms; g_om_tsec[3]++; }
    else g_om_tsec[0] += (q1.QuadPart - q0.QuadPart) * ms;
}
// Last frame's object for o (prev: last frame's slot, h: o's bucket): the nearest of the same kind; on a tie the earliest
// drawn - Arma's grass chunks share shader, mesh and counts and all sit at the camera (their places are in the records):
// the n-th pairs with last frame's n-th (the newest won before: chunks paired crosswise, records compared garbage).
// Usually the first unpaired one of its kind in the bucket (draw order holds) at (almost) the same place: taken at once;
// else the whole chain for the nearest - scanning it for every draw was quadratic in the draws sharing a model (600
// soldiers: 0.45 ms a frame, DLSS_LOG 43). "Almost the same place" is 20 cm: with 1 m, a soldier standing in a row of
// the same model took his neighbour's last place when the draw order changed (the player walking) - frame generation
// moved helmets and belts between soldiers (DLSS_LOG 51).
static int om_same_mesh(const OmObj *a,const OmObj *b){
    return a->shaderSerial==b->shaderSerial && a->vs==b->vs && a->vb==b->vb && a->ib==b->ib && a->kind==b->kind &&
           a->offset==b->offset && a->stride==b->stride && a->indexOffset==b->indexOffset &&
           a->affine==b->affine && a->meshSlot==b->meshSlot && a->islot==b->islot &&
           !memcmp(a->args,b->args,sizeof a->args);
}
// Require a rigid basis, stable pivot and actual rotation. A changed scale,
// reflection or unrelated translation must keep the normal outlier guard.
static int om_rotation(const OmObj *a,const OmObj *b){
    float delta=0,det[2];
    for(int k=0;k<2;k++){
        const float *m=k?a->cb4:b->cb4;
        for(int i=0;i<3;i++)for(int j=i;j<3;j++){
            float dot=0;
            for(int t=0;t<3;t++)dot+=m[4*i+t]*m[4*j+t];
            if(!(fabsf(dot-(i==j))<.015f))return 0;
        }
        det[k]=m[0]*(m[5]*m[10]-m[6]*m[9])-m[1]*(m[4]*m[10]-m[6]*m[8])+m[2]*(m[4]*m[9]-m[5]*m[8]);
    }
    for(int i=0;i<12;i++)if(i%4!=3){
        float d=a->cb4[i]-b->cb4[i];delta+=d*d;
    }
    return det[0]*det[1]>.95f && delta>1e-6f;
}
#define OM_PAIR_NEAR 0.04f   // squared: 20 cm
#include "../motion_index.h"
static OmObj *om_pair(const OmObj *o, int prev, unsigned h) {
    OmObj *p = NULL;
    float best = 400;   // 20 units, squared
    int *cur = &g_om_cur[prev][h];
    while (*cur >= 0 && g_om_obj[prev][*cur].used) *cur = g_om_obj[prev][*cur].next;
    // The first match within 20 cm is ambiguous around touching animated
    // subjects. Resolve the near cases by geometry and distance, including
    // re-ordered draws. A newly allocated stream can still use normal replay.
    if(o->pose.mesh && o->islot<0){
        OmObj *q0=*cur<0?NULL:&g_om_obj[prev][*cur];
        if(q0 && om_same_mesh(q0,o) && pose_same(&o->pose,&q0->pose) && spatial_dist(q0,o->t)<1.e-8f)return q0;
        SpatialNode *tree=spatial_tree(prev,h);
        if(tree){
            p=spatial_find(prev,tree,o,o->t,NULL,*cur,NEAR_POSE);
            if(p)return p;
        }else{
        float distance=OM_PAIR_NEAR;
        for(int i=*cur;i>=0;i=g_om_obj[prev][i].next){
            OmObj *q=&g_om_obj[prev][i];
            if(q->used || q->islot>=0 || !om_same_mesh(q,o) || !pose_same(&o->pose,&q->pose))continue;
            float x=q->t[0]-o->t[0],y=q->t[1]-o->t[1],z=q->t[2]-o->t[2];
            float d=x*x+y*y+z*z;
            if(d<distance){p=q;distance=d;if(d<1.e-8f)break;}
        }
        if(p)return p;
        }
    }
    for (int i = *cur, k = 0; i >= 0 && k < 8; i = g_om_obj[prev][i].next, k++) {   // the first unpaired of its kind, a few steps on
        OmObj *q = &g_om_obj[prev][i];
        if (q->used || !om_same_mesh(q,o)) continue;
        float dx = q->t[0] - o->t[0], dy = q->t[1] - o->t[1], dz = q->t[2] - o->t[2];
        if (dx * dx + dy * dy + dz * dz < OM_PAIR_NEAR) return q;
        break;
    }
    if(*cur<0)return NULL;
    SpatialNode *tree=spatial_tree(prev,h);
    if(tree)return spatial_find(prev,tree,o,o->t,NULL,*cur,MOVING_NEAREST);
    for (int i = *cur; i >= 0; i = g_om_obj[prev][i].next) {   // the nearest; the chain's earliest wins a tie
        OmObj *q = &g_om_obj[prev][i];
        if (q->used || !om_same_mesh(q,o)) continue;
        float dx = q->t[0] - o->t[0], dy = q->t[1] - o->t[1], dz = q->t[2] - o->t[2], d = dx * dx + dy * dy + dz * dz;
        // over 20 cm only from what was moving: at most twice its last move and 20 cm - a crate still last frame took
        // one 2.1-2.4 m away (its own left out of the frame, the other one too: om_taken saw no owner), DLSS_LOG 54
        float lim = 2 * q->mv + 0.2f;
        if (d < best && d < lim * lim) { best = d; p = q; }
    }
    return p;
}
// A fast vehicle first seen in motion can move farther than the still-object
// limit every frame. Record one tentative displacement without using it.
// Require a unique candidate and two consistent displacements before reuse.
static OmObj *om_reacquire(OmObj *o, int prev, unsigned h) {
    OmObj *q = NULL;
    for (int i = g_om_head[prev][h]; i >= 0; i = g_om_obj[prev][i].next) {
        OmObj *v = &g_om_obj[prev][i];
        if (!om_same_mesh(v,o)) continue;
        if (q || v->used || v->islot >= 0) return NULL;
        q = v;
    }
    if (!q) return NULL;
    float d2=0, last2=0, err=0;
    for (int k=0;k<3;k++) {
        float d=o->t[k]-q->t[k], e=d-q->pending[k];
        d2+=d*d; last2+=q->pending[k]*q->pending[k]; err+=e*e;
    }
    if (!(d2 >= OM_PAIR_NEAR && d2 <= 64)) return NULL;
    if (last2 >= OM_PAIR_NEAR && err <= .16f*last2) return q;
    for (int k=0;k<3;k++) o->pending[k]=o->t[k]-q->t[k];
    return NULL;
}
// A draw that writes neither colour nor depth is never what is seen: Arma's stencil shadow volumes (the first-person
// weapon's, VS 0c02ecb0: the mesh pushed away from the light by cb1[6].x) lie on the surface where they start, passed the
// pass's depth test there and, swinging with the light as the player turned, put 100-530 px on the suppressor (DLSS_LOG 55)
// The scope's lens (DLSS_LOG 49, 56): Arma (RHS's 3D and PiP optics) draws it with the weapon - camera-locked - and its pixel
// shader reads the scene rendered this frame: the lens is a window onto the world behind it (the picture in it moves
// with the world's: 0.8-1.0 of the corner's shift in 24 captures), not part of the gun. It got the gun's zero motion: 5-32 %
// of the screen's blocks wrong in the scope. Such a draw - camera-locked, main view, reading a render-size colour target
// rendered into this frame - goes into the camera-locked mask as a lens (the camera's motion of far scenery there, as
// through a scope one looks far) and out of the per-object pass.
static unsigned g_lens_draws;
static int g_lens_slot;   // the lens draw's pixel-shader slot holding the scene (lens_hit)
static int lens_hit(ID3D11DeviceContext *c) {
    if (!g_cam_locked || !g_lv_main || g_frt_frame != g_frame) return 0;
    ID3D11ShaderResourceView *sv[8] = {0};
    ID3D11DeviceContext_PSGetShaderResources(c, 0, 8, sv);
    int hit = 0;
    for (int i = 0; i < 8; i++) {
        if (!sv[i]) continue;
        ID3D11Resource *r = NULL;
        ID3D11ShaderResourceView_GetResource(sv[i], &r);
        for (unsigned k = 0; r && !hit && k < g_frt_n; k++)
            if (g_frt[k] == r) {
                D3D11_RESOURCE_DIMENSION dim;
                ID3D11Resource_GetType(r, &dim);
                if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
                    D3D11_TEXTURE2D_DESC td;
                    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r, &td);
                    // the scene's colour at render size - not the shadow mask (R8), ambient occlusion or half-size copies
                    int colour = td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || td.Format == DXGI_FORMAT_R11G11B10_FLOAT ||
                                 td.Format == DXGI_FORMAT_R32G32B32A32_FLOAT || td.Format == DXGI_FORMAT_R10G10B10A2_UNORM ||
                                 td.Format == DXGI_FORMAT_R8G8B8A8_UNORM || td.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                                 td.Format == DXGI_FORMAT_B8G8R8A8_UNORM;
                    hit = colour && td.Width == g_rw && td.Height == g_rh;
                    if (hit) g_lens_slot = i;
                }
            }
        if (r) ID3D11Resource_Release(r);
        ID3D11ShaderResourceView_Release(sv[i]);
    }
    return hit;
}
static unsigned g_om_unseen;
static int om_unseen(ID3D11DeviceContext *c) {
    static ID3D11DepthStencilState *lds; static ID3D11BlendState *lbs; static int ldw, lcw;   // the last states' verdicts
    // shortcut: a state freed and another made at its address keeps the old verdict; D3D11 shares state objects, Arma keeps its
    ID3D11DepthStencilState *ds = NULL; UINT ref; ID3D11BlendState *bs = NULL; FLOAT bf[4]; UINT bm;
    ID3D11DeviceContext_OMGetDepthStencilState(c, &ds, &ref);
    ID3D11DeviceContext_OMGetBlendState(c, &bs, bf, &bm);
    if (ds != lds || !lds) {
        D3D11_DEPTH_STENCIL_DESC d = {.DepthEnable = TRUE, .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL};   // NULL: the default, depth written
        if (ds) ID3D11DepthStencilState_GetDesc(ds, &d);
        lds = ds; ldw = d.DepthEnable && d.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO;
    }
    if (bs != lbs || !lbs) {
        D3D11_BLEND_DESC d = {0};
        d.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (bs) ID3D11BlendState_GetDesc(bs, &d);
        lbs = bs; lcw = d.RenderTarget[0].RenderTargetWriteMask != 0;
    }
    if (ds) ID3D11DepthStencilState_Release(ds);
    if (bs) ID3D11BlendState_Release(bs);
    if (ldw) return 0;
    if (!lcw) return 1;
    ID3D11RenderTargetView *rt = NULL;
    ID3D11DeviceContext_OMGetRenderTargets(c, 1, &rt, NULL);
    if (rt) ID3D11RenderTargetView_Release(rt);
    return !rt;
}
// A new nearby skinned mesh has no correspondence yet. Save its actual
// post-animation vertices once, without drawing into motion, so the first
// real pair already has yesterday's morph constants and vertex stream.
// Tail only, no previous reserve, and at most 1/32 stream spent on misses.
static unsigned seed_only,seed_bytes;
static void seed_pose(ID3D11DeviceContext *c,OmObj *o,int vi,unsigned kind,const UINT *a,int close){
    int group=o->islot>=0;
    if(g_motion_mode!=MOTION_WORLD || !o->bone || g_omdbg || g_mcf || g_omcost ||
       !a[0] || a[0]%3 || !a[1] || a[1]>16 || (!group && !close) ||
       (group && (!o->affine || !g_om_cls_ok)) || g_pressure)return;
    uint64_t amount=(uint64_t)a[0]*a[1]*16;
    if(amount+seed_bytes>g_so_bytes/32 || amount+poses.current>pose_limit(&poses,g_so_bytes) ||
       !om_space(group,(UINT)amount) || (group && (!pose_group_fits(&poses,g_so_bytes,(UINT)amount) ||
       !pose_key(c,&o->pose,o->islot,kind==2))))return;
    D3D11_PRIMITIVE_TOPOLOGY topo;
    ID3D11DeviceContext_IAGetPrimitiveTopology(c,&topo);
    if(topo!=D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST || game_stream_output(c))return;
    ID3D11GeometryShader *active=NULL;
    ID3D11DeviceContext_GSGetShader(c,&active,NULL,NULL);
    if(active){ID3D11GeometryShader_Release(active);return;}
    ID3D11GeometryShader *gs=om_gs(vi);
    if(!gs)return;
    ID3D11Buffer *b[3]={0};
    ID3D11DeviceContext_VSGetConstantBuffers(c,2,3,b);
    if(b[0]==g_om_b2 && b[2]==g_om_b4){
        poses.current+=(UINT)amount;
        if(group){poses.groups+=(UINT)amount;g_om_used_inst+=(UINT)amount;}
        seed_only++;seed_bytes+=(UINT)amount;
        g_om_used+=(UINT)amount;
        UINT offset=g_so_bytes-poses.current;
        o->pose.saved=offset;
        ID3D11DeviceContext_GSSetShader(c,gs,NULL,0);
        projection_bind(c,0,o->cb2);
        ID3D11DeviceContext_SOSetTargets(c,1,&g_om_so[0],&offset);
        om_redraw(c,kind,a);
        ID3D11DeviceContext_SOSetTargets(c,0,NULL,NULL);
        ID3D11DeviceContext_GSSetShader(c,NULL,NULL,0);
        rehook_check(c);
        ORIG(cbs_fn,S_VSCB,c)(c,2,1,b);
    }
    for(unsigned k=0;k<3;k++)if(b[k])ID3D11Buffer_Release(b[k]);
}
#include "../motion_draw.h"
#include "../motion_replay.h"
static void om_draw_(ID3D11DeviceContext *c, unsigned kind, UINT count, UINT inst, UINT start, INT base, UINT sinst) {
    if (g_omdbg == 3) { UINT da[5] = {count, kind >= 2 ? inst : 1, start, (UINT)base, sinst}; om_dbg_all(c, kind, da, g_om_vi); return; }
    g_om_calls += g_om_timing;
    int unseen;
    { OM_T0; unseen = om_unseen(c); OM_T1(0); }
    if (unseen) { g_om_unseen++; return; }
    if (g_cam_locked && lens_hit(c)) return;   // the lens: the world's motion (wm_apply), not the gun's
    int i2 = om_cb_find(g_om_b2, 112), i4 = om_cb_find(g_om_b4, 240), vi = g_om_vi;
    int me = g_frame & 1;
    if (i2 < 0 || i4 < 0 || g_om_n[me] == OM_RECORDS) { if(g_om_n[me]==OM_RECORDS)g_records_full++; om_reason(current_vs.vs, current_vs.skinned, 8); return; }
    OmReplay draw={
        .args={count,kind>=2?inst:1,start,(UINT)base,sinst},
        .me=me,.vi=vi,.kind=kind,.skinned=current_vs.skinned,.locked=g_cam_locked
    };
    if(!om_note_draw(c,&draw,i2,i4) || !om_find_previous(c,&draw) || !om_choose_replay(c,&draw))return;
    OmBindings saved={0};
    if(!om_pin(c,&saved,&draw))return;
    if(om_plan_streams(c,&draw)){
        om_emit_streams(c,&draw,&saved);
        om_commit_segment(c,&draw);
    }
    om_unpin(&saved);
}
