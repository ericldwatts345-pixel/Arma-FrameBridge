#pragma once
// A near, nearly planar, alpha-tested canopy repeatedly covers the same
// sky samples during a walk. Run complete native histories with jitter,
// both polarities of edge motion, a cut, thermal tints and scope overlays.
// Foliage is world geometry even when the color ratio resembles a blade.
// A swing of a dark blade repeated on the same ray is a positive control.
static void sequence_tests(void){
    static BYTE out[N*4],lens[N*4];
    static float dep[N];
    ID3D11Texture2D *depthRead=create(DXGI_FORMAT_R32_FLOAT,0);
    float prior[36];memcpy(prior,frame,sizeof prior);
    int rejected=0;
    enum { WALK, SWAY, GOGGLES, ZOOM, CROSSING, SEQUENCES };
    const char *label[]={"foliage","sway","night vision","moving scope","fast blade"};
    for(int mode=0;mode<SEQUENCES;mode++){
        memset(frame,0,sizeof frame);
        frame[0]=frame[5]=frame[10]=frame[15]=frame[26]=1;
        frame[32]=W;frame[33]=H;frame[20]=frame[22]=.011f;frame[21]=frame[23]=.999f;
        frame[24]=frame[25]=mode==ZOOM?.25f:.07f;
        fgb_set_eye_near(frame[24]);
        unsigned samples=0,discard=0,broken=0,reticles=0,lost=0;
        for(int step=0;step<27;step++){
            int cut=step==0 || step==14,show=step>=2 && step%4>=2;
            // Unjittered screen speed / previous jitter / current jitter.
            float pan=mode==WALK?1.2f:mode==ZOOM?-4.5f:0;
            frame[3]=2.f*pan/W;
            frame[16]=frame[34];frame[17]=frame[35];
            frame[34]=((step*5)%8-3.5f)*.125f;frame[35]=((step*3)%8-3.5f)*.125f;
            memset(reconstructed,0,sizeof reconstructed);memset(layer,0,sizeof layer);
            for(int y=0;y<H;y++)for(int x=0;x<W;x++){
                int p=y*W+x;
                int center=W/2+(mode==SWAY?((step*3)%9-4):0);
                int leaf=show && abs(x-center+(y/31)%3)<17;
                float flow=mode==SWAY?-1.8f:mode==CROSSING?.23f*W:pan;
                vel[2*p]=leaf?flow:pan;vel[2*p+1]=0;
                z[p]=leaf?.966f:1;
                BYTE tone=leaf?48:216;
                memset(rawColor+4*p,tone,3);rawColor[4*p+3]=255;
                if(mode==GOGGLES){
                    rawColor[4*p]=tone/3;rawColor[4*p+2]=tone/3;
                }
                memcpy(out+4*p,rawColor+4*p,4);
                if(mode==ZOOM || mode==GOGGLES){
                    int dx=x-(W/2+(step*5)%15),dy=y-(H/2+(step*7)%11);
                    int radius=H/3;
                    int hide=dx*dx+dy*dy>radius*radius;
                    int mark=!dx || !dy;
                    if(hide || mark){
                        BYTE *u=reconstructed+4*p;
                        u[3]=255;
                        if(!hide)u[0]=255;
                        memcpy(out+4*p,u,4);
                    }
                    if(mode==ZOOM)layer[4*p+3]=hide?2.f:.28f;
                }
            }
            upload(g_ui,reconstructed,4);upload(g_final,out,4);
            upload_local(cut);
            if(mode==ZOOM){
                upload(gun,layer,16);
                fgb_gun_layer(gunView,g_dcopy_srv,gunView,g_dcopy_srv);
            }
            upload(g_srout[g_n&1],rawColor,4);
            CHECK(compose_frame(g_srout_srv[g_n&1]));
            readback(g_d32,depthRead,dep,4);
            readback(g_srout[g_n&1],colorRead,recovered,4);
            readback(g_ui,colorRead,lens,4);
            for(int p=0;p<N;p++){
                if(z[p]<1 && !cut){
                    samples++;discard+=dep[p]!=z[p];
                }
                if(reconstructed[4*p+3] && reconstructed[4*p]){
                    reticles++;lost+=lens[4*p+3]!=255 || lens[4*p]!=255;
                }
                for(int c=0;c<3;c++){
                    int v=lens[4*p+c]+(recovered[4*p+c]*(255-lens[4*p+3])+127)/255;
                    broken+=abs(v-out[4*p+c])>1;
                }
            }
        }
        printf("Sequence %s, %u/27 cut frames, split %u/%u samples, composition errors %u, lost marks %u/%u\n",
               label[mode],2u,discard,samples,broken,lost,reticles);
        rejected+=samples==0 || (mode==CROSSING?discard<samples/2:discard>0) || broken || lost;
        if(mode==GOGGLES || mode==ZOOM)CHECK(reticles>4000);
    }
    FGB_DROP(depthRead);memcpy(frame,prior,sizeof prior);
    fgb_set_eye_near(frame[24]);g_gl_frame=~0u;
    CHECK(!rejected);
}
