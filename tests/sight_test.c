// Hardware / WARP exercise of the production illumination and overlay shaders.
// Optional local fixtures contain a 640px RGBA crop (alpha = observed HUD mask).
#include "test_driver.h"
#include "../fgbridge.c"
#include <stdarg.h>
#define CHECK(v) do { if(!(v)){printf("FAILED line %d: %s\n",__LINE__,#v);exit(1);} } while(0)
#define RES(x) ((ID3D11Resource*)(x))
static void report(const char *fmt,...){
    va_list a;va_start(a,fmt);vprintf(fmt,a);va_end(a);puts("");
}
enum { W=2560,H=1440,S=640,N=S*S };
static BYTE color[N][4],original[N][4],clean[N][4],restored[N][4];
static float gun[N][4];
static ID3D11Texture2D *tex(UINT w,UINT h,DXGI_FORMAT fmt,UINT flags){
    D3D11_TEXTURE2D_DESC d={w,h,1,1,fmt,{1,0},flags?D3D11_USAGE_DEFAULT:D3D11_USAGE_STAGING,
        flags,flags?0:D3D11_CPU_ACCESS_READ,0};
    ID3D11Texture2D *t=NULL;
    CHECK(SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&t)));
    return t;
}
static ID3D11Texture2D *stage,*view,*body;
static ID3D11RenderTargetView *target;
static ID3D11ShaderResourceView *gunView;
static D3D11_BOX crop={(W-S)/2,(H-S)/2,0,(W+S)/2,(H+S)/2,1};
static void copy_pixels(ID3D11Texture2D *t,BYTE dest[][4]){
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx,RES(stage),0,0,0,0,RES(t),0,&crop);
    D3D11_MAPPED_SUBRESOURCE m;
    CHECK(SUCCEEDED(ID3D11DeviceContext_Map(g_ctx,RES(stage),0,D3D11_MAP_READ,0,&m)));
    for(int y=0;y<S;y++)memcpy(dest+y*S,(BYTE*)m.pData+y*m.RowPitch,S*4);
    ID3D11DeviceContext_Unmap(g_ctx,RES(stage),0);
}
static void init(void){
    CHECK(SUCCEEDED(D3D11CreateDevice(NULL,TEST_DRIVER,NULL,0,NULL,0,D3D11_SDK_VERSION,&g_dev,NULL,&g_ctx)));
    g_log=report;g_w=g_rw=W;g_h=g_rh=H;g_sr=1;
    UINT rd=D3D11_BIND_SHADER_RESOURCE;
    g_hud=tex(W,H,DXGI_FORMAT_R8G8B8A8_UNORM,rd|D3D11_BIND_UNORDERED_ACCESS);
    stage=tex(S,S,DXGI_FORMAT_R8G8B8A8_UNORM,0);
    view=tex(W,H,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_RENDER_TARGET);
    g_d32=tex(W,H,DXGI_FORMAT_R32_FLOAT,rd);
    body=tex(W,H,DXGI_FORMAT_R32G32B32A32_FLOAT,rd);
    CHECK(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,RES(body),NULL,&gunView)));
    CHECK(SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_dev,RES(view),NULL,&target)));
    CHECK(gl_init() && g_gli_uav && sight_init());
}
static int run(unsigned id,unsigned idx,FILE *out){
    g_n++;
    for(int i=0;i<N;i++){
        gun[i][3]=color[i][3]>=235?2:0;
        memcpy(original[i],color[i],3);original[i][3]=255;
    }
    fgb_gun_layer(gunView,g_gl_d32_srv,gunView,g_gl_d32_srv);
    ID3D11DeviceContext_UpdateSubresource(g_ctx,RES(body),0,&crop,gun,S*16,0);
    ID3D11DeviceContext_UpdateSubresource(g_ctx,RES(g_gl_orig),0,&crop,original,S*4,0);
    ID3D11DeviceContext_CopyResource(g_ctx,RES(g_hud),RES(g_gl_orig));
    float k[]={W,H,0,0};
    ID3D11DeviceContext_UpdateSubresource(g_ctx,RES(g_gl_cb),0,NULL,k,0,0);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx,0,1,&g_gl_cb);
    sight_extract(g_gl_orig_srv,0);
    copy_pixels(g_hud,clean);
    ID3D11DeviceContext_CopyResource(g_ctx,RES(view),RES(g_hud));
    g_gl_orig_n=g_n;
    gun_composite(target,W,H,0,0);
    copy_pixels(view,restored);
    unsigned n=0,err=0,bad=0;
    for(int i=0;i<N;i++){
        if(memcmp(clean[i],original[i],3)){n++;CHECK(!gun[i][3]);}
        if(gun[i][3])continue;
        for(int c=0;c<3;c++){
            unsigned d=abs((int)restored[i][c]-original[i][c]);
            err=max(err,d);bad+=d>2;
        }
    }
    printf("sample %u %u pixels %u maxError %u bad %u\n",id,idx,n,err,bad);
    if(out){
        fwrite(&id,4,1,out);fwrite(&idx,4,1,out);
        for(int y=192;y<448;y++)fwrite(clean+y*S+192,4,256,out);
    }
    CHECK(!bad);
    return n;
}
enum {
    RED_RING,NV_RING,OPEN_RING,HORIZON,DOT,RED_DISK,NV_DISK,CROSS,
    RED_NOISE,NV_NOISE,POST,BIG_RING,HALF_RING,SMALL_RING,TUBE,TUBE_DIM,TUBE_OPEN,TUBE_POST,TUBE_DARK,CASES
};
static void fixture(int kind){
    memset(color,0,sizeof color);
    unsigned seed=2026;
    for(int i=0;i<N;i++){
        int x=i%S-284,y=i/S-323;
        float r=hypotf(x,y);
        BYTE *p=color[i];
        p[0]=p[1]=p[2]=18;
        if(kind>=TUBE){
            // A compact, off-axis red dot in a round, opaque sight.
            float radius=hypotf(x-6,y+3);
            if(radius>=44 && radius<52 && (kind!=TUBE_OPEN || y>=0))p[3]=255;
            if(kind==TUBE_POST){if(abs(x)<2)p[0]=200;continue;}
            if(kind==TUBE_DARK)continue;
            float h=(kind==TUBE_DIM?62:200)*expf(-.28f*r*r);
            p[0]+=(BYTE)h;p[1]+=(BYTE)(h*.15f);p[2]+=(BYTE)(h*.22f);
            continue;
        }
        if(kind!=OPEN_RING && abs(x)<=104 && abs(y)<=92 && (abs(x)>86 || abs(y)>59))p[3]=255;
        if(kind==HORIZON){if(abs(y)<2)p[0]=225;continue;}
        if(kind==DOT){if(r<5)p[0]=225;continue;}
        if(kind==RED_DISK){if(r<15)p[0]=230;continue;}
        if(kind==NV_DISK){if(r<15){p[1]=190;p[2]=230;}continue;}
        if(kind==CROSS){if(abs(y)<2 || abs(x)<2)p[0]=225;continue;}
        if(kind==RED_NOISE || kind==NV_NOISE){
            seed=1664525*seed+1013904223;
            if((seed>>24)<50){
                if(kind==RED_NOISE)p[0]=220;else {p[1]=190;p[2]=229;}
            }
            continue;
        }
        if(kind==POST){if((abs(x)<2 && y>=-24 && y<25) || (x*x+y*y<64))p[0]=225;continue;}
        if(kind==BIG_RING){if(fabsf(r-26)<2)p[0]=225;continue;}
        if(kind==HALF_RING){if(y<=0 && fabsf(r-13.6f)<2)p[0]=225;continue;}
        if(kind==SMALL_RING){if(fabsf(r-9)<2)p[0]=225;continue;}
        if(fabsf(r-13.6f)<1.65f || r<1.6f){
            p[0]=kind==NV_RING?115:225;p[1]=kind==NV_RING?195:35;p[2]=kind==NV_RING?228:30;
        }
    }
}
// Exercise both production fill destinations, UI coverage, and the
// frame immediately after the sight disappears. No real game required.
static void integration(void){
    g_world_filter=1;
    ID3D11Texture2D *ui=tex(W,H,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_RENDER_TARGET);
    CHECK(SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_dev,RES(ui),NULL,&frame_ui)));
    float zero[4]={0};
    const int center=323*S+284;
    fixture(RED_RING);CHECK(run(999,RED_RING,NULL)>240);
    for(int pass=0;pass<2;pass++){
        if(pass && !g_gli_tmp){
            FGB_DROP(g_gli_uav);
            g_gli_tmp=tex(W,H,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_UNORDERED_ACCESS);
            CHECK(SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,RES(g_gli_tmp),NULL,&g_gli_uav)));
        }

        for(int scene=0;scene<3;scene++){
            g_n++;
            fgb_gun_layer(gunView,g_gl_d32_srv,gunView,g_gl_d32_srv);
            if(scene==1)g_lr_frame=g_n; // dedicated magnified lens
            g_sr=scene!=2;
            ID3D11DeviceContext_ClearRenderTargetView(g_ctx,frame_ui,zero);
            ID3D11DeviceContext_UpdateSubresource(g_ctx,RES(view),0,&crop,original,S*4,0);
            scene_color(RES(view),W,H,0,0);
            CHECK(sight.valid==(scene==0));
            copy_pixels(g_hud,clean);
            CHECK(clean[center][0]==(scene?225:18));
            ID3D11DeviceContext_CopyResource(g_ctx,RES(view),RES(g_hud));
            gun_composite(target,W,H,0,0);
            copy_pixels(view,restored);
            CHECK(abs(restored[center][0]-225)<=1);
            copy_pixels(ui,restored);
            CHECK(scene?restored[center][3]==0:restored[center][3]>200);
            CHECK(restored[center+32][3]==0);
        }
        g_sr=1;
    }
    FGB_DROP(frame_ui);FGB_DROP(ui);
    puts("Sight fill destinations, UI, lens and stale-frame checks passed");
}
int main(int argc,char **argv){
    init();
    for(int i=0;i<CASES;i++){
        fixture(i);int n=run(999,i,NULL);
        if(i==RED_RING || i==NV_RING)CHECK(n>240);
        else if(i==HALF_RING)CHECK(n>120);
        else if(i==TUBE || i==TUBE_DIM){
            CHECK(n>=12 && n<100);
            CHECK(clean[323*S+284][0]<23);
        }else CHECK(n==0);
    }
    if(argc==3){
        FILE *f=fopen(argv[1],"rb"),*out=fopen(argv[2],"wb");
        CHECK(f && out);
        unsigned id,idx;
        while(fread(&id,4,1,f)==1){
            CHECK(fread(&idx,4,1,f)==1 && fread(color,4,N,f)==N);
            run(id,idx,out);
        }
        fclose(f);CHECK(!fclose(out));
    }
    integration();
    sight_release();
    puts("Illuminated sight controls passed");
    return 0;
}
