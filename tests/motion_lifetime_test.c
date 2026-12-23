// Loader races, address recycling, negative layout controls and production
// copy ownership. No process injection, game, private data or vendor DLLs.
#define FGB_CAPTURE_TEST 1
#include "test_driver.h"
#include "../bridgeprobe.c"
#define VERIFY(x) do{if(!(x)){printf("FAILED motion ownership line %d: %s\n",__LINE__,#x);exit(1);}}while(0)

#include "pair_test.h"
static void note(const char *format,...){(void)format;}
static const D3D11_INPUT_ELEMENT_DESC layout[]={
 {"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,3,0,D3D11_INPUT_PER_VERTEX_DATA,0},
 {"POS",0,DXGI_FORMAT_R32G32B32A32_FLOAT,2,0,D3D11_INPUT_PER_INSTANCE_DATA,1},
 {"POS",1,DXGI_FORMAT_R32G32B32A32_FLOAT,2,16,D3D11_INPUT_PER_INSTANCE_DATA,1},
 {"POS",2,DXGI_FORMAT_R32G32B32A32_FLOAT,2,32,D3D11_INPUT_PER_INSTANCE_DATA,1}
};
static char identities[32];
static DWORD WINAPI loader(void *arg){
    unsigned lane=(unsigned)(UINT_PTR)arg;
    for(int n=0;n<3200;n++){
        unsigned char b[64]={0};
        b[0]=(BYTE)((n+lane)&63);
        if(b[0]&1)memcpy(b+32,"BLENDINDICES",12);
        const void *vs=identities+((n*7+lane)&31);
        om_vs_add(vs,b,sizeof b,256+b[0]);
        D3D11_INPUT_ELEMENT_DESC desc[4];memcpy(desc,layout,sizeof layout);
        desc[1].InstanceDataStepRate=1+(b[0]&1);
        publish_layout(vs,desc,4);
    }
    return 0;
}
static void loader_test(void){
    int a=0,b=0,c=0;
    om_vs_add(&a,"a",1,4);om_vs_add(&b,"b",1,4);om_vs_add(&c,"a",1,4);
    int i=om_vs_find(&a),j=om_vs_find(&b),k=om_vs_find(&c);
    VERIFY(i>=0 && j>=0 && k>=0 && g_omvs[i].canon!=g_omvs[j].canon && g_omvs[i].canon==g_omvs[k].canon);
    g_om_vi=bind_vertex_shader(&a);
    om_vs_add(&a,"c",1,4);
    VERIFY(current_vs.body->bytes[0]=='a' && current_vs.serial!=g_omvs[i].serial);
    shader_collect(0);
    VERIFY(current_vs.body && current_vs.body->bytes[0]=='a');
    om_vs_add(&c,"x",1,7);shader_collect(0);VERIFY(!current_vs.body);
    HANDLE threads[4];
    for(unsigned n=0;n<4;n++){
        threads[n]=CreateThread(NULL,0,loader,(void*)(UINT_PTR)n,0,NULL);VERIFY(threads[n]);
    }
    unsigned reads=0;
    do{
        for(unsigned n=0;n<32;n++){
            ShaderRecord out;
            if(shader_lookup(identities+n,&out)>=0){
                VERIFY(out.body && out.serial && out.body->len==64 && out.body->bytes[0]==out.sum-256 && out.skinned==(out.sum&1));
                reads++;
            }
            McIl l;
            if(lookup_layout(identities+n,NULL,&l)){
                VERIFY(l.n==4 && l.il==identities+n);
                VERIFY(l.shape.affine==(l.e[1].InstanceDataStepRate==1));
            }
        }
        shader_collect(0);
    }while(WaitForMultipleObjects(4,threads,TRUE,0)==WAIT_TIMEOUT);
    for(unsigned i=0;i<4;i++){VERIFY(WaitForSingleObject(threads[i],1000)==WAIT_OBJECT_0);CloseHandle(threads[i]);}
    shader_collect(0);
    VERIFY(shader_bytes<=35*(sizeof(ShaderBody)+64));
    printf("12,800 concurrent shader/layout publications, %u reads, %zu live bytes\n",reads,shader_bytes);
    for(int i=0;i<10000;i++){
        unsigned value=(unsigned)i;
        om_vs_add(&a,&value,sizeof value,value);
        shader_collect(0);
        VERIFY(g_omvs[om_vs_find(&a)].sum==(uint64_t)i);
    }
    shader_collect(1);VERIFY(!shader_bytes);
}
static void feedback_test(void){
    FeedbackQueue q={0};
    for(unsigned i=0;i<8;i++)VERIFY(feedback_take(&q,i)==(int)i);
    for(unsigned i=8;i<15;i++)VERIFY(feedback_take(&q,i)==-1 && q.issued[0]==0);
    VERIFY(q.dropped==7 && feedback_take(&q,15)==0 && q.expired==1);
    VERIFY(!feedback_ready(&q,0,16) && feedback_ready(&q,0,17));
    VERIFY(!feedback_ready(&q,0,46) && !feedback_ready(&q,1,46));
    q=(FeedbackQueue){0};
    VERIFY(feedback_take(&q,UINT_MAX-1)==0 && feedback_ready(&q,0,1));
    g_frame=100;
    feedback_motion(3,97,.4f);feedback_motion(3,95,2);feedback_motion(3,97,.1f);
    VERIFY(g_om_px[3]==.4f && g_om_pxf[3]==97);
    feedback_motion(3,97,1);feedback_motion(3,84,4);feedback_motion(4,85,0);
    VERIFY(g_om_px[3]==1 && !g_om_pxid[4]);
    static unsigned flags[OM_FLN];
    feedback_shader(98,555);feedback_shader(99,777);
    g_om_job[0].slot=g_om_job[1].slot=98;g_om_job[2].slot=99;
    feedback_snapshot(&sample_shaders[4],3);
    VERIFY(sample_shaders[4].n==2);
    flags[97]=flags[98]=flags[99]=3;
    feedback_shader(99,778);
    feedback_flags(&sample_shaders[4],flags,98);
    feedback_flags(&sample_shaders[4],flags,92);
    VERIFY(!g_om_sway[97] && g_om_sway[98]==338 && !g_om_sway[99]);
    g_frame=0;
    puts("Busy, expired, out-of-order, wrapped and recycled shader feedback passed");
}
static void layout_test(void){
    D3D11_INPUT_ELEMENT_DESC d[4];memcpy(d,layout,sizeof layout);
    InstanceLayout shape=inspect_layout(d,4);
    VERIFY(shape.affine && shape.mesh==3 && shape.instance==2 && shape.extent==48);
    d[2].AlignedByteOffset=D3D11_APPEND_ALIGNED_ELEMENT;
    VERIFY(inspect_layout(d,4).affine);
    d[2].AlignedByteOffset=12;VERIFY(inspect_layout(d,4).instance<0);
    d[2]=layout[2];d[3].InstanceDataStepRate=2;VERIFY(inspect_layout(d,4).instance<0);
    d[3].InstanceDataStepRate=0;VERIFY(inspect_layout(d,4).instance<0);
    d[3]=layout[3];d[2].InputSlot=1;VERIFY(inspect_layout(d,4).instance<0);
    d[2]=layout[2];d[2].Format=DXGI_FORMAT_R32G32B32A32_UINT;VERIFY(inspect_layout(d,4).instance<0);
    VERIFY(!inspect_layout(layout,2).affine && inspect_layout(layout,2).extent==16);
}
static void STDMETHODCALLTYPE external_draw(ID3D11DeviceContext *c,UINT n,UINT start){ (void)c;(void)n;(void)start; }
static void hook_test(void){
    // A private copy simulates an external overlay followed by a driver reset.
    ID3D11DeviceContext *real=g_ctx;
    ID3D11DeviceContextVtbl v=*real->lpVtbl;
    ID3D11DeviceContext test={&v};
    g_ctx=&test;hook_context();
    void *original=last_hooks->orig[S_D];
    VERIFY(original && v.Draw==w_d);
    unsigned scans=hook_scans,lookups=hook_lookups,repairs=g_rehooks;
    v.Draw=external_draw;
    for(int i=0;i<50000;i++)rehook_check(g_ctx);
    VERIFY(hook_scans==scans+1 && hook_lookups==lookups+1 && v.Draw==external_draw);
    VERIFY(last_hooks->orig[S_D]==original && g_rehooks==repairs);
    v.Draw=(d_fn)original;rehook_check(g_ctx);
    VERIFY(v.Draw==w_d && g_rehooks==repairs+1 && last_hooks->orig[S_D]==original);
    g_ctx=real;last_hooks=NULL;g_nvt=0;memset(g_vts,0,sizeof g_vts);
    puts("50,000 external checks, one module lookup, one native reset repaired");
}
static void projection_test(void){
    Projection p={0},q={0};q[27]=5;
    projection_reset(0);projection_reset(1);
    for(int i=0;i<OM_RECORDS;i++){
        p[27]=(float)i;
        const float *a=projection_note(0,p);
        VERIFY(a[27]==(float)i);
        projection_note(1,q);
    }
    VERIFY(projection_count[0]==OM_RECORDS && projection_count[1]==1 && projections[0][0][27]==0);
    projection_reset(1);VERIFY(projections[0][OM_RECORDS-1][27]==OM_RECORDS-1);
    D3D11_BUFFER_DESC d={sizeof(Projection),D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER,0,0,0};
    for(unsigned i=0;i<2;i++){
        VERIFY(SUCCEEDED(ID3D11Device_CreateBuffer(g_dev,&d,NULL,&projection_cb[i])));
        D3D11_BUFFER_DESC actual;
        ID3D11Buffer_GetDesc(projection_cb[i],&actual);
        VERIFY(actual.ByteWidth==112);
    }
    for(int i=0;i<OM_RECORDS;i++){projection_bind(g_ctx,0,p);projection_bind(g_ctx,1,q);}
    VERIFY(projection_uploads==2 && uploads_saved==2*(OM_RECORDS-1));
    q[27]=6;projection_bind(g_ctx,1,q);VERIFY(projection_uploads==3);
    ID3D11Buffer *none=NULL;
    ORIG(cbs_fn,S_VSCB,g_ctx)(g_ctx,2,1,&none);
    for(int i=0;i<2;i++)ID3D11Buffer_Release(projection_cb[i]);
    printf("Object record %zu bytes, 16,384 unique projections kept, %llu redundant updates skipped\n",sizeof(OmObj),uploads_saved);
}
static void map_test(void){
    g_live_state=1;g_om_ok=1;g_motion_mode=MOTION_WORLD;g_lv_main=1;g_jx=.25f;g_jy=-.25f;g_hud_frame=~0u;
    g_sr_on=1;g_rw=1536;g_rh=864;
    hook_context();projection_test();
    D3D11_BUFFER_DESC d={sizeof(Projection),D3D11_USAGE_DYNAMIC,D3D11_BIND_CONSTANT_BUFFER,D3D11_CPU_ACCESS_WRITE,0,0};
    ID3D11Buffer *b[2]={0};
    VERIFY(SUCCEEDED(ID3D11Device_CreateBuffer(g_dev,&d,NULL,&b[0])));
    d.ByteWidth=240;
    VERIFY(SUCCEEDED(ID3D11Device_CreateBuffer(g_dev,&d,NULL,&b[1])));
    for(int n=0;n<2;n++){
        for(unsigned i=0;i<2;i++){
            D3D11_MAPPED_SUBRESOURCE m;
            VERIFY(SUCCEEDED(ID3D11DeviceContext_Map(g_ctx,(ID3D11Resource*)b[i],0,D3D11_MAP_WRITE_DISCARD,0,&m)));
            memset(m.pData,0,i?240:112);
            ((float*)m.pData)[11]=1;
            ((float*)m.pData)[7]=100.f*i+n;
            VERIFY(mapped_count==i+1);
        }
        ID3D11DeviceContext_Unmap(g_ctx,(ID3D11Resource*)b[n],0);VERIFY(mapped_count==1);
        ID3D11DeviceContext_Unmap(g_ctx,(ID3D11Resource*)b[!n],0);VERIFY(!mapped_count);
        int a=om_cb_find(b[0],112),c=om_cb_find(b[1],240);
        VERIFY(a>=0 && c>=0 && a!=c && g_om_cbs[a].f[7]==n && g_om_cbs[c].f[7]==100+n);
        VERIFY(g_om_cbs[a].f[8]==0 && g_om_cbs[a].f[9]==0 && g_om_cbs[a].jx==g_jx && g_om_cbs[a].jy==g_jy);
        VERIFY(!g_om_cbs[c].jx && !g_om_cbs[c].jy);
    }
    VERIFY(g_jit_writes==2 && !mapped_overflows && g_om_ncbs==2);
    for(unsigned i=0;i<2;i++){
        ID3D11Buffer_Release(b[i]);
        IUnknown_Release((IUnknown*)g_om_cbs[i].b);
    }
    g_om_ncbs=g_live_state=g_om_ok=g_lv_main=0;
    puts("Overlapping mapped projection and transform, both Unmap orders passed");
}
static void optics_test(void){
    g_live_w=320;g_live_h=180;g_rw=241;g_rh=135;
    VERIFY(!gun_size.ready && !lens_size.ready);
    for(int pass=0;pass<3;pass++){
        g_rw=pass==0?241:pass==1?320:219;
        g_rh=pass==0?135:pass==1?180:123;
        VERIFY(optics_prepare(0) && optics_prepare(1));
        VERIFY(optics_prepare(0) && optics_prepare(1) && optic_allocations==2*(pass+1));
        D3D11_TEXTURE2D_DESC td;
        for(int i=0;i<2;i++){
            ID3D11Texture2D_GetDesc(gun[i].depth,&td);
            VERIFY(td.Width==(i?g_live_w:g_rw) && td.Height==(i?g_live_h:g_rh));
            ID3D11Texture2D_GetDesc(lens_out[i*2].color,&td);
            VERIFY(td.Width==(i?g_live_w:g_rw) && td.Format==DXGI_FORMAT_R32G32B32A32_FLOAT);
            ID3D11Texture2D_GetDesc(lens_in[i].color,&td);
            VERIFY(td.Width==g_rw && td.Height==g_rh && td.Format==DXGI_FORMAT_R8G8B8A8_UNORM);
            td.Usage=D3D11_USAGE_STAGING;td.BindFlags=0;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            ID3D11Texture2D *cpu=NULL;D3D11_MAPPED_SUBRESOURCE m;
            VERIFY(SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&td,NULL,&cpu)));
            ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)cpu,(ID3D11Resource*)lens_in[i].color);
            VERIFY(SUCCEEDED(ID3D11DeviceContext_Map(g_ctx,(ID3D11Resource*)cpu,0,D3D11_MAP_READ,0,&m)));
            for(unsigned y=0;y<g_rh;y++)for(unsigned x=0;x<g_rw;x++)
                VERIFY(((unsigned*)((char*)m.pData+y*m.RowPitch))[x]==(i?0xff000000u:0xffffffffu));
            ID3D11DeviceContext_Unmap(g_ctx,(ID3D11Resource*)cpu,0);
            ID3D11Texture2D_Release(cpu);
        }
    }
    optics_release();
    VERIFY(!gun[1].color && !lens_out[1].rtv && !lens_in[1].read && !optic_failures);
    puts("Native and odd-size gun, depth, lens and exact constant image contents passed");
}
static void diagnostic_test(void){
    for(int i=0;i<DV_RING;i++){
        dv_test_fail=i;dv_failed=0;
        VERIFY(!dv_ready() && !dv_ready() && dv_failed && !g_dv_uav && !g_dv_seg && !g_dv_buf);
        for(unsigned s=0;s<DV_RING;s++)VERIFY(!g_dv_st[s]);
    }
    dv_test_fail=-1;dv_failed=0;VERIFY(dv_ready() && g_dv_uav && g_dv_seg);
    dv_release();g_dv_rows=200000;VERIFY(!dv_ready());
    unsigned w,h,cap;
    VERIFY(history_layout(2560,1440,&w,&h,&cap) && w==448 && h==252 && cap==6);
    VERIFY(history_layout(3840,2160,&w,&h,&cap) && cap==3);
    VERIFY(!history_layout(20000,20000,&w,&h,&cap));
    VERIFY(capture_room(CAPTURE_BUDGET-1,CAPTURE_RESERVE+20,2)==-3);
    VERIFY(capture_room(0,CAPTURE_RESERVE,4)==-2 && capture_room(0,CAPTURE_RESERVE+10,10)==1);
    VERIFY(!capture_name(L"World24-private") && !capture_name(L"World24-5-") && capture_name(L"World24-5-9"));
    history_enable(0);VERIFY(!record_enabled && !hist.cs && hist.disabled);
    history_enable(1);VERIFY(record_enabled && !hist.disabled);
    hist.saves=HIST_LIMIT;history_finish(1);VERIFY(hist.disabled && !hist.cs);
    history_enable(0);
    VERIFY(GetFullPathNameW(L"build",MAX_PATH,g_dir,NULL)>0);
    g_live_state=1;g_live_w=64;g_live_h=64;g_rw=g_rh=64;
    UINT px[4096];for(int i=0;i<4096;i++)px[i]=i*31+42;
    D3D11_TEXTURE2D_DESC td={64,64,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE,0,0};
    ID3D11Texture2D *t=NULL;
    D3D11_SUBRESOURCE_DATA data={px,256,0};
    VERIFY(SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&td,&data,&t)));
    quick_begin();VERIFY(detail_active() && quick_left==3);
    wchar_t marker[MAX_PATH];VERIFY(BRIDGE_PATH(marker,L"%ls\\capture-status.txt",detail->dir));
    VERIFY(GetFileAttributesW(marker)==INVALID_FILE_ATTRIBUTES);
    wchar_t target[MAX_PATH];VERIFY(BRIDGE_PATH(target,L"%ls\\2_13.raw",detail->dir));
    for(int i=0;i<3;i++){
        quick_frames++;
        for(int j=0;j<14;j++){
            wchar_t name[16];VERIFY(BRIDGE_PATH(name,L"%d",j));
            mc_tex((ID3D11Resource*)t,name);
        }
        detail_poll();
    }
    VERIFY(detail_requested==42 && detail->queued==42 && detail_next<=4 && !quick_left);
    ID3D11DeviceContext_Flush(g_ctx);
    for(int i=0;i<500 && detail_active();i++){detail_poll();Sleep(1);}
    VERIFY(!detail_active() && detail_done==42);
    FILE *done=_wfopen(marker,L"rb");VERIFY(done);
    char line[128];VERIFY(fgets(line,sizeof line,done) && fgets(line,sizeof line,done) && !strcmp(line,"state=complete\n"));fclose(done);
    FILE *fp=_wfopen(target,L"rb");VERIFY(fp);
    UINT head[3],stored[4096];
    VERIFY(fread(head,4,3,fp)==3 && head[0]==64 && head[1]==64 && head[2]==td.Format);
    VERIFY(fread(stored,4,4096,fp)==4096 && !memcmp(stored,px,sizeof px));fclose(fp);
    quick_begin();mc_tex((ID3D11Resource*)t,L"test");detail_cancel();
    VERIFY(!detail_active() && !detail_gpu[0] && !quick_left);
    ID3D11Texture2D_Release(t);g_live_state=0;
    puts("All four partial debug failures, capture limits, 42 asynchronous crops and cancellation passed");
}
static void pin_test(void){
    D3D11_BUFFER_DESC d={112,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER,0,0,0};
    ID3D11Buffer *cb[3]={0};
    for(int i=0;i<3;i++){
        d.ByteWidth=i==2?240:112;
        VERIFY(SUCCEEDED(ID3D11Device_CreateBuffer(g_dev,&d,NULL,cb+i)));
    }
    ID3D11DeviceContext_VSSetConstantBuffers(g_ctx,2,3,cb);
    OmObj obj={0};OmReplay draw={.object=&obj};
    OmBindings refs={0};
    g_om_b2=cb[1];g_om_b4=cb[2];
    VERIFY(!om_pin(g_ctx,&refs,&draw) && !refs.projection && !refs.transform);
    g_om_b2=cb[0];g_om_b4=cb[1];
    VERIFY(!om_pin(g_ctx,&refs,&draw) && !refs.projection && !refs.transform);
    g_om_b4=cb[2];draw.skinned=1;
    VERIFY(!om_pin(g_ctx,&refs,&draw));
    obj.bone=1;VERIFY(!om_pin(g_ctx,&refs,&draw));
    D3D11_TEXTURE2D_DESC td={8,8,1,1,DXGI_FORMAT_R32_FLOAT,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE,0,0};
    ID3D11Texture2D *texture=NULL;
    ID3D11ShaderResourceView *views[2]={0};
    VERIFY(SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&td,NULL,&texture)));
    for(int i=0;i<2;i++)VERIFY(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)texture,NULL,views+i)));
    ID3D11Texture2D_Release(texture);
    g_pools[0].source=views[0];
    ID3D11DeviceContext_VSSetShaderResources(g_ctx,15,1,views+1);
    VERIFY(!om_pin(g_ctx,&refs,&draw) && !refs.bones && !refs.projection && !refs.transform);
    ID3D11DeviceContext_VSSetShaderResources(g_ctx,15,1,views);
    VERIFY(om_pin(g_ctx,&refs,&draw) && refs.bones==views[0] && refs.projection==cb[0] && refs.transform==cb[2]);
    // Drop all original bindings and caller references. The replay owner
    // alone must suffice to inspect and restore the captured resources.
    g_om_b2=g_om_b4=NULL;g_pools[0].source=NULL;
    ID3D11DeviceContext_ClearState(g_ctx);
    for(int i=0;i<2;i++)ID3D11ShaderResourceView_Release(views[i]);
    for(int i=0;i<3;i++)ID3D11Buffer_Release(cb[i]);
    ID3D11Buffer_GetDesc(refs.projection,&d);VERIFY(d.ByteWidth==112);
    ID3D11Buffer_GetDesc(refs.transform,&d);VERIFY(d.ByteWidth==240);
    D3D11_SHADER_RESOURCE_VIEW_DESC sd;
    ID3D11ShaderResourceView_GetDesc(refs.bones,&sd);VERIFY(sd.Format==DXGI_FORMAT_R32_FLOAT);
    om_unpin(&refs);VERIFY(!refs.projection && !refs.transform && !refs.bones);
    puts("Stale CB2, CB4, bone pool and dropped replay bindings passed");
}
static void ring_test(void){
    g_log=note;
    VERIFY(SUCCEEDED(D3D11CreateDevice(NULL,TEST_DRIVER,NULL,0,NULL,0,D3D11_SDK_VERSION,&g_dev,NULL,&g_ctx)));
    UINT data[64];for(unsigned i=0;i<64;i++)data[i]=i+7;
    D3D11_BUFFER_DESC d={256*32,D3D11_USAGE_DEFAULT,D3D11_BIND_VERTEX_BUFFER,0,0,0};
    ID3D11Buffer *read=NULL;
    UINT zero[2048]={0};D3D11_SUBRESOURCE_DATA blank={zero,0,0};
    VERIFY(SUCCEEDED(ID3D11Device_CreateBuffer(g_dev,&d,&blank,g_om_inst)));
    d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.BindFlags=0;
    VERIFY(SUCCEEDED(ID3D11Device_CreateBuffer(g_dev,&d,NULL,&read)));
    d.Usage=D3D11_USAGE_DEFAULT;d.CPUAccessFlags=0;d.BindFlags=D3D11_BIND_VERTEX_BUFFER;d.ByteWidth=256;
    D3D11_SUBRESOURCE_DATA init={data,0,0};
    for(unsigned i=0;i<32;i++){
        ID3D11Buffer *b=NULL;OmObj obj={0};
        VERIFY(SUCCEEDED(ID3D11Device_CreateBuffer(g_dev,&d,&init,&b)));
        VERIFY(!om_ring_track(b,0,48,UINT_MAX,2,&obj));
        VERIFY(!om_ring_track(b,0,48,1,UINT_MAX,&obj));
        VERIFY(om_ring_track(b,0,16,6,2,&obj));
        VERIFY(om_ring_track(b,0,16,4,1,&obj));
        VERIFY(obj.ioff==i*256+64);
        ID3D11Buffer_Release(b);
    }
    for(int i=0;i<g_om_nring;i++)om_ring_flush(g_om_ring+i);
    VERIFY(g_om_icopies==32);
    ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)read,(ID3D11Resource*)g_om_inst[0]);
    D3D11_MAPPED_SUBRESOURCE m;
    VERIFY(SUCCEEDED(ID3D11DeviceContext_Map(g_ctx,(ID3D11Resource*)read,0,D3D11_MAP_READ,0,&m)));
    for(unsigned i=0;i<2048;i++)VERIFY(((unsigned*)m.pData)[i]==((i%64>=16 && i%64<32)?data[i%64]:0));
    ID3D11DeviceContext_Unmap(g_ctx,(ID3D11Resource*)read,0);
    om_ring_cancel();
    VERIFY(!g_om_nring);
    ID3D11Buffer_Release(read);ID3D11Buffer_Release(g_om_inst[0]);
    d.BindFlags=D3D11_BIND_STREAM_OUTPUT;
    ID3D11Buffer *so=NULL;UINT off=0;
    VERIFY(SUCCEEDED(ID3D11Device_CreateBuffer(g_dev,&d,NULL,&so)));
    ID3D11DeviceContext_SOSetTargets(g_ctx,1,&so,&off);
    VERIFY(game_stream_output(g_ctx));
    ID3D11DeviceContext_SOSetTargets(g_ctx,0,NULL,NULL);
    VERIFY(!game_stream_output(g_ctx));
    ID3D11Buffer_Release(so);
    pin_test();
    optics_test();
    hook_test();
    map_test();
    diagnostic_test();
    ID3D11DeviceContext_Release(g_ctx);ID3D11Device_Release(g_dev);
    puts("32-buffer deferred lifetime, span, overflow and stream-output tests passed");
}
int main(void){pair_test();feedback_test();layout_test();loader_test();ring_test();return 0;}
