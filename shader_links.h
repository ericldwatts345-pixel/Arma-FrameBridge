#pragma once
#include <d3d11.h>
// Shader references are owned by the caller. Holds the matching dynamic
// class instances as a single unit for the duration of one replay.
typedef struct {
    ID3D11ClassInstance *vs[256],*ps[256],*gs[256],*hs[256],*ds[256];
    UINT nvs,nps,ngs,nhs,nds;
} ShaderLinks;
#define GET_LINKS(ctx,stage,name) do { \
    links.n##name=_countof(links.name); \
    (ctx)->lpVtbl->stage##GetShader((ctx),&name,links.name,&links.n##name); \
}while(0)
#define LINKS(name) (links.n##name?links.name:NULL),links.n##name
#define DROP_LINKS(name) do{ \
    for(UINT k_=0;k_<links.n##name;k_++)if(links.name[k_])ID3D11ClassInstance_Release(links.name[k_]); \
}while(0)

// KEEP still drops UAVs overlapping a newly bound RTV. Save only the
// potentially affected prefix, preserving append/consume counters.
typedef struct { ID3D11UnorderedAccessView *u[3]; UINT start,end; } OutputPrefix;
static inline OutputPrefix save_outputs(ID3D11DeviceContext *c,ID3D11RenderTargetView **rtv,UINT end){
    OutputPrefix x={{0},0,end};
    for(UINT i=0;i<8;i++)if(rtv[i])x.start=i+1;
    if(x.start<end)c->lpVtbl->OMGetRenderTargetsAndUnorderedAccessViews(c,0,NULL,NULL,x.start,end-x.start,&x.u[x.start]);
    return x;
}
static inline void restore_outputs(ID3D11DeviceContext *c,OutputPrefix *x){
    if(x->start>=x->end)return;
    int changed=0;
    for(UINT i=x->start;i<x->end;i++)if(x->u[i])changed=1;
    if(changed)c->lpVtbl->OMSetRenderTargetsAndUnorderedAccessViews(c,D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL,
        NULL,NULL,x->start,x->end-x->start,&x->u[x->start],NULL);
    for(UINT i=x->start;i<x->end;i++)if(x->u[i])ID3D11UnorderedAccessView_Release(x->u[i]);
}
