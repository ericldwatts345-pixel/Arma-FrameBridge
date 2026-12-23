#pragma once
// Ownership starts before planning and ends after restore. No failure
// path past the first binding change. These references protect the game
// resources even if replay temporarily removed their last binding.
typedef struct {
    ID3D11Buffer *projection,*transform;
    ID3D11ShaderResourceView *bones;
} OmBindings;
static void om_unpin(OmBindings *saved){
    if(saved->projection)ID3D11Buffer_Release(saved->projection);
    if(saved->transform)ID3D11Buffer_Release(saved->transform);
    if(saved->bones)ID3D11ShaderResourceView_Release(saved->bones);
    *saved=(OmBindings){0};
}
static int om_pin(ID3D11DeviceContext *c,OmBindings *saved,const OmReplay *draw){
    ID3D11Buffer *original[3]={0};
    if(draw->skinned && (!draw->object || !draw->object->bone ||
       draw->object->bone>_countof(g_pools)))return 0;
    ID3D11DeviceContext_VSGetConstantBuffers(c,2,3,original);
    if(original[1])ID3D11Buffer_Release(original[1]);
    saved->projection=original[0];saved->transform=original[2];
    if(draw->skinned)ID3D11DeviceContext_VSGetShaderResources(c,15,1,&saved->bones);
    if(!saved->projection || saved->projection!=g_om_b2 || !saved->transform ||
       saved->transform!=g_om_b4 || game_stream_output(c) ||
       (draw->skinned && (!saved->bones || saved->bones!=g_pools[draw->object->bone-1].source))){
        om_unpin(saved);
        return 0;
    }
    return 1;
}

static int om_plan_streams(ID3D11DeviceContext *c,OmReplay *draw){
    OmObj *o=draw->object,*p=draw->prior;
    const UINT *a=draw->args;
    UINT count=a[0];
    unsigned kind=draw->kind;
    int skinned=draw->skinned,locked=draw->locked,instanced=o->islot>=0;
    int animatedGroup=draw->animatedGroup,job=draw->job,closePose=draw->closePose;
    D3D11_PRIMITIVE_TOPOLOGY topo=draw->topology;
    uint64_t per = topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST ? count : count >= 3 ? (uint64_t)(count - 2) * 3 : 0;
    UINT verts = per && a[1] > g_so_bytes / 16 / per ? g_so_bytes / 16 + 1 : (UINT)(per * a[1]);
    ID3D11GeometryShader *gs = om_gs(draw->vi);
    PoseRange pose;
    // Retain visible animated triangles for one frame. Avoid strips (restart
    // indices), debug captures and large vegetation batches. Leave at least
    // half the pose budget available to individual animated subjects.
    int keep=skinned && !locked && g_motion_mode==MOTION_WORLD && !g_omdbg && !g_mcf &&
        topo==D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && !(count%3) &&
        (instanced?(animatedGroup && job>=0 && pose_group_fits(&poses,g_so_bytes,verts*16) &&
                    pose_key(c,&o->pose,o->islot,kind==2)):closePose);
    UINT saved=keep?pose_match(&o->pose,&p->pose):0;
    int full=!om_space(instanced,verts*16);
    int relief=full && om_pose_space(keep && instanced,verts*16);
    if (!verts || !gs || (full && !relief) || g_om_nseg == OM_MAX ||
        !pose_plan(&poses,g_so_bytes,g_om_used,verts*16,keep,saved,&pose)) {
        if (gs && verts && instanced && g_motion_mode == MOTION_WORLD && g_om_nseg < OM_MAX) {
            if (g_pressure != 121) g_budget_frames++;
            g_pressure = 121;
        }
        if(gs && verts){
            g_rejected_bytes+=per*(uint64_t)a[1]*16;
            if(g_om_nseg==OM_MAX)g_segments_full++;
            else if(verts*16>g_so_bytes-g_om_used || !full || relief)g_total_full++;
            else g_instance_full++;
        }
        g_om_full += gs && verts;
        g_om_full_inst += gs && verts && instanced;
        om_reason(o->vs,skinned,7);
        return 0;
    }
    if(relief)poseRelief++;
    if(pose.keep){
        o->pose.saved=pose.now;
        if(instanced)poses.groups+=verts*16;
        if(poses.current>g_so_bytes/8)poseExtra++;
        if(pose.hit && pose.old<g_so_bytes-g_so_bytes/8)poseExtraHits++;
        if(pose.hit){
            poseHits++;poseGroups+=instanced;poseVertices+=verts;poseBypassed+=verts;
        }else poseSeeds++;
        if(poses.current>posePeak)posePeak=poses.current;
    }else if(keep)poseFallback++;
    draw->range=pose;draw->vertices=verts;draw->shader=gs;
    return 1;
}

static void om_emit_streams(ID3D11DeviceContext *c,const OmReplay *draw,OmBindings *saved){
    OmObj *o=draw->object,*p=draw->prior;
    const UINT *a=draw->args;
    unsigned kind=draw->kind;
    int me=draw->me,skinned=draw->skinned,instanced=o->islot>=0;
    PoseRange pose=draw->range;
    UINT so_off = pose.now;
    if (g_om_timing) QueryPerformanceCounter(&g_om_tmid);
    ID3D11DeviceContext_GSSetShader(c, draw->shader, NULL, 0);
    projection_bind(c,0,o->cb2);
    ID3D11DeviceContext_SOSetTargets(c, 1, &g_om_so[0], &so_off);
    om_redraw(c, kind, a);
    if(!pose.hit){
        projection_bind(c,1,p->cb2);
        ORIG(upd_fn, S_UPD, c)(c, (ID3D11Resource *)g_om_cb4, 0, NULL, p->cb4, 0, 0);
        ORIG(cbs_fn, S_VSCB, c)(c, 4, 1, &g_om_cb4);
        if (skinned) {
            if (o->bone != p->bone) g_pool_switch++;
            ID3D11DeviceContext_VSSetShaderResources(c,15,1,&g_pools[p->bone-1].view);
        }
        ID3D11DeviceContext_SOSetTargets(c, 1, &g_om_so[1], &pose.old);
        ID3D11Buffer *givb = NULL;
        UINT gst = 0, gof = 0;
        if (instanced) {
            ID3D11DeviceContext_IAGetVertexBuffers(c, (UINT)o->islot, 1, &givb, &gst, &gof);
            ID3D11DeviceContext_IASetVertexBuffers(c, (UINT)o->islot, 1, &g_om_inst[!me], &p->istride, &p->ioff);
            UINT pa[5] = {a[0], a[1], a[2], a[3], 0};   // the copy starts at the draw's first instance
            om_redraw(c, kind, pa);
            ID3D11DeviceContext_IASetVertexBuffers(c, (UINT)o->islot, 1, &givb, &gst, &gof);
            if (givb) ID3D11Buffer_Release(givb);
        } else
            om_redraw(c, kind, a);   // last frame's
    }
    ID3D11Buffer *none = NULL;
    ID3D11DeviceContext_SOSetTargets(c, 1, &none, &so_off);
    ID3D11DeviceContext_GSSetShader(c, NULL, NULL, 0);
    hook_context();   // d3d11 put its own draw functions back in the table with the stream output (DLSS_LOG 39)
    ORIG(cbs_fn,S_VSCB,c)(c,2,1,&saved->projection);
    ORIG(cbs_fn,S_VSCB,c)(c,4,1,&saved->transform);
    if(skinned)ID3D11DeviceContext_VSSetShaderResources(c,15,1,&saved->bones);
}

static void om_commit_segment(ID3D11DeviceContext *c,const OmReplay *draw){
    OmObj *o=draw->object,*p=draw->prior;
    UINT count=draw->args[0],verts=draw->vertices;
    int me=draw->me,skinned=draw->skinned,locked=draw->locked,instanced=o->islot>=0;
    int rotation=draw->rotation,job=draw->job;
    D3D11_PRIMITIVE_TOPOLOGY topo=draw->topology;
    PoseRange pose=draw->range;
    OmSeg *sg = &g_om_seg[g_om_nseg];
    sg->oldPose=pose.keep?pose.old/16:0;
    sg->poseHit=pose.hit;
    sg->start = pose.now / 16; sg->n = verts; sg->locked = locked; sg->jx = o->jx; sg->jy = o->jy; sg->pjx = p->jx; sg->pjy = p->jy;
    sg->ck=g_omdbg?current_vs.sum:0;
    sg->vsum = current_vs.sum; sg->skinned = skinned; sg->inst = instanced;
    sg->job = job; sg->rotation=rotation;
    sg->vertices_per_instance=job>=0 && !g_omdbg && g_motion_mode==MOTION_WORLD &&
        topo==D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && count%3==0 ? count : 0;
    if(sg->vertices_per_instance){
        OmJob *j=&g_om_job[job];
        j->base=om_map_allocate(&g_om_mapped,j->n);
        if(!j->base){sg->vertices_per_instance=0;g_om_map_full++;j->resolve=0;}
    } else if(job>=0)g_om_job[job].resolve=0;
    sg->id = o->id;
    sg->pd=o->mv;sg->bo=o->cb4[53]*255;sg->pbo=p->cb4[53]*255;sg->cands=draw->candidates;
    memcpy(sg->pt, p->t, sizeof sg->pt); sg->h = draw->hash; sg->oi = (int)(o - g_om_obj[me]); sg->taken = 0;
    {   // drawn back through the game's own viewport: its depth range decides the depth the test compares (a weapon drawn
        // with a narrow range in front would otherwise never match)
        UINT nv = 1;
        D3D11_VIEWPORT gv = {0, 0, (FLOAT)g_rw, (FLOAT)g_rh, 0, 1};
        ID3D11DeviceContext_RSGetViewports(c, &nv, &gv);
        sg->vp = gv;
    }
    g_om_nseg++;
    g_om_used += verts * 16;
    if (instanced) g_om_used_inst += verts * 16;
    g_om_draws++;
    om_reason(o->vs, skinned, 0);
}
