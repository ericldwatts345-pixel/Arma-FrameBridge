#pragma once
#include <windows.h>
#include <wchar.h>
#include <stdarg.h>
// All callers supply the destination capacity in wide characters. Never
// operate on a truncated path, including on CRTs that omit the terminator.
static inline int bridge_format(wchar_t *out,size_t count,const wchar_t *fmt,...){
    if(!out || !count)return 0;
    va_list args;
    va_start(args,fmt);
    int n=vswprintf(out,count,fmt,args);
    va_end(args);
    if(n<0 || (size_t)n>=count){out[0]=0;return 0;}
    return 1;
}
#define BRIDGE_PATH(dst,...) bridge_format((dst),sizeof(dst)/sizeof((dst)[0]),__VA_ARGS__)

static inline int bridge_module_path(HMODULE module,wchar_t *out,DWORD capacity){
    if(!out || !capacity)return 0;
    DWORD n=GetModuleFileNameW(module,out,capacity);
    if(!n || n>=capacity || out[n]){out[0]=0;return 0;}
    return 1;
}
#define BRIDGE_MODULE(module,dst) bridge_module_path((module),(dst),(DWORD)_countof(dst))
