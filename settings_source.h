#pragma once
#include "build_mode.h"
#include "bridge_path.h"
#include "player_options.h"
typedef struct {
    wchar_t helper[MAX_PATH],runtime[MAX_PATH],path[MAX_PATH];
    char lines[4][MAX_PATH];
    PlayerOptions options;
    int packaged,read_only;
} SettingsSource;

// The shipping file always has two reserved lines, a single digit and
// one option line. Bound the entire read, reject embedded NULs, excess
// fields and truncated records, and never rewrite a malformed file.
static inline int read_choices(FILE *file,SettingsSource *s){
    char data[4*(MAX_PATH+2)+4];
    size_t n=fread(data,1,sizeof data,file);
    if(!n || ferror(file) || n==sizeof data || memchr(data,0,n))return 0;
    size_t pos=n>=3 && !memcmp(data,"\xef\xbb\xbf",3)?3:0;
    for(int i=0;i<4;i++){
        size_t begin=pos;
        while(pos<n && data[pos]!='\n' && data[pos]!='\r')pos++;
        size_t len=pos-begin;
        if(len>=MAX_PATH || (pos==n && i<2))return 0;
        if(!s->packaged || i>=2){
            memcpy(s->lines[i],data+begin,len);s->lines[i][len]=0;
        }
        if(pos<n && data[pos]=='\r')pos++;
        if(pos<n && data[pos]=='\n')pos++;
    }
    while(pos<n && strchr("\r\n \t",data[pos]))pos++;
    const char *fg=s->lines[2];
    if(pos!=n || fg[0]<'0' || fg[0]>'3' || fg[1])return 0;
    s->options=parse_options(fg,s->lines[3]);
    return valid_options(s->options);
}
static inline int settings_source(const wchar_t *dir,SettingsSource *s){
    memset(s,0,sizeof *s);
    s->options=recovery_options();
    if(!dir || !*dir)return 0;
#ifdef FGB_DEV
    wchar_t dev[MAX_PATH];
    FILE *custom=BRIDGE_PATH(dev,L"%ls\\fgbridge_on.txt",dir)?_wfopen(dev,L"rb"):NULL;
    if(custom){
        int ok=read_choices(custom,s);
        fclose(custom);
        return ok && s->lines[0][0] && s->lines[1][0] &&
            MultiByteToWideChar(CP_ACP,MB_ERR_INVALID_CHARS,s->lines[0],-1,s->helper,MAX_PATH)>0 &&
            MultiByteToWideChar(CP_ACP,MB_ERR_INVALID_CHARS,s->lines[1],-1,s->runtime,MAX_PATH)>0 &&
            BRIDGE_PATH(s->path,L"%ls",dev);
    }
#endif
    if(!BRIDGE_PATH(s->runtime,L"%ls\\FrameBridge",dir) ||
       !BRIDGE_PATH(s->helper,L"%ls\\helper64.exe",s->runtime))return 0;
    DWORD attr=GetFileAttributesW(s->helper);
    if(attr==INVALID_FILE_ATTRIBUTES || (attr&FILE_ATTRIBUTE_DIRECTORY))return FGB_DEVELOPMENT;
    s->packaged=1;
    if(!BRIDGE_PATH(s->path,L"%ls\\settings.txt",s->runtime)){
        s->read_only=1;return 1;
    }
    FILE *file=_wfopen(s->path,L"rb");
    if(!file){
        DWORD existing=GetFileAttributesW(s->path);
        if(existing!=INVALID_FILE_ATTRIBUTES || GetLastError()!=ERROR_FILE_NOT_FOUND)s->read_only=1;
    }else{
        if(!read_choices(file,s)){
            s->read_only=1;s->options=recovery_options();
        }
        fclose(file);
    }
    return 1;
}
