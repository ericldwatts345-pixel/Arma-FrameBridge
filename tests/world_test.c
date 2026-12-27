/* End-to-end D3D11 tests of the World foreground and exposure passes.
   No game, swapchain, downloads or game images required. */
#include "test_driver.h"
#include "../fgbridge.c"
#include <stdarg.h>
#define CHECK(x) do{if(!(x)){printf("FAILED line %d: %s\n",__LINE__,#x);exit(1);}}while(0)
#define OK(x) CHECK(SUCCEEDED(x))
#define RES(x) ((ID3D11Resource*)(x))
#ifndef TEST_WIDTH
#define TEST_WIDTH 448
#define TEST_HEIGHT 252
#endif
enum { W=TEST_WIDTH,H=TEST_HEIGHT,N=W*H };
static float frame[36],z[N],old[N],layer[N*4],vel[N*2];
static ID3D11Texture2D *raw,*previous,*gun,*staging;
static ID3D11ShaderResourceView *gunView;
static pD3DCompile compiler;
static void report(const char *fmt,...) {
    va_list args;va_start(args,fmt);vprintf(fmt,args);va_end(args);puts("");
}
static ID3D11Texture2D *create(DXGI_FORMAT fmt,UINT bind) {
    D3D11_TEXTURE2D_DESC d={W,H,1,1,fmt,{1,0},bind?D3D11_USAGE_DEFAULT:D3D11_USAGE_STAGING,
        bind,bind?0:D3D11_CPU_ACCESS_READ,0};
    ID3D11Texture2D *t=NULL;
    OK(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&t));return t;
}
static void upload(ID3D11Texture2D *tex,const void *data,UINT bytes) {
    ID3D11DeviceContext_UpdateSubresource(g_ctx,RES(tex),0,NULL,data,W*bytes,0);
}
static void readback(ID3D11Texture2D *tex,ID3D11Texture2D *tmp,void *out,UINT bytes) {
    ID3D11DeviceContext_CopyResource(g_ctx,RES(tmp),RES(tex));
    D3D11_MAPPED_SUBRESOURCE m;
    OK(ID3D11DeviceContext_Map(g_ctx,RES(tmp),0,D3D11_MAP_READ,0,&m));
    for(int y=0;y<H;y++)memcpy((BYTE*)out+y*W*bytes,(BYTE*)m.pData+y*m.RowPitch,W*bytes);
    ID3D11DeviceContext_Unmap(g_ctx,RES(tmp),0);
}
static ID3D11ComputeShader *shader(const char *source) {
    ID3DBlob *code=NULL,*err=NULL;
    HRESULT hr=compiler(source,strlen(source),"world-test",NULL,NULL,"cs","cs_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&err);
    if(err){puts(ID3D10Blob_GetBufferPointer(err));ID3D10Blob_Release(err);}
    OK(hr);
    ID3D11ComputeShader *cs=NULL;
    OK(ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(code),ID3D10Blob_GetBufferSize(code),NULL,&cs));
    ID3D10Blob_Release(code);return cs;
}
static void init(void) {
    OK(D3D11CreateDevice(NULL,TEST_DRIVER,NULL,0,NULL,0,D3D11_SDK_VERSION,&g_dev,NULL,&g_ctx));
    compiler=(pD3DCompile)(void*)GetProcAddress(LoadLibraryExA("d3dcompiler_47.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32),"D3DCompile");
    CHECK(compiler);
    g_log=report;g_w=g_rw=W;g_h=g_rh=H;g_n=10;g_world_filter=1;
    UINT rd=D3D11_BIND_SHADER_RESOURCE,rw=rd|D3D11_BIND_UNORDERED_ACCESS;
    raw=create(DXGI_FORMAT_R32_FLOAT,rd);previous=create(DXGI_FORMAT_R32_FLOAT,rd);
    gun=create(DXGI_FORMAT_R32G32B32A32_FLOAT,rd);
    g_hud=create(DXGI_FORMAT_R8G8B8A8_UNORM,rw);
    g_d32=create(DXGI_FORMAT_R32_FLOAT,rw);g_mv=create(DXGI_FORMAT_R32G32_FLOAT,rw);
    staging=create(DXGI_FORMAT_R32G32_FLOAT,0);
    OK(ID3D11Device_CreateShaderResourceView(g_dev,RES(raw),NULL,&g_dcopy_srv));
    OK(ID3D11Device_CreateShaderResourceView(g_dev,RES(previous),NULL,&prior_depth_srv));
    OK(ID3D11Device_CreateShaderResourceView(g_dev,RES(gun),NULL,&gunView));
    OK(ID3D11Device_CreateUnorderedAccessView(g_dev,RES(g_mv),NULL,&g_mv_uav));
    OK(ID3D11Device_CreateUnorderedAccessView(g_dev,RES(g_d32),NULL,&g_d32_uav));
    D3D11_BUFFER_DESC bd={sizeof frame,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER,0,0,0};
    OK(ID3D11Device_CreateBuffer(g_dev,&bd,NULL,&g_cb));
    g_cs=shader(cs_src);
    CHECK(hand_init(compiler) && gl_init() && hand.cs && g_gli_cs);
    frame[0]=frame[5]=frame[10]=frame[15]=1;
    frame[18]=1;frame[20]=frame[22]=.011f;frame[21]=frame[23]=.999f;
    frame[32]=W;frame[33]=H;prior_valid=1;
    fgb_set_world_range(.011f,.999f);
}
static void project(void) {
    upload(raw,z,4);upload(previous,old,4);
    ID3D11DeviceContext_UpdateSubresource(g_ctx,RES(g_cb),0,NULL,frame,0,0);
    ID3D11ShaderResourceView *in[]={g_dcopy_srv,prior_depth_srv,hand_estimate(W,H)};
    ID3D11UnorderedAccessView *out[]={g_d32_uav,g_mv_uav},*nulls[2]={0};
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx,0,1,&g_cb);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,3,in);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,2,out,NULL);
    ID3D11DeviceContext_CSSetShader(g_ctx,g_cs,NULL,0);
    ID3D11DeviceContext_Dispatch(g_ctx,(W+7)/8,(H+7)/8,1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,2,nulls,NULL);
}
static void overlay(void) {
    upload(gun,layer,16);
    fgb_gun_layer(gunView,g_dcopy_srv,gunView,g_dcopy_srv);
    scene_color((ID3D11Resource*)g_hud,W,H,0,0);
    readback(g_mv,staging,vel,8);
}
static float shapeZ(int x,int y) {
    if(x<108||x>=329||y<50||y>=198)return 1;
    if(x>=195&&x<246&&y>=65&&y<124)return .9989f;
    return .0095f+.00011f*sinf(.09f*x+.013f*y)+.00016f*cosf(.067f*y-.019f*x);
}
static void shape_test(void) {
    // Camera translation produces >200 pixels in the wrong projection.
    frame[2]=-1.125f;frame[3]=1.125f;
    int steps[][2]={{0,0},{3,-2},{-9,5},{17,13},{24,-12},{-32,25}};
    for(unsigned t=0;t<_countof(steps);t++){
        int dx=steps[t][0],dy=steps[t][1];
        for(int y=0;y<H;y++)for(int x=0;x<W;x++){
            int p=y*W+x;
            z[p]=shapeZ(x,y);old[p]=shapeZ(x-dx,y-dy);
            // Black material with two kinds of imperfect redraw coverage.
            layer[4*p+3]=z[p]<.011f?(x<150?0:x<240?1.45f:2):0;
        }
        ++g_n;project();
        // Even without an isolated gun redraw the geometry pass should run.
        readback(g_mv,staging,vel,8);
        int before=0;
        for(int p=0;p<N;p++)if(z[p]<.011f)before+=hypotf(vel[2*p]-dx,vel[2*p+1]-dy)<1.1f;
        overlay();
        int count=0,accurate=0,holes=0;
        double total=0;
        for(int p=0;p<N;p++){
            float x=vel[2*p],y=vel[2*p+1];
            CHECK(isfinite(x)&&isfinite(y));
            if(z[p]>=.011f){CHECK(fabsf(x)<.10f&&fabsf(y)<.001f);continue;}
            CHECK(fabsf(x)<45&&fabsf(y)<45);
            float e=hypotf(x-dx,y-dy);
            count++;accurate+=e<1.1f;holes+=(x==0&&y==0);total+=e;
        }
        printf("Dark foreground %d,%d: within 1.1 px %d/%d, zero %d, mean error %.3f\n",dx,dy,accurate,count,holes,total/count);
        CHECK(accurate>count*.975 && before>count*.975);
    }
    // Clear the prior mask, then simulate a camera reset. Neither may
    // follow a stale match, even with the same unlit weapon in view.
    for(int pass=0;pass<2;pass++){
        for(int p=0;p<N;p++)old[p]=pass?shapeZ(p%W-3,p/W+2):1;
        frame[18]=!pass;g_reset_next=pass;g_n++;project();overlay();
        for(int p=0;p<N;p++)if(z[p]<.011f)CHECK(vel[2*p]==0 && vel[2*p+1]==0);
    }
    frame[2]=frame[3]=0;frame[18]=1;g_reset_next=0;
}
static unsigned char rawColor[N*4],reconstructed[N*4],recovered[N*4];
static ID3D11Texture2D *colorRead;
static void init_recovery(void) {
    CHECK(world_compute("fgbsharp",sharp_src,"cs",D3DCOMPILE_OPTIMIZATION_LEVEL3,&g_sharp_cs));
    g_sharp=create(DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_UNORDERED_ACCESS);
    colorRead=create(DXGI_FORMAT_R8G8B8A8_UNORM,0);
    OK(ID3D11Device_CreateUnorderedAccessView(g_dev,RES(g_sharp),NULL,&g_sharp_uav));
    OK(ID3D11Device_CreateShaderResourceView(g_dev,RES(g_mv),NULL,&g_motion_srv));
    OK(ID3D11Device_CreateShaderResourceView(g_dev,RES(g_hud),NULL,&g_scene_srv));
    for(int i=0;i<2;i++){
        g_srout[i]=create(DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_SHADER_RESOURCE);
        OK(ID3D11Device_CreateShaderResourceView(g_dev,RES(g_srout[i]),NULL,&g_srout_srv[i]));
    }
    D3D11_BUFFER_DESC bd={16,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER,0,0,0};
    OK(ID3D11Device_CreateBuffer(g_dev,&bd,NULL,&g_sharp_cb));
    CHECK(phase_init(compiler));
    CHECK(sky_init());
}
static void expose(void) {
    upload(raw,z,4);upload(g_mv,vel,8);
    upload(g_hud,rawColor,4);upload(g_srout[g_n&1],reconstructed,4);
    ID3D11DeviceContext_UpdateSubresource(g_ctx,RES(g_cb),0,NULL,frame,0,0);
    recover_scene(W,H,frame[34],frame[35],1,0,0);
    readback(g_sharp,colorRead,recovered,4);
}
static void sky_test(void) {
    int p=90*W+115;
    memset(rawColor,33,sizeof rawColor);memset(reconstructed,29,sizeof reconstructed);
    memset(vel,0,sizeof vel);memset(layer,0,sizeof layer);
    for(int i=0;i<N;i++)z[i]=1;
    for(int test=0;test<7;test++){
        // A long thin object moves out of view. Look back 21 px, preserve
        // real detail, glass, mixed coverage and the unexposed background.
        int offset=21;
        g_reset_next=1;
        for(int i=0;i<32;i++)z[p+offset+i]=.991f;
        g_n++;expose();
        CHECK(recovered[4*p]==29);
        g_reset_next=0;
        for(int i=0;i<32;i++)z[p+offset+i]=1;
        for(int i=0;i<N;i++)vel[2*i]=(float)offset;
        z[p+8+W]=.991f;
        rawColor[4*(p+11)]=3;
        layer[4*(p+15)+3]=.5f;upload(gun,layer,16);
        g_n++;
        if(test==1)g_reset_next=1;
        if(test==2)discontinuity=1;
        if(test==3)frame[18]=0;
        if(test==4)g_n++;
        if(test==5)prior_valid=0;
        if(test==6)vel[2*p]=W+offset;
        fgb_gun_layer(gunView,g_dcopy_srv,gunView,g_dcopy_srv);
        expose();
        CHECK(recovered[4*p]==(test?29:33));
        CHECK(recovered[4*(p-1)]==29 && recovered[4*(p+8)]==29);
        CHECK(recovered[4*(p+12)]==29 && recovered[4*(p+15)]==29);
        CHECK(recovered[4*p+3]==29);
        memset(vel,0,sizeof vel);z[p+8+W]=1;
        if(test==0){
            for(int h=2;h<=17;h++){
                g_n++;expose();
                if(h<=6)CHECK(recovered[4*p]==33);
            }
            CHECK(recovered[4*p]==29);
        }
        g_reset_next=discontinuity=0;prior_valid=1;frame[18]=1;
    }
    puts("Exposed sky transport, edges, expiry, cuts, gaps and reset passed");
}
#include "instance_test.h"
#if defined(OM_PROFILE) || defined(GLASS_PROFILE)
#include "classify_profile.h"
#endif
#include "glass_fixture.h"
static void phase_test(void){
    // Calibrate only against the reconstructed image. A matching texture in
    // the input, an isolated grating, or no clear sky must veto the response.
    memset(vel,0,sizeof vel);g_reset_next=1;
    for(int mode=0;mode<5;mode++){
        for(int y=0;y<H;y++)for(int x=0;x<W;x++){
            int i=y*W+x;
            z[i]=mode==1?.91f:1;
            int mask=((x>>1)&1)?2:-2;
            if(mode==2 && x>W/2)mask=-mask;
            if(mode==3 && x>W/2)mask=0;
            for(int k=0;k<4;k++){
                rawColor[4*i+k]=mode==4?48+mask:48;
                reconstructed[4*i+k]=48+mask;
            }
        }
        g_n++;expose();
        for(int i=0;i<N;i++){
            for(int c=0;c<3;c++)CHECK(recovered[4*i+c]==(mode?reconstructed[4*i+c]:48));
            CHECK(recovered[4*i+3]==reconstructed[4*i+3]);
        }
    }
    g_reset_next=0;
    puts("Measured grid removal, two-sided agreement, input and coverage vetoes passed");
}
static void invalid_depth_test(void) {
    ID3D11Texture2D *read=create(DXGI_FORMAT_R32_FLOAT,0);
    for(int i=0;i<N;i++){z[i]=.96f;vel[i*2]=120;vel[i*2+1]=-20;}
    upload(g_d32,z,4);upload(g_mv,vel,8);
    prior_valid=g_have_prev=sky.valid=1;g_reset_next=0;
    clear_projection();
    readback(g_d32,read,z,4);readback(g_mv,staging,vel,8);
    for(int i=0;i<N;i++)CHECK(z[i]==1 && vel[i*2]==0 && vel[i*2+1]==0);
    CHECK(!prior_valid && !sky.valid && !g_have_prev && g_reset_next);
    ID3D11Texture2D_Release(read);
    puts("Menu and missing-depth textures cleared");
}
// Read what the actual camera entry point uploads. Supplying zoom flags to
// the shader by hand misses a CPU-side invalidation of an otherwise good pair.
static void clip_pair_test(ID3D11Texture2D *depth){
    ID3D11Buffer *copy=NULL;
    D3D11_BUFFER_DESC d={sizeof frame,D3D11_USAGE_STAGING,0,D3D11_CPU_ACCESS_READ,0,0};
    OK(ID3D11Device_CreateBuffer(g_dev,&d,NULL,&copy));
    float view[16]={1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,1,0};
    // Clip levels from the walking-camera sequence. Include a false change
    // (unchanged projection), a large cut and a missing intervening frame.
    const float nearPlane[]={.07f,.218217f,.250748f,.284914f,.284914f,.358f,.398f,.447f};
    const int valid[]={0,0,1,1,1,0,1,0},zoom[]={0,0,1,1,0,0,1,0};
    for(int i=0;i<(int)_countof(nearPlane);i++){
        g_n+=i==5?2:1;g_reset_next=i==0;last_scene_tick.QuadPart=0;
        fgb_set_eye_near(nearPlane[i]);
        view[11]=-(i==7?nearPlane[6]:nearPlane[i]);
        CHECK(fgb_make_vectors(RES(depth),view));
        CHECK(prior_valid==valid[i] && !!g_reset_next==(i==0 || i==1 || i==7));
        ID3D11DeviceContext_CopyResource(g_ctx,RES(copy),RES(g_cb));
        D3D11_MAPPED_SUBRESOURCE mapped;
        OK(ID3D11DeviceContext_Map(g_ctx,RES(copy),0,D3D11_MAP_READ,0,&mapped));
        const float *cb=mapped.pData;
        CHECK(cb[18]==valid[i] && cb[19]==zoom[i]);
        ID3D11DeviceContext_Unmap(g_ctx,RES(copy),0);
    }
    ID3D11Buffer_Release(copy);
    puts("Camera clip continuity, reset, inconsistent matrix, frame gap and uploaded flags passed");
}
// Go through the actual two-frame camera entry point and the production
// state save/restore. Running the two shaders directly can hide a stale
// compute-shader binding or a broken depth-buffer swap.
static void camera_entry_test(void) {
    static unsigned packed[N];
    static FgbShared shared;
    static const float view[16]={1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    ID3D11DeviceContext_ClearState(g_ctx);
    ID3D11ShaderResourceView_Release(g_dcopy_srv);g_dcopy_srv=NULL;
    ID3D11ShaderResourceView_Release(prior_depth_srv);prior_depth_srv=NULL;
    ID3D11Buffer_Release(g_cb);
    D3D11_BUFFER_DESC desc={sizeof frame,D3D11_USAGE_DYNAMIC,D3D11_BIND_CONSTANT_BUFFER,D3D11_CPU_ACCESS_WRITE,0,0};
    OK(ID3D11Device_CreateBuffer(g_dev,&desc,NULL,&g_cb));
    g_live=1;g_sh=&shared;g_waited=1;
    g_helper=CreateEventW(NULL,TRUE,FALSE,NULL);
    CHECK(g_helper);
    ID3D11Texture2D *read=create(DXGI_FORMAT_R32_FLOAT,0);
    for(int format=0;format<2;format++){
        UINT flags=D3D11_BIND_DEPTH_STENCIL|(format?0:D3D11_BIND_SHADER_RESOURCE);
        ID3D11Texture2D *depth=create(format?DXGI_FORMAT_D24_UNORM_S8_UINT:DXGI_FORMAT_R24G8_TYPELESS,flags);
        for(int f=0;f<3;f++){
            g_reset_next=f!=1;g_n++;
            for(int i=0;i<N;i++){
                float d=shapeZ(i%W-(f?0:13),i/W+(f?0:7));
                packed[i]=(unsigned)(d*16777215.f+.5f);
                if(d==1)packed[i]=0xffffff;
            }
            upload(depth,packed,4);
            // Make stale writes visible even when the camera hasn't moved.
            static const float sentinel[4]={-.5f,-.5f};
            ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g_ctx,g_d32_uav,sentinel);
            ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g_ctx,g_mv_uav,sentinel);
            ID3D11DeviceContext_CSSetShader(g_ctx,g_sharp_cs,NULL,0);
            last_scene_tick.QuadPart=0;
            CHECK(fgb_make_vectors(RES(depth),view) && g_have_prev);
            ID3D11ComputeShader *restored=NULL;
            ID3D11DeviceContext_CSGetShader(g_ctx,&restored,NULL,NULL);
            CHECK(restored==g_sharp_cs);
            ID3D11ComputeShader_Release(restored);
            readback(g_d32,read,z,4);readback(g_mv,staging,vel,8);
            int hits=0,count=0;
            for(int i=0;i<N;i++){
                float d=packed[i]/16777215.f;
                float expect=d>=.011f && d<=.999f?(d-.011f)/.988f:d;
                CHECK(fabsf(z[i]-expect)<.000001f);
                if(d<.011f && f==1) {
                    count++;hits+=hypotf(vel[2*i]-13,vel[2*i+1]+7)<1.1f;
                } else CHECK(fabsf(vel[2*i])<.001f && fabsf(vel[2*i+1])<.001f);
            }
            if(f==1) CHECK(hand.frame==g_n && hits>.975f*count && count>28000);
        }
        if(format==1)clip_pair_test(depth);
        ID3D11Texture2D_Release(depth);
    }
    // The same dimensions with a different format must not reuse stale
    // data or leave the helper looking at the previous frame's texture.
    g_n++;
    CHECK(fgb_make_vectors(RES(raw),view) && !g_have_prev && invalid_depth_frame==g_n && !prior_valid);
    readback(g_d32,read,z,4);readback(g_mv,staging,vel,8);
    for(int i=0;i<N;i++)CHECK(z[i]==1 && vel[2*i]==0 && vel[2*i+1]==0);
    ID3D11Texture2D_Release(read);
    CloseHandle(g_helper);g_helper=NULL;g_sh=NULL;g_live=0;
    puts("Production R24 camera and hand dispatch, state restore and reset passed");
}
// Use an actual full-sized bound writable destination. The game bridge
// harness usually has no DSV at this point, so it cannot test this mapping.
static void depth_resample_test(UINT w,UINT h,UINT rw,UINT rh){
    size_t count=(size_t)rw*rh;
    float *src=malloc(count*sizeof(float));
    CHECK(src);
    for(size_t i=0;i<count;i++)src[i]=(float)(1+(i%65534))/65536.f;
    D3D11_TEXTURE2D_DESC d={rw,rh,1,1,DXGI_FORMAT_R32_FLOAT,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE,0,0};
    ID3D11Texture2D *source=NULL,*out=NULL,*st=NULL;
    D3D11_SUBRESOURCE_DATA init={src,4*rw,0};
    OK(ID3D11Device_CreateTexture2D(g_dev,&d,&init,&source));
    FGB_DROP(g_dcopy_srv);
    OK(ID3D11Device_CreateShaderResourceView(g_dev,RES(source),NULL,&g_dcopy_srv));
    d.Format=DXGI_FORMAT_R32_TYPELESS;d.Width=w;d.Height=h;d.BindFlags=D3D11_BIND_DEPTH_STENCIL;
    OK(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&out));
    d.BindFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    OK(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&st));
    D3D11_DEPTH_STENCIL_VIEW_DESC vd={DXGI_FORMAT_D32_FLOAT,D3D11_DSV_DIMENSION_TEXTURE2D,0,{0}};
    ID3D11DepthStencilView *write=NULL,*readonly=NULL;
    OK(ID3D11Device_CreateDepthStencilView(g_dev,RES(out),&vd,&write));
    vd.Flags=D3D11_DSV_READ_ONLY_DEPTH;
    OK(ID3D11Device_CreateDepthStencilView(g_dev,RES(out),&vd,&readonly));
    g_w=w;g_h=h;g_dw=g_rw=rw;g_dh=g_rh=rh;g_mv_frame=++g_n;
    invalid_depth_frame=~0u;
    unsigned before=g_up_frames;
    D3D11_VIEWPORT vp={0,0,(float)w,(float)h,0,1};
    ID3D11DeviceContext_RSSetViewports(g_ctx,1,&vp);
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx,0,NULL,NULL);
    depth_upscale();CHECK(g_up_frames==before);
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx,0,NULL,readonly);
    depth_upscale();CHECK(g_up_frames==before);
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx,0,NULL,write);
    invalid_depth_frame=g_n;depth_upscale();CHECK(g_up_frames==before);
    invalid_depth_frame=~0u;
    vp.Width--;ID3D11DeviceContext_RSSetViewports(g_ctx,1,&vp);
    depth_upscale();CHECK(g_up_frames==before);
    vp.Width++;ID3D11DeviceContext_RSSetViewports(g_ctx,1,&vp);
    ID3D11DeviceContext_ClearDepthStencilView(g_ctx,write,D3D11_CLEAR_DEPTH,0,0);
    depth_upscale();CHECK(g_up_frames==before+1);
    ID3D11DepthStencilView *check=NULL;
    ID3D11DeviceContext_OMGetRenderTargets(g_ctx,0,NULL,&check);
    CHECK(check==write);FGB_DROP(check);
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx,0,NULL,NULL);
    ID3D11DeviceContext_CopyResource(g_ctx,RES(st),RES(out));
    D3D11_MAPPED_SUBRESOURCE m;
    OK(ID3D11DeviceContext_Map(g_ctx,RES(st),0,D3D11_MAP_READ,0,&m));
    UINT wrong=0;
    for(UINT y=0;y<h;y++)for(UINT x=0;x<w;x++){
        float sample=((float*)((BYTE*)m.pData+(size_t)y*m.RowPitch))[x];
        UINT sx=((2*x+1)*rw)/(2*w),sy=((2*y+1)*rh)/(2*h);
        if(src[sy*rw+sx]!=sample)wrong++;
    }
    ID3D11DeviceContext_Unmap(g_ctx,RES(st),0);
    printf("Depth %ux%u to %ux%u, %u/%u pixel mismatches\n",rw,rh,w,h,wrong,w*h);
    CHECK(!wrong);
    FGB_DROP(readonly);FGB_DROP(write);FGB_DROP(out);FGB_DROP(st);FGB_DROP(source);FGB_DROP(g_dcopy_srv);
    free(src);
}
#include "transport_test.h"
#include "carried_test.h"
#include "sequences_test.h"
#include "frame_path_test.h"
#include "thin_lines_test.h"
#include "interior_test.h"
int main(void){
#ifdef TEST_WIRE
    init();init_recovery();thin_lines_test();broken_lines_test();return 0;
#endif
#ifdef OM_PROFILE
    init();profile_classifier();return 0;
#endif
#ifdef GLASS_PROFILE
    init();glass_test();return 0;
#endif
    init();interior_test();shape_test();init_recovery();interior_light_test();
    sky_test();phase_test();thin_lines_test();broken_lines_test();records_test();
    test_coverage_policy();local_test();clipped_sweep_test();contact_test();separation_test();crossing_test();solid_blade_test();
    distant_test();zoom_test();walking_reveal_test();cabin_test();rotor_test();carried_test();sequence_tests();
#ifdef WORLD_EMBEDDED
    ProgramCounts fixed=fgb_program_counts();
    CHECK(fixed.hits>=9 && !fixed.misses);
    printf("Loaded %ld embedded shader requests without source fallback\n",fixed.hits);
#endif
    frame_path_test();readers_test();glass_test();
    invalid_depth_test();camera_entry_test();
    depth_resample_test(1920,1080,960,540);
    depth_resample_test(2560,1440,1920,1080);
    depth_resample_test(1919,1079,1279,719);
    depth_resample_test(2560,1440,1707,960);
    depth_resample_test(3440,1440,2293,960);
    depth_resample_test(3840,2160,2560,1440);
    depth_resample_test(1920,1080,1536,864);

    return 0;
}
