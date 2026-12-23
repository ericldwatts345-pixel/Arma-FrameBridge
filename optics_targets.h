#pragma once
// Render-space and display-space attachments have different consumers.
// The four lens results retain float blending. Only the two known
// constant substitutions use UNORM. They keep the full input rectangle
// for shaders using Load, GetDimensions, or non-clamping samplers.
enum { RENDER_WHITE,RENDER_BLACK,OUTPUT_WHITE,OUTPUT_BLACK,LENS_PASSES };
typedef struct {
    ID3D11Texture2D *color,*depth;
    ID3D11RenderTargetView *rtv;
    ID3D11ShaderResourceView *read,*depthRead;
    ID3D11DepthStencilView *dsv;
} OpticAttachment;
typedef struct { UINT w,h,ow,oh;int ready; } OpticSize;
static OpticAttachment gun[2],lens_out[LENS_PASSES],lens_in[2];
static OpticSize gun_size,lens_size;
static unsigned optic_allocations,optic_failures;

static void release_attachments(OpticAttachment *a,int n){
    for(int i=0;i<n;i++){
#define ODROP(f) if(a[i].f)IUnknown_Release((IUnknown*)a[i].f)
        ODROP(dsv);ODROP(depthRead);ODROP(depth);ODROP(rtv);ODROP(read);ODROP(color);
#undef ODROP
        a[i]=(OpticAttachment){0};
    }
}
static void optics_release(void){
    release_attachments(gun,2);release_attachments(lens_in,2);release_attachments(lens_out,LENS_PASSES);
    gun_size=lens_size=(OpticSize){0};
}
static int optic_target(OpticAttachment *a,UINT w,UINT h,DXGI_FORMAT format,int depth){
    D3D11_TEXTURE2D_DESC d={w,h,1,1,format,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE,0,0};
    if(FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&a->color)) ||
       FAILED(ID3D11Device_CreateRenderTargetView(g_dev,(ID3D11Resource*)a->color,NULL,&a->rtv)) ||
       FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)a->color,NULL,&a->read)))return 0;
    if(!depth)return 1;
    d.Format=DXGI_FORMAT_R24G8_TYPELESS;d.BindFlags=D3D11_BIND_DEPTH_STENCIL|D3D11_BIND_SHADER_RESOURCE;
    D3D11_DEPTH_STENCIL_VIEW_DESC dv={DXGI_FORMAT_D24_UNORM_S8_UINT,D3D11_DSV_DIMENSION_TEXTURE2D,0,{{0}}};
    D3D11_SHADER_RESOURCE_VIEW_DESC sv={DXGI_FORMAT_R24_UNORM_X8_TYPELESS,D3D11_SRV_DIMENSION_TEXTURE2D,.Texture2D={0,1}};
    return SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&a->depth)) &&
        SUCCEEDED(ID3D11Device_CreateDepthStencilView(g_dev,(ID3D11Resource*)a->depth,&dv,&a->dsv)) &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)a->depth,&sv,&a->depthRead));
}
static int optics_match(const OpticSize *s){
    return s->w==g_rw && s->h==g_rh && s->ow==g_live_w && s->oh==g_live_h;
}
static int optics_prepare(int lens){
    OpticSize *s=lens?&lens_size:&gun_size;
    if(optics_match(s))return s->ready;
    if(!g_rw || !g_rh || g_rw>g_live_w || g_rh>g_live_h)return 0;
    OpticAttachment *out=lens?lens_out:gun;
    int count=lens?LENS_PASSES:2;
    // Keep compatible display attachments across a Sampling change.
    int reuse=s->ready && s->ow==g_live_w && s->oh==g_live_h;
    *s=(OpticSize){g_rw,g_rh,g_live_w,g_live_h,0};
    release_attachments(out,reuse?count/2:count);
    if(lens)release_attachments(lens_in,2);
    optic_allocations++;
    for(int i=0;i<(reuse?count/2:count);i++){
        int display=i>=count/2;
        if(!optic_target(&out[i],display?g_live_w:g_rw,display?g_live_h:g_rh,
             lens?DXGI_FORMAT_R32G32B32A32_FLOAT:DXGI_FORMAT_R16G16B16A16_FLOAT,!lens))goto failed;
    }
    if(lens){
        for(int i=0;i<2;i++){
            if(!optic_target(lens_in+i,g_rw,g_rh,DXGI_FORMAT_R8G8B8A8_UNORM,0)){
                release_attachments(lens_in+i,1);
                if(!optic_target(lens_in+i,g_rw,g_rh,DXGI_FORMAT_R32G32B32A32_FLOAT,0))goto failed;
            }
            float v=i?0.f:1.f;
            const FLOAT rgba[4]={v,v,v,1};
            ID3D11DeviceContext_ClearRenderTargetView(g_ctx,lens_in[i].rtv,rgba);
            ID3D11RenderTargetView_Release(lens_in[i].rtv);lens_in[i].rtv=NULL;
        }
    }
    s->ready=1;
    g_log("optics: %s active at %ux%u and %ux%u",lens?"lens":"weapon",g_rw,g_rh,g_live_w,g_live_h);
    return 1;
failed:
    release_attachments(out,count);
    if(lens)release_attachments(lens_in,2);
    optic_failures++;
    g_log("optics: %s unavailable at %ux%u and %ux%u",lens?"lens":"weapon",g_rw,g_rh,g_live_w,g_live_h);
    return 0;
}
