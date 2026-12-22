#pragma once
#include <math.h>

// Both views use the current camera as their origin. Project a far clip
// grid directly, including for infinite projections. An assumed ground
// plane through the eye gives no useful distance on a banked aircraft.
static inline float view_jump(const float m[16]) {
    float d[9],left=0,right=0;
    for(int i=0;i<9;i++){
        float x=(i%3-1)*.8f,y=(i/3-1)*.8f;
        float w=m[12]*x+m[13]*y+m[14]+m[15];
        if(!(w>1e-6f)){d[i]=100;continue;}
        float u=(m[0]*x+m[1]*y+m[2]+m[3])/w;
        float v=(m[4]*x+m[5]*y+m[6]+m[7])/w;
        if(!isfinite(u)||!isfinite(v))return 100;
        d[i]=hypotf(u-x,v-y);
        if(i==3)left=u;
        if(i==5)right=u;
    }
    // Large zoom-out steps can move the median less than a third of
    // the screen while replacing most of the peripheral image.
    float span=(right-left)/1.6f;
    if(span<.625f || span>1.6f)return 100;
    for(int i=1;i<9;i++)
        for(int j=i;j>0 && d[j-1]>d[j];j--){
            float t=d[j];d[j]=d[j-1];d[j-1]=t;
        }
    return d[4];
}
// Changing the near plane is not in itself a change of viewpoint. For a
// projection with forward Z, row W minus row Z of the reprojection of a
// clip point estimates previousNear / currentNear times (W-Z). A finite
// far plane contributes a small residual. Require this identity and real
// overlap before retaining temporal history across a clip adjustment.
static inline int clip_jump(float current,float previous){
    return !(current>0 && previous>0 && isfinite(current) && isfinite(previous)) ||
        current>2.f*previous || previous>2.f*current;
}
static inline int clip_continuous(const float m[16],float current,float previous,float jump){
    if(clip_jump(current,previous))return 0;
    float scale=previous/current;
    if(fabsf(scale-1.f)<.06f)return 1;
    if(!(current<2.f && previous<2.f && jump<.28f))return 0;
    const float target[4]={0,0,scale,-scale};
    for(unsigned k=0;k<4;k++)
        if(!(fabsf((m[8+k]-m[12+k])-target[k])<.0075f*scale))return 0;
    return 1;
}
// Only the native close-surface passes use this limit. Scope zoom can
// move the eye plane from 7 cm to 25 cm without leaving the aircraft.
static inline int close_view(float eye){return eye>0 && eye<.45f;}

static inline int history_break(float jump,double gap_ms){
    return !isfinite(jump) || jump>.67f || gap_ms>100.;
}
