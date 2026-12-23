#pragma once
// Advisory readback. A pending sample is never replaced by a modulo write.
// Reuse expired buffers in immediate-context order without a blocking Map.
typedef struct {
    unsigned issued[OM_FLST],active,next,dropped,expired,busy;
} FeedbackQueue;
static FeedbackQueue flag_samples,own_samples;
static int feedback_ready(FeedbackQueue *q,int i,unsigned now){
    if(!(q->active & (1u<<i)))return 0;
    unsigned age=now-q->issued[i];
    if(age>=OM_OWN_FRAMES){
        q->active&=~(1u<<i);
        q->expired++;
        return 0;
    }
    return age>=2;
}
static int feedback_take(FeedbackQueue *q,unsigned now){
    for(unsigned k=0;k<OM_FLST;k++){
        int i=(q->next+k)%OM_FLST;
        feedback_ready(q,i,now);
        if(!(q->active & (1u<<i))){
            q->active|=1u<<i;
            q->issued[i]=now;
            q->next=(i+1)%OM_FLST;
            return i;
        }
    }
    q->dropped++;
    return -1;
}
static void feedback_motion(unsigned id,unsigned frame,float px){
    unsigned ix=id&65535;
    if(!id || g_frame-frame>=OM_OWN_FRAMES || !isfinite(px) || px<0)return;
    if(g_om_pxid[ix]){
        if(g_frame-g_om_pxf[ix]<g_frame-frame)return;
        if(g_om_pxid[ix]==id && g_om_pxf[ix]==frame && g_om_px[ix]>=px)return;
    }
    g_om_pxid[ix]=id;g_om_pxf[ix]=frame;g_om_px[ix]=px;
}
// Only j.slot can set the three per-shader banks. Snapshot the canonical
// generation so a result cannot migrate to a different shader after reuse.
typedef struct { unsigned n,slot[OM_MAX];uint64_t serial[OM_MAX]; } FeedbackShaders;
static FeedbackShaders sample_shaders[OM_FLST];
static uint64_t observed_serial[8192];
static unsigned sample_seen[8192],sample_tag,observed_frame[8192];
static void feedback_shader(unsigned slot,uint64_t serial){
    if(observed_serial[slot]!=serial){
        observed_serial[slot]=serial;
        g_om_sway[slot]=g_om_jump[slot]=0;
        g_om_rmax[slot]=g_om_mmax[slot]=0;
        observed_frame[slot]=g_frame-OM_OWN_FRAMES;
    }
}
static void feedback_snapshot(FeedbackShaders *s,unsigned n){
    s->n=0;
    if(!++sample_tag){memset(sample_seen,0,sizeof sample_seen);sample_tag++;}
    for(unsigned i=0;i<n;i++){
        unsigned slot=g_om_job[i].slot;
        if(slot>=8192 || sample_seen[slot]==sample_tag)continue;
        sample_seen[slot]=sample_tag;
        s->slot[s->n]=slot;s->serial[s->n++]=observed_serial[slot];
    }
}
static void feedback_flags(FeedbackShaders *s,const UINT *f,unsigned issued){
    for(unsigned k=0;k<s->n;k++){
        unsigned i=s->slot[k];
        if(s->serial[k]!=observed_serial[i])continue;
        if(g_frame-issued<=g_frame-observed_frame[i])observed_frame[i]=issued;
        if((f[i]&1) && (int32_t)(issued+240-g_om_sway[i])>0)g_om_sway[i]=issued+240;
        if((f[i]&2) && (int32_t)(issued+240-g_om_jump[i])>0)g_om_jump[i]=issued+240;
        float r,mm;
        memcpy(&r,&f[8192+i],4);memcpy(&mm,&f[16384+i],4);
        if(r>g_om_rmax[i])g_om_rmax[i]=r;
        if(mm>g_om_mmax[i])g_om_mmax[i]=mm;
    }
}
