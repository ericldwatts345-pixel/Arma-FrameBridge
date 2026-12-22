// Render-thread D3D11 history. Only detached CPU copies cross into the file writer.
enum { HIST_PRE=96, HIST_POST=3, HIST_N=HIST_PRE+HIST_POST, HIST_FULL=6, HIST_LIMIT=12,
       HIST_PAIR=12, HIST_HOLD_MS=15000 };
typedef struct {
    unsigned frame, shown, fg, rw, rh;
    ULONGLONG tick;
    float jx,jy,near_,matrix[16],depth_min,depth_max;
    unsigned passes,requested;
} HistStamp;
typedef struct HistJob {
    struct HistJob *prior;
    int priorOK;
    wchar_t dir[MAX_PATH];
    unsigned w,h,W,H,n,before,full,firstFull,rgba,layers;
    ULONGLONG trigger;
    HistStamp stamps[HIST_N];
    BYTE data[];
} HistJob;
static struct {
    ID3D11ComputeShader *cs;
    ID3D11Buffer *cb;
    ID3D11Texture2D *packed,*small[HIST_N],*native[HIST_FULL],*stage;
    ID3D11ShaderResourceView *in[6],*views[HIST_FULL];
    ID3D11UnorderedAccessView *uav;
    HistStamp stamps[HIST_N];
    unsigned w,h,W,H,rgba,layers,cap,head,count,fhead,fc,post,before,read,queued;
    ULONGLONG trigger,deadline;
    int disabled,saves,saved,pending;
    HistJob *job,*prior;
    unsigned priorBase,priorRead;
    HANDLE writer;
} hist;

static const char hist_shader[]=
    "Texture2D<float4> A,B; Texture2D<float> Z; Texture2D<float2> V,BeforeFG; RWTexture2D<uint4> O;"
    "Texture2D<float4> finalColor : register(t5), hud : register(t6);"
    "Texture2D<float> choice:register(t7);Texture2D<float4> plate:register(t8);"
    "Texture2D<float> raster:register(t9);"
    "cbuffer Params { uint2 size; uint2 render; row_major float4x4 repro; float2 jitter; float layers,worldMin; };"
    "uint rgb(float3 c){uint3 b=round(saturate(c)*255);return b.b|(b.g<<8)|(b.r<<16);}"
    "[numthreads(8,8,1)] void cs(uint3 id:SV_DispatchThreadID){"
    "uint2 t=id.xy;if(any(t>=size))return; float2 uv=(t+.5)/size; uint2 screen; B.GetDimensions(screen.x,screen.y);"
    // Four BGRA samples fit in one extra uint4. Pack below the unchanged
    // raw frame and read it back with the same non-blocking map. Each row
    // is padded to four samples so odd aspect ratios cannot cross rows.
    "if(layers>0 && t.x*4<size.x){"
    "  uint4 block=0; uint stride=(size.x+3)/4;"
    "  [unroll]for(uint i=0;i<4;i++){uint2 s=uint2(t.x*4+i,t.y);"
    "    uint2 tap=(s+.5)/size*screen;"
    "    if(s.x<size.x)block[i]=rgb(finalColor[tap].rgb)|(uint(round(hud[tap].a*255))<<24);}"
    "  O[uint2(t.x+(t.y%4)*stride,size.y+t.y/4)]=block;}"
    // One byte per sample in decisions.bin. Low three bits identify
    // the pre-SR choice, bit 3 a separated FG pixel, bit 4 a newly visible
    // background, bits 5/6 a hidden/visible pose and bit 7 a pre-repair
    // speed over 15% of render width. Pack 16 consecutive bytes in a uint4.
    "if(t.x*16<size.x){uint4 labels=0;uint stride=(size.x+15)>>4;"
    "  [unroll]for(uint k=0;k<16;k++){uint2 s=uint2(t.x*16+k,t.y);"
    "    uint2 tap=(s+.5)/size*render;"
    "    if(s.x<size.x){uint label=uint(round(choice[tap]*255));"
    "      if(round(plate[tap].a*255)>=18)label|=8;"
    "      labels[k>>2]|=label<<((k&3)*8);}}"
    "  O[uint2(t.x+(t.y&15)*stride,size.y+(layers>0?((size.y+3)>>2):0)+(t.y>>4))]=labels;}"
    "uint2 p=uv*render,q=uv*screen; float2 v=V[p]; float z=Z[p];"
    "float2 xy=(p+.5-jitter)/render*float2(2,-2)+float2(-1,1); float4 r=mul(repro,float4(xy,z,1));"
    "float2 cam=(r.xy/r.w-xy)*float2(.5,-.5)*render;"
    "uint f=(!all(isfinite(v))||!isfinite(z)||z<0||z>1)?1:0;"
    "if(length(v)>.15*render.x)f|=2;"
    "[unroll] for(uint i=0;i<2;i++){uint2 s=min(p+uint2(i,1-i),render-1);"
    "if(abs(Z[s]-z)>.002)f|=4; if(length(V[s]-v)>12)f|=8;}"
    "if(r.w<=0||!all(isfinite(cam))||length(cam-v)>32)f|=16;"
    "if(z>.5 && z<.98 && length(cam)>.08*render.x && length(v)<.04*render.x)f|=64;"
    "float3 a=A[p].rgb,b=B[q].rgb; if(any(abs(a-b)>.3))f|=32;"
    "if(any(V[p]!=BeforeFG[p]))f|=128;"
    // Store speed before the FG-only adjustments in the unused byte.
    // log2 encoding in sixteenths keeps the existing raw record layout.
    "uint speed=uint(round(16*log2(1+min(length(BeforeFG[p]),8191.))));"
    // A separated sky ray has known tagged Z=1. Use its staging word
    // to carry the displaced D24 sample and provenance to the writer.
    // The sign bit also disambiguates near world Z from real hand depth.
    // Restore the original positive tagged depth before writing .raw.
    "uint packedZ=z==0?0:asuint(z);"
    "if(worldMin>=0 && !(f&1)){"
    "  if(z==1){uint state=uint(round(plate[p].a*255));"
    "    if((state>=18 && state<24) || state==30 || state==31)"
    "      packedZ=0x80000000u|(state<<24)|uint(round(saturate(raster[p])*16777215.));"
    "  }else if(z<worldMin && raster[p]+2./16777215.>=worldMin)packedZ|=0x80000000u;"
    "}"
    "O[t]=uint4(rgb(a)|(speed<<24),rgb(b)|(f<<24),packedZ,f32tof16(v.x)|(f32tof16(v.y)<<16));}";

static int history_init(ID3D11Resource *out) {
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D*)out,&d);
    hist.W=d.Width; hist.H=d.Height;
    hist.rgba=d.Format==DXGI_FORMAT_R8G8B8A8_UNORM;
    if ((!hist.rgba && d.Format!=DXGI_FORMAT_B8G8R8A8_UNORM) || d.SampleDesc.Count!=1 ||
        !d.Width || !d.Height || d.Width*d.Height>1280*720*12) return 0;
    hist.cap=min(HIST_FULL,96u*1024*1024/(4*d.Width*d.Height));
    double scale=fmin(1.,fmin(448./d.Width,288./d.Height));
    hist.w=max(1,(int)(d.Width*scale+.5)); hist.h=max(1,(int)(d.Height*scale+.5));
    HMODULE lib=GetModuleHandleW(L"d3dcompiler_47.dll");
    typedef HRESULT(WINAPI *Compile)(LPCVOID,SIZE_T,LPCSTR,const void *,void *,LPCSTR,LPCSTR,UINT,UINT,ID3DBlob **,ID3DBlob **);
    Compile compile=lib ? (Compile)(void *)GetProcAddress(lib,"D3DCompile") : NULL;
    ID3DBlob *b=NULL,*err=NULL;
    HRESULT hr=compile ? compile(hist_shader,sizeof hist_shader-1,"history",NULL,NULL,"cs","cs_5_0",0,0,&b,&err) : E_FAIL;
    if(err){g_log("history shader %s",(char*)ID3D10Blob_GetBufferPointer(err));ID3D10Blob_Release(err);}
    if(FAILED(hr)) return 0;
    hr=ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(b),ID3D10Blob_GetBufferSize(b),NULL,&hist.cs);
    ID3D10Blob_Release(b);
    D3D11_BUFFER_DESC bd={96,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER,0,0,0};
    if(FAILED(hr)||FAILED(ID3D11Device_CreateBuffer(g_dev,&bd,NULL,&hist.cb))) return 0;
    ID3D11Texture2D *src[]={fgb_dlss_in(),NULL,fgb_depth_tex(),fgb_mv_texture()};
    for(int i=0;i<4;i++) if(i!=1 && FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)src[i],NULL,&hist.in[i])))return 0;
    d.MiscFlags=0; d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    for(unsigned i=0;i<hist.cap;i++) {
        if(FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&hist.native[i])) ||
           FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)hist.native[i],NULL,&hist.views[i])))return 0;
    }
    d.Usage=D3D11_USAGE_STAGING; d.BindFlags=0; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    if(FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&hist.stage)))return 0;
    ID3D11Texture2D *final=fgb_final_tex(),*ui=fgb_ui_tex();
    if(final && SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)final,NULL,&hist.in[4]))){
        hist.layers=1;
        if(ui && SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)ui,NULL,&hist.in[5])))hist.layers|=2;
    }
    d.Width=(hist.w+15)&~15u;
    d.Height=hist.h+(hist.layers?(hist.h+3)/4:0)+(hist.h+15)/16;
    d.Format=DXGI_FORMAT_R32G32B32A32_UINT;
    d.Usage=D3D11_USAGE_DEFAULT; d.BindFlags=D3D11_BIND_UNORDERED_ACCESS; d.CPUAccessFlags=0;
    if(FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&hist.packed)) ||
       FAILED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)hist.packed,NULL,&hist.uav)))return 0;
    g_log("World 23 history %ux%u x %d, native %ux%u x %u, layer flags %u, textures %u MiB before padding",hist.w,hist.h,HIST_N,
          hist.W,hist.H,hist.cap,hist.layers,((HIST_N+1)*16*d.Width*d.Height+(hist.cap+1)*4*hist.W*hist.H)>>20);
    return 1;
}

// A menu toggle often precedes the hotkey by more than the whole ring.
// Pin a short consecutive sequence from the OLD requested mode, using
// only the compact staging textures we already have. No extra GPU copies,
// no disk writes on a toggle, and never treat an overlay pause as a toggle.
static void history_discard_prior(void){
    free(hist.prior);hist.prior=NULL;hist.priorRead=0;
}
static void history_free(HistJob *job){
    if(job){free(job->prior);free(job);}
}
static size_t history_compact_bytes(unsigned count){
    return (size_t)count*hist.w*hist.h*(hist.layers?21:17);
}
static unsigned history_select_prior(const HistStamp *s,unsigned *first){
    if(!hist.count)return 0;
    unsigned mode=hist.stamps[(hist.head+HIST_N-1)%HIST_N].requested;
    if(s->requested==mode)return 0;
    // Leave at least one spare slot per read plus the normal post-roll.
    unsigned maxAge=min(hist.count,HIST_N-HIST_PAIR-HIST_POST-1);
    unsigned run=0,best=0;
    ULONGLONG error=~0ull;
    for(unsigned age=1;age<=maxAge;age++){
        unsigned i=(hist.head+HIST_N-age)%HIST_N;
        const HistStamp *a=&hist.stamps[i],*next=&hist.stamps[(i+1)%HIST_N];
        if(a->requested!=mode || s->tick-a->tick>2500)break;
        if(run && (a->frame+1!=next->frame || (next->passes&WORLD_RESET)))run=0;
        if(a->fg!=mode || (a->passes&(WORLD_NO_SCENE|WORLD_NO_DEPTH|WORLD_COVERED))){run=0;continue;}
        if(run<HIST_PAIR)run++;
        // Prefer a run ending half a second before the setting changed.
        ULONGLONG span=s->tick-hist.stamps[(i+run-1)%HIST_N].tick;
        ULONGLONG distance=span>500?span-500:500-span;
        if(run>best || (run==best && distance<error)){best=run;error=distance;*first=i;}
    }
    return best>=3?best:0;
}
static void history_switch(const HistStamp *s){
    if(!hist.count || hist.before || hist.stamps[(hist.head+HIST_N-1)%HIST_N].requested==s->requested)return;
    history_discard_prior();
    unsigned n=history_select_prior(s,&hist.priorBase);
    if(!n)return;
    HistJob *a=hist.prior=malloc(sizeof *a+history_compact_bytes(n));
    if(!a)return;
    *a=(HistJob){.w=hist.w,.h=hist.h,.W=hist.W,.H=hist.H,.n=n,.before=n,.firstFull=n,
        .rgba=hist.rgba,.layers=hist.layers,.trigger=s->tick};
    for(unsigned j=0;j<n;j++)a->stamps[j]=hist.stamps[(hist.priorBase+j)%HIST_N];
}
// The packed texture can have both a padded row pitch and a padded width.
// Unpack the exact same raw records, UI layers and decision bytes for both windows.
static void history_unpack(HistJob *a,unsigned i,const D3D11_MAPPED_SUBRESOURCE *m){
    unsigned small=a->w*a->h*16;
    BYTE *pixels=a->data+(size_t)i*small;
    for(unsigned y=0;y<a->h;y++)memcpy(pixels+(size_t)y*a->w*16,(BYTE*)m->pData+(size_t)y*m->RowPitch,a->w*16);
    BYTE *layers=a->data+(size_t)a->n*small+(size_t)a->full*a->W*a->H*4;
    if(a->layers){
        BYTE *layer=layers+(size_t)i*small/4;
        UINT rowBytes=((a->w+3)&~3u)*4;
        for(UINT y=0;y<a->h;y++){
            BYTE *row=(BYTE*)m->pData+(size_t)(a->h+y/4)*m->RowPitch+(y%4)*rowBytes;
            memcpy(layer+y*a->w*4,row,a->w*4);
        }
    }
    BYTE *labels=layers+(a->layers?(size_t)a->n*small/4:0)+(size_t)i*small/16;
    UINT rowBytes=(a->w+15)&~15u,start=a->h+(a->layers?(a->h+3)/4:0);
    for(UINT y=0;y<a->h;y++){
        BYTE *row=(BYTE*)m->pData+(size_t)(start+y/16)*m->RowPitch+(y%16)*rowBytes;
        memcpy(labels+y*a->w,row,a->w);
    }
}
static void history_prior_tick(int focus,ULONGLONG now){
    HistJob *a=hist.prior;
    if(!a)return;
    if(!focus || now-a->trigger>HIST_HOLD_MS){history_discard_prior();return;}
    unsigned j=hist.priorRead;
    if(j==a->n)return;
    unsigned slot=(hist.priorBase+j)%HIST_N;
    if(hist.stamps[slot].frame!=a->stamps[j].frame || !hist.small[slot]){
        history_discard_prior();return;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Resource *src=(ID3D11Resource*)hist.small[slot];
    HRESULT hr=ORIG(map_fn,S_MAP,g_ctx)(g_ctx,src,0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
    if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return;
    if(FAILED(hr)){history_discard_prior();return;}
    history_unpack(a,j,&m);
    ORIG(unmap_fn,S_UNMAP,g_ctx)(g_ctx,src,0);
    hist.priorRead++;
}

static void history_release(void){
    // The bridge never restarts on the same swap chain. The writer owns
    // only detached bytes and can finish after a fallback.
    hist.disabled=1;
    history_discard_prior();
    if(hist.before && !hist.writer){
        history_free(hist.job);hist.job=NULL;hist.before=0;
        g_log("World 23 history cancelled on bridge stop");
    }
#define HIST_DROP(v) do { if(v){ IUnknown_Release((IUnknown*)(v)); (v)=NULL; } } while(0)
    for(int i=0;i<6;i++)HIST_DROP(hist.in[i]);
    for(int i=0;i<HIST_N;i++)HIST_DROP(hist.small[i]);
    for(int i=0;i<HIST_FULL;i++){HIST_DROP(hist.views[i]);HIST_DROP(hist.native[i]);}
    HIST_DROP(hist.cs);HIST_DROP(hist.cb);HIST_DROP(hist.uav);HIST_DROP(hist.packed);HIST_DROP(hist.stage);
#undef HIST_DROP
}
static int history_focus(void) { return g_live_state==1 && g_out_hwnd && GetForegroundWindow()==g_out_hwnd; }
static void history_scene(ID3D11Resource *out,const ProjKey *k) {
    if(hist.disabled || hist.saves>=HIST_LIMIT || g_mc || hist.job || (hist.before && hist.post==HIST_POST) ||
       !history_focus() || !fgb_dlss_in() || !fgb_mv_texture() || !fgb_depth_tex() || !g_rw || !g_rh)return;
    if(!hist.cs){
        wchar_t off[MAX_PATH];
        if(wcslen(g_dir)+72>=MAX_PATH)goto fail;
        swprintf(off,MAX_PATH,L"%ls\\World11-history-off.txt",g_dir);
        if(GetFileAttributesW(off)!=INVALID_FILE_ATTRIBUTES){hist.disabled=1;return;}
        if(!history_init(out))goto fail;
    }
    unsigned i=hist.head,j=hist.fhead;
    if(!hist.small[i]){
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D_GetDesc(hist.packed,&d);
        d.Usage=D3D11_USAGE_STAGING; d.BindFlags=0; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if(FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&hist.small[i])))goto fail;
    }
    ID3D11DeviceContext *c=g_ctx;
    ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)hist.native[j],out);
    HistStamp *s=&hist.stamps[i];
    if(k){
        *s=(HistStamp){g_frame,fgb_shown(),g_fg,g_rw,g_rh,GetTickCount64(),g_jx,g_jy,k->near_,{0},scene_range.lo,scene_range.hi,0,0};
        memcpy(s->matrix,g_om_reproj,64);
    }else{
        *s=(HistStamp){g_frame,fgb_shown(),0,hist.W,hist.H,GetTickCount64(),0,0,0,{0},0,1,0,0};
        s->matrix[0]=s->matrix[5]=s->matrix[10]=s->matrix[15]=1;
    }
    hist.pending=1;
    return;
fail:
    history_release();
    g_log("World 23 history disabled: texture or shader unavailable");
}
static void history_pack(ID3D11ShaderResourceView *before,unsigned frame_fg,unsigned passes,
                         ID3D11ShaderResourceView *local,ID3D11ShaderResourceView *sweep,unsigned requested,
                         ID3D11ShaderResourceView *raster){
    // Continue an existing in-game rolling buffer through camera-less
    // map/menu frames. Only the focused game's own render target is read.
    if((passes&WORLD_NO_SCENE) && hist.cs && fgb_final_tex())
        history_scene((ID3D11Resource*)fgb_final_tex(),NULL);
    if(!hist.pending || hist.disabled)return;
    hist.pending=0;
    unsigned i=hist.head,j=hist.fhead;
    HistStamp *s=&hist.stamps[i];
    if(s->frame!=g_frame || !history_focus())return;
    s->fg=frame_fg;s->passes=passes;s->requested=requested;
    history_switch(s);
    ID3D11DeviceContext *c=g_ctx;
    ID3D11ShaderResourceView *inputs[10]={hist.in[0],hist.views[j],hist.in[2],hist.in[3],
        before?before:hist.in[3],hist.in[4],hist.in[5],local,sweep,raster};
    struct {UINT w,h,rw,rh; float m[16],jx,jy,pad[2];} params={hist.w,hist.h,s->rw,s->rh,{0},s->jx,s->jy,{(float)hist.layers,raster?s->depth_min:-1.f}};
    memcpy(params.m,s->matrix,64);
    ID3D11DeviceContext_UpdateSubresource(c,(ID3D11Resource*)hist.cb,0,NULL,&params,0,0);
    ID3D11ComputeShader *cs=NULL;
    ID3D11ClassInstance *classes[256]; UINT n=256;
    ID3D11ShaderResourceView *views[10];
    ID3D11UnorderedAccessView *uav;
    ID3D11Buffer *cb;
    ID3D11DeviceContext_CSGetShader(c,&cs,classes,&n);
    ID3D11DeviceContext_CSGetShaderResources(c,0,10,views);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(c,0,1,&uav);
    ID3D11DeviceContext_CSGetConstantBuffers(c,0,1,&cb);
    ID3D11DeviceContext_CSSetShader(c,hist.cs,NULL,0);
    ID3D11DeviceContext_CSSetConstantBuffers(c,0,1,&hist.cb);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c,0,1,&hist.uav,NULL);
    ID3D11DeviceContext_CSSetShaderResources(c,0,10,inputs);
    ID3D11DeviceContext_Dispatch(c,(hist.w+7)/8,(hist.h+7)/8,1);
    ID3D11DeviceContext_CSSetShaderResources(c,0,10,views);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c,0,1,&uav,NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(c,0,1,&cb);
    ID3D11DeviceContext_CSSetShader(c,cs,classes,n);
    for(UINT v=0;v<n;v++)if(classes[v])ID3D11ClassInstance_Release(classes[v]);
    for(int v=0;v<10;v++)if(views[v])ID3D11ShaderResourceView_Release(views[v]);
    if(uav)ID3D11UnorderedAccessView_Release(uav);
    if(cb)ID3D11Buffer_Release(cb);
    if(cs)ID3D11ComputeShader_Release(cs);
    ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)hist.small[i],(ID3D11Resource*)hist.packed);
    rehook_check(c);
    hist.head=(i+1)%HIST_N; hist.fhead=(j+1)%hist.cap;
    if(hist.fc<hist.cap)hist.fc++;
    if(hist.before)hist.post++;
    else if(hist.count<HIST_PRE)hist.count++;

}

static int history_file(HistJob *a,unsigned i,const wchar_t *name,void *hdr,size_t len,void *buf,size_t bytes){
    wchar_t path[MAX_PATH];
    swprintf(path,MAX_PATH,L"%ls\\%03u%ls",a->dir,i,name);
    FILE *f=_wfopen(path,L"wb");
    if(!f)return 0;
    int ok=fwrite(hdr,len,1,f)==1 && fwrite(buf,bytes,1,f)==1;
    return !fclose(f) && ok;
}
static int history_bmp(HistJob *a,unsigned i,int full,UINT *pixels){
    UINT w=full?a->W:a->w,h=full?a->H:a->h;
    BITMAPINFOHEADER bi={sizeof bi,w,-(LONG)h,1,32,BI_RGB,0,0,0,0,0};
    BYTE hdr[sizeof(BITMAPFILEHEADER)+sizeof bi];
    BITMAPFILEHEADER bf={0x4d42,sizeof hdr+w*h*4,0,0,sizeof hdr};
    memcpy(hdr,&bf,sizeof bf); memcpy(hdr+sizeof bf,&bi,sizeof bi);
    return history_file(a,i,full?L"-native.bmp":L".bmp",hdr,sizeof hdr,pixels,w*h*4);
}
static int history_save(HistJob *a){
    wchar_t path[MAX_PATH];
    swprintf(path,MAX_PATH,L"%ls\\timeline.csv",a->dir);
    FILE *csv=_wfopen(path,L"wb");
    if(!csv)return 0;
    fprintf(csv,"index,relative,frame,ms,fg_extra,shown_cumulative,rw,rh,jx,jy,near,invalid,extreme,depth_edge,flow_edge,camera_delta,color_delta,near_slow,fg_changed,hot_tile_x,hot_tile_y");
    for(int k=0;k<16;k++)fprintf(csv,",m%d",k);
    fprintf(csv,",depth_min,depth_max,game_reset,hand_pass,sky_pass,fg_compare,no_depth,low_depth,low_fast,sky,sky_zero,layer_flags,ui_nonzero,ui_opaque,final_changed");
    fprintf(csv,",fg_requested,no_scene,overlay_pause,local_pass,sweep_pass,fast_before,matched,stationary,rotation,sky_restored,exposed,separated");
    fprintf(csv,",pose_gap,rotor_plane,pose_visible,pose_hidden,revealed,terrain_split,sky_depths,spatial_crossings,near_world");
    unsigned hdr[]={a->w,a->h,DXGI_FORMAT_R32G32B32A32_UINT},n=a->w*a->h;
    UINT *preview=malloc(n*4);
    int ok=preview!=NULL;
    // One optional row-major sidecar, following timeline indices. The
    // high byte is UI coverage supplied by the bridge. Never desktop data.
    BYTE *final=a->data+(size_t)n*16*a->n+(size_t)a->full*a->W*a->H*4;
    if(a->layers){
        swprintf(path,MAX_PATH,L"%ls\\layers.bin",a->dir);
        FILE *file=_wfopen(path,L"wb");
        UINT head[]={0x4c303257u,a->w,a->h,a->n,a->layers}; // W20L
        if(!file)ok=0;
        else{
            if(fwrite(head,sizeof head,1,file)!=1 || fwrite(final,n*4,a->n,file)!=a->n)ok=0;
            if(fclose(file))ok=0;
        }
    }
    BYTE *decisions=final+(a->layers?(size_t)n*4*a->n:0);
    swprintf(path,MAX_PATH,L"%ls\\decisions.bin",a->dir);
    FILE *marks=_wfopen(path,L"wb");
    UINT info[]={0x44313257u,a->w,a->h,a->n}; // W21D
    if(!marks)ok=0;
    else{
        if(fwrite(info,sizeof info,1,marks)!=1 || fwrite(decisions,n,a->n,marks)!=a->n)ok=0;
        if(fclose(marks))ok=0;
    }
    // W23Z. Frame order follows timeline.csv. Each frame starts with
    // a count, then pairs of sample index and value. For sky, the high
    // byte identifies the source and the low 24 bits hold raster depth.
    // For a low projected world depth, value is 0 (Z is already in .raw).
    swprintf(path,MAX_PATH,L"%ls\\inputs.bin",a->dir);
    FILE *inputs=_wfopen(path,L"wb");
    UINT ih[]={0x5a333257u,a->w,a->h,a->n};
    UINT *extra=malloc(((size_t)n*2+1)*sizeof(UINT));
    if(!inputs || !extra || fwrite(ih,sizeof ih,1,inputs)!=1)ok=0;
    for(unsigned i=0;ok && i<a->n;i++){
        HistStamp *s=&a->stamps[i];
        UINT *raw=(UINT*)a->data+4*n*i;
        unsigned labels[8]={0},separated=0,fast=0,pose=0,hidden=0,reveal=0,terrain=0;
        unsigned counts[8]={0},tiles[144]={0},best=0;
        unsigned records=0,skyDepth=0,crossing=0,nearWorld=0;
        unsigned low=0,low_fast=0,clear=0,still=0,covered=0,opaque=0,changed=0;
        for(unsigned y=0;y<a->h;y++)for(unsigned x=0;x<a->w;x++){
            unsigned p=y*a->w+x,c=raw[4*p+1],flags=c>>24;
            preview[p]=c|0xff000000;
            unsigned action=decisions[n*i+p];
            pose+=(action>>6)&1;hidden+=(action>>5)&1;reveal+=(action>>4)&1;
            labels[action&7]++;separated+=(action>>3)&1;fast+=action>>7;
            if(a->layers){
                unsigned v=((const UINT*)final)[n*i+p];
                covered+=(v>>24)!=0;
                opaque+=(v>>24)==255;
                changed+=((v^c)&0xffffff)!=0;
            }
            UINT *word=raw+4*p+2;
            if((*word>>31) && !(flags&1) && (s->passes&WORLD_RIDER)){
                UINT value=0;
                if(action&8){
                    value=*word&0x7fffffffu;
                    crossing+=(value>>24)==31;
                    *word=0x3f800000u;
                    skyDepth++;
                }else{
                    *word&=0x7fffffffu;
                    nearWorld++;
                }
                extra[1+2*records]=p;
                extra[2+2*records]=value;records++;
            }
            float z;
            memcpy(&z,raw+4*p+2,4);
            terrain+=(action&8) && z<1;
            if(z>=0 && z<s->depth_min){
                low++;
                low_fast+=(raw[4*p]>>24)>112; // encoded pre-FG speed above ~129 px
            }
            if(z==1){
                clear++;
                still+=(raw[4*p+3]&0x7fff7fff)==0;
            }
            if(!flags)continue;
            for(int k=0;k<8;k++)counts[k]+=(flags>>k)&1;
            unsigned t=(y*9/a->h)*16+x*16/a->w;
            tiles[t]+=((flags&3)?8:0)+((flags&24)?2:0)+((flags&32)?1:0);
            if(tiles[t]>tiles[best])best=t;
        }
        fprintf(csv,"\n%u,%d,%u,%lld,%u,%u,%u,%u,%.6g,%.6g,%.6g",i,(int)i-(int)a->before,s->frame,
                (long long)s->tick-(long long)a->trigger,s->fg,s->shown,s->rw,s->rh,s->jx,s->jy,s->near_);
        for(int k=0;k<8;k++)fprintf(csv,",%u",counts[k]);
        fprintf(csv,",%d,%d",tiles[best]?(int)(best%16):-1,tiles[best]?(int)(best/16):-1);
        for(int k=0;k<16;k++)fprintf(csv,",%.9g",s->matrix[k]);
        fprintf(csv,",%.9g,%.9g,%d,%d,%d,%d,%d,%u,%u,%u,%u",s->depth_min,s->depth_max,
            !!(s->passes&WORLD_RESET),!!(s->passes&WORLD_HAND_PASS),!!(s->passes&WORLD_SKY_PASS),
            !!(s->passes&WORLD_FG_COMPARE),!!(s->passes&WORLD_NO_DEPTH),low,low_fast,clear,still);
        fprintf(csv,",%u,%u,%u,%u",a->layers,covered,opaque,changed);
        fprintf(csv,",%u,%d,%d,%d,%d,%u,%u,%u,%u,%u,%u,%u",s->requested,
            !!(s->passes&WORLD_NO_SCENE),!!(s->passes&WORLD_COVERED),!!(s->passes&WORLD_RIDER),
            !!(s->passes&WORLD_SWEEP),fast,labels[1],labels[2],labels[3],labels[4],labels[5],separated);
        fprintf(csv,",%u,%u,%u,%u,%u,%u",labels[6],labels[7],pose,hidden,reveal,terrain);
        fprintf(csv,",%u,%u,%u",skyDepth,crossing,nearWorld);
        extra[0]=records;
        if(fwrite(extra,(1+2*records)*sizeof(UINT),1,inputs)!=1){ok=0;break;}
        ok=history_file(a,i,L".raw",hdr,sizeof hdr,raw,n*16) && history_bmp(a,i,0,preview);
        if(ok && i>=a->firstFull){
            UINT *full=(UINT*)a->data+4*n*a->n+(i-a->firstFull)*a->W*a->H;
            if(a->rgba)for(unsigned j=0;j<a->W*a->H;j++){
                UINT c=full[j];full[j]=(c&0xff00ff00)|((c&255)<<16)|((c>>16)&255);
            }
            ok=history_bmp(a,i,1,full);
        }
    }
    free(extra);
    if(inputs && fclose(inputs))ok=0;
    free(preview);
    if(fputc('\n',csv)==EOF||ferror(csv))ok=0;
    return !fclose(csv) && ok;
}

static DWORD WINAPI history_write(void *arg){
    HistJob *a=arg;
    if(!history_save(a))return 0;
    if(a->prior){
        swprintf(a->prior->dir,MAX_PATH,L"%ls\\prior-mode",a->dir);
        a->priorOK=CreateDirectoryW(a->prior->dir,NULL) && history_save(a->prior);
    }
    return 1;
}

static void history_begin(void){
    if(hist.job || hist.before || quick_left || g_mc)return;
    if(hist.saves>=HIST_LIMIT){fgp_capture_note(0,-1,HIST_LIMIT);return;}
    if(hist.disabled || wcslen(g_dir)+72>=MAX_PATH){fgp_capture_note(0,0,HIST_LIMIT);return;}
    if(!hist.count){fgp_capture_note(0,4,HIST_LIMIT);return;}
    // Count both preview and raw, native BMPs, plus room for CSV/headers
    // and filesystem rounding. Check only on the manual trigger.
    ULARGE_INTEGER freeBytes;
    ULONGLONG need=(hist.layers?33ull:29ull)*hist.w*hist.h*HIST_N+4ull*hist.W*hist.H*hist.cap+(8ull<<20);
    if(hist.prior)need+=(hist.layers?33ull:29ull)*hist.w*hist.h*hist.prior->n;
    if(GetDiskFreeSpaceExW(g_dir,&freeBytes,NULL,NULL) && freeBytes.QuadPart<need+(2ull<<30)){
        if(g_log)g_log("World 23 history skipped, below 2 GiB reserve");
        fgp_capture_note(0,-2,HIST_LIMIT);return;
    }
    hist.trigger=GetTickCount64();
    hist.before=hist.count; hist.post=0;
    fgp_capture_note(hist.saves+1,3,HIST_LIMIT);
    g_log("World 23 trigger frame %u, %u prior scenes",g_frame,hist.before);
}
static void history_finish(int ok){
    if(ok)hist.saved++;
    if(ok && hist.job && hist.job->prior)
        g_log("World 23 prior-mode: %u frames at %ux, %s",hist.job->prior->n,
              hist.job->prior->stamps[0].fg+1,hist.job->priorOK?"saved":"FAILED");
    g_log("World 23 history %ls: %u prior, %u following, %s",hist.job?hist.job->dir:L"",hist.before,hist.post,ok?"saved":"FAILED");
    fgp_capture_note(hist.saves,ok?(hist.before==HIST_PRE && hist.post==min(HIST_POST,hist.cap/2)?1:2):0,HIST_LIMIT);
    history_free(hist.job); hist.job=NULL;
    hist.before=hist.post=hist.read=hist.queued=hist.count=hist.fc=0;
}
static void history_tick(void){
    static int down;
    int focus=history_focus();
    if(hist.prior)history_prior_tick(focus,GetTickCount64());
    int key=focus && ((GetAsyncKeyState(VK_SCROLL)&0x8000) ||
        (GetAsyncKeyState(VK_CONTROL)&GetAsyncKeyState(VK_SHIFT)&GetAsyncKeyState(VK_F10)&0x8000));
    if(key && !down)history_begin();
    down=key;
    if(!hist.before){
        if(!focus)hist.count=hist.fc=0;
        return;
    }
    if(hist.writer){
        if(WaitForSingleObject(hist.writer,0)!=WAIT_OBJECT_0)return;
        DWORD ok=0; GetExitCodeThread(hist.writer,&ok);
        CloseHandle(hist.writer);hist.writer=NULL;
        history_finish(ok==1);
        return;
    }
    ULONGLONG now=GetTickCount64();
    if(!hist.job && focus && hist.post<min(HIST_POST,hist.cap/2) && now-hist.trigger<500)return;
    unsigned n=hist.before+hist.post,base=(hist.head+HIST_N-n)%HIST_N;
    unsigned small=hist.w*hist.h*16,large=hist.W*hist.H*4;
    if(!hist.job){
        unsigned nf=min(hist.fc,n);
        size_t bytes=sizeof(HistJob)+history_compact_bytes(n)+(size_t)nf*large;
        HistJob *a=hist.job=malloc(bytes);
        if(!a){history_finish(0);return;}
        a->w=hist.w;a->h=hist.h;a->W=hist.W;a->H=hist.H;a->n=n;a->before=hist.before;
        a->trigger=hist.trigger;a->full=nf;a->firstFull=n-nf;a->rgba=hist.rgba;a->layers=hist.layers;
        for(unsigned i=0;i<n;i++)a->stamps[i]=hist.stamps[(base+i)%HIST_N];
        a->prior=NULL;a->priorOK=0;
        // If the parent burst still includes the whole earlier window
        // there is no reason to write it a second time.
        if(hist.prior && hist.priorRead==hist.prior->n && hist.prior->stamps[0].frame<a->stamps[0].frame){
            a->prior=hist.prior;hist.prior=NULL;
            a->prior->trigger=a->trigger;
            a->prior->before=(a->before<n?a->stamps[a->before].frame:a->stamps[n-1].frame+1)-a->prior->stamps[0].frame;
        }
        history_discard_prior();
        swprintf(a->dir,MAX_PATH,L"%ls\\World23-%lu-%llu",g_dir,GetCurrentProcessId(),hist.trigger);
        if(!CreateDirectoryW(a->dir,NULL)){history_finish(0);return;}
        hist.saves++;
        hist.deadline=now+10000;
    }
    HistJob *a=hist.job;
    if(now>hist.deadline){history_finish(0);return;}
    // Never wait for the GPU. Copy at most four compact frames or one native frame per Present.
    for(unsigned step=0;step<4 && hist.read<n+a->full;step++){
        unsigned i=hist.read;
        int full=i>=n;
        if(full && !hist.queued){
            unsigned j=(hist.fhead+hist.cap-a->full+i-n)%hist.cap;
            ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)hist.stage,(ID3D11Resource*)hist.native[j]);
            hist.queued=1;return;
        }
        ID3D11Resource *src=(ID3D11Resource*)(full?hist.stage:hist.small[(base+i)%HIST_N]);
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr=ORIG(map_fn,S_MAP,g_ctx)(g_ctx,src,0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
        if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return;
        if(FAILED(hr)){history_finish(0);return;}
        if(full){
            BYTE *dst=a->data+(size_t)n*small+(size_t)(i-n)*large;
            for(unsigned y=0;y<hist.H;y++)memcpy(dst+(size_t)y*hist.W*4,(BYTE*)m.pData+(size_t)y*m.RowPitch,hist.W*4);
        }else history_unpack(a,i,&m);
        ORIG(unmap_fn,S_UNMAP,g_ctx)(g_ctx,src,0);
        hist.read++;hist.queued=0;
    }
    if(hist.read==n+a->full){
        hist.writer=CreateThread(NULL,0,history_write,a,0,NULL);
        if(!hist.writer)history_finish(0);
    }
}
