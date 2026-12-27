#pragma once
#include "../shaders/history.h"
#include "../history_hand.h"

// Inspect the diagnostic bytes after the same shaders used between
// final gun rendering and the World motion pass. No negative Z can escape.
static void carried_log(int armed,int carried,int wanted){
    ID3D11ComputeShader *cs=shader(hist_shader);
    D3D11_TEXTURE2D_DESC d={W,H+(H+15)/16,1,1,DXGI_FORMAT_R32G32B32A32_UINT,{1,0},
        D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS,0,0};
    ID3D11Texture2D *out=NULL,*tmp=NULL;
    ID3D11UnorderedAccessView *uav=NULL;
    OK(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&out));
    OK(ID3D11Device_CreateUnorderedAccessView(g_dev,RES(out),NULL,&uav));
    d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.BindFlags=0;
    OK(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&tmp));
    struct {UINT w,h,rw,rh;float m[16],jx,jy,layers,worldMin;} params={W,H,W,H,{0},0,0,0,armed?.011f:-1.f};
    memcpy(params.m,frame,sizeof params.m);
    D3D11_BUFFER_DESC bd={sizeof params,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER,0,0,0};
    D3D11_SUBRESOURCE_DATA data={&params,0,0};
    ID3D11Buffer *cb=NULL;
    OK(ID3D11Device_CreateBuffer(g_dev,&bd,&data,&cb));
    ID3D11ShaderResourceView *in[10]={g_scene_srv,g_scene_srv,g_gl_d32_srv,g_motion_srv,
        g_mvobj_srv,NULL,NULL,rider_labels(),NULL,g_dcopy_srv};
    WorldBindings b;
    world_begin(&b);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,10,in);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx,0,1,&cb);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&uav,NULL);
    ID3D11DeviceContext_CSSetShader(g_ctx,cs,NULL,0);
    ID3D11DeviceContext_Dispatch(g_ctx,(W+7)/8,(H+7)/8,1);
    world_end(&b);
    ID3D11DeviceContext_CopyResource(g_ctx,RES(tmp),RES(out));
    D3D11_MAPPED_SUBRESOURCE m;
    OK(ID3D11DeviceContext_Map(g_ctx,RES(tmp),0,D3D11_MAP_READ,0,&m));
    HandStats stats={0};
    for(int y=0;y<H;y++){
        const UINT *row=(UINT*)((BYTE*)m.pData+y*m.RowPitch);
        const BYTE *labels=(BYTE*)m.pData+(H+y/16)*m.RowPitch+(y%16)*((W+15)/16)*16;
        for(int x=0;x<W;x++){
            UINT word=row[4*x+2];
            int marked=decode_hand(&stats,&word,labels[x],row[4*x+1]>>24);
            float depth;memcpy(&depth,&word,4);
            CHECK(isfinite(depth) && depth>=0 && depth<=1);
            if(marked)CHECK(fabsf(depth-.89f)<1e-5f);
        }
    }
    printf("Hand layer logging: %u/%d underlay, %u remaining extreme, repaired %u (%u fast)\n",
        stats.samples,wanted,stats.extreme,stats.repaired,stats.fast);
    CHECK(stats.samples==wanted && stats.repaired==carried && stats.fast==carried && stats.extreme==wanted-carried);
    UINT nearMark=0xbc23d70au,skyMark=0x9f123456;
    CHECK(!decode_hand(&stats,&nearMark,0,0) && nearMark==0xbc23d70au);
    CHECK(!decode_hand(&stats,&skyMark,8,0) && skyMark==0x9f123456);
    ID3D11DeviceContext_Unmap(g_ctx,RES(tmp),0);
    FGB_DROP(tmp);FGB_DROP(out);FGB_DROP(cs);FGB_DROP(uav);FGB_DROP(cb);
}

// A first-person layer is filled from a surface behind it. The raster
// still describes the occluder. The new depth belongs to the exposed
// surface. The old code gave that background the motion of fixed terrain.
static void carried_test(void){
    static float raster[N];
    static BYTE labels[N];
    ID3D11Texture2D *stage=create(DXGI_FORMAT_R8_UNORM,0);
    UINT sample=0,wrong=0,leaked=0;
    float worst=0;
    ID3D11Texture2D *bgZ=create(DXGI_FORMAT_R32_FLOAT,D3D11_BIND_SHADER_RESOURCE);
    ID3D11Texture2D *color=create(DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_SHADER_RESOURCE);
    ID3D11ShaderResourceView *early=NULL,*rgb=NULL;
    OK(ID3D11Device_CreateShaderResourceView(g_dev,RES(bgZ),NULL,&early));
    OK(ID3D11Device_CreateShaderResourceView(g_dev,RES(color),NULL,&rgb));
    static float background[N];
    unsigned filled=0,bad=0;
    for(int pass=0;pass<16;pass++){
        float yaw=pass==5?.21f*W:2.25f;
        float translate=pass==5?.1f:5.f;
        float move=yaw+.11f*translate*W*.5f;
        float local=yaw+.625f;
        memset(frame,0,sizeof frame);
        frame[0]=frame[5]=frame[10]=frame[15]=1;
        frame[20]=frame[22]=.011f;frame[21]=frame[23]=.999f;
        frame[24]=frame[25]=pass==6?.72f:.07f;
        eye_near=frame[24];frame[26]=1;frame[32]=W;frame[33]=H;
        frame[2]=-translate;frame[3]=translate+2*yaw/W;
        int begin=pass==1?0:W/3, size=pass==1?W:W/4;
        for(int t=0;t<5;t++){
            int offset=pass==0 || pass==9?t:0;
            for(int y=0;y<H;y++)for(int x=0;x<W;x++){
                int i=y*W+x;
                int wall=x>=begin && x<begin+size;
                int gap=x>=W/3+offset && x<W/3+offset+9;
                int voids=pass==4 && x>=W/3+9 && x<=W/3+12;
                int hand=gap && pass==2;
                float zhere=hand?.007f:voids?.999f:wall?.89f:.998f;
                // A single matching raw witness along the center row, with no
                // supporting pixels to its sides, must never become two votes.
                if(pass==10 && wall && !gap && (x>W/3+9 || y!=H/2))zhere=.43f;
                // A seam just outside the mask, a real depth cut, and
                // a second plausible world match with and without support
                // from the previous cabin color.
                if(wall && !gap && pass==12)zhere=.915f;
                if(wall && !gap && pass==13)zhere=.959f;
                if(pass>=14 && abs(x-W/3-4-(int)roundf(move))<=6)zhere=.89f;
                background[i]=.011f+.988f*zhere;
                layer[4*i+3]=gap?2:0;
                if(pass==9 && gap)zhere=.007f;
                z[i]=zhere;
                raster[i]=gap?.007f:.011f+zhere*.988f;
                vel[2*i]=gap?(pass==3?-31.f:move):wall && pass!=1?local:yaw+.5f*W*translate*(1-zhere);
                vel[2*i+1]=0;
                memset(rawColor+4*i,wall?45:188,4);
                if(pass==15 && (t&1) && wall)memset(rawColor+4*i,171,4);
                if(pass==7 && !gap)vel[2*i]=move;
                if(pass==8 && gap)vel[2*i]=local;
                if(pass==9 && gap)vel[2*i]=0;
                if(pass==11 && wall && !gap)vel[2*i]=-local*3;
            }
            upload(g_d32,z,4);upload(g_mv,vel,8);upload(g_hud,rawColor,4);
            if(pass==11)for(int i=0;i<N;i++)old[i]=1;
            upload(previous,old,4);upload(raw,raster,4);memcpy(old,raster,sizeof raster);
            g_n++;g_mv_frame=g_n;frame[18]=t!=0;g_reset_next=!t;
            ID3D11DeviceContext_UpdateSubresource(g_ctx,RES(g_cb),0,NULL,frame,0,0);
            if(pass==9){
                upload(bgZ,background,4);upload(color,rawColor,4);upload(gun,layer,16);
                fgb_gun_layer(gunView,g_dcopy_srv,gunView,g_dcopy_srv);
                fgb_background(rgb,early);
                scene_color(RES(color),W,H,0,0);
                readback(g_mv,staging,vel,8);
                for(int y=0;y<H;y++)for(int x=W/3+offset;x<W/3+offset+9;x++){
                    filled++;bad+=fabsf(vel[2*(y*W+x)]-move)>.01f;
                }
            }
            rider_frame(W,H);
            readback(g_mv,staging,vel,8);
            if(t)motion_label(labels,stage);
            if(t==3 && pass==9){
                carried_log(0,0,0);carried_log(1,9*H,9*H);
            }
            if(t==3 && pass==7)carried_log(1,0,9*H);
            for(int y=H/5;y<4*H/5;y++)for(int x=W/3+offset;x<W/3+offset+9;x++){
                int i=y*W+x;
                if((pass==0 || pass==9 || pass==12 || pass==14) && t){
                    float err=fabsf(vel[2*i]-local);
                    sample++;wrong+=err>.8f;
                    if(err>worst)worst=err;
                }else{
                    float expected=pass==3?-31.f:pass==8?local:move;
                    if(fabsf(vel[2*i]-expected)>.01f || vel[2*i+1]!=0)leaked++;
                }
            }
        }
    }
    printf("Carried foreground boundary: %u/%u wrong, worst %.2f px, negative controls %u changed\n",wrong,sample,worst,leaked);
    printf("Actual gun separation: %u/%u rays got a different input motion\n",bad,filled);
    CHECK(!wrong && sample>10000 && !leaked && !bad && filled==45*H);
    g_gl_frame=early_n=~0u;early_rgb=early_z=NULL;
    FGB_DROP(rgb);FGB_DROP(early);FGB_DROP(color);FGB_DROP(bgZ);
    ID3D11Texture2D_Release(stage);
    eye_near=.07f;
    frame[2]=frame[3]=0;
}
