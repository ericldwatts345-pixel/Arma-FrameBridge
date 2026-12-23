#pragma once
#include "fgb_proto.h"
#include "present_cost.h"
// Optional tail. The prefix is ABI-compatible with all three older maps.
// Game publishes the request with frame metadata. The two helper threads
// each write their own record and release the id last. The game reads it
// no later than eight frames after submission, with no CPU or GPU wait.
#define FGB_PROFILE_MAGIC 0x34544d46u
#define FGB_CAP_PROFILE 1024u
enum { FGB_SAMPLES=24 };
typedef struct {
    PresentCost display;
    double dispatch_ms,pacing_ms,display_cpu_ms;
    uint32_t sr_backend,fg_backend,suspended,sr_applied;
} FrameReceipt;
typedef struct {
    FgbDisplayMap prefix;
    uint32_t profile_magic;
    uint32_t request[FGB_SAMPLES],present_id[FGB_SAMPLES],sr_id[FGB_SAMPLES];
    FrameReceipt receipt[FGB_SAMPLES];
    double sr_gpu[FGB_SAMPLES];
} FgbProfileMap;
_Static_assert(sizeof(FgbProfileMap)<=4096,"shared map must fit a single page");
static inline void request_profile(FgbProfileMap *m,uint32_t frame,int enabled){
    m->request[frame%FGB_SAMPLES]=enabled?frame+1:0;
}
static inline int wants_profile(const FgbProfileMap *m,uint32_t frame){
    return m && frame!=UINT32_MAX && m->request[frame%FGB_SAMPLES]==frame+1;
}
static inline void publish_receipt(FgbProfileMap *m,uint32_t frame,FrameReceipt v){
    uint32_t i=frame%FGB_SAMPLES;
    if(!wants_profile(m,frame))return;
    m->receipt[i]=v;
    __atomic_store_n(&m->present_id[i],frame+1,__ATOMIC_RELEASE);
}
static inline void publish_sr_cost(FgbProfileMap *m,uint32_t now,uint32_t frame,double ms){
    if(frame>now || now-frame>=FGB_SAMPLES-2 || !(ms>=0) || !wants_profile(m,frame))return;
    uint32_t i=frame%FGB_SAMPLES;
    m->sr_gpu[i]=ms;
    __atomic_store_n(&m->sr_id[i],frame+1,__ATOMIC_RELEASE);
}
typedef struct {
    uint32_t id,scene,game_reset,requested,limit_us,vsync_off;
    double ack_ms,frame_gpu_ms,hud_gpu_ms,motion_gpu_ms,sr_gpu_ms;
    FrameReceipt receipt;
} Sample;
static inline Sample empty_sample(uint32_t n){
    Sample v={0};
    v.id=n+1;
    v.ack_ms=v.frame_gpu_ms=v.hud_gpu_ms=v.motion_gpu_ms=v.sr_gpu_ms=-1;
    v.receipt.dispatch_ms=v.receipt.pacing_ms=v.receipt.display_cpu_ms=v.receipt.display.present_ms=-1;
    return v;
}
static inline void collect_profile(const FgbProfileMap *m,uint32_t frame,Sample *s){
    if(!wants_profile(m,frame) || s->id!=frame+1)return;
    uint32_t i=frame%FGB_SAMPLES;
    if(__atomic_load_n(&m->present_id[i],__ATOMIC_ACQUIRE)==frame+1)s->receipt=m->receipt[i];
    if(__atomic_load_n(&m->sr_id[i],__ATOMIC_ACQUIRE)==frame+1)s->sr_gpu_ms=m->sr_gpu[i];
}
int fgb_sample(uint32_t frame,Sample *out);
