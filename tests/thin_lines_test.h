#pragma once
// Controlled native-resolution input to the production edge recovery shader.
// The two scene values and subpixel offset give an independent coverage
// oracle. The simulated AA output either drops this line or is already
// correct. No frame interpolation or previous RGB is involved.
static void thin_lines_test(void){
    float saved[36];memcpy(saved,frame,sizeof saved);
    int bad=0;
    float sharp=g_sharpness;
    g_sharpness=0;g_gl_frame=~0u;
    memset(frame,0,sizeof frame);
    frame[0]=frame[5]=frame[10]=frame[15]=frame[18]=frame[21]=frame[23]=frame[26]=1;
    frame[32]=W;frame[33]=H;
    prior_valid=1;
    enum {DROP,FAINT,GOOD,SPECK,GLARE,CASES};
    const char *name[]={"dropped","faint","intact","speckle","glare"};
    static unsigned char control[N*4];
    for(int mode=0;mode<CASES;mode++){
        double referr=0,err=0,worst=0,variation=0,prior=0;
        unsigned altered=0,controls=0,total=0;
        for(int step=0;step<36;step++){
            static const int speed[]={0,1,14,15,16,17,24,42,80};
            int axis=step/9,v=speed[step%9];
            int dx=axis==1?0:1,dy=axis==0?0:axis==3?-1:1;
            int shift=(step*17)%35-17;
            frame[16]=frame[34];frame[17]=frame[35];
            frame[34]=((step*5)%8-3.5f)*.125f;
            frame[35]=((step*3)%8-3.5f)*.125f;
            float subpixel=dx*frame[34]+dy*frame[35];
            g_reset_next=step%9==0;
            for(int y=0;y<H;y++)for(int x=0;x<W;x++){
                int p=y*W+x,offset=(x-W/2)*dx+(y-H/2)*dy-shift;
                int along=axis==1?x-W/2:y-H/2;
                int hit=!offset && (mode!=SPECK || !(along%8));
                int dark=mode==GLARE?245:27,light=mode==GLARE?202:247;
                float ideal=fmaxf(0,1-fabsf(offset+subpixel));
                float aa=mode==GOOD?ideal:mode==FAINT?.1f*ideal:0;
                unsigned src=hit?dark:light;
                unsigned input=(unsigned)lroundf(light+(dark-light)*aa);
                memset(rawColor+4*p,src,3);rawColor[p*4+3]=255;
                memset(reconstructed+4*p,input,3);reconstructed[p*4+3]=255;
                z[p]=hit && mode!=GLARE ? (step%2?.9982f:.85f):1;
                vel[2*p]=dx*v;vel[2*p+1]=dy*v;
            }
            g_n++;
            expose();
            recover_scene(W,H,frame[34],frame[35],0,0,0);
            readback(g_sharp,colorRead,control,4);
            CHECK(!memcmp(control,reconstructed,sizeof control));
            double mass=0;
            for(int along=-60;along<=60;along++)for(int off=-2;off<=2;off++){
                int x=axis==1?along:off+shift-along*dy;
                int y=axis==1?off+shift:along;
                int k=((y+H/2)*W+x+W/2)*4;
                int wanted=mode>=SPECK?control[k]:(int)lroundf(247-220*fmaxf(0,1-fabsf(off+subpixel)));
                referr+=abs(control[k]-wanted);err+=abs(recovered[k]-wanted);
                mass+=(247.-recovered[k])/220.;
                if(mode>=GOOD){altered+=abs(control[k]-recovered[k])>2;controls++;}
                total++;
            }
            mass/=121;
            if(step && step%9)variation=fmax(variation,fabs(mass-prior));
            prior=mass;
            worst=fmax(worst,fabs(mass-1));
        }
        printf("Wire %s: reference MAE %.3f, filtered %.3f, worst area error %.3f, change %.3f, altered %u/%u\n",
               name[mode],referr/total,err/total,worst,variation,altered,controls);
        if(mode<GOOD)bad+=err>referr*.45 || variation>.16 || worst>.5;
        else bad+=altered!=0;
    }
    g_reset_next=0;sky.valid=0;
    memcpy(frame,saved,sizeof saved);g_sharpness=sharp;
    CHECK(!bad);
}

// Include real gaps in jittered geometry. The long rail has a matching
// support six pixels below it. A distant twig has no such support.
static void broken_lines_test(void){
    float saved[36];memcpy(saved,frame,sizeof saved);
    float sharp=g_sharpness;
    g_sharpness=0;g_gl_frame=~0u;
    memset(frame,0,sizeof frame);
    frame[0]=frame[5]=frame[10]=frame[15]=frame[18]=frame[21]=frame[23]=frame[26]=1;
    frame[32]=W;frame[33]=H;prior_valid=1;
    enum {RAIL,TWIG,CLEAR,CUT,PARALLAX,NEAR_OBJECT,BROKEN_DECK,GLASS,LONG_GAP,CASES};
    memset(layer,0,sizeof layer);
    for(int mode=0;mode<CASES;mode++){
        int vertical=mode==TWIG;
        for(int step=0;step<5;step++){
            int dx=3*step,px=W/2-dx,py=H/2;
            int center=py*W+px;
            g_reset_next=!step || (mode==CUT && step==1);
            for(int y=0;y<H;y++)for(int x=0;x<W;x++){
                int p=y*W+x,off=vertical?x-px:y-py;
                int along=vertical?y-py:x-px;
                int gap=mode==LONG_GAP?65:vertical?3:17;
                int hit=off==0 && (!step || (mode!=CLEAR && abs(along)>gap));
                int deck=mode!=TWIG && off>=5 && (mode!=BROKEN_DECK || abs(along)>12);
                int color=hit?(vertical?70:178):(deck?148:236);
                memset(rawColor+p*4,color,3);rawColor[p*4+3]=255;
                memset(reconstructed+p*4,hit?236:color,3);reconstructed[p*4+3]=255;
                z[p]=hit?(mode==NEAR_OBJECT?.84f:vertical?.9995f:.994f):deck?.994f:1;
                vel[p*2]=mode==PARALLAX && hit?55:3;vel[p*2+1]=0;
                layer[p*4+3]=(mode==GLASS && step && abs(off)<3 && abs(along)<5)?.5f:0;
            }
            g_n++;
            if(mode==GLASS){
                upload(gun,layer,16);
                fgb_gun_layer(gunView,g_dcopy_srv,gunView,g_dcopy_srv);
            }else g_gl_frame=~0u;
            expose();
            if(!step)continue;
            int strength=236-recovered[center*4];
            int expect=mode==RAIL || (mode==TWIG && step<=2) || (mode==BROKEN_DECK && step<=2);
            if(expect?strength<10:abs(strength)>1)printf("Gap mode %d step %d signal %d\n",mode,step,strength);
            CHECK(expect?strength>=10:abs(strength)<=1);
            CHECK(recovered[center*4+3]==255);
            CHECK(abs((int)recovered[(center+(vertical?2:2*W))*4]-236)<=1);
        }
    }
    // A two-sample tip at 51/53 metres must retain its contrast through
    // the clip change from the walking sequence. Compare with a fixed lens.
    const float planes[]={.660594f,1.01476f,.992106f,.966897f,.943076f};
    int reference[5]={0};
    frame[20]=frame[22]=.011f;frame[21]=frame[23]=.999f;
    frame[3]=6.f/W;g_gl_frame=~0u;
    for(int change=0;change<2;change++){
        for(int t=0;t<5;t++){
            g_n++;g_reset_next=!t;
            frame[24]=change?planes[t]:.07f;
            frame[25]=change && t?planes[t-1]:frame[24];
            frame[10]=frame[26]=frame[25]/frame[24];frame[11]=1-frame[26];
            frame[19]=change && t==1;
            int p=(H/2)*W+W/2-3*t;
            for(int i=0;i<N;i++){
                int hit=t && t<4 && (i==p || i==p+W);
                z[i]=hit?.999f-.988f*frame[24]/(i==p?51:53):1;
                vel[2*i]=3;vel[2*i+1]=0;
                memset(rawColor+4*i,hit?70:236,3);rawColor[4*i+3]=255;
            }
            memcpy(reconstructed,rawColor,sizeof reconstructed);expose();
            int value=recovered[4*p];
            if(!change)reference[t]=value;
            else CHECK(abs(value-reference[t])<=1);
            if(t==1)CHECK(value>90 && value<120);
            if(t==4)CHECK(value==236);
        }
    }
    printf("Tip across clip change: %d %d %d %d %d, matched fixed lens\n",
        reference[0],reference[1],reference[2],reference[3],reference[4]);
    memset(layer,0,sizeof layer);upload(gun,layer,16);
    g_reset_next=0;g_gl_frame=~0u;sky.valid=0;
    memcpy(frame,saved,sizeof saved);g_sharpness=sharp;
    puts("Rail and twig coverage, motion, expiry, reset, glass and unrelated silhouettes passed");
}
