#pragma once

static const char overlay_src[]=
    "Texture2D<float4> before:register(t0),hud:register(t1),shown:register(t2);\n"
    "RWTexture2D<uint> sampleCounts:register(u0);\n"
    "groupshared uint stats[7];\n"
    "// One small dispatch per rendered scene. A scope/NVG vignette can cover\n"
    "// the outside, a panel can cover the middle. Require both and real changes.\n"
    "[numthreads(16,16,1)] void coverage(uint3 t:SV_GroupThreadID,uint lane:SV_GroupIndex){\n"
    "    if(lane<7)stats[lane]=0;\n"
    "    GroupMemoryBarrierWithGroupSync();\n"
    "    uint2 size;shown.GetDimensions(size.x,size.y);\n"
    "    uint2 p=uint2((t.xy+.5)*(size/16.));\n"
    "    float4 ui=hud[p];\n"
    "    float3 gap=abs(before[p].rgb-shown[p].rgb);\n"
    "    if(ui.a>.91){\n"
    "        InterlockedAdd(stats[0],1);\n"
    "        if(any(gap>7./255.))InterlockedAdd(stats[1],1);\n"
    "        if(all(t.xy>=4) && all(t.xy<12))InterlockedAdd(stats[2],1);\n"
    "        InterlockedAdd(stats[3+(t.x>>3)+2*(t.y>>3)],1);\n"
    "    }\n"
    "    GroupMemoryBarrierWithGroupSync();\n"
    "    if(lane<7)sampleCounts[uint2(lane,0)]=stats[lane];\n"
    "}\n";

// Coverage is delayed evidence. Retire only ready staging slots and drop
// stale samples. Never make the render thread wait for a classification.
typedef struct {
    unsigned score,miss,active,observed,stamp,coverage,center,changed;
} OverlayPolicy;
static struct {
    ID3D11ComputeShader *cs;
    ID3D11ShaderResourceView *layer,*final;
    ID3D11Texture2D *counts,*read[4];
    ID3D11UnorderedAccessView *out;
    unsigned frame[4],pending[4],toggles;
    int disabled;
    OverlayPolicy policy;
} overlayGuard;

static void overlay_vote(OverlayPolicy *s,unsigned n,const unsigned *v){
    if(s->observed && (int)(n-s->stamp)<=0)return;
    if(!s->observed || n-s->stamp>3)s->score=s->miss=s->active=0;
    s->observed=1;s->stamp=n;s->coverage=v[0];s->center=v[2];s->changed=v[1];
    if(v[0]>=210 && v[1]>=154 && v[2]>=51 && v[3]>=40 && v[4]>=40 && v[5]>=40 && v[6]>=40){
        if(s->score<2)s->score++;
        s->miss=0;
        if(s->score==2)s->active=1;
    }else{
        s->score=0;
        if(v[0]<170 || v[1]<103 || v[2]<38 || ++s->miss>=2)s->active=0;
    }
}
static void overlay_drop(void){
    memset(&overlayGuard.policy,0,sizeof overlayGuard.policy);
    memset(overlayGuard.pending,0,sizeof overlayGuard.pending);
}
static int overlay_init(void){
    if(overlayGuard.disabled || overlayGuard.cs)return !overlayGuard.disabled;
    D3D11_TEXTURE2D_DESC d={7,1,1,1,DXGI_FORMAT_R32_UINT,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS,0,0};
    if(!world_shader(overlay_src,"coverage",&overlayGuard.cs) ||
      FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)g_ui,NULL,&overlayGuard.layer)) ||
      FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)g_final,NULL,&overlayGuard.final)) ||
      FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&overlayGuard.counts)) ||
      FAILED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)overlayGuard.counts,NULL,&overlayGuard.out)))goto fail;
    d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    for(int i=0;i<4;i++)if(FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&overlayGuard.read[i])))goto fail;
    if(g_log)g_log("World 23 full-screen overlay detection ready");
    return 1;
fail:
    if(overlayGuard.cs)ID3D11ComputeShader_Release(overlayGuard.cs);
    if(overlayGuard.layer)ID3D11ShaderResourceView_Release(overlayGuard.layer);
    if(overlayGuard.final)ID3D11ShaderResourceView_Release(overlayGuard.final);
    if(overlayGuard.counts)ID3D11Texture2D_Release(overlayGuard.counts);
    if(overlayGuard.out)ID3D11UnorderedAccessView_Release(overlayGuard.out);
    for(int i=0;i<4;i++)if(overlayGuard.read[i])ID3D11Texture2D_Release(overlayGuard.read[i]);
    memset(&overlayGuard,0,sizeof overlayGuard);overlayGuard.disabled=1;
    if(g_log)g_log("World 23 overlay detection unavailable, keeping normal FG");
    return 0;
}
static int overlay_supported(void){
    return g_world_filter && g_sh && g_sr && g_ui_rtv && g_sh->fg_frames &&
        (g_sh->helper_caps&FGB_CAP_OVERLAY) && (g_sh->helper_caps&FGB_CAP_SNAPSHOT);
}
static void overlay_sample(ID3D11ShaderResourceView *scene){
    unsigned slot=g_n%4;
    if(!scene || !g_hud_done || g_hud_post || !overlay_supported()){overlay_drop();return;}
    if(overlayGuard.pending[slot] || !overlay_init())return;
    WorldBindings b;
    world_begin(&b);
    ID3D11ShaderResourceView *in[3]={scene,overlayGuard.layer,overlayGuard.final};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,3,in);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&overlayGuard.out,NULL);
    ID3D11DeviceContext_CSSetShader(g_ctx,overlayGuard.cs,NULL,0);
    ID3D11DeviceContext_Dispatch(g_ctx,1,1,1);
    world_end(&b);
    ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)overlayGuard.read[slot],(ID3D11Resource*)overlayGuard.counts);
    overlayGuard.frame[slot]=g_n;overlayGuard.pending[slot]=1;
}
static int overlay_poll(void){
    if(!overlay_supported()){overlay_drop();return 0;}
    OverlayPolicy *s=&overlayGuard.policy;
    unsigned before=s->active;
    for(unsigned i=0;i<4;i++){
        unsigned j=(g_n+i)%4;
        if(!overlayGuard.pending[j])continue;
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr=ID3D11DeviceContext_Map(g_ctx,(ID3D11Resource*)overlayGuard.read[j],0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
        if(hr==DXGI_ERROR_WAS_STILL_DRAWING)continue;
        overlayGuard.pending[j]=0;
        if(FAILED(hr))continue;
        unsigned v[7];memcpy(v,m.pData,sizeof v);
        ID3D11DeviceContext_Unmap(g_ctx,(ID3D11Resource*)overlayGuard.read[j],0);
        if(g_n-overlayGuard.frame[j]<=4)overlay_vote(s,overlayGuard.frame[j],v);
    }
    if(s->observed && g_n-s->stamp>4)overlay_drop();
    if(before!=s->active){
        g_reset_next=1;
        if(g_log && (++overlayGuard.toggles<32 || overlayGuard.toggles%100==0))
            g_log("World 23 overlay %s at frame %u: opaque %u/256, changed %u, center %u/64",
                s->active?"suspends FG":"resumes FG",g_n,s->coverage,s->changed,s->center);
    }
    return s->active;
}
