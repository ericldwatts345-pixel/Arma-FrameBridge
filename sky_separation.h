#pragma once
#include "shaders/sky_separation.h"

static struct {
    ID3D11ShaderResourceView *in[2];
    ID3D11UnorderedAccessView *out[2];
    int disabled,valid;
    unsigned last;
} sweep;

static int sweep_init(void){
    if(sweep.disabled || sweep.in[1])return !sweep.disabled;
    for(int i=0;i<2;i++){
        if(!world_surface(g_w,g_h,DXGI_FORMAT_R8G8B8A8_UNORM,&sweep.in[i],&sweep.out[i])){
            for(int j=0;j<=i;j++){
                if(sweep.in[j])ID3D11ShaderResourceView_Release(sweep.in[j]);
                if(sweep.out[j])ID3D11UnorderedAccessView_Release(sweep.out[j]);
            }
            memset(&sweep,0,sizeof sweep);sweep.disabled=1;
            g_log("World 24 sweep history unavailable, retaining original FG scene");return 0;
        }
    }
    g_log("World 24 FG sky separation ready at %ux%u",g_w,g_h);
    return 1;
}
static ID3D11ShaderResourceView *sweep_view(void){
    return sweep.valid && sweep.last==g_n?sweep.in[g_n&1]:NULL;
}
