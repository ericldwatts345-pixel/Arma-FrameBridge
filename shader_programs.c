// One module-wide catalog, shared by every D3D11 stage and the panel.
#define COBJMACROS
#include <windows.h>
#include <stdio.h>
#include "shader_programs.h"

static INIT_ONCE compiler_once=INIT_ONCE_STATIC_INIT;
static pD3DCompile compiler;
static LONG hits,misses;
static BOOL CALLBACK load_compiler(PINIT_ONCE once,PVOID param,PVOID *ctx){
    (void)once;(void)param;(void)ctx;
    // A single process-lifetime reference, acquired only for source fallback.
    HMODULE h=LoadLibraryExW(L"d3dcompiler_47.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(h)compiler=(pD3DCompile)(void*)GetProcAddress(h,"D3DCompile");
    if(h && !compiler)FreeLibrary(h);
    return TRUE;
}
pD3DCompile fgb_compiler(void){
    InitOnceExecuteOnce(&compiler_once,load_compiler,NULL,NULL);
    return compiler;
}
ProgramCounts fgb_program_counts(void){
    return (ProgramCounts){InterlockedCompareExchange(&hits,0,0),InterlockedCompareExchange(&misses,0,0)};
}
#ifdef WORLD_EMBEDDED
// D3D11 accepts immutable bytecode. Keep a permanent reference per program
// and hand the existing stage constructors borrowed data via ID3DBlob.
typedef struct {
    ID3DBlob iface;
    LONG refs;
    const BYTE *bytes;
    SIZE_T length;
    const char *name,*entry,*profile;
    char stage;
    UINT flags;
    uint64_t id;
} WorldProgram;
static ULONG STDMETHODCALLTYPE program_add(ID3DBlob *b){return InterlockedIncrement(&((WorldProgram*)b)->refs);}
static ULONG STDMETHODCALLTYPE program_done(ID3DBlob *b){return InterlockedDecrement(&((WorldProgram*)b)->refs);}
static HRESULT STDMETHODCALLTYPE program_query(ID3DBlob *b,REFIID iid,void **result){
    static const GUID blob={0x8ba5fb08,0x5195,0x40e2,{0xac,0x58,0x0d,0x98,0x9c,0x3a,0x01,0x02}};
    static const GUID unknown={0,0,0,{0xc0,0,0,0,0,0,0,0x46}};
    if(!result)return E_POINTER;
    *result=NULL;
    if(!IsEqualGUID(iid,&unknown) && !IsEqualGUID(iid,&blob))return E_NOINTERFACE;
    program_add(b);*result=b;return S_OK;
}
static void *STDMETHODCALLTYPE program_data(ID3DBlob *b){return (void*)((WorldProgram*)b)->bytes;}
static SIZE_T STDMETHODCALLTYPE program_size(ID3DBlob *b){return ((WorldProgram*)b)->length;}
static ID3D10BlobVtbl immutable={program_query,program_add,program_done,program_data,program_size};
#include "build/world_programs.h"
#endif
HRESULT WINAPI fgb_compile(const void *source,SIZE_T length,const char *name,const D3D_SHADER_MACRO *defines,
                           ID3DInclude *includes,const char *entry,const char *profile,UINT flags,UINT flags2,
                           ID3DBlob **blob,ID3DBlob **errors){
    if(errors)*errors=NULL;
    if(!blob)return E_POINTER;
    *blob=NULL;
    if(!source || !length || !entry || !profile)return E_INVALIDARG;
#ifdef WORLD_EMBEDDED
    if(!defines && !includes && !flags2 && name){
        uint64_t id=world_source_id(source,length);
        for(unsigned i=0;i<_countof(world_programs);i++){
            WorldProgram *p=world_programs+i;
            if(p->id!=id || p->flags!=flags || p->stage!=profile[0] || strcmp(p->profile,profile) ||
               strcmp(p->name,name) || strcmp(p->entry,entry))continue;
            *blob=&p->iface;program_add(*blob);InterlockedIncrement(&hits);
            return S_OK;
        }
    }
#endif
    InterlockedIncrement(&misses);
    pD3DCompile api=fgb_compiler();
    if(!api)return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    ID3DBlob *msg=NULL;
    HRESULT hr=api(source,length,name,defines,includes,entry,profile,flags,flags2,blob,errors?errors:&msg);
    if(msg){
        if(FAILED(hr))OutputDebugStringA((LPCSTR)ID3D10Blob_GetBufferPointer(msg));
        ID3D10Blob_Release(msg);
    }
    return hr;
}
