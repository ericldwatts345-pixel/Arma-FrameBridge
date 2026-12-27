#include "shaders/rider.h"
#pragma once
#include "rotor_fit.h"

// Match close surfaces in screen space after replay and before the helper
// reads motion. Never match against a temporally reconstructed color.
typedef struct {
    ID3D11ComputeShader *cs;
    ID3D11ClassInstance *ci[D3D11_SHADER_MAX_INTERFACES];
    UINT count;
    ID3D11Buffer *cb;
    ID3D11ShaderResourceView *input[10];
    ID3D11UnorderedAccessView *output[3];
} WorldBindings;

static void world_begin(WorldBindings *b){
    b->count=_countof(b->ci);
    ID3D11DeviceContext_CSGetShader(g_ctx,&b->cs,b->ci,&b->count);
    ID3D11DeviceContext_CSGetConstantBuffers(g_ctx,0,1,&b->cb);
    ID3D11DeviceContext_CSGetShaderResources(g_ctx,0,_countof(b->input),b->input);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(g_ctx,0,_countof(b->output),b->output);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx,0,1,&g_cb);
}
static void world_end(WorldBindings *b){
    ID3D11UnorderedAccessView *none[3]={0};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,3,none,NULL);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,_countof(b->input),b->input);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,3,b->output,NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx,0,1,&b->cb);
    ID3D11DeviceContext_CSSetShader(g_ctx,b->cs,b->count?b->ci:NULL,b->count);
    if(b->cs)ID3D11ComputeShader_Release(b->cs);
    if(b->cb)ID3D11Buffer_Release(b->cb);
    for(UINT i=0;i<b->count;i++)if(b->ci[i])ID3D11ClassInstance_Release(b->ci[i]);
    for(UINT i=0;i<_countof(b->input);i++)if(b->input[i])ID3D11ShaderResourceView_Release(b->input[i]);
    for(int i=0;i<3;i++)if(b->output[i])ID3D11UnorderedAccessView_Release(b->output[i]);
}
static int world_shader(const char *src,const char *entry,ID3D11ComputeShader **cs){
    return world_compute(entry,src,entry,D3DCOMPILE_OPTIMIZATION_LEVEL3,cs);
}
static int world_surface(UINT w,UINT h,DXGI_FORMAT fmt,ID3D11ShaderResourceView **srv,ID3D11UnorderedAccessView **uav){
    D3D11_TEXTURE2D_DESC d={w,h,1,1,fmt,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS,0,0};
    ID3D11Texture2D *tex=NULL;
    int ok=SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&tex)) &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)tex,NULL,srv)) &&
        SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)tex,NULL,uav));
    if(tex)ID3D11Texture2D_Release(tex);
    return ok;
}

// 64 x 32 pilot samples and one row for the plane, ping-ponged on
// consecutive frames. No CPU readback, no extra full-resolution surfaces.
static struct {
    ID3D11ComputeShader *cs;
    ID3D11ShaderResourceView *model[2];
    ID3D11UnorderedAccessView *write[2];
    int disabled,valid;
    unsigned last;
} rotor;

static int rotor_init(void){
    if(rotor.disabled || rotor.cs)return !rotor.disabled;
    if(world_shader(rider_src,"fitRotor",&rotor.cs) &&
       world_surface(64,33,DXGI_FORMAT_R32G32B32A32_FLOAT,&rotor.model[0],&rotor.write[0]) &&
       world_surface(64,33,DXGI_FORMAT_R32G32B32A32_FLOAT,&rotor.model[1],&rotor.write[1])){
        if(g_log)g_log("World 24 rotor plane detection ready");
        return 1;
    }
    if(rotor.cs)ID3D11ComputeShader_Release(rotor.cs);
    for(int k=0;k<2;k++){
        if(rotor.model[k])ID3D11ShaderResourceView_Release(rotor.model[k]);
        if(rotor.write[k])ID3D11UnorderedAccessView_Release(rotor.write[k]);
    }
    memset(&rotor,0,sizeof rotor);rotor.disabled=1;
    if(g_log)g_log("World 24 rotor fit unavailable, retaining local separation");
    return 0;
}
static void rotor_update(void){
    unsigned i=g_n&1;
    int eligible=close_view(eye_near) && g_w>=128 && g_h>=64 && rotor_init();
    ID3D11ShaderResourceView *history=eligible && rotor.valid && rotor.last+1==g_n ? rotor.model[1-i]:NULL;
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,8,1,&history);
    if(eligible){
        ID3D11DeviceContext_CSSetShader(g_ctx,rotor.cs,NULL,0);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&rotor.write[i],NULL);
        ID3D11DeviceContext_Dispatch(g_ctx,1,1,1);
        ID3D11UnorderedAccessView *empty=NULL;
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&empty,NULL);
        ID3D11DeviceContext_CSSetShaderResources(g_ctx,8,1,&rotor.model[i]);
    }
    rotor.valid=eligible;rotor.last=g_n;
}

static struct {
    ID3D11ComputeShader *estimate,*refine;
    ID3D11Texture2D *previous;
    ID3D11ShaderResourceView *color,*field,*label,*priorLabel;
    ID3D11UnorderedAccessView *patches,*decision,*priorDecision;
    unsigned last,frame;
    int disabled,valid,active,colorReady;
    unsigned colors,omitted;
} rider;

static int rider_init(void){
    if(rider.disabled || rider.previous)return !rider.disabled;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(g_hud,&d);
    d.MiscFlags=0;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    if(!world_shader(rider_src,"estimate",&rider.estimate) ||
       !world_shader(rider_src,"refine",&rider.refine) ||
       !world_surface((g_w+15)/16,(g_h+15)/16,DXGI_FORMAT_R16G16B16A16_FLOAT,&rider.field,&rider.patches) ||
       !world_surface(g_w,g_h,DXGI_FORMAT_R8_UNORM,&rider.label,&rider.decision) ||
       !world_surface(g_w,g_h,DXGI_FORMAT_R8_UNORM,&rider.priorLabel,&rider.priorDecision) ||
       FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&rider.previous)) ||
       FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)rider.previous,NULL,&rider.color))){
        if(rider.estimate)ID3D11ComputeShader_Release(rider.estimate);
        if(rider.refine)ID3D11ComputeShader_Release(rider.refine);
        if(rider.field)ID3D11ShaderResourceView_Release(rider.field);
        if(rider.label)ID3D11ShaderResourceView_Release(rider.label);
        if(rider.priorLabel)ID3D11ShaderResourceView_Release(rider.priorLabel);
        if(rider.priorDecision)ID3D11UnorderedAccessView_Release(rider.priorDecision);
        if(rider.patches)ID3D11UnorderedAccessView_Release(rider.patches);
        if(rider.decision)ID3D11UnorderedAccessView_Release(rider.decision);
        if(rider.previous)ID3D11Texture2D_Release(rider.previous);
        memset(&rider,0,sizeof rider);rider.disabled=1;
        if(g_log)g_log("World 24 local motion unavailable, retaining geometry");
        return 0;
    }
    if(g_log)g_log("World 24 local motion ready at %ux%u",g_w,g_h);
    return 1;
}
static ID3D11ShaderResourceView *rider_labels(void){
    return rider.active && rider.frame==g_n?rider.label:NULL;
}
static void rider_frame(UINT rw,UINT rh){
    int continuous=rider.active && rider.frame+1==g_n;
    rider.active=0;
    if(cabin_camera() && cabin_pose()){
        // The foreground has a registered pose. Keep the original terrain
        // and object vectors through windows, without a second near fit.
        rider.valid=rider.colorReady=rotor.valid=0;
        return;
    }
    if(!g_world_filter || rw!=g_w || rh!=g_h || !prior_valid || !prior_depth_srv || !g_mvobj_srv ||
       !g_mv_uav || !g_dcopy_srv || !g_scene_srv || !g_cb || !scene_depth_view() || !rider_init()){
        rider.valid=rider.colorReady=0;
        return;
    }
    // Labels and motion stay continuous through distant shots. Reentering
    // a close view always needs an immediately preceding color image.
    int distant=verified_near==g_n && eye_near>=2.f;
    if(close_view(eye_near) && !rider.colorReady){
        rider.valid=rotor.valid=0;
    }
    if(rider.valid && rider.last+1==g_n && !g_reset_next && !discontinuity){
        ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)g_mvobj,(ID3D11Resource*)g_mv);
        WorldBindings b;
        world_begin(&b);
        ID3D11ShaderResourceView *swap=rider.label;
        rider.label=rider.priorLabel;rider.priorLabel=swap;
        ID3D11UnorderedAccessView *tmp=rider.decision;
        rider.decision=rider.priorDecision;rider.priorDecision=tmp;
        ID3D11ShaderResourceView *in[10]={g_scene_srv,rider.colorReady?rider.color:NULL,g_gl_d32_srv,prior_depth_srv,
            g_dcopy_srv,g_mvobj_srv,NULL,rotation_frame==g_n?rotation_srv:NULL,NULL,
            continuous?rider.priorLabel:NULL};
        ID3D11UnorderedAccessView *out[3]={rider.patches,NULL,NULL};
        ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,_countof(in),in);
        rotor_update();
        // The tile proposals are read only by the close-surface branch.
        if(close_view(eye_near)){
            ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,3,out,NULL);
            ID3D11DeviceContext_CSSetShader(g_ctx,rider.estimate,NULL,0);
            ID3D11DeviceContext_Dispatch(g_ctx,(rw+15)/16,(rh+15)/16,1);
        }
        out[0]=NULL;out[1]=g_mv_uav;out[2]=rider.decision;
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,3,out,NULL);
        if(close_view(eye_near))ID3D11DeviceContext_CSSetShaderResources(g_ctx,6,1,&rider.field);
        ID3D11DeviceContext_CSSetShader(g_ctx,rider.refine,NULL,0);
        ID3D11DeviceContext_Dispatch(g_ctx,(rw+7)/8,(rh+7)/8,1);
        world_end(&b);
        rider.frame=g_n;rider.active=1;
    }
    if(!distant){
        ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)rider.previous,(ID3D11Resource*)g_hud);
        rider.colors++;
    }else rider.omitted++;
    rider.colorReady=!distant;
    rider.last=g_n;rider.valid=1;
}
