#pragma once

// These native World passes are large enough to stall the first scene.
// Compile them as part of the Windows build. Direct single-file builds
// and unsupported blobs retain the exact same HLSL source path.
#if defined(WORLD_EMBEDDED) || defined(WORLD_GENERATOR)
static unsigned world_source_id(const char *s){
    unsigned value=0;
    for(;*s;s++)value=33u*value+(unsigned char)*s;
    return value;
}
#endif
#ifdef WORLD_EMBEDDED
#include "build/world_programs.h"
static unsigned world_binary_hits;
#endif

static int world_compute(const char *name,const char *src,const char *entry,UINT flags,ID3D11ComputeShader **cs){
#ifdef WORLD_EMBEDDED
    for(unsigned i=0;i<_countof(world_programs);i++){
        const WorldProgram *p=&world_programs[i];
        if(flags!=p->flags || strcmp(name,p->name) || strcmp(entry,p->entry) || world_source_id(src)!=p->id)continue;
        if(SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev,p->bytes,p->length,NULL,cs))){
            world_binary_hits++;
            return 1;
        }
        break;
    }
    if(g_log)g_log("World 23 %s using source fallback",name);
#endif
    HMODULE lib=GetModuleHandleW(L"d3dcompiler_47.dll");
    pD3DCompile comp=lib?(pD3DCompile)(void*)GetProcAddress(lib,"D3DCompile"):NULL;
    ID3DBlob *b=NULL,*err=NULL;
    HRESULT hr=comp?comp(src,strlen(src),name,NULL,NULL,entry,"cs_5_0",flags,0,&b,&err):E_FAIL;
    if(err){
        if(g_log)g_log("World 23 %s shader %s",name,(char*)ID3D10Blob_GetBufferPointer(err));
        ID3D10Blob_Release(err);
    }
    if(SUCCEEDED(hr) && b)hr=ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(b),ID3D10Blob_GetBufferSize(b),NULL,cs);
    if(b)ID3D10Blob_Release(b);
    return SUCCEEDED(hr) && *cs;
}
