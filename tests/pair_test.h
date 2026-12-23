#pragma once
// Unindexed matching oracle, including near-pose tie breaks and the
// eight-entry fast path. Keep it independent of the spatial query.
static uint64_t linear_candidates;
static OmObj *linear_pair(const OmObj *o, int prev, unsigned h) {
    OmObj *p = NULL;
    float best = 400;   // 20 units, squared
    int *cur = &g_om_cur[prev][h];
    while (*cur >= 0 && g_om_obj[prev][*cur].used) *cur = g_om_obj[prev][*cur].next;
    // The first match within 20 cm is ambiguous around touching animated
    // subjects. Resolve the near cases by geometry and distance, including
    // re-ordered draws. A newly allocated stream can still use normal replay.
    if(o->pose.mesh && o->islot<0){
        float distance=OM_PAIR_NEAR;
        for(int i=*cur;i>=0;i=g_om_obj[prev][i].next){
            linear_candidates++;
            OmObj *q=&g_om_obj[prev][i];
            if(q->used || q->islot>=0 || !om_same_mesh(q,o) || !pose_same(&o->pose,&q->pose))continue;
            float x=q->t[0]-o->t[0],y=q->t[1]-o->t[1],z=q->t[2]-o->t[2];
            float d=x*x+y*y+z*z;
            if(d<distance){p=q;distance=d;if(d<1.e-8f)break;}
        }
        if(p)return p;
    }
    for (int i = *cur, k = 0; i >= 0 && k < 8; i = g_om_obj[prev][i].next, k++) {   // the first unpaired of its kind, a few steps on
        linear_candidates++;
        OmObj *q = &g_om_obj[prev][i];
        if (q->used || !om_same_mesh(q,o)) continue;
        float dx = q->t[0] - o->t[0], dy = q->t[1] - o->t[1], dz = q->t[2] - o->t[2];
        if (dx * dx + dy * dy + dz * dz < OM_PAIR_NEAR) return q;
        break;
    }
    for (int i = *cur; i >= 0; i = g_om_obj[prev][i].next) {   // the nearest; the chain's earliest wins a tie
        linear_candidates++;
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

static unsigned pair_rng=0xe234567;
static unsigned pair_random(void){pair_rng=pair_rng*1664525+1013904223;return pair_rng>>8;}
static void pair_fixture(int n,int mode){
    g_om_head[0][7]=g_om_cur[0][7]=0;
    spatial_clear(0);
    for(int j=0;j<n;j++){
        OmObj *q=&g_om_obj[0][j];
        *q=(OmObj){.id=j+1,.islot=-1,.next=j==n-1?-1:j+1};
        q->t[0]=j%128;q->t[1]=j/128;
        if(mode)q->pose.mesh=(void*)(UINT_PTR)(1+pair_random()%3);
        if(mode==2){
            q->t[0]=(int)(pair_random()%60)*.09f;
            q->t[1]=(int)(pair_random()%60)*.1f;
            q->t[2]=(int)(pair_random()%60)*.095f;
            q->mv=(pair_random()%120)*.05f;
            q->meshSlot=j%3;q->indexOffset=j%2;
        }
        if(mode==3){
            q->t[0]=(j%4)*.000025f;
            q->t[1]=j<20?0:10;
        }
        if(mode==4){
            q->t[0]=j*.25f;q->t[1]=0;q->mv=.8f;
        }
        spatial_add(0,7);
    }
}
static void pair_test(void){
    LARGE_INTEGER frequency,a,b,c;QueryPerformanceFrequency(&frequency);
    static int predicted[OM_RECORDS],actual[OM_RECORDS],indices[OM_RECORDS];
    uint64_t count=0,ownership=0;
    for(int mode=0;mode<=4;mode++){
        int n=mode==1?OM_RECORDS:mode==2?2048:mode==3?512:4096;
        pair_fixture(n,mode);
        for(int i=0;i<n;i++)indices[i]=i;
        for(int i=n-1;i>0;i--){int j=pair_random()%(i+1),sw=indices[i];indices[i]=indices[j];indices[j]=sw;}
        uint64_t tested=linear_candidates,visits=spatial_candidates;
        for(int pass=0;pass<2;pass++){
            g_om_cur[0][7]=0;
            for(int i=0;i<n;i++)g_om_obj[0][i].used=0;
            QueryPerformanceCounter(pass?&b:&a);
            for(int i=0;i<n;i++){
                int j=indices[i];OmObj o=g_om_obj[0][j];
                if(mode==1 || mode==2)o.t[0]+=(j%8)*.013f;
                if(mode==3)o.t[0]=.000042f;
                if(mode==4){o.t[0]+=(i%3)?1.125f:21.5f;o.pose.mesh=NULL;}
                OmObj *p=pass?om_pair(&o,0,7):linear_pair(&o,0,7);
                (pass?actual:predicted)[i]=p?(int)p->id:-1;
                if(p){if(pass)spatial_consume(p,0,7);else p->used=1;}
            }
            QueryPerformanceCounter(&c);
            double ms=1000.*(c.QuadPart-(pass?b:a).QuadPart)/frequency.QuadPart;
            printf("%s %d objects, fixture %d: %.3f ms, %llu candidates\n",pass?"Indexed":"Linear",n,mode,ms,
                  (unsigned long long)(pass?spatial_candidates-visits:linear_candidates-tested));
        }
        for(int i=0;i<n;i++){
            if(actual[i]!=predicted[i])printf("Mismatch at draw %d, ids %d/%d\n",i,actual[i],predicted[i]);
            VERIFY(actual[i]==predicted[i]);count++;
        }
        if(mode==1)VERIFY(spatial_candidates-visits<(linear_candidates-tested)/100);
        SpatialNode *root=spatial_tree(0,7);VERIFY(root);
        for(int j=0;j<n;j+=13){
            OmObj *o=g_om_obj[0]+j;
            float target[3]={o->t[0]+.25f,o->t[1],o->t[2]};
            int exists=0;
            for(int k=0;k<n;k++){
                OmObj *v=g_om_obj[0]+k;
                if(o!=v && spatial_dist(v,target)<OM_PAIR_NEAR && om_same_mesh(v,o)){exists=1;break;}
            }
            VERIFY(exists==(spatial_find(0,root,o,target,o,0,ANY_OTHER)!=NULL));ownership++;
        }
        spatial_add(0,7);VERIFY(!spatial_tree(0,7));
    }
    spatial_clear(0);
    printf("%llu pairing ids and %llu competing-owner decisions identical\n",count,ownership);
}
