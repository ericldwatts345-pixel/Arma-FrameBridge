#pragma once
#include <d3dcompiler.h>
#include <stdint.h>
#include <string.h>
// Identity of a fixed source, including expanded layout constants. Used for
// cache invalidation only. Programs with external defines never use a blob.
static inline uint64_t world_source_id(const void *source,size_t bytes){
    const unsigned char *p=source;
    uint64_t value=bytes;
    for(size_t i=0;i<bytes;i++)value=33u*value+p[i];
    return value;
}
HRESULT WINAPI fgb_compile(const void *,SIZE_T,const char *,const D3D_SHADER_MACRO *,ID3DInclude *,
                           const char *,const char *,UINT,UINT,ID3DBlob **,ID3DBlob **);
pD3DCompile fgb_compiler(void);
typedef struct {LONG hits,misses;} ProgramCounts;
ProgramCounts fgb_program_counts(void);
