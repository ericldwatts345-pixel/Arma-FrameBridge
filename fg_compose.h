#include "shaders/compose.h"
#include "sky_separation.h"

// Validate the exact layers about to be tagged for DLSS-G. Preserve the
// displayed frame. Only the interpolation inputs can change.
enum { FG_LAYER_COUNTS=19 };
static struct {
    ID3D11ComputeShader *cs,*stats;
    ID3D11Texture2D *temp,*counts,*read,*worldDepth;
    ID3D11RenderTargetView *raw;
    ID3D11ShaderResourceView *worldDepthView;
    ID3D11ShaderResourceView *layer,*final;
    ID3D11UnorderedAccessView *out[2];
    unsigned frames,pending,last;
    int valid,compared;
    int disabled,statsOff;
} compose;

static void compose_release(void){
    FGB_DROP(compose.stats);FGB_DROP(compose.raw);FGB_DROP(compose.cs);FGB_DROP(compose.layer);
    FGB_DROP(compose.final);FGB_DROP(compose.worldDepthView);FGB_DROP(compose.worldDepth);
    FGB_DROP(compose.read);FGB_DROP(compose.counts);FGB_DROP(compose.temp);
    FGB_DROP(compose.out[0]);FGB_DROP(compose.out[1]);
    memset(&compose,0,sizeof compose);
}

static int compose_init(void) {
    if(!world_compute("compose",compose_src,"cs",0,&compose.cs))return 0;
    D3D11_TEXTURE2D_DESC d={g_w,g_h,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS,0,0};
    if(FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)g_final,NULL,&compose.final)))return 0;
    // Accumulate coverage privately and write the corrected image directly
    // to the handle already opened by the helper. Keep both surfaces distinct.
    D3D11_TEXTURE2D_DESC shared;
    ID3D11Texture2D_GetDesc(g_ui,&shared);
    d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
    if(!(shared.BindFlags&D3D11_BIND_UNORDERED_ACCESS) ||
       FAILED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)g_ui,NULL,&compose.out[0])) ||
       FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&compose.temp)) ||
       FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)compose.temp,NULL,&compose.layer)) ||
       FAILED(ID3D11Device_CreateRenderTargetView(g_dev,(ID3D11Resource*)compose.temp,NULL,&compose.raw))){
        FGB_DROP(compose.out[0]);FGB_DROP(compose.layer);FGB_DROP(compose.temp);FGB_DROP(compose.raw);
        d.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
        if(FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)g_ui,NULL,&compose.layer)) ||
           FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&compose.temp)) ||
           FAILED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)compose.temp,NULL,&compose.out[0]))){
            FGB_DROP(compose.layer);FGB_DROP(compose.temp);FGB_DROP(compose.out[0]);FGB_DROP(compose.final);
            return 0;
        }
    }
    // The previous RGB is the separated scene, so pair it with the depth
    // actually submitted after gun/optic work. Leave raw depth for earlier passes.
    d.Format=DXGI_FORMAT_R32_FLOAT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    if(FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&compose.worldDepth)) ||
       FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)compose.worldDepth,NULL,&compose.worldDepthView))){
        if(compose.worldDepth)ID3D11Texture2D_Release(compose.worldDepth);
        compose.worldDepth=NULL;g_log("World 24 FG depth history unavailable, motion correction disabled");
    }
    return 1;
}

static void compose_stats_off(HRESULT reason){
    if(g_log)g_log("World 24 statistics unavailable (%08lx), continuing layer correction",reason);
    compose.statsOff=1;compose.pending=compose.frames=0;
    FGB_DROP(compose.stats);FGB_DROP(compose.out[1]);FGB_DROP(compose.counts);FGB_DROP(compose.read);
}

static int compose_stats(void){
    if(compose.statsOff || !need.statistics)return 0;
    if(compose.stats)return 1;
    D3D11_TEXTURE2D_DESC d={FG_LAYER_COUNTS,1,1,1,DXGI_FORMAT_R32_UINT,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS,0,0};
    HRESULT hr=E_FAIL;
    if(!world_compute("compose",compose_src,"measured",0,&compose.stats) ||
       FAILED(hr=ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&compose.counts)) ||
       FAILED(hr=ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)compose.counts,NULL,&compose.out[1])))goto failed;
    d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    if(FAILED(hr=ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&compose.read)))goto failed;
    return 1;
failed:
    compose_stats_off(hr);return 0;
}

static int compose_ready(void){
    if(compose.disabled)return 0;
    if(!compose.cs && !compose_init()){
        compose_release();compose.disabled=1;
        if(g_log)g_log("World 24 composition unavailable, leaving UI intact");
        return 0;
    }
    return 1;
}
static ID3D11RenderTargetView *ui_destination(int covered){
    frame_coverage=NULL;
    if(!need.ui || !g_ui_rtv)return NULL;
    if(!covered && g_world_filter && g_sr && g_sh && g_sh->fg_frames && fgb_fg_backend_nv() &&
       g_rw==g_w && g_rh==g_h && compose_ready() && compose.raw){
        work.split++;
        frame_coverage=compose.layer;
        return compose.raw;
    }
    return g_ui_rtv;
}

static int compose_frame(ID3D11ShaderResourceView *scene) {
    if(!scene || !compose_ready() || (compose.raw && frame_ui!=compose.raw))return 0;
    ID3D11DeviceContext *c=g_ctx;
    if(compose.pending){
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr=ID3D11DeviceContext_Map(c,(ID3D11Resource*)compose.read,0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
        if(SUCCEEDED(hr)){
            UINT v[FG_LAYER_COUNTS];memcpy(v,m.pData,sizeof v);
            ID3D11DeviceContext_Unmap(c,(ID3D11Resource*)compose.read,0);
            g_log("World 24 FG layers, %u frames sampled 1/64: covered %u, repaired %u, uncovered differences %u, covered residuals %u, cleared %u, faint %u, opaque %u, depth-color %u, sky %u, separated %u, local %u, rotor plane %u, terrain %u, same-frame sky %u, pose visible %u, pose hidden %u, pose gap %u, reveal %u, crossed sky %u",
                  compose.pending,v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],v[8],v[9],v[10],
                  v[11],v[12],v[13],v[14],v[15],v[16],v[17],v[18]);
            compose.pending=0;
        }else if(hr!=DXGI_ERROR_WAS_STILL_DRAWING)compose_stats_off(hr);
    }
    int measure=compose_stats();
    if(measure && !compose.frames){
        UINT zero[4]={0};
        ID3D11DeviceContext_ClearUnorderedAccessViewUint(c,compose.out[1],zero);
    }
    ID3D11ComputeShader *old=NULL;
    ID3D11ClassInstance *ci[D3D11_SHADER_MAX_INTERFACES];UINT n=_countof(ci);
    int ready=compose.valid && compose.last+1==g_n && g_mv_frame==g_n && !g_reset_next && !discontinuity &&
        prior_valid && compose.worldDepthView && g_cb && g_gl_d32_srv && g_mvobj_srv && g_mv_uav && g_srout_srv[(g_n+1)%2];
    compose.compared=ready;
    compose.valid=1; compose.last=g_n;
    if(ready)ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)g_mvobj,(ID3D11Resource*)g_mv);
    int separate=ready && scene==g_srout_srv[g_n%2] && rider_labels() && g_d32_uav && g_sharp_uav &&
        close_view(eye_near) && sweep_init();
    unsigned now=g_n&1;
    if(separate && (!sweep.valid || sweep.last+1!=g_n)){
        const float empty[4]={0};
        ID3D11DeviceContext_ClearUnorderedAccessViewFloat(c,sweep.out[1-now],empty);
    }
    sweep.valid=separate;sweep.last=g_n;
    ID3D11ShaderResourceView *prev[13],*in[13]={scene,compose.layer,compose.final,
        ready?g_srout_srv[(g_n+1)%2]:NULL,g_gl_frame==g_n && !g_gl_fail?g_gl_in[2]:NULL,
        ready?g_mvobj_srv:NULL,ready && !separate?g_gl_d32_srv:NULL,ready?compose.worldDepthView:NULL,rotation_frame==g_n?rotation_srv:NULL,
        ready?rider_labels():NULL,separate?g_dcopy_srv:NULL,separate?sweep.in[1-now]:NULL,
        separate && rotor.valid && rotor.last==g_n?rotor.model[now]:NULL};
    ID3D11UnorderedAccessView *outs[6],*targets[6]={compose.out[0],measure?compose.out[1]:NULL,ready?g_mv_uav:NULL,
        separate?sweep.out[now]:NULL,separate?g_sharp_uav:NULL,separate?g_d32_uav:NULL};
    ID3D11Buffer *oldCB=NULL,*cb=ready?g_cb:NULL;
    ID3D11DeviceContext_CSGetConstantBuffers(c,0,1,&oldCB);
    ID3D11DeviceContext_CSSetConstantBuffers(c,0,1,&cb);
    ID3D11DeviceContext_CSGetShader(c,&old,ci,&n);
    ID3D11DeviceContext_CSGetShaderResources(c,0,13,prev);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(c,0,6,outs);
    ID3D11DeviceContext_CSSetShader(c,measure?compose.stats:compose.cs,NULL,0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c,0,6,targets,NULL);
    ID3D11DeviceContext_CSSetShaderResources(c,0,13,in);
    ID3D11DeviceContext_Dispatch(c,(g_w+7)/8,(g_h+7)/8,1);
    ID3D11UnorderedAccessView *empty[6]={0};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c,0,6,empty,NULL);
    ID3D11DeviceContext_CSSetShaderResources(c,0,13,prev);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c,0,6,outs,NULL);
    ID3D11DeviceContext_CSSetShader(c,old,n?ci:NULL,n);
    ID3D11DeviceContext_CSSetConstantBuffers(c,0,1,&oldCB);
    if(oldCB)ID3D11Buffer_Release(oldCB);
    if(old) ID3D11ComputeShader_Release(old);
    for(UINT i=0;i<n;i++)if(ci[i])ID3D11ClassInstance_Release(ci[i]);
    for(int i=0;i<13;i++)if(prev[i])ID3D11ShaderResourceView_Release(prev[i]);
    for(int i=0;i<6;i++)if(outs[i])ID3D11UnorderedAccessView_Release(outs[i]);
    if(separate)ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)g_srout[now],(ID3D11Resource*)g_sharp);
    if(compose.worldDepth && g_d32)
        ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)compose.worldDepth,(ID3D11Resource*)g_d32);
    if(!compose.raw)ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)g_ui,(ID3D11Resource*)compose.temp);
    work.compose++;
    if(measure && ++compose.frames>=240 && !compose.pending){
        ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)compose.read,(ID3D11Resource*)compose.counts);
        compose.pending=compose.frames;compose.frames=0;
    }
    return 1;
}
