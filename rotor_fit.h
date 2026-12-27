#pragma once

#define ANGULAR_FLOW_HLSL \
    "// Distinguish an actual turning surface from a translating card or\n" \
    "// a single bad vector. In a locally smooth rotation, opposite samples\n" \
    "// predict the center motion and have a measurable transverse gradient.\n" \
    "bool angularFlow(Texture2D<float2> flow,int2 p,float2 v,float width){\n" \
    " int r=max(2,int(round(.0035*width)));\n" \
    " float tol=max(.45,.038*length(v));\n" \
    " [loop]for(int i=0;i<4;i++){\n" \
    "  int2 d=int2(i==1?0:1,i==0?0:i==3?-1:1)*r;\n" \
    "  float2 a=flow[p-d]-v,b=flow[p+d]-v;\n" \
    "  float2 change=.5*(b-a);\n" \
    "  float across=abs(dot(change,float2(-d.y,d.x)))/dot(float2(d),float2(d));\n" \
    "  if(across>.024 && across<2.8 && length(change)<.32*length(v) &&\n" \
    "     length(a+b)<min(tol,.52*length(change)+.08))return true;\n" \
    " }\n" \
    " return false;\n" \
    "}\n"

#define BEHIND_HLSL \
    "// Solve the depth of a static background along this pixel's ray from a\n" \
    "// measured previous depth. The rotation projects infinity. For a finite\n" \
    "// point, subtract (1-z) times the third column, then divide by W.\n" \
    "float behindDepth(float4 sky,float prior){\n" \
    "    float denominator=(rp[2].z-rp[3].z)+(1-prior)*rp[3].z;\n" \
    "    float numerator=(sky.z-sky.w)+(1-prior)*sky.w;\n" \
    "    return denominator>.03?1-numerator/denominator:0;\n" \
    "}\n" \
    "float2 behindMotion(float2 n,float4 sky,float z){\n" \
    "    float4 h=sky-(1-z)*float4(rp[0].z,rp[1].z,rp[2].z,rp[3].z);\n" \
    "    return (h.xy/max(.01,h.w)-n)*size*float2(.5,-.5);\n" \
    "}\n"

#define ROTOR_FIT_HLSL \
    "Texture2D<float4> rotorModel : register(t8);\n" \
    "// Perspective depth of a flat surface is affine in screen coordinates.\n" \
    "// Test a whole sheet, even where it crosses from sky onto terrain. Require\n" \
    "// repeated coverage at independent locations. A translating door can have\n" \
    "// a perfect plane but no second crossing. This is a single workgroup.\n" \
    "groupshared uint starts[256];\n" \
    "int2 pilot(float2 tile){\n" \
    "    int2 p=int2((tile+.5)*size/float2(64,32));\n" \
    "    return p;\n" \
    "}\n" \
    "groupshared float3 crossings[2048];\n" \
    "groupshared uint probed,carried,stationary;\n" \
    "// Decide whether this view contains surfaces sharing the camera's\n" \
    "// translation. Contrast two predictions of *previous* inverse depth.\n" \
    "// Neither brightness nor dark upholstery alone is evidence of a cabin.\n" \
    "uint3 cabinProbe(int2 p,float z){\n" \
    "    bool zoom=meta[0].w>0;\n" \
    "    if(zoom ? (z<=.65 || z>=.992 || 1-z<=.055*meta[2].x) : (z<=.35 || z>=.979 || !layer(z)))return 0;\n" \
    "    float2 n=uv(p);\n" \
    "    float4 a=mul(rp,float4(n,1,1)),b=mul(rp,float4(n,z,1));\n" \
    "    if(a.w<=.5 || a.w>=2)return 0;\n" \
    "    float2 pan=motion(n,a),q=at(p,pan);\n" \
    "    if(zoom){\n" \
    "        // The two depth layers have different scales. Vote with the\n" \
    "        // measured flow on these frames, before local estimates can\n" \
    "        // influence it. A true fast pan carries the world projection.\n" \
    "        if(b.w<=.05 || abs(clipDepth(raster[p],meta[1].xy)-z)>.000005)return 0;\n" \
    "        float2 world=motion(n,b),v=engine[p];\n" \
    "        if(length(world-pan)<.055*size.x)return 0;\n" \
    "        return uint3(1,length(v-pan)<max(3.,.012*size.x),length(v-world)<max(1.5,.0015*size.x));\n" \
    "    }\n" \
    "    if(!inside(q))return 0;\n" \
    "    float inv=(1-z)*meta[2].z/a.w;\n" \
    "    bool relative=abs(1-lastZ(int2(q))-inv)<.055*inv;\n" \
    "    bool world=false;\n" \
    "    if(b.w>.0001){\n" \
    "        float2 v=motion(n,b);\n" \
    "        if(length(v-pan)<max(.0125*size.x,8.))return 0;\n" \
    "        q=at(p,v);\n" \
    "        inv=1-b.z/b.w;\n" \
    "        if(inside(q))world=abs(1-lastZ(int2(q))-inv)<.055*inv;\n" \
    "    }\n" \
    "    return uint3(1,relative,world);\n" \
    "}\n" \
    "groupshared uint total,ranked;\n" \
    "groupshared float3 fit;\n" \
    "groupshared uint support,cycles,coverage;\n" \
    "float2 planeUV(int2 p){return (p+.5)/size;}\n" \
    "uint pick(uint k){\n" \
    "    k^=k>>16;k*=0x7feb352du;k^=k>>15;k*=0x846ca68bu;k^=k>>16;\n" \
    "    return k%max(1u,total);\n" \
    "}\n" \
    "float3 crossing(uint n){\n" \
    "    float3 x=crossings[n];x.z=abs(x.z);return x;\n" \
    "}\n" \
    "float3 generate(uint lane,out float area){\n" \
    "    float3 a=crossing(pick(3*lane+17));\n" \
    "    float3 b=crossing(pick(3*lane+18))-a,c=crossing(pick(3*lane+19))-a;\n" \
    "    float3 normal=cross(b,c);\n" \
    "    area=abs(normal.z);\n" \
    "    float2 slope=area>1e-5?-normal.xy/normal.z:0;\n" \
    "    return float3(slope,a.z-dot(slope,a.xy));\n" \
    "}\n" \
    "float errorAt(float3 plane,float3 samplePoint){\n" \
    "    return abs(dot(plane,float3(samplePoint.xy,1))-abs(samplePoint.z));\n" \
    "}\n" \
    "// The fitted plane describes a blurred disc. A solid rotor can have\n" \
    "// strongly nonplanar roots and partially overlap the previous stroke.\n" \
    "// Vote on the existing 64x32 grid before doing any local reassignment.\n" \
    "// Require rotational flow, clear sky, and a real subject at the motion-\n" \
    "// compensated point. A camera turn or translating card is insufficient.\n" \
    "groupshared uint tested,curved,matched,openSky;\n" \
    "uint4 bladeProbe(int2 p,float z){\n" \
    " if(z>=.9999998)return uint4(0,0,0,1);\n" \
    " if(z<=.83 || z>=.992 || abs(clipDepth(raster[p],meta[1].xy)-z)>.000005)return 0;\n" \
    " float3 rgb=scene[p].rgb;\n" \
    " if(max(rgb.r,max(rgb.g,rgb.b))>.42)return 0;\n" \
    " float2 n=uv(p),v=engine[p];\n" \
    " float4 s=mul(rp,float4(n,z,1));\n" \
    " if(s.w<.5 || s.w>2 || length(v-motion(n,s))<max(4.,.008*size.x))return 0;\n" \
    " float2 q=at(p,v);\n" \
    " if(!inside(q))return 0;\n" \
    " bool good=abs(lastZ(int2(q))-z)<.30*(1-z) && l1(previous[int2(q)].rgb-rgb)<.12;\n" \
    " return uint4(1,angularFlow(engine,p,v,size.x),good,0);\n" \
    "}\n" \
    "[numthreads(256,1,1)] void fitRotor(uint lane:SV_GroupIndex){\n" \
    "    uint arrivals=0,repeats=0;uint3 votes=0;uint4 solid=0;\n" \
    "    float shift=meta[2].x*length(float3(rp[0].z,rp[1].z*size.y/size.x,rp[3].z));\n" \
    "    if(!lane){probed=carried=stationary=tested=curved=matched=openSky=0;}\n" \
    "    if(!lane){total=0;ranked=0;support=0;cycles=0;coverage=0;fit=0;proposals[uint2(0,32)]=0;}\n" \
    "    GroupMemoryBarrierWithGroupSync();\n" \
    "    [loop]for(uint i=lane;i<2048;i+=256){\n" \
    "        uint2 tile=uint2(i&63,i>>6);\n" \
    "        int2 p=pilot(tile);\n" \
    "        float z=depth[p];\n" \
    "        if(shift>.14)votes+=cabinProbe(p,z);else if(shift<.06 && meta[0].w<=0 && meta[2].x<.25)solid+=bladeProbe(p,z);\n" \
    "        float4 last=rotorModel[tile];\n" \
    "        bool arrival=false;\n" \
    "        if(z>.79 && z<.992 && layer(z) && abs(clipDepth(raster[p],meta[1].xy)-z)<.000005){\n" \
    "            float2 n=uv(p);float4 s=mul(rp,float4(n,1,1));\n" \
    "            if(s.w>.5 && s.w<2){\n" \
    "                float2 rot=motion(n,s),q=at(p,rot);\n" \
    "                arrival=length(rot)<.145*size.x && inside(q) && lastZ(int2(q))>.997;\n" \
    "            }\n" \
    "        }\n" \
    "        bool repeatVisit=last.y>0 && last.y<6 && abs(last.x-z)<.025 && lastZ(p)>.997;\n" \
    "        proposals[tile]=float4(arrival?z:last.x,arrival?6:max(0,last.y-1),0,0);\n" \
    "        if(arrival){\n" \
    "            arrivals|=1u<<(i>>8);\n" \
    "            if(repeatVisit)repeats|=1u<<(i>>8);\n" \
    "        }\n" \
    "    }\n" \
    "    // A stable compacted order matters. Atomic append order can change\n" \
    "    // which triples are tried even when every input is identical.\n" \
    "    starts[lane]=countbits(arrivals);\n" \
    "    if(solid.x || solid.w){\n" \
    "        InterlockedAdd(tested,solid.x);InterlockedAdd(curved,solid.y);\n" \
    "        InterlockedAdd(matched,solid.z);InterlockedAdd(openSky,solid.w);\n" \
    "    }\n" \
    "    if(votes.x){\n" \
    "        InterlockedAdd(probed,votes.x);InterlockedAdd(carried,votes.y);InterlockedAdd(stationary,votes.z);\n" \
    "    }\n" \
    "    GroupMemoryBarrierWithGroupSync();\n" \
    "    if(!lane){\n" \
    "        bool vehicle=probed>=64 && (meta[0].w>0 ? carried*5>=probed*3 && stationary*4<probed : carried*20>=probed*13 && stationary*3<carried*2);\n" \
    "        proposals[uint2(1,32)]=float4(vehicle?1:0,probed,carried,stationary);\n" \
    "        bool blades=openSky>=96 && tested>=24 && curved>=10 && curved*5>=tested && matched*2>=tested;\n" \
    "        proposals[uint2(2,32)]=float4(blades?1:0,tested,curved,matched);\n" \
    "        uint base=0;\n" \
    "        [loop]for(uint j=0;j<256;j++){\n" \
    "            uint count=starts[j];starts[j]=base;base+=count;\n" \
    "        }\n" \
    "        total=base;\n" \
    "    }\n" \
    "    GroupMemoryBarrierWithGroupSync();\n" \
    "    if(total<8)return;\n" \
    "    uint slot=starts[lane];\n" \
    "    [loop]while(arrivals){\n" \
    "        uint bit=firstbitlow(arrivals);\n" \
    "        uint i=lane+(bit<<8);\n" \
    "        int2 p=pilot(uint2(i&63,i>>6));\n" \
    "        float z=depth[p];\n" \
    "        crossings[slot++]=float3(planeUV(p),(repeats&(1u<<bit))?-z:z);\n" \
    "        arrivals&=arrivals-1;\n" \
    "    }\n" \
    "    GroupMemoryBarrierWithGroupSync();\n" \
    "    // RANSAC over distributed triples. Rank by agreement, then prefer\n" \
    "    // wide triangles to limit extrapolation of D24 quantization.\n" \
    "    float area;\n" \
    "    float3 plane=generate(lane,area);\n" \
    "    float slope=length(plane.xy);\n" \
    "    if(area>.00055 && slope>.018 && slope<.32){\n" \
    "        uint matches=0;\n" \
    "        uint limit=min(total,64u);\n" \
    "        [loop]for(uint j=0;j<limit;j++)\n" \
    "            matches+=errorAt(plane,crossings[j*total/limit])<.000003;\n" \
    "        uint vote=(matches<<20)|(min(4095u,uint(area*16384))<<8)|lane;\n" \
    "        InterlockedMax(ranked,vote);\n" \
    "    }\n" \
    "    GroupMemoryBarrierWithGroupSync();\n" \
    "    if(!ranked)return;\n" \
    "    if(lane==(ranked&255))fit=plane;\n" \
    "    GroupMemoryBarrierWithGroupSync();\n" \
    "    uint good=0,twice=0;\n" \
    "    [loop]for(uint j=lane;j<total;j+=256){\n" \
    "        float3 x=crossings[j];\n" \
    "        if(errorAt(fit,x)<.000003){good++;twice+=x.z<0;}\n" \
    "    }\n" \
    "    if(good)InterlockedAdd(support,good);\n" \
    "    if(twice)InterlockedAdd(cycles,twice);\n" \
    "    GroupMemoryBarrierWithGroupSync();\n" \
    "    if(support<7 || support*20<total*9 || cycles<3)return;\n" \
    "    // An edge or thin fence can land on several rows or columns of\n" \
    "    // the regular grid. Verify area on independent, staggered points\n" \
    "    // that never participated in generating or selecting the plane.\n" \
    "    uint seen=0;\n" \
    "    [loop]for(uint t=lane;t<2048;t+=256){\n" \
    "        uint2 tile=uint2(t&63,t>>6);\n" \
    "        float2 shift2=float2((tile.y&1)?.32:-.32,(tile.x&1)?.28:-.28);\n" \
    "        int2 p=pilot(tile+shift2);\n" \
    "        float z=depth[p];\n" \
    "        if(z>.79 && z<.992 && errorAt(fit,float3(planeUV(p),z))<.000004)seen++;\n" \
    "    }\n" \
    "    if(seen)InterlockedAdd(coverage,seen);\n" \
    "    GroupMemoryBarrierWithGroupSync();\n" \
    "    if(!lane && coverage>=5 && coverage*4>=support)\n" \
    "        proposals[uint2(0,32)]=float4(fit,support);\n" \
    "}\n"

#define ROTOR_MOTION_HLSL \
    "    float4 fitPlane=rotorModel[int2(0,32)];\n" \
    "    if(fitPlane.w>0 && z>.79 && z<.992 && pan<.145*size.x &&\n" \
    "       errorAt(fitPlane.xyz,float3(planeUV(p),z))<.000004){\n" \
    "        float2 q=at(p,rot),flow=rot;\n" \
    "        if(inside(q)){\n" \
    "            float prior=lastZ(int2(q));\n" \
    "            if(prior>.997 && prior<.9999998){\n" \
    "                float behind=behindDepth(s,prior);\n" \
    "                float2 delta=behindMotion(n,s,behind);\n" \
    "                float2 dest=at(p,delta);\n" \
    "                if(behind>.997 && behind<=1 && inside(dest) && length(delta-rot)<.025*size.x &&\n" \
    "                   abs(lastZ(int2(dest))-prior)<max(.00003,.12*(1-prior)))flow=delta;\n" \
    "            }\n" \
    "        }\n" \
    "        result[p]=flow;verdict[p]=(fast+7.)/255.;return;\n" \
    "    }\n"

#define CABIN_MOTION_HLSL \
    "    // The camera moved with the aircraft. Undo only the unsupported\n" \
    "    // static-world translation. Keep independently measured motion and\n" \
    "    // require evidence at this pixel as well as across the whole view.\n" \
    "    bool cabin=false;\n" \
    "    if(mark==0 && z<.979 && speed>.045*size.x && rotorModel[int2(1,32)].x>0 &&\n" \
    "       pan<.145*size.x && length(v-rot)>.035*size.x){\n" \
    "        float4 cam=mul(rp,float4(n,z,1));\n" \
    "        if(cam.w>.0001 && length(motion(n,cam)-v)<max(1.,.0015*size.x)){\n" \
    "            float2 a=at(p,rot),b=at(p,v);\n" \
    "            float inv=(1-z)*meta[2].z/s.w,worldInv=1-cam.z/cam.w;\n" \
    "            bool interior=inside(a),visible=inside(b);\n" \
    "            float error=interior?abs(1-lastZ(int2(a))-inv)/inv:1;\n" \
    "            bool consistent=visible && abs(1-lastZ(int2(b))-worldInv)<.045*worldInv;\n" \
    "            bool strong=speed>.12*size.x && speed>pan*1.55;\n" \
    "            float localCost=interior?l1(scene[p].rgb-previous[int2(a)].rgb):1;\n" \
    "            float oldCost=visible?l1(scene[p].rgb-previous[int2(b)].rgb):1;\n" \
    "            bool better=error<.055 && localCost<oldCost+.025 &&\n" \
    "                (!consistent || (strong && error<.022 && localCost<.095));\n" \
    "            // On fast turns the previous pixel can already be offscreen.\n" \
    "            // Neither projection can reuse history. Preserve pan magnitude.\n" \
    "            bool border=!interior && !visible && strong && z<.95;\n" \
    "            if(better || border){\n" \
    "                // A fallback only. A good independent local match below\n" \
    "                // still wins over this prediction, even during a fast turn.\n" \
    "                cabin=true;result[p]=rot;verdict[p]=(fast+3.)/255.;\n" \
    "            }\n" \
    "        }\n" \
    "    }\n"
