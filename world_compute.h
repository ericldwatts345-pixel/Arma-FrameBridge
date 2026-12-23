#pragma once
// Resolve a fixed shader lazily. A driver that rejects an embedded blob
// gets one fresh source compilation before this optional pass is disabled.
static int world_compute(const char *name,const char *src,const char *entry,UINT flags,ID3D11ComputeShader **cs){
    for(unsigned attempt=0;attempt<2;attempt++){
        pD3DCompile comp=attempt?fgb_compiler():fgb_compile;
        if(!comp)return 0;
        ID3DBlob *b=NULL,*err=NULL;
        HRESULT hr=comp(src,strlen(src),name,NULL,NULL,entry,"cs_5_0",flags,0,&b,&err);
        if(err){
            if(g_log)g_log("World 24 %s shader %s",name,(char*)ID3D10Blob_GetBufferPointer(err));
            ID3D10Blob_Release(err);
        }
        if(FAILED(hr) || !b){if(b)ID3D10Blob_Release(b);return 0;}
        hr=ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(b),ID3D10Blob_GetBufferSize(b),NULL,cs);
        ID3D10Blob_Release(b);
        if(SUCCEEDED(hr) && *cs)return 1;
#ifndef WORLD_EMBEDDED
        break;
#else
        if(g_log && !attempt)g_log("World 24 %s using source fallback",name);
#endif
    }
    return 0;
}
