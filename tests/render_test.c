// Regression tests for a nearby surface far from the world origin and a
// clipped highlight crossing a dark detail in the untonemapped gun redraw.
#include "../fgbridge.c"
#include <stdarg.h>
#include "../helper/camvp.h"
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); return 1; } } while(0)
static void report(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); puts("");
}
enum { SIDE = 16, N = SIDE * SIDE };
static ID3D11Texture2D *texture(float *data, int channels, UINT flags) {
    D3D11_TEXTURE2D_DESC desc = {SIDE, SIDE, 1, 1, channels == 1 ? DXGI_FORMAT_R32_FLOAT : channels == 2 ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT,
        {1, 0}, D3D11_USAGE_DEFAULT, flags, 0, 0};
    D3D11_SUBRESOURCE_DATA init = {data, SIDE * channels * sizeof(float), 0};
    ID3D11Texture2D *tex = NULL;
    ID3D11Device_CreateTexture2D(g_dev, &desc, data ? &init : NULL, &tex);
    return tex;
}
static float component(ID3D11Texture2D *t, int x, int channels,int channel) {
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(t,&d);
    d.BindFlags=0; d.Usage=D3D11_USAGE_STAGING; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *read=NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&read))) return NAN;
    ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource *)read,(ID3D11Resource *)t);
    D3D11_MAPPED_SUBRESOURCE m;
    float v=NAN;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx,(ID3D11Resource *)read,0,D3D11_MAP_READ,0,&m))) {
        v=((float *)((char *)m.pData+8*m.RowPitch))[x*channels+channel];
        ID3D11DeviceContext_Unmap(g_ctx,(ID3D11Resource *)read,0);
    }
    ID3D11Texture2D_Release(read);
    return v;
}
static float pixel(ID3D11Texture2D *t,int x,int channels){return component(t,x,channels,0);}
static int glare(void) {
    CHECK(SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &g_dev, NULL, &g_ctx)));
    g_log = report;
    g_w = g_h = SIDE;
    float depth[N], hdr[4*N], redraw[4*N], scene[4*N];
    for (int i = 0; i < N; i++) {
        depth[i] = 0.01f;
        int x = i % SIDE;
        for (int c = 0; c < 3; c++) {
            hdr[4*i+c] = redraw[4*i+c] = 0.1f;
            scene[4*i+c] = x < 8 ? 1.0f : 0.4f;
        }
        hdr[4*i+3] = redraw[4*i+3] = 2;
        scene[4*i+3] = 1;
    }
    // The same subpixel dark feature in glare and in ordinary light.
    for (int c = 0; c < 3; c++) {
        redraw[4*(8*SIDE+4)+c] = 0.04f;
        redraw[4*(8*SIDE+12)+c] = 0.04f;
    }
    UINT bind = D3D11_BIND_SHADER_RESOURCE;
    g_hud = texture(scene, 4, bind);
    g_d32 = texture(depth, 1, bind);
    ID3D11Texture2D *hr = texture(hdr, 4, bind), *ho = texture(redraw, 4, bind), *out = texture(NULL, 4, D3D11_BIND_RENDER_TARGET);
    CHECK(g_hud && g_d32 && hr && ho && out && gl_init());
    ID3D11ShaderResourceView *r = NULL, *o = NULL;
    CHECK(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)hr, NULL, &r)));
    CHECK(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)ho, NULL, &o)));
    fgb_gun_layer(r, g_gl_d32_srv, o, g_gl_d32_srv);
    ID3D11Texture2D *read = NULL;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(out, &d);
    d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &read)));
    for (int i = -1; i <= 1; i++) {
        gun_composite((ID3D11Resource *)out, SIDE, SIDE, i * 0.4f, i * -0.4f);
        ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)read, (ID3D11Resource *)out);
        D3D11_MAPPED_SUBRESOURCE m;
        CHECK(SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)read, 0, D3D11_MAP_READ, 0, &m)));
        float *row = (float *)((char *)m.pData + 8 * m.RowPitch);
        float bright = row[4*4], dark = row[12*4], plain = row[9*4];
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)read, 0);
        printf("Clipped highlight %.4f, normal detail %.4f, normal background %.4f\n", bright, dark, plain);
        CHECK(bright > 0.99f && dark > 0.1f && dark < 0.3f && fabsf(plain - 0.4f) < 0.001f);
    }
    // Sweep an opaque weapon across sky. The temporal input should contain
    // sky under the edge but the visible composite must retain the weapon.
    CHECK(g_gli_cs);
    for (int frame=0; frame<9; frame++) {
        int edge = 5 + frame, active = frame < 3 || frame == 6 || frame==8;
        float sky=frame==2 ? .41f : .72f;
        ID3D11Texture2D *z=NULL,*v=NULL;
        g_n++; fgb_gun_layer(r,g_gl_d32_srv,o,g_gl_d32_srv);
        if (frame!=3 && frame!=7) { // Sky with depth alone, then terrain with early HDR. One pixel camera motion.
            float before[4*N], wz[N], cb[36]={0};
            for (int j=0;j<N;j++) { wz[j]=frame>=6 ? .92f : frame==4 ? .7f : 1.f; for(int k=0;k<4;k++) before[4*j+k]=.4f; }
            // Arma's early color can contain only the cleared HDR value
            // at the gun silhouette, even when terrain depth is available.
            if (frame==8) for(int j=0;j<N;j++) if(j%SIDE>=edge) {
                before[4*j]=1.75f; before[4*j+3]=.5f;
            }
            cb[0]=cb[5]=cb[10]=cb[15]=1; cb[3]=2.f/SIDE; cb[32]=cb[33]=SIDE;
            D3D11_BUFFER_DESC bd={sizeof cb,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER};
            D3D11_SUBRESOURCE_DATA data={cb};
            CHECK(SUCCEEDED(ID3D11Device_CreateBuffer(g_dev,&bd,&data,&g_cb)));
            ID3D11ShaderResourceView *rgb=NULL,*ds=NULL;
            CHECK(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource *)texture(before,4,bind),NULL,&rgb)));
            CHECK(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource *)texture(wz,1,bind),NULL,&ds)));
            z=texture(NULL,1,D3D11_BIND_UNORDERED_ACCESS);
            v=texture(NULL,2,D3D11_BIND_UNORDERED_ACCESS);
            CHECK(SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource *)z,NULL,&g_d32_uav)));
            CHECK(SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource *)v,NULL,&g_mv_uav)));
            g_dcopy_srv=g_gl_d32_srv;
            fgb_background(frame>=6 ? rgb : NULL,ds);
        }
        fgb_world_filter(frame != 3);
        for (int j=0;j<N;j++) {
            int gun = j%SIDE >= edge;
            depth[j] = gun ? .01f : frame >= 6 ? .92f : frame == 4 ? .7f : 1.f;
            hdr[4*j+3] = gun ? 2 : 0;
            redraw[4*j+3] = gun ? (frame == 5 ? .6f : 2.f) : 0;
            for (int ch=0;ch<3;ch++) {
                scene[4*j+ch] = gun ? .13f : sky;
                redraw[4*j+ch] = hdr[4*j+ch] = .1f;
            }
        }
        ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource *)g_hud,0,NULL,scene,SIDE*16,0);
        ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource *)g_d32,0,NULL,depth,SIDE*4,0);
        ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource *)hr,0,NULL,hdr,SIDE*16,0);
        ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource *)ho,0,NULL,redraw,SIDE*16,0);
        gun_glass_fill(SIDE,SIDE);
        ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource *)read,(ID3D11Resource *)g_hud);
        D3D11_MAPPED_SUBRESOURCE m;
        CHECK(SUCCEEDED(ID3D11DeviceContext_Map(g_ctx,(ID3D11Resource *)read,0,D3D11_MAP_READ,0,&m)));
        float *line = (float *)((char *)m.pData + 8*m.RowPitch);
        printf("Sky sweep %d, temporal edge %.3f\n",frame,line[4*edge]);
        CHECK(fabsf(line[4*edge]-(active ? sky : .13f))<.001f && fabsf(line[4*(edge-1)]-sky)<.001f);
        ID3D11DeviceContext_Unmap(g_ctx,(ID3D11Resource *)read,0);
        if (active) {
            CHECK(fabsf(pixel(z,edge,1)-(frame>=6 ? .92f : 1.f))<.001f);
            CHECK(fabsf(pixel(v,edge,2)-1.f)<.001f);
        }
        if (!active) continue;
        gun_composite((ID3D11Resource *)out,SIDE,SIDE,.25f,-.25f);
        ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource *)read,(ID3D11Resource *)out);
        CHECK(SUCCEEDED(ID3D11DeviceContext_Map(g_ctx,(ID3D11Resource *)read,0,D3D11_MAP_READ,0,&m)));
        line = (float *)((char *)m.pData + 8*m.RowPitch);
        CHECK(fabsf(line[4*edge]-.13f)<.001f);
        ID3D11DeviceContext_Unmap(g_ctx,(ID3D11Resource *)read,0);
    }
    // The camera vector at compressed weapon depth can exceed 300 px.
    // Use the redraw's translation, reject a skipped frame and protect glass.
    for (int i=0;i<10;i++) {
        g_n+=i%2==0 ? 2 : 1;
        int shift=i==1 ? 1 : i==5 || i==9 ? -6 : 0;
        float camera[2*N];
        for (int j=0;j<N;j++) {
            int x=j%SIDE,y=j/SIDE+(i==7 || i==9 ? -6 : 0);
            depth[j]=.0098f;
            camera[j*2]=310; camera[j*2+1]=-60;
            float val=.01f+.02f*(((x+16-shift)*7+y*5+x*y-shift*y)%13);
            if(i==1 && y==8 && x==5)val=0; // new optic edge in a moving block
            for (int ch=0;ch<3;ch++) hdr[4*j+ch]=redraw[4*j+ch]=val;
            hdr[4*j+3]=redraw[4*j+3]=i==3 ? .6f : 2.f;
        }
        ID3D11Texture2D *vel=texture(camera,2,D3D11_BIND_UNORDERED_ACCESS);
        CHECK(SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource *)vel,NULL,&g_mv_uav)));
        ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource *)g_d32,0,NULL,depth,SIDE*4,0);
        ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource *)hr,0,NULL,hdr,SIDE*16,0);
        ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource *)ho,0,NULL,redraw,SIDE*16,0);
        fgb_gun_layer(r,g_gl_d32_srv,o,g_gl_d32_srv);
        gun_glass_fill(SIDE,SIDE);
        float vx=pixel(vel,4,2);
        printf("Weapon tracking %d: %.2f px\n",i,vx);
        CHECK(vx==(i==1 ? -1.f : i==3 ? 310.f : i==5 || i==9 ? 6.f : 0.f));
        if(i==1)CHECK(pixel(vel,5,2)==0);
        if(i==7 || i==9)CHECK(component(vel,4,2,1)==-6.f);
    }
    return 0;
}
static int view_history_test(void) {
    RangeVotes votes={0};
    for(int i=0;i<6;i++)range_vote(&votes,0,.01f);
    range_vote(&votes,0,1);range_vote(&votes,.01f,.999f);range_vote(&votes,.01f,.999f);
    CHECK(range_pick(&votes).hi==1);
    range_vote(&votes,.01f,.999f);
    CHECK(range_pick(&votes).hi==.999f && range_pick(&votes).lo==.01f);
    range_vote(&votes,0,1);
    CHECK(range_pick(&votes).hi==1);
    float m[16]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    CHECK(!history_break(view_jump(m),100) && history_break(view_jump(m),100.01));
    CHECK(close_view(.250318f) && !close_view(10.f));
    CHECK(!clip_jump(.07f,.12f) && clip_jump(.07f,.3f) && clip_jump(NAN,.07f));
    CHECK(!clip_continuous(m,.07f,.11f,0)); // impossible identity with changed depth
    m[10]=1.5f;m[11]=-.5f;
    CHECK(clip_continuous(m,.07f,.105f,view_jump(m)));
    CHECK(!clip_continuous(m,.07f,.105f,.6f));
    m[10]=1;m[11]=0;
    m[2]=-120; m[3]=120; // large cockpit parallax, stationary far field
    CHECK(!history_break(view_jump(m),17));
    m[3]+=1;
    CHECK(history_break(view_jump(m),17));
    m[2]=m[3]=0; m[0]=m[5]=.5f;
    CHECK(history_break(view_jump(m),17));
    m[0]=m[5]=1.12f;
    CHECK(!history_break(view_jump(m),17));
    m[15]=-1;
    CHECK(history_break(view_jump(m),17));
    m[15]=1; m[0]=NAN;
    CHECK(history_break(view_jump(m),17));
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
    puts("View history and per-frame display settings passed");
    return 0;
}
static int terrain(void) {
    // Rotated, asymmetric camera (right = -Z, up = Y, forward = X).
    float test[16]={.1f,0,-2,0, -.05f,3,0,0, 1.0002f,0,0,-.80016f, 1,0,0,0};
    SceneProjection sp;
    CHECK(scene_projection(test,&sp));
    CHECK(fabsf(sp.camera.nearz-.8f)<.001f && fabsf(sp.camera.farz-4000)<2);
    CHECK(fabsf(sp.aspect-1.5f)<.001f && fabsf(sp.camera.right[2]+1)<.001f);
    CHECK(fabsf(sp.proj[8]-.1f)<.001f && fabsf(sp.proj[9]+.05f)<.001f);
    for (int i=0;i<4;i++) for (int j=0;j<4;j++) {
        float value=0;
        for (int k=0;k<4;k++) value+=sp.proj[i*4+k]*sp.inv[k*4+j];
        CHECK(fabsf(value-(i==j))<.00001f);
    }
    test[8]=1;
    CHECK(scene_projection(test,&sp) && sp.camera.farz>1000000 && isfinite(sp.camera.farz));
    test[0]=NAN; CHECK(!scene_projection(test,&sp));
    memset(test,0,sizeof test); CHECK(!scene_projection(test,&sp));
    // Looking down, a ground plane 1.6 m away. Move 0.2 mm at a 6500 m map coordinate.
    double prev[16] = {1,0,0,-6500, 0,1,0,0, 0,0,1,-0.8, 0,0,1,0};
    double cur[16], input[16], rounded[16];
    float vp[16], m[16];
    memcpy(cur, prev, sizeof cur);
    cur[3] -= 0.0002;
    for (int i = 0; i < 16; i++) rounded[i] = vp[i] = (float)cur[i];
    CHECK(camera_transform(rounded, prev, m));
    double old_px = 1280 * (m[2] * 0.5 + m[3]);
    fgb_set_vpd(cur);
    camera_input(input, vp);
    CHECK(camera_transform(input, prev, m));
    double px = 1280 * (m[2] * 0.5 + m[3]);
    printf("Ground motion at 1440p: rounded %.5f px, corrected %.5f px, expected 0.16 px\n", old_px, px);
    CHECK(fabs(px - 0.16) < 1e-5 && fabs(old_px) < 1e-5);
    g_n++;
    camera_input(input, vp);
    CHECK(input[3] == rounded[3]); // no stale camera from the previous frame
    double singular[16] = {0};
    CHECK(!camera_transform(singular, prev, m));
    return 0;
}
static int trails(void) {
    // Reconstruct a moving one-pixel antenna and a point against the sky.
    // The stale image includes both old silhouettes and a streak over ground.
    float now[4*N], old[4*N], weapon[4*N] = {0};
    for (int y = 0; y < SIDE; y++) for (int x = 0; x < SIDE; x++) {
        int j = 4*(y*SIDE+x);
        float bg = y < 11 ? .8f : .55f;
        for (int c = 0; c < 3; c++) {
            now[j+c] = (x == 4 || (x == 12 && y == 4)) ? .1f : bg;
            old[j+c] = (x == 1 || (x == 9 && y == 4) || (y == 13 && x > 6)) ? .25f : bg;
            // A partially resolved vehicle stripe, a sunlit silhouette and a washed-out sky.
            if (x == 7 && y >= 6 && y <= 8) { now[j+c] = .1f; old[j+c] = .53f; }
            if (x >= 10 && y >= 7 && y <= 9) {
                now[j+c] = x == 11 ? .12f : 1.f;
                old[j+c] = x == 11 ? .49f : .945f;
            }
            if (x == 11 && y >= 7 && y <= 9) weapon[j+3] = 2;
            if (x == 12 && y == 8) old[j+c] = .51f;
            if (x == 12 && y == 7) { weapon[j+3] = .5f; old[j+c] = .51f; }
            if (x == 14 && y == 8) old[j+c] = .955f;
            if (x == 8 && y == 10) old[j+c] = .68f; // stable antialiased boundary
        }
        now[j+3] = 1; old[j+3] = .75f;
    }
    float velocity[2*N] = {0};
    for (int y=0; y<=3; y++) {
        for (int x=6; x<=9; x++) {
            int i = y*SIDE+x;
            if (x==7) { velocity[2*i] = y==1 ? 989 : 38; velocity[2*i+1] = y==1 ? -442 : 0; }
            for (int c=0; c<3; c++) {
                now[4*i+c] = x==7 ? .08f : .8f;
                old[4*i+c] = x==7 ? .71f : x==8 ? .19f : .8f;
            }
        }
    }
    for (int y=11;y<SIDE;y++) for (int x=0;x<4;x++) {
        int i=y*SIDE+x;
        velocity[2*i] = 40;
        for (int c=0;c<3;c++) {
            now[4*i+c] = x==0 ? .05f : .85f;
            old[4*i+c] = x==1 && y==12 ? (c==0 ? .8f : .2f) : .55f;
        }
    }
    // A continuous missing bright-sky mast and a faint blade-shaped
    // afterimage. Keep the matching slow control pixel unchanged.
    for(int y=0;y<=2;y++)for(int x=11;x<SIDE;x++){
        int i=y*SIDE+x;
        if(x>=14)velocity[2*i]=900;
        for(int ch=0;ch<3;ch++){
            now[4*i+ch]=(x==12?.08f:1.f);
            old[4*i+ch]=x>=13?.978f:1.f;
        }
    }
    for (int c=0;c<3;c++) now[4*(14*SIDE+14)+c] = old[4*(14*SIDE+14)+c] = c ? .3f : .9f;
    // Bright sky, diagonal wire at eight pixels/frame, no axial continuation.
    for(int x=0;x<=2;x++)for(int y=6;y<=8;y++){
        int i=y*SIDE+x;
        velocity[2*i]=8;
        for(int ch=0;ch<3;ch++){now[4*i+ch]=x==y-6?.08f:1;old[4*i+ch]=1;}
    }
    ID3D11Texture2D *in[4] = {texture(old,4,D3D11_BIND_SHADER_RESOURCE), texture(now,4,D3D11_BIND_SHADER_RESOURCE), texture(weapon,4,D3D11_BIND_SHADER_RESOURCE),texture(velocity,2,D3D11_BIND_SHADER_RESOURCE)};
    ID3D11ShaderResourceView *srv[4] = {0};
    for (int i = 0; i < 4; i++) CHECK(in[i] && SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource *)in[i],NULL,&srv[i])));
    ID3D11Texture2D *out = texture(NULL,4,D3D11_BIND_UNORDERED_ACCESS), *read = NULL;
    ID3D11UnorderedAccessView *uav = NULL;
    CHECK(out && SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource *)out,NULL,&uav)));
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(out,&td);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&td,NULL,&read)));
    pD3DCompile compile = (pD3DCompile)(void *)GetProcAddress(GetModuleHandleW(L"d3dcompiler_47.dll"),"D3DCompile");
    ID3DBlob *code = NULL, *err = NULL;
    CHECK(compile);
    HRESULT hr = compile(sharp_src,strlen(sharp_src),"world",NULL,NULL,"cs","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&err);
    if (err) puts((const char *)ID3D10Blob_GetBufferPointer(err));
    CHECK(SUCCEEDED(hr));
    ID3D11ComputeShader *cs = NULL;
    CHECK(SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(code),ID3D10Blob_GetBufferSize(code),NULL,&cs)));
    ID3D11DeviceContext_CSSetShader(g_ctx,cs,NULL,0);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,4,srv);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx,0,1,&g_gl_cb);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&uav,NULL);
    float darkest = 1, lightest = 0;
    for (int i = 0; i <= 9; i++) {
        float k[4] = {0, i ? halton(i,2)-.5f : 0, i ? halton(i,3)-.5f : 0, i != 9};
        ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource *)g_gl_cb,0,NULL,k,0,0);
        ID3D11DeviceContext_Dispatch(g_ctx,2,2,1);
        ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource *)read,(ID3D11Resource *)out);
        D3D11_MAPPED_SUBRESOURCE m;
        CHECK(SUCCEEDED(ID3D11DeviceContext_Map(g_ctx,(ID3D11Resource *)read,0,D3D11_MAP_READ,0,&m)));
#define PIX(x,y) (((float *)((char *)m.pData + (y)*m.RowPitch))[4*(x)])
        printf("Filter %.0f, jitter %.2f: old line %.3f, new line %.3f, old point %.3f, new point %.3f, ground %.3f, edge %.3f\n",
               k[3], k[1], PIX(1,4),PIX(4,4),PIX(9,4),PIX(12,4),PIX(10,13),PIX(8,10));
        printf("Stripe %.3f, sun edge %.3f, bright sky %.3f\n", PIX(7,7),PIX(11,8),PIX(14,8));
        if (i == 9) { CHECK(PIX(1,4)==.25f && PIX(4,4)==.8f); }
        else {
            float *wall = (float *)((char *)m.pData + 12*m.RowPitch)+4;
            printf("Rotor %.3f, exposed sky %.3f, neutral %.3f %.3f, pan %.3f\n", PIX(7,1),PIX(8,1),wall[0],wall[1],PIX(1,14));
            CHECK(PIX(1,7)<.87f);
            CHECK(PIX(12,1)<.80f && PIX(15,1)>.987f && PIX(15,1)>PIX(13,1)+.005f);
            CHECK(PIX(7,2)<.56f && PIX(8,2)>.46f);
            CHECK(PIX(7,1)<.40f && PIX(8,1)>.54f && fabsf(wall[0]-wall[1])<.01f);
            CHECK(fabsf(PIX(1,14)-.55f)<.001f && PIX(14,14)>.89f);
            CHECK(fabsf(PIX(7,7)-.53f)<.005f && fabsf(PIX(11,8)-.49f)<.005f);
            CHECK(PIX(14,8)>.99f && PIX(12,8)>.99f && fabsf(PIX(12,7)-.51f)<.005f);
            darkest = fminf(darkest, PIX(4,4));
            lightest = fmaxf(lightest, PIX(4,4));
            CHECK(lightest-darkest < .09f);
            CHECK(fabsf(PIX(1,4)-.8f)<.001f && fabsf(PIX(9,4)-.8f)<.001f);
            CHECK(PIX(4,4)<.6f && PIX(12,4)<.65f && fabsf(PIX(10,13)-.55f)<.001f);
        }
        CHECK(fabsf(PIX(8,10)-.68f)<.001f && ((float *)m.pData)[3]==.75f);
#undef PIX
        ID3D11DeviceContext_Unmap(g_ctx,(ID3D11Resource *)read,0);
    }
    float fallback[4]={0,8,8,-1};
    ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_gl_cb,0,NULL,fallback,0,0);
    ID3D11DeviceContext_Dispatch(g_ctx,2,2,1);
    CHECK(fabsf(pixel(out,1,4)-.8f)<.001f && fabsf(pixel(out,8,4)-.275f)<.001f);
    return 0;
}
static int motion_gaps(void) {
    float cam[N*2], obj[N*2], z[N];
    for (int i = 0; i < N; ++i) {
        cam[2*i] = obj[2*i] = .125f*(i%SIDE);
        cam[2*i+1] = obj[2*i+1] = -1;
        z[i] = .94f;
    }
    // Rows are separated so that vertical and diagonal neighbors cannot vote.
    for (int y=2; y<=14; y+=3) {
        int i = y*SIDE+8;
        obj[2*(i-1)] += 3;
        if (y != 5) obj[2*(i+1)] += y == 8 ? -3 : 3;
        if (y == 11) z[i] = .91f;
        if (y == 14) { obj[2*(i-SIDE)] -= 2; obj[2*(i+SIDE)] -= 2; }
    }
    pD3DCompile comp = (pD3DCompile)(void *)GetProcAddress(GetModuleHandleW(L"d3dcompiler_47.dll"), "D3DCompile");
    ID3DBlob *code = NULL, *err = NULL;
    CHECK(comp);
    HRESULT hr = comp(fill_src,strlen(fill_src),"repair",NULL,NULL,"cs","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&err);
    if (err) puts((const char *)ID3D10Blob_GetBufferPointer(err));
    CHECK(SUCCEEDED(hr));
    CHECK(SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(code),ID3D10Blob_GetBufferSize(code),NULL,&g_fill_cs)));
    g_mvcam = texture(cam,2,D3D11_BIND_SHADER_RESOURCE);
    g_mvobj = texture(NULL,2,D3D11_BIND_SHADER_RESOURCE);
    g_mv = texture(obj,2,D3D11_BIND_UNORDERED_ACCESS);
    ID3D11Texture2D *depth = texture(z,1,D3D11_BIND_UNORDERED_ACCESS), *read = NULL;
    CHECK(g_mvcam && g_mvobj && g_mv && depth);
    CHECK(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource *)g_mvcam,NULL,&g_mvcam_srv)));
    CHECK(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource *)g_mvobj,NULL,&g_mvobj_srv)));
    CHECK(SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource *)g_mv,NULL,&g_mv_uav)));
    CHECK(SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource *)depth,NULL,&g_d32_uav)));
    g_fill_cb = g_gl_cb;
    fgb_world_filter(1);
    fgb_fill_end(SIDE,SIDE);
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(g_mv,&td);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&td,NULL,&read)));
    ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource *)read,(ID3D11Resource *)g_mv);
    D3D11_MAPPED_SUBRESOURCE m;
    CHECK(SUCCEEDED(ID3D11DeviceContext_Map(g_ctx,(ID3D11Resource *)read,0,D3D11_MAP_READ,0,&m)));
    for (int y=2; y<=14; y+=3) {
        float *v = (float *)((char *)m.pData + m.RowPitch*y);
        printf("Motion gap row %d: %.3f %.3f\n", y, v[16], v[17]);
        CHECK(v[16] == (y == 2 ? 4.f : 1.f) && v[17] == -1 && v[14] == 3.875f);
    }
    ID3D11DeviceContext_Unmap(g_ctx,(ID3D11Resource *)read,0);
    return 0;
}
static int cabin_motion(void) {
    float z[N],prev[N],k[36]={0};
    for(int i=0;i<N;i++){z[i]=.875f;prev[i]=1;}
    // Four pixels of translation at the cabin depth, a quarter pixel of rotation.
    k[0]=k[5]=k[10]=k[15]=1; k[2]=-4; k[3]=4.03125f; k[32]=k[33]=SIDE;
    for(int y=0;y<SIDE;y++){
        prev[y*SIDE+1]=prev[y*SIDE+3]=prev[y*SIDE+7]=.875f;
        z[y*SIDE+10]=.01f;
        z[y*SIDE+11]=1;
    }
    ID3D11ShaderResourceView *in[2]={0};
    ID3D11UnorderedAccessView *out[2]={0};
    ID3D11Texture2D *v=texture(NULL,2,D3D11_BIND_UNORDERED_ACCESS);
    z[8*SIDE+12]=.9985f;z[8*SIDE+13]=.0095f;
    z[8*SIDE+14]=.01f-1.f/16777215;z[8*SIDE+15]=.999f+1.f/16777215;
    for(int i=0;i<2;i++){
        ID3D11Texture2D *t=texture(i?prev:z,1,D3D11_BIND_SHADER_RESOURCE);
        CHECK(t && SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)t,NULL,&in[i])));
        t=i?v:texture(NULL,1,D3D11_BIND_UNORDERED_ACCESS);
        CHECK(t && SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)t,NULL,&out[i])));
    }
    pD3DCompile comp=(pD3DCompile)(void*)GetProcAddress(GetModuleHandleW(L"d3dcompiler_47.dll"),"D3DCompile");
    ID3DBlob *code=NULL,*err=NULL;
    CHECK(comp);
    HRESULT hr=comp(cs_src,strlen(cs_src),"cabin",NULL,NULL,"cs","cs_5_0",0,0,&code,&err);
    if(err)puts((const char*)ID3D10Blob_GetBufferPointer(err));
    ID3D11ComputeShader *cs=NULL;
    CHECK(SUCCEEDED(hr) && SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(code),ID3D10Blob_GetBufferSize(code),NULL,&cs)));
    ID3D11DeviceContext_CSSetShader(g_ctx,cs,NULL,0);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,2,in);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,2,out,NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx,0,1,&g_cb);
    for(int i=0;i<3;i++){
        k[18]=i!=0;
        if(i==2)k[3]=4.125f; // fast rotation must stay on the original path
        ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_cb,0,NULL,k,0,0);
        ID3D11DeviceContext_Dispatch(g_ctx,2,2,1);
        float cabin=pixel(v,1,2),supported=pixel(v,3,2),missing=pixel(v,4,2);
        printf("Cabin %.3f, supported %.3f, missing %.3f\n",cabin,supported,missing);
        CHECK(cabin==(i==0?4.25f:i==1?.25f:5.f));
        CHECK(supported==(i==2?5.f:4.25f) && missing==supported);
        CHECK(pixel(v,11,2)==(i==2?1.f:.25f));
    }
    // A real world surface may normalize below the viewport minimum.
    // Only the raw value below that minimum belongs to the weapon.
    k[20]=.011f;k[21]=.999f;k[18]=0;k[2]=-.5f;k[3]=.5f;
    ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_cb,0,NULL,k,0,0);
    ID3D11DeviceContext_Dispatch(g_ctx,2,2,1);
    CHECK(pixel(v,13,2)==0 && pixel(v,10,2)==0 && pixel(v,3,2)>.4f);
    k[20]=0;k[21]=1;
    ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_cb,0,NULL,k,0,0);
    ID3D11DeviceContext_Dispatch(g_ctx,2,2,1);
    CHECK(pixel(v,13,2)>3.9f);
    // In flight the raw viewport depth of .9985 predicts twelve pixels
    // of travel. At the measured scale the same patch moves about four.
    k[2]=-1000;k[3]=1000;k[18]=0;
    for(int i=0;i<2;i++){
        k[20]=i?.01f:0;k[21]=i?.999f:1;
        ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_cb,0,NULL,k,0,0);
        ID3D11DeviceContext_Dispatch(g_ctx,2,2,1);
        float dx=pixel(v,12,2);
        printf("Distant ground range %.3f..%.3f, motion %.4f px\n",k[20],k[21],dx);
        CHECK(fabsf(dx-(i?4.0445f:12.f))<.003f);
        ID3D11Resource *dep=NULL;
        ID3D11UnorderedAccessView_GetResource(out[0],&dep);
        CHECK(pixel((ID3D11Texture2D*)dep,11,1)==1 && pixel((ID3D11Texture2D*)dep,13,1)==.0095f);
        if(i)CHECK(pixel((ID3D11Texture2D*)dep,14,1)==0 && pixel((ID3D11Texture2D*)dep,15,1)==1);
        CHECK(fabsf(pixel((ID3D11Texture2D*)dep,12,1)-(i?.9994944f:.9985f))<1e-6f);
        ID3D11Resource_Release(dep);
    }
    return 0;
}
// An object pass can restore a four-pixel static-world vector over a
// quarter-pixel camera correction. Check both hypotheses against prior depth.
static int overwrite_test(void) {
    float z[N],prior[N],v[2*N],k[36]={0};
    for(int i=0;i<N;i++){ z[i]=.875f; prior[i]=1; v[2*i]=4.25f; v[2*i+1]=0; }
    prior[8*SIDE+1]=prior[8*SIDE+3]=prior[8*SIDE+7]=.875f;
    k[0]=k[5]=k[10]=k[15]=1; k[2]=-4; k[3]=4.03125f; k[32]=k[33]=SIDE;
    ID3D11Texture2D *old=texture(prior,1,D3D11_BIND_SHADER_RESOURCE);
    ID3D11Texture2D *depth=texture(z,1,D3D11_BIND_UNORDERED_ACCESS);
    CHECK(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)old,NULL,&prior_depth_srv)));
    CHECK(SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)depth,NULL,&g_d32_uav)));
    for(int i=0;i<3;i++){
        k[18]=i!=0;
        if(i==2){k[2]=0;k[3]=.03125f;}
        ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_cb,0,NULL,k,0,0);
        ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_mv,0,NULL,v,SIDE*8,0);
        fgb_fill_end(SIDE,SIDE);
        printf("Post-object motion case %d %.3f\n",i,pixel(g_mv,1,2));
        CHECK(pixel(g_mv,1,2)==(i==1?.25f:4.25f));
        CHECK(pixel(g_mv,3,2)==4.25f && pixel(g_mv,4,2)==4.25f);
    }
    // The projected point is 28% over a matching strut next to sky.
    // An independent object and a translated match must still survive.
    k[2]=-4;k[3]=4.035f;
    ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_cb,0,NULL,k,0,0);
    ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_mv,0,NULL,v,SIDE*8,0);
    fgb_fill_end(SIDE,SIDE);
    CHECK(fabsf(pixel(g_mv,0,2)-.28f)<.001f && pixel(g_mv,3,2)==4.25f && pixel(g_mv,4,2)==4.25f);
    // The same motion that would be replaced must survive a trusted rotation mask.
    ID3D11RenderTargetView *mask=fgb_rotation_target();
    CHECK(mask);
    const float white[4]={1,1,1,1};
    ID3D11DeviceContext_ClearRenderTargetView(g_ctx,mask,white);
    k[2]=-4;k[3]=4.03125f;
    ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_cb,0,NULL,k,0,0);
    ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_mv,0,NULL,v,SIDE*8,0);
    fgb_fill_end(SIDE,SIDE);
    CHECK(pixel(g_mv,1,2)==4.25f);
    return 0;
}
static int layer_test(void) {
    g_w=g_h=SIDE;
    UINT f[N],u[N],h[N];
    for(int i=0;i<N;i++){
        h[i]=0xff808080;
        u[i]=i%4==0?0:i%4==1?0x80402010:i%4==2?0x80010101:0x00000030;
        f[i]=i%4==1?0xff806050:i%4==3?0xff8080b0:0xff20e0f0;
    }
    D3D11_TEXTURE2D_DESC d={SIDE,SIDE,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE,0,0};
    ID3D11Texture2D *base=NULL,*read=NULL;
    ID3D11ShaderResourceView *view=NULL;
    D3D11_SUBRESOURCE_DATA data={h,SIDE*4,0};
    CHECK(SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,&data,&base)));
    CHECK(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)base,NULL,&view)));
    data.pSysMem=f;
    CHECK(SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,&data,&g_final)));
    data.pSysMem=u;
    CHECK(SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,&data,&g_ui)));
    compose_frame(view);
    CHECK(!compose.disabled && compose.frames==1);
    d.BindFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    CHECK(SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&read)));
    ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)read,(ID3D11Resource*)g_ui);
    D3D11_MAPPED_SUBRESOURCE m;
    CHECK(SUCCEEDED(ID3D11DeviceContext_Map(g_ctx,(ID3D11Resource*)read,0,D3D11_MAP_READ,0,&m)));
    UINT *p=m.pData;
    CHECK(!p[0] && p[1]==u[1]);
    for(int i=2;i<4;i++)for(int j=0;j<24;j+=8){
        int alpha=p[i]>>24, color=(p[i]>>j)&255;
        CHECK(color<=alpha && abs(color+((255-alpha)*128+127)/255-(int)((f[i]>>j)&255))<=1);
    }
    ID3D11DeviceContext_Unmap(g_ctx,(ID3D11Resource*)read,0);
    // Duplicate scene coverage, faint invisible tint, true overlay and
    // nearby matching background. Preserve the opaque edge next to UI.
    for(int i=0;i<N;i++)u[i]=f[i]=h[i];
    u[0]=0x01010101;
    u[8]=f[8]=0xff00ff00;
    g_gl_frame=~0u;
    ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_ui,0,NULL,u,SIDE*4,0);
    ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_final,0,NULL,f,SIDE*4,0);
    compose_frame(view);
    ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)read,(ID3D11Resource*)g_ui);
    CHECK(SUCCEEDED(ID3D11DeviceContext_Map(g_ctx,(ID3D11Resource*)read,0,D3D11_MAP_READ,0,&m)));
    p=m.pData;
    CHECK(!p[0] && !p[4] && p[6]==u[6] && p[8]==u[8]);
    ID3D11DeviceContext_Unmap(g_ctx,(ID3D11Resource*)read,0);
    puts("FG layer composition passed");

    // Four pixels of camera translation at depth .875, rotation of .25.
    // Keep a supported match, an independent vector, and skipped history.
    float k[36]={0},v[2*N],z[N],old[N],color[4*N];
    k[0]=k[5]=k[10]=k[15]=k[18]=1;k[2]=-4;k[3]=4.03125f;k[32]=k[33]=SIDE;
    for(int i=0;i<N;i++){
        v[2*i]=i%SIDE==5?3:4.25f;v[2*i+1]=0;
        z[i]=.875f;old[i]=i%SIDE<=2?.875f:1.f;
        for(int j=0;j<4;j++)color[4*i+j]=(i%SIDE==5||i%SIDE==7)?0.f:.5f;
    }
    // Same prior color and depth locally, different remote color.
    // An unmasked independent blade must survive this false match.
    v[2*(8*SIDE)]=5.f;
    ID3D11Texture2D *prior=texture(old,1,D3D11_BIND_SHADER_RESOURCE);
    ID3D11Texture2D *dep=texture(z,1,D3D11_BIND_SHADER_RESOURCE);
    ID3D11Texture2D *rgb=texture(color,4,D3D11_BIND_SHADER_RESOURCE);
    ID3D11ShaderResourceView *priorRGB=NULL;
    CHECK(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)prior,NULL,&prior_depth_srv)));
    CHECK(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)dep,NULL,&g_gl_d32_srv)));
    CHECK(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)rgb,NULL,&priorRGB)));
    g_srout_srv[0]=g_srout_srv[1]=priorRGB;
    prior_valid=1;g_reset_next=0;
    CHECK(compose.worldDepthView);
    ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)compose.worldDepth,(ID3D11Resource*)prior);
    ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_cb,0,NULL,k,0,0);
    for(int i=0;i<2;i++){
        g_n+=i?2:1;g_mv_frame=g_n;
        ID3D11DeviceContext_UpdateSubresource(g_ctx,(ID3D11Resource*)g_mv,0,NULL,v,SIDE*8,0);
        compose_frame(view);
        printf("FG motion %d: %.2f %.2f %.2f %.2f\n",i,pixel(g_mv,1,2),pixel(g_mv,2,2),pixel(g_mv,3,2),pixel(g_mv,5,2));
        CHECK(pixel(g_mv,0,2)==5.f);
        CHECK(pixel(g_mv,1,2)==(i?4.25f:.25f) && pixel(g_mv,2,2)==4.25f);
        CHECK(pixel(g_mv,3,2)==(i?4.25f:.25f) && pixel(g_mv,5,2)==3.f);
    }
    return 0;
}
int main(void) { return view_history_test() || terrain() || glare() || trails() || motion_gaps() || cabin_motion() || overwrite_test() || layer_test(); }
