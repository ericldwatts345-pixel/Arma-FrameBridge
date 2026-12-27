// Tests of the production native motion, overlay and sky shaders. Use
// the same D3D11 resources as the foreground suite.
static void test_coverage_policy(void){
    unsigned solid[]={240,232,59,60,60,60,60},tint[]={256,6,64,64,64,64,64};
    unsigned scope[]={232,223,28,58,58,58,58},panel[]={214,207,62,32,62,61,59};
    OverlayPolicy state={0};
    for(unsigned i=1;i<20;i++)overlay_vote(&state,i,i<7?tint:i<14?panel:scope);
    CHECK(!state.active);
    overlay_vote(&state,20,solid);overlay_vote(&state,20,solid);CHECK(!state.active);
    overlay_vote(&state,21,solid);CHECK(state.active);
    overlay_vote(&state,19,tint);CHECK(state.active);
    overlay_vote(&state,22,scope);CHECK(!state.active);
    overlay_vote(&state,23,solid);overlay_vote(&state,28,solid);CHECK(!state.active);
    overlay_vote(&state,29,solid);CHECK(state.active);
    overlay_vote(&state,30,tint);CHECK(!state.active);
    unsigned cabin[]={244,155,54,61,61,61,61};
    for(unsigned i=31;i<130;i++){
        cabin[1]=150+i%9; cabin[2]=53+i%4;
        overlay_vote(&state,i,cabin);CHECK(!state.active);
    }
    unsigned dark[]={256,155,64,64,64,64,64};
    overlay_vote(&state,130,dark);overlay_vote(&state,131,dark);CHECK(state.active);
    dark[1]=150;
    for(unsigned i=132;i<160;i++){overlay_vote(&state,i,dark);CHECK(state.active);}
    overlay_vote(&state,160,cabin);overlay_vote(&state,161,cabin);CHECK(!state.active);
    g_final=create(DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_SHADER_RESOURCE);
    g_ui=create(DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_SHADER_RESOURCE);
    CHECK(overlay_init());
    puts("Map coverage, vignette, side panel, stale readback and resume passed");
}

static void upload_local(int cut){
    upload(g_d32,z,4);upload(g_mv,vel,8);upload(g_hud,rawColor,4);
    upload(previous,old,4);
    for(int i=0;i<N;i++)old[i]=z[i]>=.011f && z[i]<1?z[i]*.988f+.011f:z[i];
    upload(raw,old,4);
    g_n++;g_mv_frame=g_n;g_reset_next=cut;discontinuity=0;frame[18]=!cut;
    ID3D11DeviceContext_UpdateSubresource(g_ctx,RES(g_cb),0,NULL,frame,0,0);
    rider_frame(W,H);
    readback(g_mv,staging,vel,8);
}

static void local_test(void){
    prior_valid=g_world_filter=1;g_gl_frame=~0u;
    int savedPrev=g_have_prev;
    g_have_prev=1;g_reset_next=0;prior_eye_near=.07f;
    fgb_set_eye_near(.071f);CHECK(!g_reset_next);
    fgb_set_eye_near(.3f);CHECK(g_reset_next);
    g_have_prev=savedPrev;g_reset_next=0;fgb_set_eye_near(.07f);
    memset(frame,0,sizeof frame);
    frame[0]=frame[5]=frame[10]=frame[15]=1;
    frame[20]=frame[22]=.011f;frame[21]=frame[23]=.999f;
    frame[24]=frame[25]=.07f;frame[26]=1;frame[32]=W;frame[33]=H;
    frame[2]=-.85f;frame[3]=.85f;
    g_mvobj=create(DXGI_FORMAT_R32G32_FLOAT,D3D11_BIND_SHADER_RESOURCE);
    OK(ID3D11Device_CreateShaderResourceView(g_dev,RES(g_mvobj),NULL,&g_mvobj_srv));
    CHECK(rider_init());
    // A near, rippled animated surface, a distant moving background and
    // the hands. Drawn-order information only covers part of the person.
    const int steps[]={0,3,-3,1,0,96};
    for(unsigned j=0;j<_countof(steps);j++){
        int dx=steps[j];
        for(int pass=0;pass<2;pass++){
            for(int y=0;y<H;y++)for(int x=0;x<W;x++){
                int i=y*W+x,u=pass?x:x-dx;
                int occupied=u>=48 && u<287 && y>=53 && y<192;
                z[i]=y<25?.0095f:occupied?.924f+.009f*sinf(u*.18f+y*.055f):.998f;
                BYTE tone=occupied?(BYTE)(112+70*sin(u*.39+y*.11)+28*sin(u*.22-y*.38)):33;
                memset(rawColor+4*i,tone,4);
                vel[2*i]=occupied?(dx==96 || (x%12==0 && y%2==0)?dx:.85f*(1-z[i])*.5f*W):y<25?192:13;
                vel[2*i+1]=0;
            }
            upload_local(!pass);
            if(!pass)CHECK(!rider_labels() && vel[2*(108*W+83)]>2);
        }
        CHECK(rider_labels());
        int total=0,hits=0,distant=0;
        for(int y=0;y<H;y++)for(int x=0;x<W;x++){
            int p=y*W+x;
            if(y<25)CHECK(vel[2*p]==192 && !vel[2*p+1]);
            if(x>=64 && x<271 && y>=69 && y<176){
                hits+=fabsf(vel[p*2]-dx)<.6f && fabsf(vel[p*2+1])<.6f;
                total++;
            }else if(z[p]>.995f)distant+=vel[2*p]!=13 || vel[2*p+1]!=0;
        }
        printf("Escort %+d: %d/%d exact, %d distant changes\n",dx,hits,total,distant);
        CHECK(hits>(dx==96?.999:.92)*total && !distant);
    }
    // A discontinuity, a missing reference, a stale frame or another
    // motion mode must leave the game vectors alone.
    for(int i=0;i<5;i++){
        g_n++;g_reset_next=i==0;discontinuity=i==1;prior_valid=i!=2;g_world_filter=i!=3;
        rider.valid=1;rider.last=g_n-(i==4?2:1);
        rider_frame(W,H);CHECK(!rider_labels());
    }
    g_world_filter=prior_valid=1;g_reset_next=discontinuity=0;
}

static void contact_test(void){
    // Exercise the production signed R16F surface. A +4 pixel animated
    // patch is surrounded by a still background and has untracked holes.
    CHECK(fgb_rotation_target());
    ID3D11Resource *surface=NULL,*labels=NULL;
    ID3D11RenderTargetView_GetResource(rotation_rtv,&surface);
    ID3D11Texture2D *tmp=create(DXGI_FORMAT_R8_UNORM,0);
    static unsigned short tag[N];
    static BYTE decisions[N];
    const int row=H/2, center=W/2+row*W;
    memset(tag,0,sizeof tag);
    for(int i=0;i<N;i++){
        z[i]=.9375f;
        memset(rawColor+4*i,74,4);
        vel[2*i]=4;vel[2*i+1]=0;
        tag[i]=0xac00; // -1/16
    }
    upload_local(1);
    // Track a hole, an already covered position, an occlusion, a
    // conflicting donor and foreground/background with different depths.
    int conflict=center+40,other=center-40,hidden=center+80;
    tag[center]=tag[conflict]=tag[other]=0;
    vel[2*center]=vel[2*conflict]=vel[2*other]=0;
    z[other]=.954f;
    vel[2*(conflict-2)]=-9;
    for(int y=-2;y<=2;y++)for(int x=2;x<=6;x++)old[hidden+y*W+x]=.84f*.988f+.011f;
    int hole=(row-35)*W+W/2+8,blocked=hole+32,wrong=hole+64;
    for(int dy=-4;dy<=4;dy++)for(int dx=-4;dx<=4;dx++){
        int j=hole+dy*W+dx;
        tag[j]=tag[j+32]=tag[j+64]=0;
        if(abs(dx)==2 || abs(dy)==2)z[j+32]=.71f;
    }
    vel[2*hole]=vel[2*blocked]=vel[2*wrong]=0;
    vel[2*(wrong+6)]=-5;
    upload((ID3D11Texture2D*)surface,tag,2);
    rotation_frame=g_n+1;
    upload_local(0);
    CHECK(rider_labels());
    ID3D11ShaderResourceView_GetResource(rider_labels(),&labels);
    readback((ID3D11Texture2D*)labels,tmp,decisions,1);
    printf("Pose contact codes: hole %u trusted %u occluded %u conflict %u other %u\n",
        decisions[center],decisions[center-1],decisions[hidden],decisions[conflict],decisions[other]);
    printf("Wider pose hole: bridged %u, occluder %u, conflicting sleeve %u\n",
        decisions[hole],decisions[blocked],decisions[wrong]);
    CHECK(decisions[hole]==6 && vel[2*hole]==4 && !vel[2*hole+1]);
    CHECK(!decisions[blocked] && !vel[2*blocked] && !decisions[wrong] && !vel[2*wrong]);
    CHECK(decisions[center]==6 && vel[2*center]==4 && !vel[2*center+1]);
    CHECK(decisions[center-1]==64 && decisions[hidden]==32 && vel[2*hidden]==4);
    CHECK(!decisions[conflict] && !decisions[other] && !vel[2*conflict] && !vel[2*other]);
    ID3D11Resource_Release(surface);ID3D11Resource_Release(labels);
    // A newly uncovered bright edge beside a dark sleeve legitimately
    // has both tones inside the 3x3 clamp. Only the measured reveal should
    // be refreshed. An untracked patch, weapon and cut are controls.
    frame[2]=frame[3]=0;
    memset(vel,0,sizeof vel);memset(layer,0,sizeof layer);
    memset(rawColor,168,sizeof rawColor);
    const int edge=center,control=conflict,gunEdge=center-16;
    for(int i=0;i<N;i++)z[i]=.998f;
    for(int y=-2;y<=2;y++){
        memset(rawColor+4*(edge+y*W+1),25,4);
        memset(rawColor+4*(control+y*W+1),25,4);
        memset(rawColor+4*(gunEdge+y*W+1),25,4);
    }
    memcpy(reconstructed,rawColor,sizeof reconstructed);
    memset(reconstructed+4*edge,55,3);
    memset(reconstructed+4*control,55,3);
    memset(reconstructed+4*gunEdge,55,3);
    layer[4*gunEdge+3]=1;
    upload(gun,layer,16);
    upload_local(0);
    CHECK(rider_labels());
    ID3D11ShaderResourceView_GetResource(rider_labels(),&labels);
    readback((ID3D11Texture2D*)labels,tmp,decisions,1);
    ID3D11Resource_Release(labels);
    CHECK((decisions[edge]&16) && !(decisions[control]&16));
    fgb_gun_layer(gunView,g_dcopy_srv,gunView,g_dcopy_srv);
    upload(g_srout[g_n&1],reconstructed,4);
    recover_scene(W,H,0,0,1,0,0);
    readback(g_sharp,colorRead,recovered,4);
    printf("Reveal: stale 55, current 168, recovered %u, untracked %u, weapon %u\n",
        recovered[4*edge],recovered[4*control],recovered[4*gunEdge]);
    CHECK(recovered[4*edge]>138 && recovered[4*edge]<=168);
    CHECK(recovered[4*control]==55 && recovered[4*gunEdge]==55 && recovered[4*edge+3]==168);
    upload_local(0);
    ID3D11ShaderResourceView_GetResource(rider_labels(),&labels);
    readback((ID3D11Texture2D*)labels,tmp,decisions,1);
    ID3D11Resource_Release(labels);
    CHECK(!(decisions[edge]&16));
    upload_local(1);CHECK(!rider_labels());

    ID3D11Texture2D_Release(tmp);
}

static void separation_test(void){
    CHECK(compose_init() && sweep_init());
    need.statistics=1;CHECK(compose_stats());need.statistics=0;
    ID3D11Texture2D *depthRead=create(DXGI_FORMAT_R32_FLOAT,0);
    const int sample=W*(H/2)+W/2;
    frame[2]=-10;frame[3]=10;
    for(int step=0;step<16;step++){
        int skyFrame=step<2 || step==9 || step==11;
        memset(rawColor,0,sizeof rawColor);
        for(int i=0;i<N;i++){
            z[i]=skyFrame?1:.942f;
            vel[i*2]=skyFrame?0:150;vel[2*i+1]=0;
            BYTE shade=skyFrame?235:34;
            memset(rawColor+4*i,shade,3);rawColor[4*i+3]=255;
            if(!skyFrame){
                // A curved silhouette, a hot flash, colored fabric, a
                // strut in front and first-person geometry on that row.
                if(i==sample+32)z[i]=.91f;
                if(i==sample+43)memset(rawColor+4*i,255,3);
                if(i==sample+52)rawColor[4*i]=189;
                if(i==sample+61)z[i]=.63f;
                if(i==sample+69)z[i]=.0095f;
                if(step==10)vel[i*2]=0;
            }
        }
        memset(reconstructed,0,sizeof reconstructed);
        upload(g_ui,reconstructed,4);upload(g_final,rawColor,4);
        upload_local(step==0 || step==13);
        upload(g_srout[g_n&1],rawColor,4);
        compose_frame(g_srout_srv[g_n&1]);
        readback(g_srout[g_n&1],colorRead,recovered,4);
        readback(g_ui,colorRead,reconstructed,4);
        readback(g_d32,depthRead,old,4);
        for(int c=0;c<3;c++){
            int under=recovered[4*sample+c],opacity=reconstructed[4*sample+3],add=reconstructed[4*sample+c];
            CHECK(add<=opacity && abs(add+(under*(255-opacity)+127)/255-rawColor[4*sample+c])<=1);
        }
        if((step>=2 && step<=7) || step==12){
            CHECK(recovered[4*sample]==235 && old[sample]==1 && reconstructed[4*sample+3]>=217);
        }else CHECK(recovered[4*sample]==rawColor[4*sample] && !reconstructed[4*sample+3]);
        if(!skyFrame){
            int offsets[]={32,43,52,61,69};
            for(unsigned j=0;j<_countof(offsets);j++){
                int q=sample+offsets[j];
                CHECK(recovered[4*q]==rawColor[4*q] && old[q]==z[q] && !reconstructed[4*q+3]);
            }
        }
        // Keep the raw depth history for the next local-motion dispatch.
        for(int i=0;i<N;i++)old[i]=z[i]>=.011f && z[i]<1?z[i]*.988f+.011f:z[i];
    }
    ID3D11Texture2D_Release(depthRead);
    puts("FG separation, recomposition, depth, expiry, cuts, flash and foreground vetoes passed");
}

// Exercise the composition pass in isolation with a deliberately
// nonplanar silhouette. The rider pass has its own end-to-end tests.
static void crossing_test(void){
    ID3D11Texture2D *depthRead=create(DXGI_FORMAT_R32_FLOAT,0);
    static BYTE bits[N];
    static float target[N];
    float save[36];memcpy(save,frame,sizeof save);
    enum { BLADES, CLOSE, LEFT_EDGE, ENTERING, ZOOM_CARD, WRONG_NEAR, STILL, FIRST_PERSON,
           GLASS, GLASS_SHEET, GLASS_PAN, VISIBLE, HIDDEN, STRUT, HORIZON, TINT, FLASH, OVERLAY, CUT, NO_SAMPLE, END_CASES };
    for(int run=0;run<END_CASES;run++){
        int border=run==LEFT_EDGE || run==ENTERING;
        int x0=border?2:W/2,p=(H/2)*W+x0;
        int good=run<=ZOOM_CARD;
        for(int step=0;step<4;step++){
            int moving=step>=2;
            memset(frame,0,sizeof frame);
            frame[0]=frame[5]=frame[10]=frame[15]=frame[26]=1;
            frame[32]=W;frame[33]=H;
            frame[20]=frame[22]=.011f;frame[21]=frame[23]=.999f;
            frame[24]=frame[25]=.07f;
            float move=run==STILL?0:.12f*W;
            if((run==ZOOM_CARD || run==WRONG_NEAR || run==GLASS_PAN) && moving){
                frame[2]=-8;frame[3]=8;move=W*.2f;
                frame[19]=run==ZOOM_CARD;frame[24]=run==GLASS_PAN?.07f:.25f;
            }
            if(run==ENTERING && moving)frame[3]=-.03f;
            memset(reconstructed,0,sizeof reconstructed);
            memset(layer,0,sizeof layer);
            memset(bits,0,sizeof bits);
            for(int i=0;i<N;i++){
                int x=i%W;
                int solid=moving && abs(x-x0)<=7;
                int shade=solid?30:221;
                z[i]=1;
                if(!moving && run==NO_SAMPLE)z[i]=.998f;
                if(solid){
                    z[i]=run==FIRST_PERSON?.009f:run==CLOSE?.21f:.95f;
                    if(run==ZOOM_CARD || run==WRONG_NEAR)shade=218;
                    if(run==FLASH)shade=254;
                    if(run==STRUT && x==x0-1)z[i]=.61f;
                    if(run==GLASS || run==GLASS_SHEET || run==GLASS_PAN)layer[i*4+3]=.2f;
                    if(run==OVERLAY)memset(reconstructed+i*4,255,4);
                    bits[i]=run==GLASS_SHEET?5:run==HIDDEN?32:run==VISIBLE?64:move>.15f*W?128:0;
                }else if(moving && x<x0){
                    if(run==HORIZON)z[i]=.999f;
                    if(run==TINT)shade=134;
                }
                vel[2*i]=solid?move:0;vel[2*i+1]=0;
                memset(rawColor+4*i,shade,3);rawColor[4*i+3]=255;
            }
            upload(g_ui,reconstructed,4);upload(g_final,rawColor,4);
            upload_local(!step || (run==CUT && moving));
            if(rider_labels()){
                ID3D11Resource *view=NULL;
                ID3D11ShaderResourceView_GetResource(rider_labels(),&view);
                upload((ID3D11Texture2D*)view,bits,1);
                ID3D11Resource_Release(view);
            }
            for(int i=0;i<N;i++)vel[2*i]=abs(i%W-x0)<=7 && moving?move:0;
            upload(g_mv,vel,8);
            upload(gun,layer,16);
            fgb_gun_layer(gunView,g_dcopy_srv,gunView,g_dcopy_srv);
            upload(g_srout[g_n&1],rawColor,4);
            compose_frame(g_srout_srv[g_n&1]);
            if(!moving)continue;
            readback(g_d32,depthRead,target,4);
            readback(g_srout[g_n&1],colorRead,recovered,4);
            readback(g_ui,colorRead,reconstructed,4);
            int expect=good && (step==2 || run==ENTERING);
            if((target[p]==1)!=expect)printf("Crossing case %d step %d: z %g, expected split %d\n",run,step,target[p],expect);
            CHECK(expect?target[p]==1:target[p]==z[p]);
            if(expect){
                int add=reconstructed[p*4],alpha=reconstructed[p*4+3];
                CHECK(recovered[4*p]==(run==ZOOM_CARD?218:221));
                CHECK(add<=alpha && abs(add+((255-alpha)*recovered[4*p]+127)/255-rawColor[p*4])<=1);
                readback(g_mv,staging,vel,8);
                CHECK(fabsf(vel[p*2]-(run==ENTERING?-.015f*W:0))<.01f);
            }else CHECK(recovered[4*p]==rawColor[4*p]);
            if(run==GLASS_PAN){
                readback(g_mv,staging,vel,8);
                CHECK(fabsf(vel[p*2]-move)<.01f);
            }
        }
    }
    memcpy(frame,save,sizeof save);g_gl_frame=~0u;
    ID3D11Texture2D_Release(depthRead);
    puts("Crossing sky, screen edge, zoom, expiry, hand, glass, pose, occluder and cut controls passed");
}

static void motion_label(BYTE *bits, ID3D11Texture2D *tmp){
    ID3D11Resource *srv=NULL;
    if(rider_labels()){
        ID3D11ShaderResourceView_GetResource(rider_labels(),&srv);
        readback((ID3D11Texture2D*)srv,tmp,bits,1);
        ID3D11Resource_Release(srv);
    }else memset(bits,0,N);
}

static void walking_reveal_test(void){
    ID3D11Texture2D *tmp=create(DXGI_FORMAT_R8_UNORM,0);
    static BYTE bits[N];
    static unsigned short tag[N];
    float save[36];memcpy(save,frame,sizeof save);
    memset(frame,0,sizeof frame);
    frame[0]=frame[5]=frame[15]=1;
    frame[10]=frame[26]=.625f;frame[11]=.375f;frame[3]=12.5f/W;
    frame[17]=.25f;frame[20]=frame[22]=.011f;frame[21]=frame[23]=.999f;
    frame[24]=eye_near=.8f;frame[25]=.5f;frame[32]=W;frame[33]=H;
    CHECK(clip_continuous(frame,.8f,.5f,view_jump(frame)));
    int p=W*(H/2)+W/4,match=p+16,mixed=p+32,handEdge=p+48,glass=p+64;
    int dynamic=p+80,visible=p+96,blocked=p+112;
    BYTE ground[4]={144,119,76,255},sleeve[4]={65,143,78,255};
    memset(layer,0,sizeof layer);layer[4*glass+3]=1;
    for(int i=0;i<N;i++){
        z[i]=.90f;vel[2*i]=6.25f;vel[2*i+1]=0;
        memcpy(rawColor+4*i,ground,4);
    }
    vel[2*dynamic]=0;
    // A camouflage color with essentially the same luminance as the ground.
    // Leave it in the 3x3 bounds so box clipping alone cannot fix this case.
    int cases[]={p,match,mixed,handEdge,glass,dynamic,visible,blocked};
    for(unsigned i=0;i<_countof(cases);i++)memcpy(rawColor+4*(cases[i]-W-1),sleeve,4);
    memcpy(reconstructed,rawColor,sizeof reconstructed);
    for(unsigned i=0;i<_countof(cases);i++)memcpy(reconstructed+4*cases[i],sleeve,4);
    upload_local(1);
    // The old occluder (.92) is closer than projected ground (.9375) even
    // though comparing raw values from the two cameras gives the opposite.
    for(int i=0;i<N;i++)old[i]=.92f*.988f+.011f;
    old[match+6]=old[mixed+7+W]=old[visible+6]=.9375f*.988f+.011f;
    old[handEdge+7+W]=.006f;
    tag[visible]=tag[blocked]=0xac00;
    CHECK(fgb_rotation_target());
    ID3D11Resource *surface=NULL;
    ID3D11RenderTargetView_GetResource(rotation_rtv,&surface);
    upload((ID3D11Texture2D*)surface,tag,2);
    ID3D11Resource_Release(surface);
    rotation_frame=g_n+1;frame[19]=1;
    upload_local(0);motion_label(bits,tmp);
    CHECK(bits[p]==16 && bits[glass]==16 && bits[visible]==64 && bits[blocked]==32);
    CHECK(!bits[match] && !bits[mixed] && !bits[handEdge] && !bits[dynamic]);
    CHECK(vel[2*p]==6.25f && !vel[2*dynamic] && vel[2*blocked]==6.25f);
    upload(gun,layer,16);
    fgb_gun_layer(gunView,g_dcopy_srv,gunView,g_dcopy_srv);
    upload(g_srout[g_n&1],reconstructed,4);
    recover_scene(W,H,0,0,1,0,0);
    readback(g_sharp,colorRead,recovered,4);
    CHECK(recovered[4*p]>122 && recovered[4*blocked]>122);
    CHECK(recovered[4*visible]==65 && recovered[4*match]==65 && recovered[4*mixed]==65);
    CHECK(recovered[4*handEdge]==65 && recovered[4*glass]==65 && recovered[4*dynamic]==65);
    printf("Walking reveal red: ground 144, stale 65, restored %u, mixed %u, lens %u\n",
        recovered[4*p],recovered[4*mixed],recovered[4*glass]);
    ID3D11Texture2D_Release(tmp);
    memcpy(frame,save,sizeof save);eye_near=frame[24];g_gl_frame=~0u;
}

static void distant_test(void){
    ID3D11Texture2D *tmp=create(DXGI_FORMAT_R8_UNORM,0);
    static BYTE bits[N];
    float save[36];memcpy(save,frame,sizeof save);
    memset(frame,0,sizeof frame);
    frame[0]=frame[5]=frame[10]=frame[15]=frame[26]=1;
    frame[32]=W;frame[33]=H;
    frame[20]=frame[22]=.011f;frame[21]=frame[23]=.999f;
    frame[24]=frame[25]=10;
    frame[2]=-1.8f;frame[3]=1.8f;eye_near=10;
    int p=(H/2)*W+W/4,open=p+32,mixed=p+64,glass=p+96,dynamic=p+128;
    int border=(H/2)*W+W-4,prior=p+(int)(W*.09f);
    for(int i=0;i<N;i++){
        z[i]=.9f;
        vel[2*i]=W*.09f;vel[2*i+1]=0;
        rawColor[4*i]=28;rawColor[4*i+1]=232;rawColor[4*i+2]=42;rawColor[4*i+3]=255;
    }
    vel[2*dynamic]=0;
    int cases[]={p,open,mixed,glass,dynamic,border};
    memset(layer,0,sizeof layer);layer[4*glass+3]=1;
    for(unsigned i=0;i<_countof(cases);i++){
        int at=cases[i];
        memset(rawColor+4*(at-1-W),255,3);
        memset(rawColor+4*(at+1+W),0,3);
    }
    memcpy(reconstructed,rawColor,sizeof reconstructed);
    for(unsigned i=0;i<_countof(cases);i++){
        int at=cases[i];
        reconstructed[4*at]=190;reconstructed[4*at+1]=191;reconstructed[4*at+2]=178;
    }
    unsigned before=rider.omitted;
    verified_near=g_n+1;upload_local(1);
    for(int i=0;i<N;i++)old[i]=.72f*.988f+.011f;
    old[prior+32]=old[prior+64+1]=.9f*.988f+.011f;
    verified_near=g_n+1;upload_local(0);motion_label(bits,tmp);
    CHECK(rider.omitted==before+2 && !rider.colorReady && rider_labels());
    CHECK((bits[p]&16) && (bits[border]&16) && (bits[glass]&16));
    CHECK(!(bits[open]&16) && !(bits[mixed]&16) && !(bits[dynamic]&16));
    upload(gun,layer,16);
    fgb_gun_layer(gunView,g_dcopy_srv,gunView,g_dcopy_srv);
    upload(g_srout[g_n&1],reconstructed,4);
    recover_scene(W,H,0,0,1,0,0);
    readback(g_sharp,colorRead,recovered,4);
    printf("Distant reveal: stale red 190, hidden %u, border %u, visible %u, mixed %u, lens %u\n",
        recovered[4*p],recovered[4*border],recovered[4*open],recovered[4*mixed],recovered[4*glass]);
    CHECK(recovered[4*p]<90 && recovered[4*border]<90);
    CHECK(recovered[4*open]==190 && recovered[4*mixed]==190 && recovered[4*glass]==190);
    memset(reconstructed,0,sizeof reconstructed);
    upload(g_ui,reconstructed,4);upload(g_final,rawColor,4);
    upload(g_srout[g_n&1],rawColor,4);
    compose_frame(g_srout_srv[g_n&1]);
    upload_local(0);CHECK(rider.colorReady);upload(g_srout[g_n&1],rawColor,4);
    compose_frame(g_srout_srv[g_n&1]);
    readback(g_mv,staging,vel,8);
    CHECK(fabsf(vel[2*border]-W*.09f)<.01 && !vel[2*dynamic]);
    ID3D11Texture2D_Release(tmp);
    memcpy(frame,save,sizeof save);g_gl_frame=~0u;eye_near=frame[24];
}

static void zoom_test(void){
    float save[36];memcpy(save,frame,sizeof save);
    ID3D11Texture2D *tmp=create(DXGI_FORMAT_R8_UNORM,0);
    static BYTE bits[N];
    memset(frame,0,sizeof frame);
    frame[0]=frame[5]=.84f;
    frame[2]=-6.5f;frame[3]=6.5f;
    frame[10]=.8f;frame[11]=.2f;frame[15]=1;
    frame[19]=1;frame[20]=frame[22]=.011f;frame[21]=frame[23]=.999f;
    frame[24]=eye_near=.25f;frame[25]=.20f;frame[26]=.8f;frame[32]=W;frame[33]=H;
    CHECK(clip_continuous(frame,.25f,.2f,view_jump(frame)));
    const int p=W*(H/2)+W/2,visible=p+32,dynamic=p-32;
    for(int ride=0;ride<2;ride++){
        for(int step=0;step<2;step++){
            for(int i=0;i<N;i++){
                z[i]=step?.92f:1;
                float pan=-.16f*(i%W+.5f-W*.5f);
                int staticWorld=!ride || i==p || i==visible || i==dynamic;
                vel[2*i]=pan+(staticWorld?.26f*W:0)+(i==dynamic?13:0);
                vel[2*i+1]=-.16f*(i/W+.5f-H*.5f);
                memset(rawColor+4*i,step?30:218,4);
            }
            if(step){
                int at=visible+(int)floorf(.5f+vel[2*visible]);
                old[at]=.936f*.988f+.011f;
            }
            upload_local(!step);
        }
        motion_label(bits,tmp);
        CHECK(ride?(bits[p]&7)==5:!(bits[p]&7));
        CHECK(fabsf(vel[2*p]+.08f-(ride?0:.26f*W))<.01f);
        CHECK(!(bits[visible]&7) && !(bits[dynamic]&7));
        CHECK(vel[2*visible]>.20f*W && vel[2*dynamic]>.25f*W);
    }
    ID3D11Texture2D_Release(tmp);
    memcpy(frame,save,sizeof save);eye_near=frame[24];
    puts("Onboard zoom, supported world surface, independent motion and genuine pan passed");
}

static void cabin_test(void){
    ID3D11Texture2D *st=create(DXGI_FORMAT_R8_UNORM,0);
    static BYTE bits[N];
    const int sample=W/3+W*(H/2);
    // A brightening cabin under substantial sideways translation. The
    // old color alone is unreliable. The same motion across an unbroken
    // wall is consistent with both hypotheses and must not activate it.
    float pan=16,worldPan=.5f*W*5*.11f+pan;
    frame[2]=-5;frame[3]=5+2*pan/W;
    for(int wall=0;wall<2;wall++){
        for(int step=0;step<2;step++){
            for(int y=0;y<H;y++)for(int x=0;x<W;x++){
                int i=y*W+x;
                int closeSurface=wall || (x>=W/8 && x<W/2);
                z[i]=closeSurface?.89f:.999f;
                vel[2*i]=closeSurface?worldPan:pan+.5f*W*5*.001f;vel[2*i+1]=0;
                memset(rawColor+4*i,step?212:41,4);
            }
            vel[2*(sample-23)]=-2;
            upload_local(step==0);
        }
        motion_label(bits,st);
        printf("Cabin control %d: %u, measured %.2f, predicted %.2f\n",wall,bits[sample],vel[2*sample],wall?worldPan:pan);
        CHECK(fabsf(vel[2*sample]-(wall?worldPan:pan))<.01f);
        CHECK(((bits[sample]&7)==3)==!wall);
        CHECK(vel[2*(sample-23)]==-2);
        if(!wall)CHECK(fabsf(vel[2*(sample+W/2)]-pan-W*.0025f)<.001f);
    }
    frame[2]=frame[3]=0;
    ID3D11Texture2D_Release(st);
}

static void rotor_test(void){
    // Repeated rotating coverage crosses a horizon. The nearer strut and
    // a hot glint must survive. Depth and vector of the distant surface
    // must describe the same finite point even though the sky is still.
    ID3D11Texture2D *depthRead=create(DXGI_FORMAT_R32_FLOAT,0);
    ID3D11Texture2D *labels=create(DXGI_FORMAT_R8_UNORM,0);
    static BYTE bits[N];
    static float target[N];
    const int a=(H/4)*W+W/2, b=(3*H/4)*W+W/2;
    const float slide=W*.5f*20*.001f;
    CHECK(rotor_init());
    frame[2]=-20;frame[3]=20;
    for(int scenario=0;scenario<6;scenario++){
        // Genuine crossings, one new surface, textured curved surface,
        // no slope, repeated cut, then narrow bars precisely aligned
        // to the first sensor grid. All cases share the same colors.
        for(int step=0;step<9;step++){
            int blade=step>=2 && (scenario==1 || !(step&1));
            memset(reconstructed,0,sizeof reconstructed);
            for(int y=0;y<H;y++)for(int x=0;x<W;x++){
                int i=y*W+x;
                int sheet=blade && x>=W/4 && x<3*W/4;
                if(scenario==5 && x%7!=3)sheet=0;
                z[i]=y<H/2?1:.999f;
                vel[2*i]=y<H/2?0:slide;vel[2*i+1]=0;
                BYTE tone=y<H/2?214:151;
                if(sheet){
                    z[i]=.886f+(scenario==3?0:.075f*(y+.5f)/H);
                    if(scenario==2)z[i]+=.012f*sinf(.133f*x+.07f*y);
                    vel[2*i]=111;tone=42;
                    if(i==a+28 || i==b+28)z[i]=.63f;
                    if(i==a+38 || i==b+38)tone=255;
                    if(i==a+48 || i==b+48)memset(reconstructed+4*i,255,4);
                }
                memset(rawColor+4*i,tone,3);rawColor[4*i+3]=255;
            }
            upload(g_ui,reconstructed,4);upload(g_final,rawColor,4);
            upload_local(!step || (scenario==4 && step%2));
            motion_label(bits,labels);
            int pixels=0;
            for(int i=0;i<N;i++)pixels+=(bits[i]&7)==7;
            int expected=!scenario && blade && step>=4;
            if(expected){
                CHECK(pixels>N*.48 && (bits[a]&7)==7 && (bits[b]&7)==7);
                CHECK(fabsf(vel[2*a])<.01 && fabsf(vel[2*b]-slide)<.02);
            }else CHECK(!pixels);
            upload(g_srout[g_n&1],rawColor,4);
            compose_frame(g_srout_srv[g_n&1]);
            readback(g_srout[g_n&1],colorRead,recovered,4);
            readback(g_ui,colorRead,reconstructed,4);
            readback(g_d32,depthRead,target,4);
            readback(g_mv,staging,vel,8);
            if(expected){
                CHECK(target[a]==1 && fabsf(target[b]-.999f)<.000001);
                CHECK(fabsf(vel[2*a])<.01 && fabsf(vel[2*b]-slide)<.02);
                CHECK(recovered[4*a]==214 && recovered[4*b]==151);
                int points[]={a,b};
                for(unsigned k=0;k<_countof(points);k++){
                    int i=points[k],ua=reconstructed[i*4+3];
                    CHECK(ua>150 && ua<255);
                    for(int c=0;c<3;c++){
                        int rgb=reconstructed[4*i+c]+((255-ua)*recovered[4*i+c]+127)/255;
                        CHECK(reconstructed[4*i+c]<=ua && abs(rgb-rawColor[4*i+c])<=1);
                    }
                    for(int n=28;n<=48;n+=10){
                        CHECK(recovered[4*(i+n)]==rawColor[4*(i+n)] && target[i+n]==z[i+n]);
                    }
                }
            }else if(blade)CHECK(target[b]==z[b]);
        }
    }

    // The center of this card never reveals a plate on its own. Only use
    // matching sky from the same frame. One half then changes color while
    // the center remains covered. The previous spatial fill must not linger.
    for(int step=0;step<=8;step++){
        memset(reconstructed,0,sizeof reconstructed);
        for(int y=0;y<H;y++)for(int x=0;x<W;x++){
            int i=y*W+x;
            int sheet=abs(x-W/2)<39 && (!(step&1) || abs(x-W/2)<5);
            z[i]=sheet?.881f+.075f*(y+.5f)/H:1;
            vel[2*i]=sheet?132:0;vel[2*i+1]=0;
            BYTE value=sheet?42:step>=6 && x<W/2?126:216;
            memset(rawColor+4*i,value,3);rawColor[4*i+3]=255;
        }
        upload(g_ui,reconstructed,4);upload(g_final,rawColor,4);
        upload_local(step==0);
        upload(g_srout[g_n&1],rawColor,4);
        compose_frame(g_srout_srv[g_n&1]);
        if(step==4 || step==6 || step==8){
            motion_label(bits,labels);
            CHECK((bits[a]&7)==7 && sweep_view());
            ID3D11Resource *plate=NULL;
            ID3D11ShaderResourceView_GetResource(sweep_view(),&plate);
            readback((ID3D11Texture2D*)plate,colorRead,recovered,4);
            ID3D11Resource_Release(plate);
            readback(g_d32,depthRead,target,4);
            if(step==4)CHECK(recovered[4*a+3]==30 && recovered[4*a]==216 && target[a]==1);
            else CHECK(!recovered[4*a+3] && target[a]==z[a]);
        }
    }
    ID3D11Texture2D_Release(labels);ID3D11Texture2D_Release(depthRead);
    puts("Rotor fit, finite background, sky, recomposition, glint, strut, UI and negative controls passed");
}
// A fast transparent blade clips the top edge without covering enough
// screen area for the full plane fit. The airframe is still visible.
static void clipped_sweep_test(void){
    float save[36];memcpy(save,frame,sizeof save);
    const int center=W/2+W*4,slide=W/4;
    memset(frame,0,sizeof frame);
    frame[0]=frame[5]=frame[10]=frame[15]=frame[26]=1;
    frame[20]=frame[22]=.011f;frame[21]=frame[23]=.999f;
    frame[24]=frame[25]=.07f;frame[32]=W;frame[33]=H;
    for(int scenario=0;scenario<5;scenario++){
        for(int pass=0;pass<2;pass++){
            for(int i=0;i<N;i++){
                int x=i%W,y=i/W;
                int wall=abs(x-W/2)<34 && y<=8;
                int dest=abs(x-W/2-slide)<34 && y<=8;
                z[i]=wall?.984f:1;
                BYTE tone=wall?25:232;
                if(scenario==1 && dest){tone=25;z[i]=.979f;}
                if(scenario==2 && wall && pass)tone=152;
                if(scenario==3 && !wall)tone=26;
                if(scenario==4 && !wall)z[i]=.995f;
                vel[i*2]=vel[i*2+1]=0;
                if(pass && wall){z[i]=.979f;vel[2*i]=slide;}
                memset(rawColor+4*i,tone,3);rawColor[4*i+3]=255;
            }
            upload_local(!pass);
        }
        printf("Clipped sweep %d: %.2f\n",scenario,vel[2*center]);
        CHECK(scenario?vel[2*center]==slide:fabsf(vel[2*center])<.01f);
    }
    memcpy(frame,save,sizeof save);
}

// A solid blade is supported at its own previous, rotated coordinates.
// Neither uniform translation nor an angular field over empty space
// justifies changing how an ordinary sky crossing is composed.
static void solid_blade_test(void){
    ID3D11Texture2D *read=create(DXGI_FORMAT_R32_FLOAT,0);
    static float target[N];
    static BYTE bits[N];
    float saved[36];memcpy(saved,frame,sizeof saved);
    memset(frame,0,sizeof frame);
    frame[0]=frame[5]=frame[10]=frame[15]=frame[26]=1;
    frame[32]=W;frame[33]=H;frame[24]=frame[25]=.07f;
    frame[20]=frame[22]=.011f;frame[21]=frame[23]=.999f;
    memset(layer,0,sizeof layer);upload(gun,layer,16);
    memset(reconstructed,0,sizeof reconstructed);
    memset(bits,0,sizeof bits);
    int center=W*(H/2)+W/2;
    for(int mode=0;mode<3;mode++){
        for(int step=0;step<3;step++){
            for(int i=0;i<N;i++){
                int x=i%W-W/2,y=i/W-H/2;
                float slope=mode==1?0:.06f;
                float dy=-.115f*W+slope*x;
                int hit=step==2?abs(y)<15:mode!=2 && fabsf(y-dy)<16;
                z[i]=hit?.943f:1;
                vel[2*i]=hit && step==2?-slope*y:0;
                vel[2*i+1]=hit && step==2?dy:0;
                memset(rawColor+4*i,hit?18:235,3);rawColor[4*i+3]=255;
            }
            upload(g_ui,reconstructed,4);upload(g_final,rawColor,4);
            upload_local(!step);
            if(step==2){
                if(!mode)CHECK(fabsf(vel[2*center+1]+.115f*W)<.05f);
                // Isolate the composition decision from the local matcher.
                ID3D11Resource *res=NULL;
                ID3D11ShaderResourceView_GetResource(rider_labels(),&res);
                upload((ID3D11Texture2D*)res,bits,1);
                ID3D11Resource_Release(res);
                for(int i=0;i<N;i++)if(z[i]<1)vel[2*i+1]=-.115f*W;
                upload(g_mv,vel,8);
            }
            fgb_gun_layer(gunView,g_dcopy_srv,gunView,g_dcopy_srv);
            upload(g_srout[g_n&1],rawColor,4);compose_frame(g_srout_srv[g_n&1]);
        }
        readback(g_d32,read,target,4);
        int splits=0;
        for(int y=-10;y<=10;y++)for(int x=-W/5;x<=W/5;x++)splits+=target[center+x+y*W]==1;
        printf("Solid sweep %d, changed interior %d\n",mode,splits);
        CHECK(mode?splits>0:splits==0);
    }
    memcpy(frame,saved,sizeof saved);FGB_DROP(read);
}
