#pragma once
#include "rotor_fit.h"

// Match close surfaces in screen space after replay and before the helper
// reads motion. Never match against a temporally reconstructed color.
static const char rider_src[]=
    WORLD_DEPTH_HLSL
    "cbuffer Camera : register(b0) { row_major float4x4 rp,meta; float2 size,jitter; };\n"
    "Texture2D<float4> scene : register(t0), previous : register(t1);\n"
    "Texture2D<float> depth : register(t2), oldDepth : register(t3), raster : register(t4);\n"
    "Texture2D<float2> engine : register(t5);\n"
    "Texture2D<float4> field : register(t6);\n"
    "Texture2D<float> lastDecision : register(t9);\n"
    "Texture2D<float> rigid : register(t7);\n"
    "RWTexture2D<float4> proposals : register(u0);\n"
    "RWTexture2D<float2> result : register(u1);\n"
    "RWTexture2D<unorm float> verdict : register(u2);\n"
    "bool inside(float2 q){return all(q>=0) && all(q<size);}\n"
    "float l1(float3 d){return dot(abs(d),float3(.27,.56,.17));}\n"
    "float lastZ(int2 q){return clipDepth(oldDepth[q],meta[1].zw);}\n"
    "float2 at(int2 p,float2 v){return p+.5+v+meta[0].xy-jitter;}\n"
    "float2 uv(int2 p){return (p+.5-jitter)/size*float2(2,-2)+float2(-1,1);}\n"
    "float2 motion(float2 n,float4 h){return (h.xy/h.w-n)*size*float2(.5,-.5);}\n"
    "bool layer(float z){return z>.35 && z<.991 && meta[2].x<.45 && abs(meta[2].z-1)<.06 && 1-z>.075*meta[2].x;}\n"
    BEHIND_HLSL
    ROTOR_FIT_HLSL
    "float penalty(float target,float prior,float3 rgb,int2 q){\n"
    "    float gap=abs(1-prior-target)/max(.0001,target);\n"
    "    return .61*saturate(gap*6)+.39*saturate(l1(previous[q].rgb-rgb)*6);\n"
    "}\n"
    "float localError(float2 q,float inv,float3 rgb){\n"
    "    if(!inside(q))return 1;\n"
    "    return penalty(inv,lastZ(int2(q)),rgb,int2(q));\n"
    "}\n"
    "float2 axis(int i){\n"
    "    const float2 directions[8]={float2(-1,0),float2(1,0),float2(0,-1),float2(0,1),\n"
    "        float2(-1,-1),float2(1,-1),float2(-1,1),float2(1,1)};\n"
    "    return directions[i&7];\n"
    "}\n"
    "// One 16x16 patch. Compare local proposals in parallel, then search around\n"
    "// the winner. Gate every patch sample by its own inverse depth. The output\n"
    "// is only a proposal. Thin edges are validated individually by refine.\n"
    "groupshared uint winner;\n"
    "groupshared float2 choices[32];\n"
    "groupshared float2 center;\n"
    "groupshared float4 samples[9];\n"
    "groupshared uint usable,anchors;\n"
    "float cost(int2 p,float2 v){\n"
    "    float sum=0,weight=0;\n"
    "    [unroll]for(int i=0;i<9;i++){\n"
    "        float4 t=samples[i];\n"
    "        if(t.w>0){\n"
    "            int2 o=i<8?int2(5*axis(i)):int2(0,0);\n"
    "            sum+=localError(at(p+o,v),t.w,t.rgb);\n"
    "            weight++;\n"
    "        }\n"
    "    }\n"
    "    return sum/max(1.,weight);\n"
    "}\n"
    "void offer(int2 p,float2 v,uint lane,float bias){\n"
    "    choices[lane]=v;\n"
    "    float e=cost(p,v)+bias;\n"
    "    InterlockedMin(winner,(uint(round(e*32767))<<5)|lane);\n"
    "}\n"
    "[numthreads(32,1,1)] void estimate(uint3 group:SV_GroupID,uint lane:SV_GroupIndex){\n"
    "    int2 p=min(int2(size)-1,int2(group.xy)*16+8);\n"
    "    if(lane==0){winner=0xffffffff; usable=0;anchors=0;}\n"
    "    GroupMemoryBarrierWithGroupSync();\n"
    "    if(lane<9){\n"
    "        int2 q=p+(lane<8?int2(5*axis(lane)):int2(0,0));float z=depth[q];\n"
    "        bool ok=layer(z) && inside(q) && !inHand(raster[q],meta[1].xy);\n"
    "        samples[lane]=ok?float4(scene[q].rgb,(1-z)*meta[2].z):0;\n"
    "        if(ok){InterlockedAdd(usable,1);if(rigid[q]<0)InterlockedOr(anchors,16);}\n"
    "    }\n"
    "    GroupMemoryBarrierWithGroupSync();\n"
    "    if(usable<2){if(lane==0)proposals[group.xy]=float4(0,0,2,0);return;}\n"
    "    float2 n=uv(p);float4 s=mul(rp,float4(n,1,1));\n"
    "    float2 rot=s.w>.5 && s.w<2?motion(n,s):0;\n"
    "    float2 move;\n"
    "    if(lane==0)move=0;\n"
    "    else if(lane==1)move=rot;\n"
    "    else if(lane<16){\n"
    "        int2 q=p+(lane==2?0:int2(axis(lane-3)*(lane<11?14:36)));\n"
    "        move=engine[q];\n"
    "        if(!inside(q)||!layer(depth[q])||length(move)>.12*size.x)move=0;\n"
    "    }else move=(lane<24?0:rot)+axis(lane)*max(3.,size.x*.006);\n"
    "    offer(p,move,lane,lane<2?0:lane<16?.002:.009);\n"
    "    GroupMemoryBarrierWithGroupSync();\n"
    "    if(lane==0)center=choices[winner&31];\n"
    "    GroupMemoryBarrierWithGroupSync();\n"
    "    // Preserve the initial candidate in lane zero. All reads of center\n"
    "    // precede any reuse of the choices array.\n"
    "    float2 base=center;\n"
    "    if(lane==0)winner=0xffffffff;\n"
    "    GroupMemoryBarrierWithGroupSync();\n"
    "    if(lane<=24){\n"
    "        float r=lane<=8?1:lane<=16?max(2.,size.x*.0015):max(4.,size.x*.003);\n"
    "        float2 v=base+(lane?axis(lane-1)*r:0);\n"
    "        offer(p,v,lane,lane?.006:0);\n"
    "    }\n"
    "    GroupMemoryBarrierWithGroupSync();\n"
    "    if(lane==0)proposals[group.xy]=float4(choices[winner&31],(winner>>5)/32767.,usable+anchors);\n"
    "}\n"
    "void compareLocal(int2 p,float2 flow,float inv,float3 rgb,float bias,float type,\n"
    "                  inout float cost,inout float2 best,inout float id){\n"
    "    float score=localError(at(p,flow),inv,rgb)+bias;\n"
    "    if(score<cost){cost=score;best=flow;id=type;}\n"
    "}\n"
    "// A negative value is the actual previous inverse depth of this\n"
    "// triangle. Classify the 2x2 footprint, not just one side of a silhouette.\n"
    "// A previous occluder is evidence against reusing color, not proof that\n"
    "// the geometric vector is wrong.\n"
    "uint poseVisibility(float2 q,float inv){\n"
    "    if(!inside(q))return 0;\n"
    "    int2 o=int2(floor(q-.5));\n"
    "    float best=10,front=10;\n"
    "    [unroll]for(uint k=0;k<4;k++){\n"
    "        int2 a=o+int2(k&1,k>>1);\n"
    "        float d=oldDepth[a];\n"
    "        if(!inside(a)||inHand(d,meta[1].zw))return 0;\n"
    "        float gap=(1-clipDepth(d,meta[1].zw)-inv)/inv;\n"
    "        best=min(best,abs(gap));front=min(front,gap);\n"
    "    }\n"
    "    return best<.035?64:front>.09?32:0;\n"
    "}\n"
    "// Fill small motion gaps within the same animated surface. Require a\n"
    "// cluster of reliable poses on the current depth layer, transported to\n"
    "// a compatible depth in the previous frame. Repeating cloth can have\n"
    "// the same color at many locations, so color alone never selects a donor.\n"
    "bool poseGap(int2 p,float z,float2 v,out float2 move){\n"
    "    move=0;\n"
    "    float inv=1-z;\n"
    "    float3 sum=0;\n"
    "    int votes=0;\n"
    "    float3 first=0;\n"
    "    int sides=0;bool coherent=true;\n"
    "    // A missing gear draw may leave a larger hole. Expand only when\n"
    "    // the smaller ring has insufficient evidence. Never vote through a\n"
    "    // different surface, or let one direction count as multiple donors.\n"
    "    bool wide=false;\n"
    "    [loop]for(int i=0;i<24;i++){\n"
    "        if((i==8 || i==16) && votes>=3)break;\n"
    "        int k=i&7;\n"
    "        if(sides&(1<<k))continue;\n"
    "        int2 dir=int2(axis(k));\n"
    "        int radius=i<8?2:i<16?6:12;\n"
    "        int2 a=p+dir*radius;\n"
    "        float w=-rigid[a];\n"
    "        if(w<=0 || abs(z-depth[a])>.03*inv)continue;\n"
    "        bool connected=true;\n"
    "        [loop]for(int j=1;j<radius;j++)\n"
    "            if(abs(depth[p+dir*j]-z)>.03*inv){connected=false;break;}\n"
    "        if(!connected)continue;\n"
    "        if(i>=8)wide=true;\n"
    "        float2 flow=engine[a];\n"
    "        if(length(flow)>.13*size.x)continue;\n"
    "        float3 value=float3(flow,w*(inv/max(1e-5,1-depth[a])));\n"
    "        if(!votes)first=value;\n"
    "        if(length(first.xy-flow)>1.+.03*length(flow) || abs(first.z-value.z)>.035*value.z)coherent=false;\n"
    "        sum+=value;votes++;sides|=1<<k;\n"
    "    }\n"
    "    if(!coherent || votes<3)return false;\n"
    "    float3 mean=sum/max(1,votes);\n"
    "    move=mean.xy;\n"
    "    if(length(move-v)<1.2)return false;\n"
    "    float2 q=at(p,move);\n"
    "    if(!inside(q) || inHand(oldDepth[int2(q)],meta[1].zw) ||\n"
    "       abs(1-lastZ(int2(q))-mean.z)>.036*mean.z)return false;\n"
    "    float3 rgb=scene[p].rgb;\n"
    "    float cost=localError(q,mean.z,rgb);\n"
    "    float base=localError(at(p,v),inv*meta[2].z,rgb);\n"
    "    bool across=(sides&1 && sides&2) || (sides&4 && sides&8) ||\n"
    "                (sides&16 && sides&128) || (sides&32 && sides&64);\n"
    "    if(wide && (!across || votes<4 || cost>.135))return false;\n"
    "    return (cost<.21 && cost+.065<base) || (votes>=5 && across && cost<.095 && cost<=base+.025);\n"
    "}\n"
    "// Keep a one-frame footprint of the independently tracked surfaces. Mark\n"
    "// background revealed behind a nearer passenger or a sweeping rotor. Read\n"
    "// *raw* previous depth here, never the substitute FG depth under a blade.\n"
    "bool uncovered(int2 p,float z){\n"
    "    if(meta[0].z<=0 || z<=.35 || rigid[p]<0)return false;\n"
    "    float2 q=at(p,engine[p]);\n"
    "    if(!inside(q))return false;\n"
    "    uint prior=uint(round(lastDecision[int2(q)]*255));\n"
    "    if(!(prior&96) && (prior&7)<6)return false;\n"
    "    float before=lastZ(int2(q));\n"
    "    if(before<=.35 || before>=.992 || before>=z)return false;\n"
    "    if(z>=.997)return true;\n"
    "    float2 n=uv(p);\n"
    "    float4 h=mul(rp,float4(n,z,1));\n"
    "    // For a finite background only test a true camera reprojection.\n"
    "    if(h.w<=.05 || length(engine[p]-motion(n,h))>1.5)return false;\n"
    "    float inv=1-h.z/h.w;\n"
    "    return inv>0 && 1-before>1.22*inv;\n"
    "}\n"
    "// A validated zoom retains the sky homography, but the change of near\n"
    "// plane invalidates ordinary local matching. Only consider severe static\n"
    "// translation on a surface traveling with the camera. Require consensus\n"
    "// in the full view and veto the correction on a real prior depth match.\n"
    "uint onboardZoom(int2 p,float z,float d,out float2 pan){\n"
    "    pan=0;\n"
    "    if(meta[0].w<=0 || z<=.78 || z>=.992 || 1-z<=.055*meta[2].x ||\n"
    "       rigid[p]!=0 || abs(clipDepth(d,meta[1].xy)-z)>.000005 ||\n"
    "       rotorModel[int2(1,32)].x==0)return 0;\n"
    "    float2 n=uv(p);\n"
    "    float4 s=mul(rp,float4(n,1,1)),h=mul(rp,float4(n,z,1));\n"
    "    if(s.w<=.5 || s.w>=2 || h.w<=.05 || h.z<=0 || h.z>=h.w)return 0;\n"
    "    pan=motion(n,s);\n"
    "    float2 v=engine[p];\n"
    "    if(length(motion(n,h)-v)>max(1.5,.0015*size.x) ||\n"
    "       length(v-pan)<.12*size.x || length(pan)>.16*size.x)return 0;\n"
    "    float2 a=at(p,pan),b=at(p,v);\n"
    "    if(inside(b)){\n"
    "        float inv=1-h.z/h.w;\n"
    "        if(abs(1-lastZ(int2(b))-inv)<max(.00004,.06*inv))return 0;\n"
    "    }\n"
    "    if(!inside(a))return inside(b)?0:3;\n"
    "    float prior=lastZ(int2(a));\n"
    "    if(prior>=.9999998)return 5;\n"
    "    // No sky: accept a similar finite surface, allowing for the change\n"
    "    // of lens. Disallow a closer obstruction or a color discontinuity.\n"
    "    float inv=(1-z)*meta[2].z/s.w;\n"
    "    return prior>.67 && prior<.992 && abs(1-prior-inv)<.33*inv &&\n"
    "        l1(scene[p].rgb-previous[int2(a)].rgb)<.085?3:0;\n"
    "}\n"
    "// From a distant camera, even normalized Z around .90 can mean a\n"
    "// hundred metres. Keep the world vectors. Mark only rays whose history\n"
    "// is outside the old image or blocked in every neighboring depth tap.\n"
    "bool distantReveal(int2 p,float z,float d){\n"
    "    if(meta[0].z<=0 || rigid[p]!=0 || z<=0 || z>=.9999998 ||\n"
    "       abs(clipDepth(d,meta[1].xy)-z)>.000005)return false;\n"
    "    float2 v=engine[p];\n"
    "    if(dot(v,v)<16)return false;\n"
    "    float2 n=uv(p);\n"
    "    float4 h=mul(rp,float4(n,z,1));\n"
    "    if(h.w<.1 || h.z<=0 || h.z>=h.w || length(motion(n,h)-v)>1.5)return false;\n"
    "    float2 q=at(p,v);\n"
    "    if(!inside(q))return true;\n"
    "    float required=1-h.z/h.w;\n"
    "    float barrier=required+max(.00004,.045*required);\n"
    "    if(1-lastZ(int2(q))<=barrier)return false;\n"
    "    int2 base=int2(floor(q-.5));\n"
    "    [unroll]for(int i=0;i<4;i++){\n"
    "        int2 s=clamp(base+int2(i&1,i>>1),0,int2(size)-1);\n"
    "        float sampleZ=oldDepth[s];\n"
    "        if(inHand(sampleZ,meta[1].zw) || 1-clipDepth(sampleZ,meta[1].zw)<=barrier)return false;\n"
    "    }\n"
    "    return true;\n"
    "}\n"
    "[numthreads(8,8,1)] void refine(uint3 tid:SV_DispatchThreadID){\n"
    "    int2 p=tid.xy;if(!inside(p))return;\n"
    "    float fast=length(engine[p])>.15*size.x?128.:0.;\n"
    "    float z=depth[p],d=raster[p];\n"
    "    if(inHand(d,meta[1].xy)){verdict[p]=fast/255.;return;}\n"
    "    if(meta[2].x>=2 ? distantReveal(p,z,d) : uncovered(p,z))fast+=16.;\n"
    "    verdict[p]=fast/255.;\n"
    "    if(meta[0].w>0 && fast>=128 && z<1){\n"
    "        float2 pan;\n"
    "        uint id=onboardZoom(p,z,d,pan);\n"
    "        if(id){result[p]=pan;verdict[p]=(fast+id)/255.;return;}\n"
    "    }\n"
    "    if(!layer(z) && z<1)return;\n"
    "    float2 n=uv(p),v=engine[p];\n"
    "    float4 s=mul(rp,float4(n,1,1));\n"
    "    if(s.w<=.5 || s.w>=2 || !all(isfinite(s)))return;\n"
    "    float2 rot=motion(n,s);\n"
    "    if(z>=1){\n"
    "        if(d>=meta[1].y-2./16777215. && length(rot-v)>.125 && length(rot)<.45*size.x){\n"
    "            result[p]=rot;verdict[p]=(fast+4.)/255.;\n"
    "        }\n"
    "        return;\n"
    "    }\n"
    "    if(abs(clipDepth(d,meta[1].xy)-z)>.000005 || meta[0].z<=0)return;\n"
    "    // Only scrutinize substantial motion. At walking speed a held subject\n"
    "    // has little parallax even when a static-world projection disagrees.\n"
    "    float speed=length(v),pan=length(rot),start=max(3.,.0035*size.x);\n"
    ROTOR_MOTION_HLSL
    "    float mark=rigid[p];\n"
    CABIN_MOTION_HLSL
    "    if(mark<-.0001){\n"
    "        uint state=poseVisibility(at(p,v),-mark);\n"
    "        if(state==64 || (state==32 && speed<.09*size.x)){\n"
    "            verdict[p]=(fast+state)/255.;return;\n"
    "        }\n"
    "    }\n"
    "    int2 tile=p>>4;\n"
    "    float4 vote=field[tile];\n"
    "    bool anchorsHere=vote.w>=16;\n"
    "    if(anchorsHere)vote.w-=16;\n"
    "    if((speed<start && !anchorsHere) || pan>.14*size.x)return;\n"
    "    float4 h=mul(rp,float4(n,z,1));\n"
    "    float2 world=h.w>1e-5?motion(n,h):v;\n"
    "    bool camera=h.w>1e-5 && length(world-v)<max(1.25,.0015*size.x);\n"
    "    if(anchorsHere && mark==0 && (camera || speed<.5)){\n"
    "        float2 donor;\n"
    "        if(poseGap(p,z,v,donor)){\n"
    "            result[p]=donor;verdict[p]=(fast+6.)/255.;return;\n"
    "        }\n"
    "    }\n"
    "    if(speed<start)return;\n"
    "    bool severe=speed>.09*size.x;\n"
    "    float shift=meta[2].x*length(float3(rp[0].z,rp[1].z*size.y/size.x,rp[3].z));\n"
    "    bool riding=shift>.14;\n"
    "    // Keep the static solution on the outer walking-depth band. Repeating\n"
    "    // brickwork and shrubs admit many accidental single-pixel matches.\n"
    "    if(camera && !riding && !severe && (z>.958 || pan>.035*size.x))return;\n"
    "    bool spinning=rigid[p]>0;\n"
    "    if(!severe && (length(v-rot)<start || (spinning && speed<.04*size.x)))return;\n"
    "    // Compare against the projected depth for a static point, and surface\n"
    "    // depth for an independently moving point. Keep credible real motion.\n"
    "    float3 rgb=scene[p].rgb;\n"
    "    float inv=(1-z)*meta[2].z;\n"
    "    float2 q=at(p,v);\n"
    "    float baseline=1;\n"
    "    if(inside(q)){\n"
    "        int2 u=int2(q);float prior=lastZ(u);\n"
    "        float estimate=camera?1-h.z/h.w:inv;\n"
    "        baseline=penalty(estimate,prior,rgb,u);\n"
    "        if(!camera || abs(h.w-1)<.10)baseline=min(baseline,penalty(inv,prior,rgb,u));\n"
    "        if((baseline<.18 && !(camera && severe && riding)) || (spinning && baseline<.34))return;\n"
    "    }\n"
    "    float2 best=0;float score=2,id=0;\n"
    "    compareLocal(p,rot,inv,rgb,.005,3,score,best,id);\n"
    "    compareLocal(p,0,inv,rgb,.004,2,score,best,id);\n"
    "    [unroll]for(int i=0;i<4;i++){\n"
    "        int2 a=tile+int2((i&1)?((p.x&15)<8?-1:1):0,(i&2)?((p.y&15)<8?-1:1):0);\n"
    "        float4 t=field[a];\n"
    "        if(t.w>=2 && t.z<.42){\n"
    "            compareLocal(p,t.xy,inv,rgb,.12*t.z+(i?.012:0),1,score,best,id);\n"
    "        }\n"
    "    }\n"
    "    // Avoid freezing a turning cabin solely because zero won a tie\n"
    "    // between two saturated color errors during a lighting change.\n"
    "    if(cabin && id==2 && pan>.01*size.x && score>.36 &&\n"
    "       localError(at(p,rot),inv,rgb)<=score+.003)return;\n"
    "    float gain=severe?.094:spinning?.27:.19;\n"
    "    if(camera && severe && riding && vote.w>=5 && vote.z<.135 && score<.055 &&\n"
    "       length(best-vote.xy)<max(2.,.012*size.x))gain=.01;\n"
    "    if(!riding && camera && !severe &&\n"
    "       (vote.w<4 || vote.z>.22 || length(best-vote.xy)>max(2.,.004*size.x)))return;\n"
    "    if(severe && riding && vote.w>=2 && vote.z<.42 && length(best)<.12*size.x &&\n"
    "       score<.44 && baseline>.75 && inside(at(p,best)) &&\n"
    "       abs(1-lastZ(int2(at(p,best)))-inv)<.015*inv && length(best-vote.xy)<.02*size.x){\n"
    "        result[p]=best;verdict[p]=(fast+id)/255.;return;\n"
    "    }\n"
    "    bool compact=length(best)<.12*size.x && min(length(best),length(best-rot))<speed*.73;\n"
    "    if(compact && score<(severe?.39:camera && !riding?.11:.23) && score+gain<baseline &&\n"
    "        length(best-v)>start*.52 && (severe || !camera || length(world-rot)>start)){\n"
    "        result[p]=best;verdict[p]=(fast+id)/255.;return;\n"
    "    }\n"
    "    // Newly occupied patches have no previous point of their own. Follow\n"
    "    // a verified sky background for extreme jumps, never a general clamp.\n"
    "    float2 back=at(p,rot);\n"
    "    if(severe && z>.83 && pan<.08*size.x && (baseline>.49 || (baseline>.31 && riding && !spinning)) &&\n"
    "       inside(back) && lastZ(int2(back))>=.9999998){\n"
    "        result[p]=rot;verdict[p]=(fast+5.)/255.;\n"
    "    }\n"
    "}\n";

typedef struct {
    ID3D11ComputeShader *cs;
    ID3D11ClassInstance *ci[D3D11_SHADER_MAX_INTERFACES];
    UINT count;
    ID3D11Buffer *cb;
    ID3D11ShaderResourceView *input[10];
    ID3D11UnorderedAccessView *output[3];
} WorldBindings;

static void world_begin(WorldBindings *b){
    b->count=_countof(b->ci);
    ID3D11DeviceContext_CSGetShader(g_ctx,&b->cs,b->ci,&b->count);
    ID3D11DeviceContext_CSGetConstantBuffers(g_ctx,0,1,&b->cb);
    ID3D11DeviceContext_CSGetShaderResources(g_ctx,0,_countof(b->input),b->input);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(g_ctx,0,_countof(b->output),b->output);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx,0,1,&g_cb);
}
static void world_end(WorldBindings *b){
    ID3D11UnorderedAccessView *none[3]={0};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,3,none,NULL);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,_countof(b->input),b->input);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,3,b->output,NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx,0,1,&b->cb);
    ID3D11DeviceContext_CSSetShader(g_ctx,b->cs,b->count?b->ci:NULL,b->count);
    if(b->cs)ID3D11ComputeShader_Release(b->cs);
    if(b->cb)ID3D11Buffer_Release(b->cb);
    for(UINT i=0;i<b->count;i++)if(b->ci[i])ID3D11ClassInstance_Release(b->ci[i]);
    for(UINT i=0;i<_countof(b->input);i++)if(b->input[i])ID3D11ShaderResourceView_Release(b->input[i]);
    for(int i=0;i<3;i++)if(b->output[i])ID3D11UnorderedAccessView_Release(b->output[i]);
}
static int world_shader(const char *src,const char *entry,ID3D11ComputeShader **cs){
    return world_compute(entry,src,entry,D3DCOMPILE_OPTIMIZATION_LEVEL3,cs);
}
static int world_surface(UINT w,UINT h,DXGI_FORMAT fmt,ID3D11ShaderResourceView **srv,ID3D11UnorderedAccessView **uav){
    D3D11_TEXTURE2D_DESC d={w,h,1,1,fmt,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS,0,0};
    ID3D11Texture2D *tex=NULL;
    int ok=SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&tex)) &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)tex,NULL,srv)) &&
        SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)tex,NULL,uav));
    if(tex)ID3D11Texture2D_Release(tex);
    return ok;
}

// 64 x 32 pilot samples and one row for the plane, ping-ponged on
// consecutive frames. No CPU readback, no extra full-resolution surfaces.
static struct {
    ID3D11ComputeShader *cs;
    ID3D11ShaderResourceView *model[2];
    ID3D11UnorderedAccessView *write[2];
    int disabled,valid;
    unsigned last;
} rotor;

static int rotor_init(void){
    if(rotor.disabled || rotor.cs)return !rotor.disabled;
    if(world_shader(rider_src,"fitRotor",&rotor.cs) &&
       world_surface(64,33,DXGI_FORMAT_R32G32B32A32_FLOAT,&rotor.model[0],&rotor.write[0]) &&
       world_surface(64,33,DXGI_FORMAT_R32G32B32A32_FLOAT,&rotor.model[1],&rotor.write[1])){
        if(g_log)g_log("World 23 rotor plane detection ready");
        return 1;
    }
    if(rotor.cs)ID3D11ComputeShader_Release(rotor.cs);
    for(int k=0;k<2;k++){
        if(rotor.model[k])ID3D11ShaderResourceView_Release(rotor.model[k]);
        if(rotor.write[k])ID3D11UnorderedAccessView_Release(rotor.write[k]);
    }
    memset(&rotor,0,sizeof rotor);rotor.disabled=1;
    if(g_log)g_log("World 23 rotor fit unavailable, retaining local separation");
    return 0;
}
static void rotor_update(void){
    unsigned i=g_n&1;
    int eligible=close_view(eye_near) && g_w>=128 && g_h>=64 && rotor_init();
    ID3D11ShaderResourceView *history=eligible && rotor.valid && rotor.last+1==g_n ? rotor.model[1-i]:NULL;
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,8,1,&history);
    if(eligible){
        ID3D11DeviceContext_CSSetShader(g_ctx,rotor.cs,NULL,0);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&rotor.write[i],NULL);
        ID3D11DeviceContext_Dispatch(g_ctx,1,1,1);
        ID3D11UnorderedAccessView *empty=NULL;
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&empty,NULL);
        ID3D11DeviceContext_CSSetShaderResources(g_ctx,8,1,&rotor.model[i]);
    }
    rotor.valid=eligible;rotor.last=g_n;
}

static struct {
    ID3D11ComputeShader *estimate,*refine;
    ID3D11Texture2D *previous;
    ID3D11ShaderResourceView *color,*field,*label,*priorLabel;
    ID3D11UnorderedAccessView *patches,*decision,*priorDecision;
    unsigned last,frame;
    int disabled,valid,active;
} rider;

static int rider_init(void){
    if(rider.disabled || rider.previous)return !rider.disabled;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(g_hud,&d);
    d.MiscFlags=0;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    if(!world_shader(rider_src,"estimate",&rider.estimate) ||
       !world_shader(rider_src,"refine",&rider.refine) ||
       !world_surface((g_w+15)/16,(g_h+15)/16,DXGI_FORMAT_R16G16B16A16_FLOAT,&rider.field,&rider.patches) ||
       !world_surface(g_w,g_h,DXGI_FORMAT_R8_UNORM,&rider.label,&rider.decision) ||
       !world_surface(g_w,g_h,DXGI_FORMAT_R8_UNORM,&rider.priorLabel,&rider.priorDecision) ||
       FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&rider.previous)) ||
       FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)rider.previous,NULL,&rider.color))){
        if(rider.estimate)ID3D11ComputeShader_Release(rider.estimate);
        if(rider.refine)ID3D11ComputeShader_Release(rider.refine);
        if(rider.field)ID3D11ShaderResourceView_Release(rider.field);
        if(rider.label)ID3D11ShaderResourceView_Release(rider.label);
        if(rider.priorLabel)ID3D11ShaderResourceView_Release(rider.priorLabel);
        if(rider.priorDecision)ID3D11UnorderedAccessView_Release(rider.priorDecision);
        if(rider.patches)ID3D11UnorderedAccessView_Release(rider.patches);
        if(rider.decision)ID3D11UnorderedAccessView_Release(rider.decision);
        if(rider.previous)ID3D11Texture2D_Release(rider.previous);
        memset(&rider,0,sizeof rider);rider.disabled=1;
        if(g_log)g_log("World 23 local motion unavailable, retaining geometry");
        return 0;
    }
    if(g_log)g_log("World 23 local motion ready at %ux%u",g_w,g_h);
    return 1;
}
static ID3D11ShaderResourceView *rider_labels(void){
    return rider.active && rider.frame==g_n?rider.label:NULL;
}
static void rider_frame(UINT rw,UINT rh){
    int continuous=rider.active && rider.frame+1==g_n;
    rider.active=0;
    if(!g_world_filter || rw!=g_w || rh!=g_h || !prior_valid || !prior_depth_srv || !g_mvobj_srv ||
       !g_mv_uav || !g_dcopy_srv || !g_scene_srv || !g_cb || !scene_depth_view() || !rider_init()){
        rider.valid=0;
        return;
    }
    if(rider.valid && rider.last+1==g_n && !g_reset_next && !discontinuity){
        ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)g_mvobj,(ID3D11Resource*)g_mv);
        WorldBindings b;
        world_begin(&b);
        ID3D11ShaderResourceView *swap=rider.label;
        rider.label=rider.priorLabel;rider.priorLabel=swap;
        ID3D11UnorderedAccessView *tmp=rider.decision;
        rider.decision=rider.priorDecision;rider.priorDecision=tmp;
        ID3D11ShaderResourceView *in[10]={g_scene_srv,rider.color,g_gl_d32_srv,prior_depth_srv,
            g_dcopy_srv,g_mvobj_srv,NULL,rotation_frame==g_n?rotation_srv:NULL,NULL,
            continuous?rider.priorLabel:NULL};
        ID3D11UnorderedAccessView *out[3]={rider.patches,NULL,NULL};
        ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,_countof(in),in);
        rotor_update();
        // The tile proposals are read only by the close-surface branch.
        if(close_view(eye_near)){
            ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,3,out,NULL);
            ID3D11DeviceContext_CSSetShader(g_ctx,rider.estimate,NULL,0);
            ID3D11DeviceContext_Dispatch(g_ctx,(rw+15)/16,(rh+15)/16,1);
        }
        out[0]=NULL;out[1]=g_mv_uav;out[2]=rider.decision;
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,3,out,NULL);
        if(close_view(eye_near))ID3D11DeviceContext_CSSetShaderResources(g_ctx,6,1,&rider.field);
        ID3D11DeviceContext_CSSetShader(g_ctx,rider.refine,NULL,0);
        ID3D11DeviceContext_Dispatch(g_ctx,(rw+7)/8,(rh+7)/8,1);
        world_end(&b);
        rider.frame=g_n;rider.active=1;
    }
    ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)rider.previous,(ID3D11Resource*)g_hud);
    rider.last=g_n;rider.valid=1;
}
