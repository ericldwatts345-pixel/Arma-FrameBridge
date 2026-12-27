// The compartment is drawn through the foreground projection. Select it
// from this frame's raster on the GPU. The optional asynchronous sample
// only stabilizes the helper camera after two consecutive enclosed frames.
#include "../shaders/cabin.h"
enum { CABIN_SLOTS=4 };
static struct {
    ID3D11ComputeShader *detect,*solve,*choose;
    ID3D11ShaderResourceView *gate,*candidates,*pose;
    ID3D11UnorderedAccessView *mark,*fits,*write;
    ID3D11Texture2D *sample[CABIN_SLOTS];
    unsigned stamp[CABIN_SLOTS],last,delayed,expired;
    unsigned frame,streak,observed,solved,stationary,missed,stable;
    unsigned checked,zoomed,lens;
    int disabled,valid,queued,relative,enter;
} cabin;

static void cabin_release(void){
    FGB_DROP(cabin.detect); FGB_DROP(cabin.solve); FGB_DROP(cabin.choose);
    FGB_DROP(cabin.gate); FGB_DROP(cabin.candidates); FGB_DROP(cabin.pose);
    FGB_DROP(cabin.mark); FGB_DROP(cabin.fits); FGB_DROP(cabin.write);
    for(unsigned i=0;i<CABIN_SLOTS;i++)FGB_DROP(cabin.sample[i]);
    memset(&cabin,0,sizeof cabin);
}
static int cabin_init(void){
    if(cabin.disabled || cabin.pose)return !cabin.disabled;
    DXGI_FORMAT fmt=DXGI_FORMAT_R32G32B32A32_FLOAT;
    UINT fast=D3DCOMPILE_OPTIMIZATION_LEVEL3;
    if(!world_compute("cabin-detect",cabin_src,"detect",fast,&cabin.detect) ||
       !world_compute("cabin-solve",cabin_src,"solve",fast,&cabin.solve) ||
       !world_compute("cabin-choose",cabin_src,"choose",fast,&cabin.choose) ||
       !world_surface(1,1,fmt,&cabin.gate,&cabin.mark) ||
       !world_surface(3,8,fmt,&cabin.candidates,&cabin.fits) ||
       !world_surface(4,1,fmt,&cabin.pose,&cabin.write)){
        cabin_release();cabin.disabled=1;
        if(g_log)g_log("World 24 interior motion unavailable, keeping foreground replay");
        return 0;
    }
    D3D11_TEXTURE2D_DESC d={4,1,1,1,fmt,{1,0},D3D11_USAGE_STAGING,0,D3D11_CPU_ACCESS_READ,0};
    for(unsigned i=0;i<CABIN_SLOTS;i++){
        if(FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&cabin.sample[i]))){
            for(unsigned j=0;j<i;j++)FGB_DROP(cabin.sample[j]);
            break;
        }
    }
    if(g_log)g_log("World 24 interior pose ready, camera feedback %s",cabin.sample[0]?"on":"off");
    return 1;
}
static ID3D11ShaderResourceView *cabin_pose(void){
    return cabin.valid && cabin.frame==g_n?cabin.pose:NULL;
}
// A driver can keep the latest copy busy every single frame. Consume
// completed observations in order, without overwriting an unread copy
// or waiting on the render thread. Only the *mode* crosses frames. All
// vectors, occlusion tests and UI decisions still use this frame's pose.
static void cabin_observe(unsigned frame,const float *v){
    if(v[0]<=.5f){cabin.streak=0;return;}
    cabin.streak=cabin.streak && cabin.last+1==frame?cabin.streak+1:1;
    cabin.last=frame;
    cabin.observed++;
    cabin.delayed+=g_n-frame>1;
    if(v[1]>.5f){
        cabin.solved++;
        cabin.stationary+=v[4]==1 && v[9]==1 && v[14]==1 && v[7]==0 && v[11]==0 && v[15]==0;
    }
    if(g_log && (cabin.observed<4 || !(cabin.observed%480)))
        g_log("World 24 interiors %u, solved %u, still %u, relative camera %u, delayed %u, expired %u, last depth agreement %.1f%%, near %.1f%%, zoom %u",
            cabin.observed,cabin.solved,cabin.stationary,cabin.stable,cabin.delayed,cabin.expired,100.f*v[2],100.f*v[3],cabin.zoomed);
}
static void cabin_poll(void){
    int live=cabin.valid && cabin.frame+1==g_n && g_world_filter && g_have_prev &&
        (!g_sr || (g_rw==g_w && g_rh==g_h)) && world_range.lo>.010f && world_range.lo<.012f;
    if(!live){cabin.queued=0;cabin.streak=0;}
    for(unsigned k=0;cabin.queued && k<CABIN_SLOTS;k++){
        unsigned i=(g_n+k)%CABIN_SLOTS;
        if(!(cabin.queued&(1<<i)))continue;
        unsigned age=g_n-cabin.stamp[i];
        if(!age)continue;
        if(age>CABIN_SLOTS){cabin.queued&=~(1<<i);cabin.expired++;continue;}
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr=ID3D11DeviceContext_Map(g_ctx,(ID3D11Resource*)cabin.sample[i],0,
            D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
        if(hr==DXGI_ERROR_WAS_STILL_DRAWING){cabin.missed++;break;}
        cabin.queued&=~(1<<i);
        if(FAILED(hr)){cabin.expired++;continue;}
        float v[16];memcpy(v,m.pData,sizeof v);
        ID3D11DeviceContext_Unmap(g_ctx,(ID3D11Resource*)cabin.sample[i],0);
        cabin_observe(cabin.stamp[i],v);
    }
    if(g_n-cabin.last>CABIN_SLOTS)cabin.streak=0;
    int relative=cabin.streak>=2;
    // A change of projection invalidates the vendor history. Entering a
    // confirmed cabin still has two valid raster depths for registration.
    cabin.enter=relative && !cabin.relative;
    if(!relative && cabin.relative)g_reset_next=1;
    cabin.relative=relative;
}
static int cabin_camera(void){return cabin.relative;}
// The jittered replay is still required to confirm current coverage.
// Once the compartment is stable the second full reconstruction of every
// near mesh is redundant. Keep the first one available even on a sudden
// exit so we can never display a stale weapon or the last cabin.
int fgb_share_near_replay(void){
    return cabin.relative && cabin.valid && cabin.frame+1==g_n && cabin.streak>=5 &&
        g_world_filter && g_sr && g_rw==g_w && g_rh==g_h && !g_reset_next &&
        g_lr_frame+1!=g_n && g_have_prev;
}
// For a confirmed compartment, all motion is already in the per-pixel
// vectors. Represent it as a moving scene at a fixed origin. This prevents
// the exterior's translations and clip-plane jumps being applied again.
static void cabin_view(void){
    if(!cabin.relative)return;
    if(cabin.enter)g_reset_next=1;
    if(!cabin_pose()){g_reset_next=1;return;}
    float *vp=(float*)g_sh->vp,*prev=(float*)g_sh->prev_vp;
    float sx=hypotf(hypotf(vp[0],vp[1]),vp[2]);
    float sy=hypotf(hypotf(vp[4],vp[5]),vp[6]);
    if(!(sx>.25f && sx<8 && sy>.25f && sy<16))return;
    float local[16]={sx,0,0,0, 0,sy,0,0, 0,0,1.00007f,-.0700049f, 0,0,1,0};
    memcpy(vp,local,sizeof local);memcpy(prev,local,sizeof local);
    cabin.stable++;
}
// scene_color has saved all affected compute bindings. The whole solve
// uses 29 float4 texels. Dispatches other than detection exit immediately
// for ordinary views. Only the summary and fitted pose are sampled later.
static ID3D11ShaderResourceView *cabin_fit(void){
    cabin.valid=0;
    // Vehicle and third-person FOVs can leave the zoom hint set for an
    // entire ride. Only a real lens redraw preempts the depth test.
    cabin.lens+=g_lr_frame==g_n;
    if(!g_gl_in[0] || !g_gl_in[2] || !prior_depth_srv || g_lr_frame==g_n ||
       !(world_range.lo>.010f && world_range.lo<.012f) || !cabin_init())return NULL;
    cabin.zoomed+=!!g_scoped;
    if(!(++cabin.checked%4096) && g_log)
        g_log("World 24 cabin checks %u, zoom %u, lens excluded %u, detected %u, feedback busy %u",
            cabin.checked,cabin.zoomed,cabin.lens,cabin.observed,cabin.missed);
    ID3D11ShaderResourceView *in[5]={g_dcopy_srv,prior_valid?prior_depth_srv:NULL,g_gl_in[0],NULL,NULL};
    ID3D11UnorderedAccessView *none=NULL;
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx,0,1,&g_cb);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,5,in);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&cabin.mark,NULL);
    ID3D11DeviceContext_CSSetShader(g_ctx,cabin.detect,NULL,0);
    ID3D11DeviceContext_Dispatch(g_ctx,1,1,1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&cabin.fits,NULL);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,3,1,&cabin.gate);
    ID3D11DeviceContext_CSSetShader(g_ctx,cabin.solve,NULL,0);
    ID3D11DeviceContext_Dispatch(g_ctx,8,1,1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&cabin.write,NULL);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,4,1,&cabin.candidates);
    ID3D11DeviceContext_CSSetShader(g_ctx,cabin.choose,NULL,0);
    ID3D11DeviceContext_Dispatch(g_ctx,1,1,1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&none,NULL);
    unsigned slot=g_n%CABIN_SLOTS;
    if(cabin.sample[slot] && !(cabin.queued&(1<<slot))){
        ID3D11Resource *src=NULL;
        ID3D11ShaderResourceView_GetResource(cabin.pose,&src);
        ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)cabin.sample[slot],src);
        ID3D11Resource_Release(src);
        cabin.stamp[slot]=g_n;
        cabin.queued|=1<<slot;
    }
    cabin.frame=g_n;cabin.valid=1;
    return cabin.pose;
}
