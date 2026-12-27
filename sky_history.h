#pragma once
#include "shaders/sky_history.h"

static struct {
    ID3D11ShaderResourceView *read[2];
    ID3D11UnorderedAccessView *write[2];
    int failed,valid;
    unsigned frame;
} sky;

static int sky_init(void) {
    if(sky.failed || sky.write[1])return !sky.failed;
    D3D11_TEXTURE2D_DESC d={g_w,g_h,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS,0,0};
    for(int i=0;i<2;i++){
        ID3D11Texture2D *t=NULL;
        int ok=SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&t)) &&
               SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)t,NULL,&sky.read[i])) &&
               SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)t,NULL,&sky.write[i]));
        if(t)ID3D11Texture2D_Release(t);
        if(!ok){
            for(int j=0;j<=i;j++){
                if(sky.read[j])ID3D11ShaderResourceView_Release(sky.read[j]);
                if(sky.write[j])ID3D11UnorderedAccessView_Release(sky.write[j]);
                sky.read[j]=NULL;sky.write[j]=NULL;
            }
            sky.failed=1;
            if(g_log)g_log("World 24 sky history unavailable, retaining spatial recovery");
            return 0;
        }
    }
    if(g_log)g_log("World 24 sky history active at %ux%u",g_w,g_h);
    return 1;
}
