#pragma once
#include <stdio.h>
#include <string.h>
#include "motion_mode.h"

// Requested settings are independent of current Sampling and device limits.
// Keep the four-line file format, with two reserved blank lines in releases.
typedef struct {
    int sr,fg,motion,cap,preset,sharp,vsync,fps,tech,history,benchmark;
} PlayerOptions;
static const char *const SR_KEYS[6] = {"off", "dlaa", "quality", "balanced", "performance", "ultra_performance"};
static const char *const CAP_KEYS[5] = {"off", "auto", "60", "90", "120"};
static const char *const PRESET_KEYS[5] = {"default", "j", "k", "l", "m"};
static const char *const SHARP_KEYS[4] = {"off", "low", "medium", "high"};
static const char *const FPSC_KEYS[5] = {"off", "top_left", "top_right", "bottom_left", "bottom_right"};
static const char *const TECH_KEYS[4] = {"auto", "fsr", "dlss", "mixed"};
static inline PlayerOptions recovery_options(void){
    return (PlayerOptions){2,0,MOTION_FULL,1,0,2,1,0,0,0,0};
}
static inline int valid_options(PlayerOptions o){
    return (o.sr==0 || o.sr==1 || o.sr==2 || o.sr==4) && (unsigned)o.fg<=3 &&
        (unsigned)o.motion<MOTION_COUNT && (unsigned)o.cap<5 && (unsigned)o.preset<5 &&
        (unsigned)o.sharp<4 && (unsigned)o.vsync<=1 && (unsigned)o.fps<5 &&
        (unsigned)o.tech<4 && (unsigned)o.history<=1 && (unsigned)o.benchmark<=1;
}
static inline int setting_word(const char *s,const char *prefix,const char *const keys[],int n,int old){
    size_t len=strlen(prefix);
    if(!strncmp(s,prefix,len))for(int j=0;j<n;j++)if(!strcmp(s+len,keys[j]))return j;
    return old;
}
static inline PlayerOptions parse_options(const char *fg,const char *words){
    PlayerOptions o=recovery_options();
    o.sr=0;
    o.fg=(fg && fg[0]>='0' && fg[0]<='3' && !fg[1])?fg[0]-'0':0;
    while(words && *words){
        words+=strspn(words," \t\r\n");
        size_t n=strcspn(words," \t\r\n");
        if(!n)break;
        char token[48];
        if(n>=sizeof token){words+=n;continue;}
        memcpy(token,words,n);token[n]=0;words+=n;
        if(!strcmp(token,"dlss") || !strcmp(token,"dlaa"))o.sr=1;
        else if(!strcmp(token,"quality"))o.sr=2;
        else if(!strcmp(token,"performance"))o.sr=4;
        else if(!strcmp(token,"worldmotion"))o.motion=MOTION_WORLD;
        else if(!strcmp(token,"nomotion"))o.motion=MOTION_FAST;
        else if(!strcmp(token,"history"))o.history=1;
        else if(!strcmp(token,"benchmark"))o.benchmark=1;
        else if(!strcmp(token,"vsyncoff"))o.vsync=0;
        else{
            o.cap=setting_word(token,"cap",CAP_KEYS,5,o.cap);
            o.preset=setting_word(token,"preset",PRESET_KEYS,5,o.preset);
            o.sharp=setting_word(token,"sharp",SHARP_KEYS,4,o.sharp);
            o.fps=setting_word(token,"fps",FPSC_KEYS,5,o.fps);
            o.tech=setting_word(token,"tech",TECH_KEYS,4,o.tech);
        }
    }
    return o;
}
static inline int format_options(PlayerOptions o,const char *dev,char *dst,size_t cap){
    if(!valid_options(o) || !dst || !cap)return 0;
    const char *words[][2]={
        {"",o.sr?SR_KEYS[o.sr]:""},{"cap",o.cap!=1?CAP_KEYS[o.cap]:""},
        {"preset",o.preset?PRESET_KEYS[o.preset]:""},{"sharp",o.sharp!=2?SHARP_KEYS[o.sharp]:""},
        {"",o.vsync?"":"vsyncoff"},{"fps",o.fps?FPSC_KEYS[o.fps]:""},{"tech",o.tech?TECH_KEYS[o.tech]:""},
        {"",o.motion==MOTION_FAST?"nomotion":o.motion==MOTION_WORLD?"worldmotion":""},
        {"",o.history?"history":""},{"",o.benchmark?"benchmark":""},{"",dev?dev:""}
    };
    size_t count=0;dst[0]=0;
    for(unsigned j=0;j<sizeof words/sizeof words[0];j++)if(words[j][1][0]){
        int n=snprintf(dst+count,cap-count,"%s%s%s",count?" ":"",words[j][0],words[j][1]);
        if(n<0 || (size_t)n>=cap-count){dst[0]=0;return 0;}
        count+=n;
    }
    return 1;
}
