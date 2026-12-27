#include "../shaders/sight.h"
// The gun redraw gives no alpha to additive light. Match a dot or ring inside
// its housing in the finished color and keep only that light out of SR.
// The original depth and velocity still belong to the scene behind it.
static struct {
    ID3D11ComputeShader *locate,*peel;
    ID3D11ShaderResourceView *winner,*light;
    ID3D11UnorderedAccessView *select,*write;
    unsigned frame;
    int disabled,valid;
} sight;
static void sight_release(void){
    FGB_DROP(sight.locate);FGB_DROP(sight.peel);
    FGB_DROP(sight.winner);FGB_DROP(sight.select);
    FGB_DROP(sight.light);FGB_DROP(sight.write);
    memset(&sight,0,sizeof sight);
}
static int sight_target(UINT side,DXGI_FORMAT fmt,ID3D11ShaderResourceView **read,ID3D11UnorderedAccessView **write){
    D3D11_TEXTURE2D_DESC d={side,side,1,1,fmt,{1,0},D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS,0,0};
    ID3D11Texture2D *t=NULL;
    int ok=SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&t)) &&
           SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)t,NULL,read)) &&
           SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)t,NULL,write));
    FGB_DROP(t);return ok;
}
static int sight_init(void){
    if(sight.disabled || sight.peel)return !sight.disabled;
    UINT side=2*((g_h*128+1439)/1440+66);
    if(!world_compute("sight",sight_src,"locate",D3DCOMPILE_OPTIMIZATION_LEVEL3,&sight.locate) ||
       !world_compute("sight",sight_src,"peel",D3DCOMPILE_OPTIMIZATION_LEVEL3,&sight.peel) ||
       !sight_target(1,DXGI_FORMAT_R32_UINT,&sight.winner,&sight.select) ||
       !sight_target(side,DXGI_FORMAT_R8G8B8A8_UNORM,&sight.light,&sight.write)){
        sight_release();sight.disabled=1;
        if(g_log)g_log("World 24 illuminated sight pass unavailable; preserving scene");
        return 0;
    }
    if(g_log)g_log("World 24 illuminated sight separation ready, %u px layer",side);
    return 1;
}
// Inside scene_color's saved CS bindings. The input is never the output,
// including the path that uses a private UAV before copying to g_hud.
static void sight_extract(ID3D11ShaderResourceView *color,int rm){
    if(!sight_init())return;
    UINT black[4]={0};float clear[4]={0};
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_ctx,sight.select,black);
    ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g_ctx,sight.write,clear);
    ID3D11ShaderResourceView *in[]={color,g_gl_in[0],NULL};
    ID3D11ShaderResourceView *empty[3]={0};
    ID3D11UnorderedAccessView *none[4]={0};
    ID3D11UnorderedAccessView *out[]={g_gli_uav,rm?g_react_uav:NULL,sight.write,NULL};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,3,in);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,3,1,&sight.select,NULL);
    ID3D11DeviceContext_CSSetShader(g_ctx,sight.locate,NULL,0);
    ID3D11DeviceContext_Dispatch(g_ctx,32,32,1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,4,out,NULL);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,2,1,&sight.winner);
    ID3D11DeviceContext_CSSetShader(g_ctx,sight.peel,NULL,0);
    UINT radius=(g_h*26+1439)/1440,groups=(2*radius+8)/8;
    ID3D11DeviceContext_Dispatch(g_ctx,groups,groups,1);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,3,empty);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,4,none,NULL);
    sight.frame=g_n;sight.valid=1;
}
