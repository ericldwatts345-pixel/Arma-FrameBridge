#pragma once
// An accepted object occupies its bank even without a previous match.
// Keep the original draw arguments separate from the normalized history
// key. In particular, only the previous instance copy starts at zero.
typedef struct {
    OmObj *object,*prior;
    UINT args[5];
    int me,vi,skinned,locked,closePose,candidates;
    unsigned kind,hash;
    int job,animatedGroup,rotation;
    D3D11_PRIMITIVE_TOPOLOGY topology;
    ID3D11GeometryShader *shader;
    UINT vertices;
    PoseRange range;
} OmReplay;

static int om_capture_layout(ID3D11DeviceContext *c,OmObj *o,unsigned kind,const UINT *a){
    UINT inst=a[1],start=a[2],count=a[0],sinst=a[4];
    if (kind >= 2 && inst && !(g_omcost & 8)) {   // an instanced draw: its instance records, copied (the field grass is rigid: its wind tilt is in them)
        ID3D11InputLayout *il = NULL;
        ID3D11DeviceContext_IAGetInputLayout(c, &il);
        InstanceLayout shape={0};
        int known=lookup_layout(il,&shape,NULL);
        if(il)ID3D11InputLayout_Release(il);
        if(!known || shape.instance<0)return 0;
        o->islot=shape.instance;
        o->meshSlot=(UINT)shape.mesh;
        o->affine=shape.affine;
        ID3D11Buffer *ivb=NULL,*mvb=NULL;
        UINT step=0,offset=0;
        ID3D11DeviceContext_IAGetVertexBuffers(c,o->meshSlot,1,&mvb,&o->stride,&o->offset);
        if(!mvb || !o->stride){if(mvb)ID3D11Buffer_Release(mvb);return 0;}
        o->vb=mvb;
        ID3D11Buffer_Release(mvb);
        if(kind==2){
            ID3D11Buffer *indices=NULL;
            DXGI_FORMAT format;
            ID3D11DeviceContext_IAGetIndexBuffer(c,&indices,&format,&o->indexOffset);
            if(!indices)return 0;
            UINT width=format==DXGI_FORMAT_R16_UINT?2:format==DXGI_FORMAT_R32_UINT?4:0;
            D3D11_BUFFER_DESC d;
            ID3D11Buffer_GetDesc(indices,&d);
            o->ib=indices;
            ID3D11Buffer_Release(indices);
            if(!width || o->indexOffset%width || o->indexOffset+((uint64_t)start+count)*width>d.ByteWidth)return 0;
            o->kind|=(UINT)format<<8;
        }
        ID3D11DeviceContext_IAGetVertexBuffers(c,(UINT)o->islot,1,&ivb,&step,&offset);
        int ok=ivb && step>=shape.extent && step<=2048 && !(step&3) && !(offset&3) &&
               (shape.affine || step==16) && om_ring_track(ivb,offset,step,sinst,inst,o);
        if(ivb)ID3D11Buffer_Release(ivb);
        if(!ok)return 0;
    }
    return 1;
}

static int om_note_draw(ID3D11DeviceContext *c,OmReplay *draw,int i2,int i4){
    int me=draw->me;
    unsigned kind=draw->kind;
    const UINT *a=draw->args;
    const float *f2 = g_om_cbs[i2].f, *f4 = g_om_cbs[i4].f;
    // this frame's record
    OmObj *o = &g_om_obj[me][g_om_n[me]];
    o->vs=current_vs.vs;o->shaderSerial=current_vs.serial; o->ib = o->vb = NULL;
    o->kind=kind;o->stride=o->offset=o->indexOffset=0;
    // Match ordinary rigid draws by geometry as well as argument counts.
    // Borrow pointer values only as keys. Animated streams may be renamed.
    if(kind<2 && !current_vs.skinned && g_motion_mode==MOTION_WORLD){
        ID3D11Buffer *mesh=NULL,*indices=NULL;
        ID3D11DeviceContext_IAGetVertexBuffers(c,0,1,&mesh,&o->stride,&o->offset);
        if(mesh){o->vb=mesh;ID3D11Buffer_Release(mesh);}
        if(kind==0){
            DXGI_FORMAT fmt;
            ID3D11DeviceContext_IAGetIndexBuffer(c,&indices,&fmt,&o->indexOffset);
            if(indices){o->ib=indices;o->kind|=(UINT)fmt<<8;ID3D11Buffer_Release(indices);}
        }
    }
    memcpy(o->args, a, sizeof o->args);
    o->t[0] = f4[3]; o->t[1] = f4[7]; o->t[2] = f4[11];
    o->jx = g_om_cbs[i2].jx; o->jy = g_om_cbs[i2].jy;
    o->used = 0;
    o->pose.saved=0;o->pose.mesh=NULL;
    o->id = 0;
    o->mv = 0;
    memset(o->pending, 0, sizeof o->pending);
    o->islot=-1;o->ibytes=0;o->affine=0;o->meshSlot=0;
    OM_T0;
    if(!om_capture_layout(c,o,kind,a))return 0;
    OM_T1(1);
    // Arma's grass comes from a ring of instance records: its start instance moves every frame (11854, 23399, 2550 in
    // three frames), so instanced draws pair by mesh and the other arguments
    // shortcut: two draws of one mesh with the same counts in a frame may pair crosswise; pair by order if that shows up
    if (o->islot >= 0) o->args[4] = 0;
    o->cb2=projection_note(me,f2);
    o->cb4=transforms[me][g_om_n[me]];
    memcpy(o->cb4,f4,sizeof transforms[me][0]);
    unsigned h = om_hash(o->vs, o->ib, o->vb, o->args);
    o->next = -1;   // appended: the chain keeps the draw order
    if (g_om_tail[me][h] >= 0) g_om_obj[me][g_om_tail[me][h]].next = g_om_n[me]; else g_om_head[me][h] = g_om_n[me];
    g_om_tail[me][h] = g_om_n[me]++;
    spatial_add(me,h);
    draw->object=o;
    draw->hash=h;
    o->bone=0;
    if(draw->skinned && (g_omcost&4))return 0;
    if(draw->skinned){
        ID3D11ShaderResourceView *srv = NULL;
        ID3D11DeviceContext_VSGetShaderResources(c,15,1,&srv);
        o->bone = om_pool(srv);
        if (srv) ID3D11ShaderResourceView_Release(srv);
        if (!o->bone) g_pool_miss++;
    }
    draw->closePose=draw->skinned && kind<2 && !draw->locked && g_motion_mode==MOTION_WORLD && !g_omdbg && !g_mcf &&
        f4[27]>-.5f && f4[27]<18.f && pose_key(c,&o->pose,-1,kind==0);
    return 1;
}

static int om_find_previous(ID3D11DeviceContext *c,OmReplay *draw){
    OmObj *o=draw->object;
    int me=draw->me,locked=draw->locked,skinned=draw->skinned;
    unsigned h=draw->hash;
    OmObj *p;
    { OM_T0; p = om_pair(o, !me, h); OM_T1(2); }
    if (!p && g_motion_mode == MOTION_WORLD && !locked && o->islot < 0) {
        p = om_reacquire(o,!me,h);
        if (p) g_reacquired++;
    }
    int dv_cands = 0;
    if (p && g_omdbg == 4)   // dev: last frame's objects of its kind within 20 cm of it (more than 1: pairing had to guess)
        for (int i = g_om_head[!me][h]; i >= 0; i = g_om_obj[!me][i].next) {
            const OmObj *q = &g_om_obj[!me][i];
            if ((q->used && q != p) || !om_same_mesh(q,o)) continue;
            float dx = q->t[0] - o->t[0], dy = q->t[1] - o->t[1], dz = q->t[2] - o->t[2];
            dv_cands += dx * dx + dy * dy + dz * dz < OM_PAIR_NEAR;
        }
    if (!p) {
        if(skinned && !locked)seed_pose(c,o,draw->vi,draw->kind,draw->args,draw->closePose);
        o->id = ++g_om_nextid; g_om_nomatch += skinned || locked; om_reason(o->vs, skinned, 1); return 0; }
    spatial_consume(p,!me,h);
    o->id = p->id ? p->id : ++g_om_nextid;
    { float dx = p->t[0] - o->t[0], dy = p->t[1] - o->t[1], dz = p->t[2] - o->t[2]; o->mv = sqrtf(dx * dx + dy * dy + dz * dz); }
    draw->prior=p;
    draw->candidates=dv_cands;
    return 1;
}

// Classification and feedback can outlive a rejected replay. For instance
// a reordered batch still has to be rechecked before its hold can expire.
static int om_classification_job(OmReplay *draw){
    const OmObj *o=draw->object,*p=draw->prior;
    const float *f2=o->cb2,*f4=o->cb4;
    int instanced=o->islot>=0,locked=draw->locked,skinned=draw->skinned;
    int animatedGroup=draw->animatedGroup;
    const UINT *a=draw->args;
    int job=-1;
    // instanced: each record compared with last frame's on the GPU (om_classify); instances that came in another
    // order (a record's place jumped) are left out in the pass (the camera's motion) - rigid ones (grass chunks) and skinned
    // ones too: Arma draws its soldiers' heads, caps and belt rigs as skinned instanced draws, re-sorted as the player moves,
    // and they took another soldier's last place (400-2,300 px, DLSS_LOG 52)
    if (instanced && !locked && g_om_cls_ok && g_om_njob < OM_MAX && o->affine && o->istride >= 48 && !(o->ioff & 3) && !(p->ioff & 3) && !(o->istride & 3)) {
        {
            job = g_om_njob;
            OmJob *j = &g_om_job[g_om_njob++];
            j->cur = o->ioff / 4; j->prev = p->ioff / 4; j->n = a[1]; j->stride = o->istride / 4; j->slot = (UINT)current_vs.canon;
            feedback_shader(current_vs.canon,current_vs.serial);
            for (int i = 0; i < 3; i++) j->dcam[i] = f4[56 + i] - p->cb4[56 + i];
            j->base=0;
            j->resolve=animatedGroup?2u:
                (g_motion_mode==MOTION_WORLD && !skinned && !g_omdbg && j->n>1 && j->n<=64);
            j->fpx = f2[0] * 0.5f * (float)g_rw;
            g_om_jid[job] = skinned ? 0 : o->id;   // a skinned draw moves by its bones, not its records: no sway verdict from them
            g_om_jobs++;
            float dc = fabsf(j->dcam[0]) + fabsf(j->dcam[1]) + fabsf(j->dcam[2]);
            if (dc > g_om_dcam_max) g_om_dcam_max = dc;
        }
    }
    return job;
}

static int om_choose_replay(ID3D11DeviceContext *c,OmReplay *draw){
    OmObj *o=draw->object,*p=draw->prior;
    const float *f2=o->cb2,*f4=o->cb4;
    int me=draw->me,skinned=draw->skinned,locked=draw->locked;
    unsigned h=draw->hash;
    const UINT *a=draw->args;
    // still: the camera's vectors are right (an instanced draw's place and sway are in its records, not b4)
    if (!skinned && !locked && o->islot < 0 && !memcmp(p->cb4, f4, 48)) return 0;
    // a far model (under ~6 px for 2 units: a soldier) keeps the camera's motion: its own is under a pixel and not worth
    // two more passes of its vertex shader (Rome 2's skip of far models)
    float z = f4[27], pxu = z > 0.01f ? f2[5] / z * 0.5f * (float)g_rh : 1e9f;
    int instanced = o->islot >= 0;
    if (instanced && (!o->ibytes || p->ibytes != o->ibytes || p->islot != o->islot || p->istride!=o->istride)) { om_reason(o->vs, skinned, 4); return 0; }   // no records to go back to
    // Rigid objects can start moving while their old subpixel result is cached.
    // Translation in projected pixels is a cheap reason to remeasure immediately.
    int rotation=g_motion_mode==MOTION_WORLD && !instanced && !locked && !skinned &&
                 o->vb && o->mv<.2f && om_rotation(o,p);
    if(rotation){
        // Repeated meshes at a shared pivot are ambiguous.
        SpatialNode *tree=spatial_tree(!me,h);
        if(tree)rotation=spatial_find(!me,tree,o,o->t,p,0,ANY_OTHER)==NULL;
        else for(int i=g_om_head[!me][h];i>=0;i=g_om_obj[!me][i].next){
            const OmObj *q=&g_om_obj[!me][i];
            if(q==p || !om_same_mesh(q,o))continue;
            float x=q->t[0]-o->t[0],y=q->t[1]-o->t[1],z=q->t[2]-o->t[2];
            if(x*x+y*y+z*z<OM_PAIR_NEAR){rotation=0;break;}
        }
    }
    if(rotation)g_rotation_draws++;
    int moving = rotation || (g_motion_mode == MOTION_WORLD && !instanced && o->mv * pxu >= .15f);
    if (!moving && !locked && !instanced && pxu * 2 < g_om_far_px) { g_om_far++; om_reason(o->vs, skinned, 3); return 0; }
    // Prior instance transforms and skinning must both be available.
    int animatedGroup=skinned && instanced && !locked && g_motion_mode==MOTION_WORLD &&
        !g_omdbg && a[1]<=16 && o->bone && p->bone && g_pools[p->bone-1].copied==g_frame;
    if (instanced && !skinned && !locked && (g_omcost & 2)) return 0;
    draw->rotation=rotation;
    draw->animatedGroup=animatedGroup;
    int job=draw->job=om_classification_job(draw);
    // Still enqueue classification. Skip expensive replay briefly for a
    // reordered batch whose vectors the GPU would discard anyway.
    if (job >= 0 && !skinned && !locked && g_motion_mode == MOTION_WORLD) {
        unsigned ix = o->id & 65535;
        if (g_reject_id[ix] == o->id && g_frame - g_reject_frame[ix] <= 3) {
            g_rechecking++;
            return 0;
        }
    }
    if (instanced && !skinned && !locked) {   // rigid instanced: drawn only if its shader sways
        if (job < 0 || (g_frame-observed_frame[current_vs.canon]<OM_OWN_FRAMES && !(g_om_sway[current_vs.canon] > g_frame))) { om_reason(o->vs, 1, 2); return 0; }
        unsigned ix = o->id & 65535;
        if (g_om_pxid[ix] == o->id && g_frame-g_om_pxf[ix] < OM_OWN_FRAMES && g_om_px[ix] < OM_SUBPX) { g_om_subpx++; om_reason(o->vs, 1, 3); return 0; }
    }
    D3D11_PRIMITIVE_TOPOLOGY topo;
    ID3D11DeviceContext_IAGetPrimitiveTopology(c, &topo);
    ID3D11GeometryShader *ggs = NULL;
    ID3D11DeviceContext_GSGetShader(c, &ggs, NULL, NULL);
    if (ggs) { ID3D11GeometryShader_Release(ggs); om_reason(o->vs, skinned, 5); return 0; }
    if (topo != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && topo != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) { om_reason(o->vs, skinned, 5); return 0; }
    if (skinned) {
        if (!o->bone || !p->bone || g_pools[p->bone-1].copied != g_frame) {
            om_reason(o->vs, skinned, 6);
            return 0;
        }
    }
    if(g_omcost&1)return 0;
    // its own motion, measured when last drawn (om_own), under OM_SUBPX: skipped - not a skinned single draw (a soldier):
    // it can start walking in any frame, and soldiers of one model swap their ids in pairing (DLSS_LOG 50: a soldier
    // setting off kept the camera's motion for up to 15 frames, his head and helmet smeared)
    if (!moving && !locked && o->id && g_om_own_ok && !(skinned && !instanced)) {
        unsigned ix = o->id & 65535;
        // An escort can start moving as soon as a hold animation starts.
        // Refresh small animated batches promptly after a stationary pose.
        unsigned hold=animatedGroup?2:OM_OWN_FRAMES;
        if (g_om_pxid[ix] == o->id && g_frame-g_om_pxf[ix] < hold && g_om_px[ix] < OM_SUBPX) {
            g_om_ownskip++; om_reason(o->vs, skinned, 3);
            return 0;
        }
    }
    draw->topology=topo;
    return 1;
}
