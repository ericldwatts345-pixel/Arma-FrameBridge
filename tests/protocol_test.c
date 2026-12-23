#include <stdio.h>
#include <stddef.h>
#include "../profile_shared.h"

#define CHECK(x) do{if(!(x)){fprintf(stderr,"protocol test line %d: %s\n",__LINE__,#x);return 1;}}while(0)
_Static_assert(sizeof(FgbShared)==256 && sizeof(FgbExtended)==916 &&
               sizeof(FgbDisplayMap)==968,"legacy layout changed");
int main(void){
    uint32_t bits=0;
    for(uint32_t n=0;n<150;n++){
        bits=fgb_reset_put(bits,n,n%5==0);
        for(uint32_t j=0;j<8 && j<=n;j++)
            CHECK(fgb_reset_get(bits,n-j,1)==((n-j)%5==0));
    }
    CHECK(!fgb_reset_get(1,10,1) && fgb_reset_get(1,10,0));
    FgbExtended ex={0};
    ex.base.helper_caps=FGB_CAP_SNAPSHOT;
    for(unsigned n=0;n<100;n++){
        ex.base.vp[2]=n;ex.base.prev_vp[2]=n+1;
        ex.base.render_w=100+n;ex.base.sr_preset=n%4;ex.base.jitter_x=.25f*n;
        fgb_snapshot(&ex.base,n,n%2,n%3==0);
        for(unsigned j=n>3?n-3:0;j<=n;j++){
            FgbSnapshot *s=&ex.frame[j%4];
            CHECK(s->vp[2]==j && s->prev_vp[2]==j+1 && s->rw==100+j &&
                  s->jx==.25f*j && s->preset==j%4 && s->scene==j%2 && s->reset==(j%3==0));
        }
    }
    FgbDisplayMap full={0};
    FgbShared *shared=&full.ext.base;
    shared->helper_caps=FGB_CAP_SNAPSHOT|FGB_CAP_DISPLAY;
    for(unsigned n=0;n<100;n++){
        shared->fg_frames=n%4;shared->vsync_off=n%2;shared->frame_limit_us=3000+n;
        fgb_snapshot(shared,n,1,0);
        shared->fg_frames=0;shared->vsync_off=0;shared->frame_limit_us=0;
        for(unsigned j=n>3?n-3:0;j<=n;j++){
            FgbDisplay d=fgb_display(shared,j);
            CHECK(d.fg==j%4 && d.vsync_off==j%2 && d.limit_us==3000+j);
        }
    }
    ex.base.fg_frames=2;
    CHECK(fgb_display(&ex.base,5).fg==2);
    FgbProfileMap m={0};
    CHECK(offsetof(FgbProfileMap,prefix)==0 && offsetof(FgbDisplayMap,ext)==0 && offsetof(FgbExtended,base)==0);
    CHECK(fgb_paused_limit(4000,2,0)==12000 && !fgb_paused_limit(4000,1,1));
    CHECK(!fgb_paused_limit(UINT32_MAX,1,0));
    for(unsigned n=0;n<10000;n++){
        request_profile(&m,n,n%7!=0);
        FrameReceipt result={{COUNT_VENDOR,n%3,n%3,0,0.5},1,0,2,1,1,0,1};
        if(n==2){result.display.kind=COUNT_HIDDEN;result.display.count=0;}
        if(n==3){result.display.kind=COUNT_FAILED;result.display.count=0;}
        if(n==4){result.suspended=2;result.display.extra=0;}
        if(n==5)result.display.kind=COUNT_ESTIMATE;
        publish_receipt(&m,n,result);
        if(n>=3)publish_sr_cost(&m,n,n-3,1000+n-3);
        if(n<6)continue;
        unsigned frame=n-6;
        Sample v=empty_sample(frame);collect_profile(&m,frame,&v);
        if(frame%7==0){CHECK(v.sr_gpu_ms<0 && !v.receipt.display.kind);continue;}
        CHECK(v.sr_gpu_ms==1000+frame);
        if(frame==2 || frame==3)CHECK(!v.receipt.display.count);
        else CHECK(v.receipt.display.count==frame%3);
        if(frame==4)CHECK(v.receipt.suspended==2 && !v.receipt.display.extra);
        if(frame==5)CHECK(v.receipt.display.kind==COUNT_ESTIMATE);
        publish_sr_cost(&m,n,frame+1,-1);
        if(n>=FGB_SAMPLES)publish_sr_cost(&m,n,n-FGB_SAMPLES,0);
        v=empty_sample(frame+FGB_SAMPLES);collect_profile(&m,frame+FGB_SAMPLES,&v);
        CHECK(v.sr_gpu_ms<0 && !v.receipt.display.kind);
    }
    printf("Protocol %u, layout %zu/%zu/%zu/%zu. 10000 producer IDs, late readbacks and suspension passed\n",
           FGB_PROTO,sizeof(FgbShared),sizeof(FgbExtended),sizeof(FgbDisplayMap),sizeof m);
    return 0;
}
