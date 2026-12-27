// Exercise the real F11 layout, fonts, mask and texture without a game window.
#include "test_driver.h"
#define COBJMACROS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(v) do { if(!(v)){printf("Failed line %d: %s\n",__LINE__,#v);exit(1);} } while(0)
enum { RATES, TIMING, HINT, NOTICE, ITEMS };
static RECT rects[ITEMS];
static int seen;
static const wchar_t warning[]=L"Automatic Sampling unavailable for this game build. Use Arma's Sampling setting.";
static int observe(HDC dc,const wchar_t *s,int n,RECT *r,UINT flags){
    int i=!wcsncmp(s,L"Game P99 ",9) || !wcsncmp(s,L"Measuring game",14)?TIMING:
        !wcsncmp(s,L"Game ",5)?RATES:!wcsncmp(s,L"Check focus",11)?HINT:!wcscmp(s,warning)?NOTICE:-1;
    if(i>=0){
        SIZE sz;
        CHECK(GetTextExtentPoint32W(dc,s,(int)wcslen(s),&sz));
        CHECK(sz.cx<=r->right-r->left && sz.cy<=r->bottom-r->top);
        if(i==RATES)CHECK(wcsstr(s,L"Shown ") || wcsstr(s,L"Est. "));
        rects[i]=*r;seen|=1<<i;
    }
    return DrawTextW(dc,s,n,r,flags);
}
#define DrawTextW observe
#include "../fgpanel.c"
#undef DrawTextW
static int amd;
unsigned fgb_sr_backend(void){return 1+amd;}
unsigned fgb_fg_backend(void){return 1+amd;}
unsigned fgb_fg_max(void){return amd?1:3;}
UINT fgb_render_w(void){return p_bw;}
UINT fgb_render_h(void){return p_bh;}
void fgb_gpu_caps(int *sr,int *fg){*sr=*fg=1;}
const wchar_t *fgb_gpu_name(void){return L"NVIDIA GeForce RTX 5070";}
static void toggle(int i){(void)i;}

static void check_footer(int note,int paused,int measuring){
    fgp_set_note(note?warning:NULL);
    fgp_set_fps(123,paused?123:246,measuring?0:123.4);
    seen=0;
    redraw();
    CHECK(seen==(3 | ((paused && !amd)<<HINT) | (note<<NOTICE)));
    CHECK(p_y+p_h<=(int)p_bh && p_x+p_w<=(int)p_bw);
    for(int i=0;i<ITEMS;i++)if(seen&(1<<i)){
        RECT r=rects[i],overlap;
        CHECK(r.top>p_cy0 && r.bottom<p_cy1);
        for(int j=0;j<i;j++)if(seen&(1<<j))CHECK(!IntersectRect(&overlap,&r,&rects[j]));
        int ink=0;
        for(int y=r.top;y<r.bottom;y++)for(int x=r.left;x<r.right;x++)
            ink+=p_rgba[(y*p_w+x)*4]>80;
        CHECK(ink>8);
    }
}
int main(void){
    ID3D11Device *dev=NULL;
    ID3D11DeviceContext *ctx=NULL;
    CHECK(SUCCEEDED(D3D11CreateDevice(NULL,TEST_DRIVER,NULL,0,NULL,0,D3D11_SDK_VERSION,&dev,NULL,&ctx)));
    const UINT heights[]={720,1080,1440,2160};
    for(unsigned i=0;i<_countof(heights);i++){
        UINT h=heights[i];
        FgpApply a={0};a.record=toggle;a.jtest=toggle;
        CHECK(fgp_init(dev,ctx,h*16/9,h,DXGI_FORMAT_R8G8B8A8_UNORM,1,1,MOTION_WORLD,a));
        for(amd=0;amd<=1;amd++){
            fgp_set_tech(amd,amd);
            check_footer(0,0,0);
            RECT rates=rects[RATES],timing=rects[TIMING];
            float height=p_cy1;
            check_footer(1,1,0);
            CHECK(EqualRect(&rates,&rects[RATES]) && EqualRect(&timing,&rects[TIMING]));
            CHECK(p_cy1>height);
            check_footer(1,0,1);
            check_footer(0,1,0);
            CHECK(p_cy1==height);
        }
        fgp_release();
        printf("F11 footer at %u rows: DLSS and FSR, warnings, FPS, P99 and warmup passed\n",h);
    }
    ID3D11DeviceContext_Release(ctx);ID3D11Device_Release(dev);
    return 0;
}
