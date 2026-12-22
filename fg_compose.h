#include "sky_separation.h"

// Validate the exact layers about to be tagged for DLSS-G. Preserve the
// displayed frame. Only the interpolation inputs can change.
static const char compose_src[] =
    "Texture2D<float4> scene,layer,finalRGB;\n"
    "RWTexture2D<unorm float4> dst; RWTexture2D<uint> counts;\n"
    "float peak(float3 x){return max(x.r,max(x.g,x.b));}\n"
    // This dispatch runs after SR. The helper re-tags motion at Present.
    "Texture2D<float4> previous,weapon; Texture2D<float2> vectors;\n"
    "Texture2D<float> depth,oldZ,rigid; RWTexture2D<float2> adjusted;\n"
    "cbuffer Camera { row_major float4x4 rp; row_major float4x4 meta; float2 size,jitter; };\n"
    "bool inside(float2 q){return all(q>=0)&&all(q<size);}\n"
    WORLD_DEPTH_HLSL
    BEHIND_HLSL
    SWEEP_HLSL
    "uint motion(uint2 p,float3 h,float z){\n"
    // Keep the projected terrain motion of an aerial / curator camera.
    "  if(meta[2].x>=2 || meta[0].z<=0 || rigid[p]!=0)return 0;\n"
    "  float2 v=vectors[p]; float lim=.08*size.x, start=min(lim,max(24.,.015*size.x));\n"
    "  if(dot(v,v)<=start*start)return 0;\n"
    "  if(z<=.5||z>=.985||weapon[p].a>0)return 0;\n"
    "  float2 cur=p+.5-jitter, ndc=cur/size*float2(2,-2)+float2(-1,1);\n"
    "  float4 sky=mul(rp,float4(ndc,1,1)),s=mul(rp,float4(ndc,z,1));\n"
    "  if(sky.w<=.5||sky.w>=2||abs(s.w)<1e-5)return 0;\n"
    "  float2 scale=size*float2(.5,-.5),rot=(sky.xy/sky.w-ndc)*scale,raw=(s.xy/s.w-ndc)*scale;\n"
    // Keep real blade/occupant motion even on unmasked skinned draws.
    // Only replace vectors explained by static-world camera translation.
    "  if(length(raw-v)>min(4.,lim*.2)||length(rot)>.25*lim||length(raw)<=start||length(raw-rot)<=start)return 0;\n"
    "  if(length(v)<=lim && length(rot)>.2*length(raw-rot))return 0;\n"
    "  float2 a=cur+rot+meta[0].xy,b=cur+v+meta[0].xy;\n"
    "  if(!inside(a))return 0;\n"
    "  float prior=oldZ[int2(a)], expected=(1-z)*(meta[2].z>0?meta[2].z:1)/sky.w;\n"
    // Color and depth must both support the local surface. Preserve good
    // independent vectors even when camera translation is extreme.
    "  if(abs(1-prior-expected)<.025*expected){\n"
    "    float2 pa=p+rot+.5,pb=p+v+.5; if(!inside(pa))return 0;\n"
    "    float local=dot(abs(previous[int2(pa)].rgb-h),float3(.333333,.333333,.333333));\n"
    "    float other=inside(pb)?dot(abs(previous[int2(pb)].rgb-h),float3(.333333,.333333,.333333)):0;\n"
    "    if(local<.075 && (!inside(b)||other>local+.10) && (length(v)>lim || (local<.04 && abs(1-prior-expected)<.012*expected))){adjusted[p]=rot;return 1;}\n"
    "  }\n"
    // A new silhouette over clear sky has no depth match at either point.
    // Reject only static-camera translation, never independent blade motion.
    "  if(z>.85 && prior>=.99999 && inside(b) && oldZ[int2(b)]>=.99999){\n"
    "    adjusted[p]=rot;return 2;}\n"
    "  return 0; }\n"
    "[numthreads(8,8,1)] void cs(uint3 id:SV_DispatchThreadID){\n"
    "  uint2 p=id.xy,dim; scene.GetDimensions(dim.x,dim.y); if(any(p>=dim))return;\n"
    "  float4 u=layer[p]; float3 h=scene[p].rgb,f=finalRGB[p].rgb;\n"
    "  uint2 extent; oldPlate.GetDimensions(extent.x,extent.y);\n"
    "  bool enabled=extent.x>0; float z=enabled?taggedZ[p]:depth[p];\n"
    "  bool lifted=false;uint split=0;\n"
    "  if(enabled){float4 fg=separateSweep(p,z,u.a,h);split=uint(fg.a);lifted=split>0;h=fg.rgb;background[p]=float4(h,scene[p].a);}\n"
    "  float err=peak(abs(u.rgb+(1-u.a)*h-f));\n"
    "  bool covered=lifted||u.a>0||any(u.rgb>0);\n"
    "  uint flags=uint(round(localChoice[p]*255)),code=flags&7,changed=0; if(!lifted && code==0)changed=motion(p,h,z);\n"
    "  bool weak=u.a<=.02,opaque=u.a>=.999;\n"
    // A transparent redraw or a duplicate scene copy can mark the entire
    // frame as HUD. Require an unchanged neighborhood for opaque copies.
    "  bool clearUI=!lifted && covered && (weak||opaque) && peak(abs(f-h))<.5/255 && weapon[p].a<=0;\n"
    "  if(clearUI && opaque){\n"
    "    [unroll] for(uint i=0;i<4;i++){\n"
    "      int2 q=clamp(int2(p)+(i<2?int2(1,0):int2(0,1))*((i&1)?2:-2),0,int2(dim)-1);\n"
    "      if(layer[q].a<.999 || any(scene[q].rgb!=finalRGB[q].rgb))clearUI=false;\n"
    "    }\n"
    "  }\n"
    "  if(clearUI)u=0;\n"
    "  bool fix=lifted || (!clearUI && covered && (err>2.5/255 || peak(u.rgb)>u.a+1.5/255));\n"
    "  if(fix){\n"
    // Solve 0 <= final - (1-alpha)*scene <= alpha per channel.
    // Keep measured opacity whenever possible. Round up to the stored UNORM.
    "    float3 lower=max((h-f)/max(h,1e-5),(f-h)/max(1-h,1e-5));\n"
    "    u.a=saturate(ceil(max(u.a,peak(lower))*255-.0001)/255);\n"
    "    u.rgb=round(clamp(f-(1-u.a)*h,0,u.a)*255)/255;\n"
    "  }\n"
    "  dst[p]=u;\n"
    "  if(all((p&7)==3)){\n"
    "    if(code==7)InterlockedAdd(counts[uint2(11,0)],1);\n"
    "    if(split==4)InterlockedAdd(counts[uint2(18,0)],1);\n"
    "    if(split==2)InterlockedAdd(counts[uint2(12,0)],1);\n"
    "    if(split==3)InterlockedAdd(counts[uint2(13,0)],1);\n"
    "    if(flags&64)InterlockedAdd(counts[uint2(14,0)],1);\n"
    "    if(flags&32)InterlockedAdd(counts[uint2(15,0)],1);\n"
    "    if(code==6)InterlockedAdd(counts[uint2(16,0)],1);\n"
    "    if(flags&16)InterlockedAdd(counts[uint2(17,0)],1);\n"
    "    if(lifted)InterlockedAdd(counts[uint2(9,0)],1);\n"
    "    if(code>0 && code!=4)InterlockedAdd(counts[uint2(10,0)],1);\n"
    "    if(clearUI)InterlockedAdd(counts[uint2(4,0)],1);\n"
    "    if(covered&&weak)InterlockedAdd(counts[uint2(5,0)],1);\n"
    "    if(opaque)InterlockedAdd(counts[uint2(6,0)],1);\n"
    "    if(changed==1)InterlockedAdd(counts[uint2(7,0)],1);\n"
    "    if(changed==2)InterlockedAdd(counts[uint2(8,0)],1);\n"
    "    if(covered)InterlockedAdd(counts[uint2(0,0)],1);\n"
    "    if(fix)InterlockedAdd(counts[uint2(1,0)],1);\n"
    "    if(!covered && err>2.5/255)InterlockedAdd(counts[uint2(2,0)],1);\n"
    "    if(covered && peak(abs(u.rgb+(1-u.a)*h-f))>2.5/255)InterlockedAdd(counts[uint2(3,0)],1);\n"
    "  }\n"
    "}\n";

enum { FG_LAYER_COUNTS=19 };
static struct {
    ID3D11ComputeShader *cs;
    ID3D11Texture2D *temp,*counts,*read,*worldDepth;
    ID3D11ShaderResourceView *worldDepthView;
    ID3D11ShaderResourceView *layer,*final;
    ID3D11UnorderedAccessView *out[2];
    unsigned frames,pending,last;
    int valid,compared;
    int disabled;
} compose;

static int compose_init(void) {
    if(!world_compute("compose",compose_src,"cs",0,&compose.cs))return 0;
    D3D11_TEXTURE2D_DESC d={g_w,g_h,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS,0,0};
    if(FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)g_ui,NULL,&compose.layer)) ||
       FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)g_final,NULL,&compose.final)) ||
       FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&compose.temp)) ||
       FAILED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)compose.temp,NULL,&compose.out[0])))return 0;
    // The previous RGB is the separated scene, so pair it with the depth
    // actually submitted after gun/optic work. Leave raw depth for earlier passes.
    d.Format=DXGI_FORMAT_R32_FLOAT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    if(FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&compose.worldDepth)) ||
       FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)compose.worldDepth,NULL,&compose.worldDepthView))){
        if(compose.worldDepth)ID3D11Texture2D_Release(compose.worldDepth);
        compose.worldDepth=NULL;g_log("World 23 FG depth history unavailable, motion correction disabled");
    }
    d.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
    d.Width=FG_LAYER_COUNTS;d.Height=1;d.Format=DXGI_FORMAT_R32_UINT;
    if(FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&compose.counts)) ||
       FAILED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)compose.counts,NULL,&compose.out[1])))return 0;
    d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&compose.read));
}

static void compose_frame(ID3D11ShaderResourceView *scene) {
    if(!scene || compose.disabled)return;
    if(!compose.cs && !compose_init()){
        compose.disabled=1;
        g_log("World 23 composition unavailable, leaving UI intact");
        return;
    }
    ID3D11DeviceContext *c=g_ctx;
    if(compose.pending){
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr=ID3D11DeviceContext_Map(c,(ID3D11Resource*)compose.read,0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
        if(SUCCEEDED(hr)){
            UINT v[FG_LAYER_COUNTS];memcpy(v,m.pData,sizeof v);
            ID3D11DeviceContext_Unmap(c,(ID3D11Resource*)compose.read,0);
            g_log("World 23 FG layers, %u frames sampled 1/64: covered %u, repaired %u, uncovered differences %u, covered residuals %u, cleared %u, faint %u, opaque %u, depth-color %u, sky %u, separated %u, local %u, rotor plane %u, terrain %u, same-frame sky %u, pose visible %u, pose hidden %u, pose gap %u, reveal %u, crossed sky %u",
                  compose.pending,v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],v[8],v[9],v[10],
                  v[11],v[12],v[13],v[14],v[15],v[16],v[17],v[18]);
            compose.pending=0;
        }
    }
    if(!compose.frames){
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
    ID3D11ShaderResourceView *prev[12],*in[12]={scene,compose.layer,compose.final,
        ready?g_srout_srv[(g_n+1)%2]:NULL,g_gl_frame==g_n && !g_gl_fail?g_gl_in[2]:NULL,
        ready?g_mvobj_srv:NULL,ready && !separate?g_gl_d32_srv:NULL,ready?compose.worldDepthView:NULL,rotation_frame==g_n?rotation_srv:NULL,
        ready?rider_labels():NULL,separate?g_dcopy_srv:NULL,separate?sweep.in[1-now]:NULL};
    ID3D11UnorderedAccessView *outs[6],*targets[6]={compose.out[0],compose.out[1],ready?g_mv_uav:NULL,
        separate?sweep.out[now]:NULL,separate?g_sharp_uav:NULL,separate?g_d32_uav:NULL};
    ID3D11Buffer *oldCB=NULL,*cb=ready?g_cb:NULL;
    ID3D11DeviceContext_CSGetConstantBuffers(c,0,1,&oldCB);
    ID3D11DeviceContext_CSSetConstantBuffers(c,0,1,&cb);
    ID3D11DeviceContext_CSGetShader(c,&old,ci,&n);
    ID3D11DeviceContext_CSGetShaderResources(c,0,12,prev);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(c,0,6,outs);
    ID3D11DeviceContext_CSSetShader(c,compose.cs,NULL,0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c,0,6,targets,NULL);
    ID3D11DeviceContext_CSSetShaderResources(c,0,12,in);
    ID3D11DeviceContext_Dispatch(c,(g_w+7)/8,(g_h+7)/8,1);
    ID3D11UnorderedAccessView *empty[6]={0};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c,0,6,empty,NULL);
    ID3D11DeviceContext_CSSetShaderResources(c,0,12,prev);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c,0,6,outs,NULL);
    ID3D11DeviceContext_CSSetShader(c,old,n?ci:NULL,n);
    ID3D11DeviceContext_CSSetConstantBuffers(c,0,1,&oldCB);
    if(oldCB)ID3D11Buffer_Release(oldCB);
    if(old) ID3D11ComputeShader_Release(old);
    for(UINT i=0;i<n;i++)if(ci[i])ID3D11ClassInstance_Release(ci[i]);
    for(int i=0;i<12;i++)if(prev[i])ID3D11ShaderResourceView_Release(prev[i]);
    for(int i=0;i<6;i++)if(outs[i])ID3D11UnorderedAccessView_Release(outs[i]);
    if(separate)ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)g_srout[now],(ID3D11Resource*)g_sharp);
    if(compose.worldDepth && g_d32)
        ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)compose.worldDepth,(ID3D11Resource*)g_d32);
    ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)g_ui,(ID3D11Resource*)compose.temp);
    if(++compose.frames>=240 && !compose.pending){
        ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)compose.read,(ID3D11Resource*)compose.counts);
        compose.pending=compose.frames;compose.frames=0;
    }
}
