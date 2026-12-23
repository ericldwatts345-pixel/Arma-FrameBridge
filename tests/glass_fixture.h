#pragma once
#ifdef GLASS_PROFILE
static void glass_bench(ID3D11Texture2D *input,int route,int scope){
    ID3D11Query *q[3]={0};
    enum{ITERATIONS=9,LOOPS=6};
    for(int i=0;i<3;i++){
        D3D11_QUERY_DESC d={i?D3D11_QUERY_TIMESTAMP:D3D11_QUERY_TIMESTAMP_DISJOINT,0};
        OK(ID3D11Device_CreateQuery(g_dev,&d,&q[i]));
    }
    double sample[ITERATIONS];
    for(int n=-2;n<ITERATIONS;n++){
        ID3D11DeviceContext_Begin(g_ctx,(ID3D11Asynchronous*)q[0]);
        ID3D11DeviceContext_End(g_ctx,(ID3D11Asynchronous*)q[1]);
        for(int i=0;i<LOOPS;i++)scene_color(RES(input),W,H,-.25f,-.25f);
        ID3D11DeviceContext_End(g_ctx,(ID3D11Asynchronous*)q[2]);
        ID3D11DeviceContext_End(g_ctx,(ID3D11Asynchronous*)q[0]);
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d;UINT64 t[2];
        read_profile(q[0],&d,sizeof d);
        for(int i=0;i<2;i++)read_profile(q[i+1],&t[i],8);
        if(n<0)continue;
        CHECK(!d.Disjoint && d.Frequency);
        double us=1e6*(t[1]-t[0])/d.Frequency/LOOPS;
        int j=n;
        for(;j>0 && sample[j-1]>us;j--)sample[j]=sample[j-1];
        sample[j]=us;
    }
    printf("%dx%d scope %d, %s: median %.3f us, min %.3f max %.3f\n",W,H,scope,
        route==0?"copies and group search":route==1?"direct and group search":"direct and no match",
        sample[ITERATIONS/2],sample[0],sample[ITERATIONS-1]);
    for(int j=0;j<3;j++)ID3D11Query_Release(q[j]);
}
#endif
static void glass_test(void){
    CHECK(g_gli_uav && !g_gli_tmp && g_single_cs);
    ID3D11UnorderedAccessView *shared=g_gli_uav,*temp=NULL;
    ID3D11ComputeShader *fast=g_single_cs;
    ID3D11Texture2D *copy=create(DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_UNORDERED_ACCESS);
    ID3D11Texture2D *input=create(DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_SHADER_RESOURCE);
    ID3D11Texture2D *read=create(DXGI_FORMAT_R8G8B8A8_UNORM,0);
    OK(ID3D11Device_CreateUnorderedAccessView(g_dev,RES(copy),NULL,&temp));
    static UINT ref[N],out[N],src[N];
    for(int i=0;i<N;i++){
        src[i]=0xff000000 | ((i*683u+68891u)&0xffffff);z[i]=.66f;
    }
    upload(raw,z,4);upload(g_d32,z,4);upload(input,src,4);
    g_world_filter=0;g_lr_frame=~0u;
    fgb_gun_layer(gunView,g_dcopy_srv,gunView,g_dcopy_srv);
    for(int scope=0;scope<3;scope++){
        memset(layer,0,sizeof layer);
        if(scope){
            int half=scope==1?W/12:W/5;
            for(int y=0;y<H;y++)for(int x=0;x<W;x++){
                int dx=x-W/2,dy=y-H/2;
                if(dx*dx+dy*dy<half*half)layer[4*(y*W+x)+3]=(abs(dx)<2 || abs(dy)<2)?.95f:.36f;
            }
        }
        upload(gun,layer,16);
#ifndef GLASS_PROFILE
        for(int fill=0;fill<3;fill++){
#else
        for(int fill=2;fill<3;fill++){
#endif
            fgb_set_fill_mode(fill);
            for(int route=0;route<3;route++){
                g_gli_uav=route?shared:temp;
                g_gli_tmp=route?NULL:copy;
                g_single_cs=route==2?fast:NULL;
                scene_color(RES(input),W,H,-.25f,-.25f);
                readback(g_gl_orig,read,out,4);
                for(int y=0;y<H;y++)for(int x=0;x<W;x++)
                    CHECK(out[y*W+x]==src[min(y,H-2)*W+min(x,W-2)]);
                readback(g_hud,read,out,4);
                if(route==0)memcpy(ref,out,sizeof ref);
                else CHECK(!memcmp(out,ref,sizeof ref));
                if(scope)CHECK(out[(H/2)*W+W/2]!=src[(H/2)*W+W/2]);
#ifdef GLASS_PROFILE
                glass_bench(input,route,scope);
#endif
            }
        }
    }
    g_gl_frame=~0u;g_world_filter=1;
    ID3D11UnorderedAccessView_Release(temp);ID3D11Texture2D_Release(copy);
    ID3D11Texture2D_Release(input);ID3D11Texture2D_Release(read);
    puts("Glass copies, direct output, no-match, jitter edges and original colors passed");
}
