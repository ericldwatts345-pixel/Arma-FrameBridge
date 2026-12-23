#pragma once
#include "shaders/foreground_motion.h"

static struct {
    ID3D11ShaderResourceView *view,*seed;
    ID3D11UnorderedAccessView *out,*scratch;
    ID3D11ComputeShader *cs,*verify;
    int failed,valid;
    unsigned frame;
} hand;

static int hand_init(pD3DCompile comp) {
    if(hand.cs || hand.failed)return hand.cs!=NULL;
    D3D11_TEXTURE2D_DESC d={(g_w+15)/16,(g_h+15)/16,1,1,DXGI_FORMAT_R16G16B16A16_FLOAT,
        {1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS|D3D11_BIND_SHADER_RESOURCE,0,0};
    ID3D11Texture2D *tmp=NULL;
    ID3DBlob *code=NULL,*err=NULL,*verify=NULL;
    int ok=comp && SUCCEEDED(comp(hand_src,strlen(hand_src),"foreground",NULL,NULL,"cs","cs_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&err)) &&
        SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&tmp)) &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)tmp,NULL,&hand.view)) &&
        SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)tmp,NULL,&hand.out)) &&
        SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(code),ID3D10Blob_GetBufferSize(code),NULL,&hand.cs));
    if(tmp)ID3D11Texture2D_Release(tmp);
    tmp=NULL;
    if(ok && err){ID3D10Blob_Release(err);err=NULL;}
    ok=ok && SUCCEEDED(comp(hand_src,strlen(hand_src),"foreground",NULL,NULL,"verify","cs_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&verify,&err)) &&
        SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&tmp)) &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)tmp,NULL,&hand.seed)) &&
        SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)tmp,NULL,&hand.scratch)) &&
        SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(verify),ID3D10Blob_GetBufferSize(verify),NULL,&hand.verify));
    if(tmp)ID3D11Texture2D_Release(tmp);
    if(verify)ID3D10Blob_Release(verify);
    if(code)ID3D10Blob_Release(code);
    if(!ok){
        if(hand.view)ID3D11ShaderResourceView_Release(hand.view);
        if(hand.out)ID3D11UnorderedAccessView_Release(hand.out);
        if(hand.cs)ID3D11ComputeShader_Release(hand.cs);
        if(hand.seed)ID3D11ShaderResourceView_Release(hand.seed);
        if(hand.scratch)ID3D11UnorderedAccessView_Release(hand.scratch);
        memset(&hand,0,sizeof hand);
        hand.failed=1;
    }
    if(g_log)g_log("World 24 foreground geometry %s%s",ok?"ready":"unavailable, keeping redraw tracking ",
        !ok && err?(const char*)ID3D10Blob_GetBufferPointer(err):"");
    if(err)ID3D10Blob_Release(err);
    return ok;
}

// Inside the camera pass's saved CS state. The consumer replaces t0..t2,
// b0 and the shader. Unbind u0 before reading the field.
static ID3D11ShaderResourceView *hand_estimate(UINT w,UINT h) {
    if(!hand.cs || !prior_depth_srv || !prior_valid || !world_range.lo ||
       g_reset_next || discontinuity || w!=g_w || h!=g_h)return NULL;
    ID3D11ShaderResourceView *z[2]={g_dcopy_srv,prior_depth_srv};
    ID3D11UnorderedAccessView *none=NULL;
    ID3D11DeviceContext_CSSetShader(g_ctx,hand.cs,NULL,0);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx,0,1,&g_cb);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,2,z);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&hand.scratch,NULL);
    ID3D11DeviceContext_Dispatch(g_ctx,(w+15)/16,(h+15)/16,1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&hand.out,NULL);
    ID3D11DeviceContext_CSSetShader(g_ctx,hand.verify,NULL,0);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,2,1,&hand.seed);
    ID3D11DeviceContext_Dispatch(g_ctx,(w+15)/16,(h+15)/16,1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&none,NULL);
    hand.frame=g_n;hand.valid=1;
    return hand.view;
}
