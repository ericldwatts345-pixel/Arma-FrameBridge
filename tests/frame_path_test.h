// Compare fallback shared input, direct shared output and instrumented
// output, using a deterministic mix of opaque and partly covered pixels.
static void frame_path_test(void){
    static BYTE ref[N*4],input[N*4],out[N*4];
    UINT r=103;
    for(unsigned i=0;i<sizeof input;i++){
        r=r*1664525+1013904223;
        input[i]=r>>24;
        rawColor[i]=r>>16;
        reconstructed[i]=r>>8;
    }
    upload(g_final,rawColor,4);
    g_reset_next=1;discontinuity=0;g_gl_frame=~0u;
    upload(g_srout[g_n&1],reconstructed,4);
    ID3D11ShaderResourceView *scene=g_srout_srv[g_n&1];
    CHECK(!compose.raw);
    need.statistics=0;
    upload(g_ui,input,4);
    CHECK(compose_frame(scene));
    readback(g_ui,colorRead,ref,4);
    CHECK(memcmp(ref,input,sizeof input));
    compose_release();
    ID3D11Texture2D *original=g_ui;
    g_ui=create(DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET|D3D11_BIND_UNORDERED_ACCESS);
    OK(ID3D11Device_CreateRenderTargetView(g_dev,RES(g_ui),NULL,&g_ui_rtv));
    FgbShared s={0};s.fg_backend=1;s.fg_frames=1;
    FgbShared *save=g_sh;g_sh=&s;
    int oldsr=g_sr,oldworld=g_world_filter;
    g_sr=g_world_filter=1;
    for(int i=0;i<3;i++){
        need=frame_uses(1,1,1,1,1,1,i==0?0:READ_STATS);
        frame_ui=ui_destination(0);
        CHECK(frame_ui && frame_ui!=g_ui_rtv && frame_coverage && compose.temp!=g_ui);
        upload(compose.temp,input,4);
        if(i==2)compose_stats_off(E_FAIL);
        CHECK(compose_frame(scene));
        CHECK((compose.stats!=NULL)==(i==1));
        readback(g_ui,colorRead,out,4);
        CHECK(!memcmp(ref,out,sizeof ref));
        readback(compose.temp,colorRead,out,4);
        CHECK(!memcmp(input,out,sizeof input));
    }
    CHECK(ui_destination(1)==g_ui_rtv && !frame_coverage);
    s.fg_backend=2;CHECK(ui_destination(0)==g_ui_rtv && !frame_coverage);
    g_sh=save;g_sr=oldsr;g_world_filter=oldworld;
    frame_ui=NULL;compose_release();
    FGB_DROP(g_ui_rtv);FGB_DROP(g_ui);g_ui=original;
    puts("Raw UI unchanged and all bytes equal across fallback, direct, measured and statistics failure");
}
static void readers_test(void){
    for(int base=0;base<2;base++)for(int sr=0;sr<2;sr++)for(int b=1;b<=2;b++)
    for(int fg=0;fg<4;fg++)for(int nv=0;nv<2;nv++)for(int diag=0;diag<2;diag++)for(int watch=0;watch<2;watch++){
        FrameUses a=frame_uses(base,sr,b,fg,nv,watch,diag?READ_COLOR:0);
        CHECK(a.scene==(!base||sr||fg||diag));
        CHECK(a.ui==(!base||diag||watch||(fg && nv)));
        CHECK(a.react==(sr && b==2));
        CHECK(a.writeback==(!base||diag||watch||fg));
        CHECK(a.menu_copy==!base);
    }
    unsigned saved=g_n;g_n=32;need.profile=0;
    tq(TQ_DIS);tq(TQ_END);CHECK(!disjoint_active && !g_tq_set[0]);
    need.profile=1;tq(TQ_DIS);CHECK(disjoint_active==1);
    g_tq_failed=1;tq(TQ_H1);tq_close();CHECK(!disjoint_active);
    g_tq_failed=0;tq(TQ_DIS);tq(TQ_END);tq_close();
    CHECK(!disjoint_active && g_tq_set[0]==((1<<TQ_DIS)|(1<<TQ_END)));
    g_tq_set[0]=0;g_n=saved;need.profile=0;
    puts("256 feature and reader combinations and disjoint balancing passed");
}
