#pragma once

// Native World mode only. The low-depth foreground has a different lens
// from the world. Match its geometry even when a black redraw or a scope
// rim has no usable color features. One small surface per 16x16 block.
// Values in the field are in raw raster coordinates until the final gather.
#define HAND_GATHER_HLSL(current) \
    "float2 geometry(int2 p,float z){\n" \
    "  if(pad[0].z<=0 || !inHand(z,pad[1].xy))return 0;\n" \
    "  if(abs(z-lastSurface[p])<.6/16777215.){\n" \
    "    int agree=0;\n" \
    "    [unroll]for(int i=0;i<4;i++){\n" \
    "      int2 q=p+int2(i==0?4:i==1?-4:0,i==2?4:i==3?-4:0);\n" \
    "      agree+=abs(" current "[q]-lastSurface[q])<.6/16777215.;\n" \
    "    }\n" \
    "    if(agree>=3)return 0;\n" \
    "  }\n" \
    "  float2 coord=(p+.5)/16-.5;\n" \
    "  int2 origin=int2(floor(coord));float2 f=frac(coord);\n" \
    "  float2 sum=0,ref=0;float weights=0,highest=0;\n" \
    "  [unroll]for(int j=0;j<4;j++){\n" \
    "    int2 step=int2(j&1,j>>1);\n" \
    "    float4 estimate=handField[origin+step];\n" \
    "    int2 q=p+int2(estimate.xy); float prevZ=lastSurface[q];\n" \
    "    if(estimate.w<=0 || any(q<0)||any(q>=int2(size))||!inHand(prevZ,pad[1].zw))continue;\n" \
    "    float2 w=1-abs(f-step);\n" \
    "    float conf=w.x*w.y*(1-3*estimate.z)*saturate(1-abs(prevZ-z)*42000);\n" \
    "    if(conf>highest){highest=conf;ref=estimate.xy;}\n" \
    "    sum+=estimate.xy*conf;weights+=conf;\n" \
    "  }\n" \
    "  if(weights<.10)return 0;\n" \
    "  float2 v=sum/weights;\n" \
    "  if(length(v-ref)>1.5)v=ref;\n" \
    "  return v+jitter-pad[0].xy;\n" \
    "}\n"

static const char hand_src[] =
    WORLD_DEPTH_HLSL
    "Texture2D<float> nowZ:register(t0), lastZ:register(t1);\n"
    "RWTexture2D<float4> field:register(u0);\n"
    "cbuffer Frame:register(b0) { row_major float4x4 rp,meta; float2 size,jitter; }\n"
    "groupshared float shape[25];\n"
    "groupshared uint support, bestCost, anchor, runner;\n"
    "groupshared float still;\n"
    "int2 lattice(uint i){if(!i)return 0; uint k=(i-1)%8; k+=k>=4?1:0; return (int2(k%3,k/3)-1)*(i<=8?6:i<=16?24:56);}\n"
    "bool valid(int2 p){return all(p>=0)&&all(p<int2(size));}\n"
    // Compare the shape relative to its anchor, allowing a bounded
    // common shift in depth during an aim transition. A small regularizer
    // distinguishes two slopes with identical profiles.
    "float cost(int2 c,int2 d,float slope){\n"
    "  float e=0; float bias=clamp(lastZ[c+d]-shape[0],-.000009,.000009);\n"
    "  [unroll]for(uint i=0;i<25;i++){\n"
    "    int2 q=c+lattice(i)+d;\n"
    "    float a=shape[i],b=lastZ[q];\n"
    "    bool m=valid(q)&&inHand(b,meta[1].zw);\n"
    "    e+=a<0?(m?.60:0):(!m?1:min(1.,(abs(a-b+bias)+min(.00000020,.18*abs(bias)))*slope));\n"
    "  }\n"
    "  return e/max(1u,support)+.0006*length(float2(d));\n"
    "}\n"
    "int2 shift(uint n,int stepSize){\n"
    "  if(n<49)return (int2(n%7,n/7)-3)*stepSize;\n"
    "  return (int2((n-49)%3,(n-49)/3)-1)*3;\n"
    "}\n"
    "[numthreads(8,8,1)] void cs(uint3 tile:SV_GroupID,uint lane:SV_GroupIndex){\n"
    "  int2 center=int2(tile.xy)*16+8;\n"
    "  if(lane==0){field[tile.xy]=0; support=0; anchor=0xffffffff; bestCost=runner=0xffffffff;still=0;}\n"
    "  if(meta[0].z<=0 || meta[1].x<=0 || meta[1].x!=meta[1].z)return;\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  // Anchor on visible foreground, even on tiles straddling an edge.\n"
    "  int2 o=int2(lane%8,lane/8)*2-8;\n"
    "  if(valid(center+o)&&inHand(nowZ[center+o],meta[1].xy))\n"
    "    InterlockedMin(anchor,((uint)dot(o,o)<<6)|lane);\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(anchor==0xffffffff)return;\n"
    "  if(!lane)field[tile.xy]=float4(0,0,1,-1);\n"
    "  uint idx=anchor&63; center+=int2(idx%8,idx/8)*2-8;\n"
    "  if(lane<25){\n"
    "    int2 q=center+lattice(lane); float z=nowZ[q];\n"
    "    bool hit=valid(q)&&inHand(z,meta[1].xy);\n"
    "    shape[lane]=hit?z:-1;\n"
    "    if(hit)InterlockedAdd(support,1u);\n"
    "  }\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(support<4)return;\n"
    "  // Keep a second coarse minimum. A flat grip and an optic rim can\n"
    "  // both be plausible at a 12 px spacing but differ at finer scales.\n"
    "  float coarse=8;\n"
    "  if(lane<58)coarse=cost(center,shift(lane,12),6000);\n"
    "  uint pack=((uint)(min(8.,coarse)*32768)<<6)|lane;\n"
    "  if(lane==24)still=cost(center,0,42000);\n"
    "  InterlockedMin(bestCost,pack);\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  uint first=bestCost&63;\n"
    "  if(lane!=first)InterlockedMin(runner,pack);\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  int2 base=shift(first,12),alt=shift(runner&63,12);\n"
    "  if(still<.014)return;\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(lane==0)bestCost=runner=0xffffffff;\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(lane<49){\n"
    "    int2 o=shift(lane,2);\n"
    "    float a=cost(center,base+o,18000);\n"
    "    float b=cost(center,alt+o,18000);\n"
    "    InterlockedMin(bestCost,((uint)(min(8.,min(a,b))*32768)<<7)|lane|(b<a?64:0));\n"
    "  }\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  base=((bestCost&64)?alt:base)+shift(bestCost&63,2);\n"
    "  if(lane<9){\n"
    "    float err=cost(center,base+int2(lane%3,lane/3)-1,42000);\n"
    "    InterlockedMin(runner,((uint)(min(8.,err)*32768)<<6)|lane);\n"
    "  }\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(lane==0){\n"
    "    float score=(runner>>6)/32768.;\n"
    "    int win=int(runner&63);\n"
    "    base+=int2(win%3,win/3)-1;\n"
    "    if(score<.27 && still>score+.014)field[tile.xy]=float4(base,score,1);\n"
    "  }\n"
    "}\n"
    // The second dispatch reads a completed field. w == 0 has no
    // foreground, -1 has an anchor but no seed, 1 has a local proposal.
    // Check the proposal on a new 5x5 grid plus two sparse outer rings.
    "Texture2D<float4> seeds:register(t2);\n"
    "groupshared float outer[16];\n"
    "groupshared float2 moves[64],scores[64];\n"
    // Lanes 1..49 span a 7x7 set of offers. The central 3x3, starting
    // at 1+2*7+2, supply a soft vote. The central surface must still match.
    "groupshared float3 hints[50];\n"
    "float supportFor(float2 d){\n"
    "  float weight=0;\n"
    "  [unroll] for(int k=0;k<9;k++){\n"
    "    float3 proposal=hints[17+(k/3)*7+k%3];\n"
    "    float2 a=abs(d-proposal.xy);\n"
    "    weight+=proposal.z*saturate(1-.30*max(a.x,a.y));\n"
    "  }\n"
    "  return weight;\n"
    "}\n"
    "groupshared uint winCost;\n"
    "int2 radial(uint i){\n"
    "  int k=i%8+(i%8>=4?1:0);\n"
    "  return (int2(k%3,k/3)-1)*(i<8?38:98);\n"
    "}\n"
    "float residual(float z,int2 q,float bias){\n"
    "  float b=lastZ[q]; bool m=valid(q)&&inHand(b,meta[1].zw);\n"
    "  return z<0?(m?.55:0):(!m?1:min(1.,abs(z-b+bias)*38000));\n"
    "}\n"
    "float2 review(int2 c,int2 d){\n"
    "  float e=0,f=0; float bias=clamp(lastZ[c+d]-shape[12],-.000009,.000009);\n"
    "  [unroll] for(uint i=0;i<25;i++)e+=residual(shape[i],c+(int2(i%5,i/5)-2)*5+d,bias);\n"
    "  [unroll] for(uint j=0;j<16;j++)f+=residual(outer[j],c+radial(j)+d,bias);\n"
    "  e/=max(support,1u);\n"
    "  return float2(e,e+.22*f/16.+min(.0025,3500.*abs(bias))+.00006*length(float2(d)));\n"
    "}\n"
    "[numthreads(8,8,1)] void verify(uint3 tile:SV_GroupID,uint lane:SV_GroupIndex){\n"
    "  int2 t=tile.xy;\n"
    "  float4 own=seeds[t];\n"
    "  if(!own.w){if(!lane)field[t]=0;return;}\n"
    "  if(own.w>0 && own.z<.004){if(!lane)field[t]=own;return;}\n"
    "  int2 center=t*16+8;\n"
    "  if(lane==0){support=0;winCost=0xffffffff;anchor=0xffffffff;}\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  int2 o=int2(lane%8,lane/8)*2-8;\n"
    "  if(valid(center+o)&&inHand(nowZ[center+o],meta[1].xy))\n"
    "    InterlockedMin(anchor,((uint)dot(o,o)<<6)|lane);\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  uint idx=anchor&63;center+=int2(idx%8,idx/8)*2-8;\n"
    "  if(lane<41){\n"
    "    int2 q=center+(lane<25?(int2(lane%5,lane/5)-2)*5:radial(lane-25));\n"
    "    float z=nowZ[q];\n"
    "    bool hit=valid(q)&&inHand(z,meta[1].xy);\n"
    "    if(lane<25){shape[lane]=hit?z:-1;if(hit)InterlockedAdd(support,1u);}\n"
    "    else outer[lane-25]=hit?z:-1;\n"
    "  }\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  int2 step=int2(0,0);\n"
    "  if(lane>0 && lane<50){\n"
    "    int2 at=int2((lane-1)%7,(lane-1)/7)-3;\n"
    "    step=at*(1+(abs(at)==2)+2*(abs(at)==3));\n"
    "  }\n"
    "  float4 offer=seeds[t+step];\n"
    "  bool use=!lane || (lane<50 && offer.w>0);\n"
    "  int2 d=!lane?0:int2(offer.xy);\n"
    "  if(lane>=50 && lane<59 && own.w>0){\n"
    "    d=int2(own.xy)+int2((lane-50)%3,(lane-50)/3)-1;\n"
    "    use=true;\n"
    "  }\n"
    "  float2 error=8;\n"
    "  if(use)error=review(center,d);\n"
    "  if(lane<50)hints[lane]=float3(d,lane&&use?1:0);\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(lane>0 && use)error.y=error.y/(1+.22*supportFor(d));\n"
    "  moves[lane]=d;scores[lane]=error;\n"
    "  uint packed=((uint)(min(8.,error.y)*65536)<<6)|lane;\n"
    "  InterlockedMin(winCost,packed);\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "\n"
    "  // Local refinement around the proposal, including the still solution.\n"
    "  float2 chosen=moves[winCost&63];\n"
    "  float baseCost=scores[0].y;\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(!lane)winCost=0xffffffff;\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(lane<49){\n"
    "    int2 refine=int2(chosen)+int2(lane%7,lane/7)-3;\n"
    "    float2 penalty=review(center,refine);\n"
    "    if(any(refine!=0))penalty.y=penalty.y/(1+.095*supportFor(refine));\n"
    "    moves[lane]=refine;scores[lane]=penalty;\n"
    "    InterlockedMin(winCost,((uint)(min(8.,penalty.y)*65536)<<6)|lane);\n"
    "  }\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(!lane){\n"
    "    uint best=winCost&63;\n"
    "    float2 e=scores[best],v=moves[best];\n"
    "    bool ok=support>=4 && e.x<.27 && baseCost>e.y+.0006;\n"
    "    field[t]=ok?float4(v,e.x,1):0;\n"
    "  }\n"
    "}\n";

static struct {
    ID3D11ShaderResourceView *view,*seed;
    ID3D11UnorderedAccessView *out,*scratch;
    ID3D11ComputeShader *cs,*verify;
    int failed,valid;
    unsigned frame;
} hand;

static int hand_init(pD3DCompile comp) {
    if(hand.cs || hand.failed)return hand.cs!=NULL;
    D3D11_TEXTURE2D_DESC d={(g_w+15)/16,(g_h+15)/16,1,1,DXGI_FORMAT_R16G16B16A16_FLOAT,
        {1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS|D3D11_BIND_SHADER_RESOURCE,0,0};
    ID3D11Texture2D *tmp=NULL;
    ID3DBlob *code=NULL,*err=NULL,*verify=NULL;
    int ok=comp && SUCCEEDED(comp(hand_src,strlen(hand_src),"foreground",NULL,NULL,"cs","cs_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&err)) &&
        SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&tmp)) &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)tmp,NULL,&hand.view)) &&
        SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)tmp,NULL,&hand.out)) &&
        SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(code),ID3D10Blob_GetBufferSize(code),NULL,&hand.cs));
    if(tmp)ID3D11Texture2D_Release(tmp);
    tmp=NULL;
    if(ok && err){ID3D10Blob_Release(err);err=NULL;}
    ok=ok && SUCCEEDED(comp(hand_src,strlen(hand_src),"foreground",NULL,NULL,"verify","cs_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&verify,&err)) &&
        SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&tmp)) &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)tmp,NULL,&hand.seed)) &&
        SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)tmp,NULL,&hand.scratch)) &&
        SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(verify),ID3D10Blob_GetBufferSize(verify),NULL,&hand.verify));
    if(tmp)ID3D11Texture2D_Release(tmp);
    if(verify)ID3D10Blob_Release(verify);
    if(code)ID3D10Blob_Release(code);
    if(!ok){
        if(hand.view)ID3D11ShaderResourceView_Release(hand.view);
        if(hand.out)ID3D11UnorderedAccessView_Release(hand.out);
        if(hand.cs)ID3D11ComputeShader_Release(hand.cs);
        if(hand.seed)ID3D11ShaderResourceView_Release(hand.seed);
        if(hand.scratch)ID3D11UnorderedAccessView_Release(hand.scratch);
        memset(&hand,0,sizeof hand);
        hand.failed=1;
    }
    if(g_log)g_log("World 23 foreground geometry %s%s",ok?"ready":"unavailable, keeping redraw tracking ",
        !ok && err?(const char*)ID3D10Blob_GetBufferPointer(err):"");
    if(err)ID3D10Blob_Release(err);
    return ok;
}

// Inside the camera pass's saved CS state. The consumer replaces t0..t2,
// b0 and the shader. Unbind u0 before reading the field.
static ID3D11ShaderResourceView *hand_estimate(UINT w,UINT h) {
    if(!hand.cs || !prior_depth_srv || !prior_valid || !world_range.lo ||
       g_reset_next || discontinuity || w!=g_w || h!=g_h)return NULL;
    ID3D11ShaderResourceView *z[2]={g_dcopy_srv,prior_depth_srv};
    ID3D11UnorderedAccessView *none=NULL;
    ID3D11DeviceContext_CSSetShader(g_ctx,hand.cs,NULL,0);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx,0,1,&g_cb);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,2,z);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&hand.scratch,NULL);
    ID3D11DeviceContext_Dispatch(g_ctx,(w+15)/16,(h+15)/16,1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&hand.out,NULL);
    ID3D11DeviceContext_CSSetShader(g_ctx,hand.verify,NULL,0);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,2,1,&hand.seed);
    ID3D11DeviceContext_Dispatch(g_ctx,(w+15)/16,(h+15)/16,1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&none,NULL);
    hand.frame=g_n;hand.valid=1;
    return hand.view;
}
