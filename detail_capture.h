#pragma once
// Ctrl+Shift+F9 captures pixel-level crops. D3D belongs to the immediate
// context thread. The writer gets only detached bytes and checked paths.
enum { DETAIL_LIMIT=6, DETAIL_LAYERS=48, DETAIL_BYTES=128<<20, DETAIL_STEP=4<<20 };
typedef struct {
    wchar_t path[MAX_PATH];
    UINT header[3];
    SIZE_T pitch,bytes;
    BYTE *data;
} DetailImage;
typedef struct {
    wchar_t dir[MAX_PATH];
    unsigned requested,queued,frames,saved;
    SIZE_T bytes;
    DetailImage images[DETAIL_LAYERS];
} DetailJob;
static DetailJob *detail;
static ID3D11Texture2D *detail_gpu[DETAIL_LAYERS];
static unsigned detail_requested,detail_next,detail_done;
static ULONGLONG detail_deadline;
static HANDLE detail_writer;
static int detail_active(void){return detail!=NULL;}
static unsigned detail_bpp(DXGI_FORMAT f){
    switch(f){
    case DXGI_FORMAT_R32G32B32A32_FLOAT:return 16;
    case DXGI_FORMAT_R32G32_FLOAT:case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:case DXGI_FORMAT_R32G8X24_TYPELESS:return 8;
    case DXGI_FORMAT_R8_UNORM:return 1;
    case DXGI_FORMAT_R16_UNORM:case DXGI_FORMAT_R16_FLOAT:return 2;
    case DXGI_FORMAT_R16G16_FLOAT:case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:case DXGI_FORMAT_R32_TYPELESS:case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R24G8_TYPELESS:case DXGI_FORMAT_D24_UNORM_S8_UINT:return 4;
    default:return 0;
    }
}
static int detail_room(const D3D11_TEXTURE2D_DESC *d){
    unsigned bpp=detail_bpp(d->Format);
    if(!bpp || !detail || detail->queued>=DETAIL_LAYERS || !d->Width || !d->Height || d->Width>512 || d->Height>512)return 0;
    SIZE_T bytes=(SIZE_T)d->Width*d->Height*bpp;
    return bytes<=DETAIL_STEP && bytes<=DETAIL_BYTES-detail->bytes;
}
static int detail_enqueue(ID3D11Texture2D *st,const D3D11_TEXTURE2D_DESC *d,const wchar_t *name){
    if(!detail_room(d))return 0;
    DetailImage *image=&detail->images[detail->queued];
    if(!BRIDGE_PATH(image->path,L"%ls\\%d_%ls.raw",detail->dir,3-quick_left,name))return 0;
    image->header[0]=d->Width;image->header[1]=d->Height;image->header[2]=d->Format;
    image->pitch=(SIZE_T)d->Width*detail_bpp(d->Format);
    image->bytes=image->pitch*d->Height;
    detail->bytes+=image->bytes;
    detail_gpu[detail->queued++]=st;
    return 1;
}
static void detail_free(void){
    if(!detail)return;
    for(unsigned i=0;i<detail->queued;i++){
        if(detail_gpu[i])ID3D11Texture2D_Release(detail_gpu[i]);
        detail_gpu[i]=NULL;
        free(detail->images[i].data);
    }
    free(detail);detail=NULL;
}
static void detail_cancel(void){
    quick_left=0;
    if(!detail_writer)detail_free();
}
static DWORD WINAPI detail_write(void *arg){
    DetailJob *job=arg;
    AcquireSRWLockExclusive(&capture_io);
    int result=capture_create(job->dir,job->bytes+(1ull<<20));
    if(result==1){
        for(unsigned i=0;i<job->queued;i++){
            DetailImage *im=job->images+i;
            if(!im->data)continue;
            FILE *file=_wfopen(im->path,L"wbx");
            if(!file)continue;
            int ok=fwrite(im->header,sizeof im->header,1,file)==1 && fwrite(im->data,im->bytes,1,file)==1;
            if(fclose(file)==0 && ok)job->saved++;
        }
        if(!job->saved || !capture_complete(job->dir,"detail",job->saved,job->requested,0))result=0;
    }
    ReleaseSRWLockExclusive(&capture_io);
    return (DWORD)result;
}
static void detail_finish(int result){
    unsigned missing=detail->requested-detail->saved;
    g_log("detail capture %ls: %u requested, %u queued, %u written, %u skipped, %u frames, result %d",detail->dir,
          detail->requested,detail->queued,detail->saved,missing,detail->frames,result);
    fgp_capture_note(quick_count,result==1?(missing || detail->frames!=3?2:1):result,DETAIL_LIMIT);
    detail_done=detail->saved;
    detail_free();
}
static void quick_begin(void){
    if(g_mc || detail_active() || hist.before || g_live_state!=1)return;
    if(quick_count>=DETAIL_LIMIT){fgp_capture_note(0,-1,DETAIL_LIMIT);return;}
    detail=calloc(1,sizeof *detail);
    if(!detail || wcslen(g_dir)+72>=MAX_PATH ||
       !BRIDGE_PATH(detail->dir,L"%ls\\" CAPTURE_PREFIX L"detail-%lu-%llu",g_dir,GetCurrentProcessId(),GetTickCount64())){
        detail_free();fgp_capture_note(0,0,DETAIL_LIMIT);return;
    }
    quick_frames=detail_requested=detail_next=detail_done=0;
    quick_left=3;quick_count++;
    detail_deadline=GetTickCount64()+15000;
    fgp_capture_note(quick_count,3,DETAIL_LIMIT);
    g_log("detail capture %ls starting frame %u, FG %u",detail->dir,g_frame,g_fg);
}
static void detail_poll(void){
    if(!detail)return;
    if(detail_writer){
        if(WaitForSingleObject(detail_writer,0)==WAIT_OBJECT_0){
            DWORD result=0;GetExitCodeThread(detail_writer,&result);
            CloseHandle(detail_writer);detail_writer=NULL;
            detail_finish((int)result);
        }
        return;
    }
    if(quick_left && --quick_left)return;
    detail->requested=detail_requested;detail->frames=quick_frames;
    SIZE_T budget=DETAIL_STEP;
    int stale=GetTickCount64()>detail_deadline;
    for(int step=0;step<4 && detail_next<detail->queued;step++){
        DetailImage *im=detail->images+detail_next;
        if(im->bytes>budget)return;
        ID3D11Resource *r=(ID3D11Resource*)detail_gpu[detail_next];
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr=stale?E_FAIL:ORIG(map_fn,S_MAP,g_ctx)(g_ctx,r,0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
        if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return;
        if(SUCCEEDED(hr)){
            if(m.pData && m.RowPitch>=im->pitch && (im->data=malloc(im->bytes))!=NULL){
                for(UINT y=0;y<im->header[1];y++)memcpy(im->data+y*im->pitch,(BYTE*)m.pData+(SIZE_T)y*m.RowPitch,im->pitch);
                budget-=im->bytes;
            }
            ORIG(unmap_fn,S_UNMAP,g_ctx)(g_ctx,r,0);
        }
        ID3D11Resource_Release(r);
        detail_gpu[detail_next++]=NULL;
    }
    if(detail_next==detail->queued){
        if(detail_next)detail_writer=CreateThread(NULL,0,detail_write,detail,0,NULL);
        if(!detail_writer)detail_finish(0);
    }
}
static void quick_frame(void){
    static int down;
    detail_poll();
    if(g_mc)return;
    int key=g_out_hwnd && GetForegroundWindow()==g_out_hwnd &&
        (GetAsyncKeyState(VK_CONTROL)&GetAsyncKeyState(VK_SHIFT)&GetAsyncKeyState(VK_F9)&0x8000);
    if(key && !down)quick_begin();
    down=key;
}
