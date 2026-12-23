#pragma once
#include "version.h"
// Pin the file being checked through process creation and all replacements.
// A second, older helper may speak the same wire protocol but lack fixes.
static HANDLE pair_open(const wchar_t *path,void (*log)(const char*,...)){
    HANDLE h=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    if(h==INVALID_HANDLE_VALUE){
        log("frame bridge: helper64.exe missing or inaccessible (%lu). Extract the entire %s package, including FrameBridge.",GetLastError(),MOD_VERSION);
        return NULL;
    }
    HMODULE v=LoadLibraryExW(L"version.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    int ok=0,wire=-1,helper=0;
    if(v){
        DWORD (WINAPI *size)(LPCWSTR,LPDWORD)=(void*)GetProcAddress(v,"GetFileVersionInfoSizeW");
        BOOL (WINAPI *get)(LPCWSTR,DWORD,DWORD,LPVOID)=(void*)GetProcAddress(v,"GetFileVersionInfoW");
        BOOL (WINAPI *query)(LPCVOID,LPCWSTR,LPVOID*,PUINT)=(void*)GetProcAddress(v,"VerQueryValueW");
        DWORD unused=0,len=size?size(path,&unused):0;
        void *data=len && len<=1024*1024?malloc(len):NULL,*value=NULL;
        UINT chars=0;
        if(data && get && query && get(path,0,len,data)){
#define FIELD(key,expected) (query(data,L"\\StringFileInfo\\040904B0\\" key,&value,&chars) && \
        value && chars>=_countof(expected) && !wmemcmp(value,expected,_countof(expected)))
            static const wchar_t file[]=L"helper64.exe",version[]=L"" MOD_VERSION,proto[]=L"" FGB_PROTO_STR;
            helper=FIELD(L"OriginalFilename",file);
            ok=helper && FIELD(L"FileVersion",version);
            if(query(data,L"\\StringFileInfo\\040904B0\\BridgeProtocol",&value,&chars))
                wire=value && chars>=_countof(proto) && !wmemcmp(value,proto,_countof(proto));
#undef FIELD
        }
        free(data);
        FreeLibrary(v);
    }
    if(ok && wire==1)return h;
    CloseHandle(h);
    const char *reason=!helper?"not a versioned helper64.exe":!wire?"protocol mismatch":
        wire<0?"legacy helper (protocol not declared)":"different package revision";
    log("frame bridge: %s. Restore dinput8.dll and FrameBridge together from %s (protocol %u).",reason,MOD_VERSION,FGB_PROTO);
    return NULL;
}
