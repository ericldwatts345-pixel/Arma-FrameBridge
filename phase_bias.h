#pragma once
#include "shaders/phase_bias.h"

static struct {
    ID3D11ShaderResourceView *in[2];
    ID3D11UnorderedAccessView *out[2];
    ID3D11ComputeShader *cs[2];
    int failed;
} phase;

static int phase_init(pD3DCompile compile){
    if(phase.failed || phase.cs[1])return !phase.failed;
    for(int i=0;i<2;i++){
        const char *s=i?phase_reduce:phase_patches;
        ID3DBlob *code=NULL,*errors=NULL;
        ID3D11Texture2D *texture=NULL;
        D3D11_TEXTURE2D_DESC d={i?4u:16u,i?4u:576u,1,1,DXGI_FORMAT_R16G16B16A16_FLOAT,
            {1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS,0,0};
        int ok=compile && SUCCEEDED(compile(s,strlen(s),"phase",NULL,NULL,"cs","cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors)) &&
            SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&texture)) &&
            SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)texture,NULL,&phase.in[i])) &&
            SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)texture,NULL,&phase.out[i])) &&
            SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(code),
                ID3D10Blob_GetBufferSize(code),NULL,&phase.cs[i]));
        if(texture)ID3D11Texture2D_Release(texture);
        if(code)ID3D10Blob_Release(code);
        if(!ok && g_log)g_log("World 24 phase calibration unavailable %s",errors?(const char*)ID3D10Blob_GetBufferPointer(errors):"");
        if(errors)ID3D10Blob_Release(errors);
        if(!ok){
            for(int k=0;k<=i;k++){
                if(phase.in[k])ID3D11ShaderResourceView_Release(phase.in[k]);
                if(phase.out[k])ID3D11UnorderedAccessView_Release(phase.out[k]);
                if(phase.cs[k])ID3D11ComputeShader_Release(phase.cs[k]);
            }
            memset(&phase,0,sizeof phase);phase.failed=1;return 0;
        }
    }
    if(g_log)g_log("World 24 phase calibration ready");
    return 1;
}

// Uses only the slots saved for the surrounding recovery dispatch.
static ID3D11ShaderResourceView *phase_measure(void){
    if(!phase.cs[1] || g_w<256 || g_h<144)return NULL;
    ID3D11UnorderedAccessView *none=NULL;
    ID3D11ShaderResourceView *inputs[]={g_srout_srv[g_n%2],g_scene_srv,g_dcopy_srv};
    for(int i=0;i<2;i++){
        ID3D11DeviceContext_CSSetShader(g_ctx,phase.cs[i],NULL,0);
        ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,i?1:3,i?phase.in:inputs);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&phase.out[i],NULL);
        ID3D11DeviceContext_Dispatch(g_ctx,i?1:32,i?1:18,1);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&none,NULL);
    }
    return phase.in[1];
}
