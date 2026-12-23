#pragma once

// GPU record table. One previous instance number (or UINT_MAX) for every
// eligible triangle list. Never alias two records. Keep only the summary on
// the CPU readback ring. The first three 8192-entry banks are per shader.
#define OM_MAX 8192
#define OM_BAD (3u*8192u)
#define OM_STATS (OM_BAD+OM_MAX)
#define OM_PIX (OM_STATS+2u)
#define OM_RECOVERED (OM_PIX+OM_MAX)
#define OM_NEAR_RECOVERED (OM_RECOVERED+1u)
#define OM_FLN (OM_NEAR_RECOVERED+1u)
#define OM_MAP_RECORDS (1u<<19)
#define OM_GPU_WORDS (OM_FLN+OM_MAP_RECORDS)

typedef struct {
    UINT cur,prev,n,stride,slot;
    float dcam[3],fpx;
    UINT base,resolve,pad;
} OmJob;
_Static_assert(sizeof(OmJob)==48 && OM_GPU_WORDS<(1u<<24),"Match classifier shader layout");

// Share the layout constants with both shaders, even when the job count changes.
#define OM_EXPAND_(x) #x
#define OM_EXPAND(x) OM_EXPAND_(x)

// Reserve table space in whole jobs, falling back to a whole-draw verdict
// if the table fills. Shader indices are passed as exactly representable floats.
static inline UINT om_map_allocate(UINT *used,UINT n){
    if(!n || n>OM_MAP_RECORDS-*used)return 0;
    UINT first=OM_FLN+*used;
    *used+=n;
    return first;
}

// Falling back at individual vertices breaks interpolation across a triangle.
// In World mode decide at the visible pixel. A passenger and a nearby seat
// can be almost stationary even when the landscape moves very rapidly.
// Preserve measured local motion for the subsequent depth/color test.
#define OM_REPLAY_HLSL \
    "float2 validateReplay(float2 v,float2 cam,float2 rot,float width){\n" \
    "  float limit=.06*width;\n" \
    "  if(length(v-cam)<=limit)return v;\n" \
    "  float local=min(length(v),length(v-rot));\n" \
    "  if(length(cam-rot)>limit && local<min(.1*width,.55*length(cam-rot)))return v;\n" \
    "  return cam;\n" \
    "}\n"

// Source indices for the two stream-output buffers. Mapped draws start
// at zero so vertex is local even when the streams have a nonzero offset.
// For strips, debug draws or missing storage, retain the draw-level check.
#define OM_RECORD_VS \
    "Buffer<float4> thisStream:register(t3), oldStream:register(t4);\n" \
    "bool selectRecord(uint vertex,inout float4 c,inout float4 p){\n" \
    "  if(worldMode.w>0 && (jb.x<0 || jb.z<=0)){\n" \
    "    c=thisStream[(uint)jb.y+vertex];p=oldStream[(uint)worldMode.w+vertex];\n" \
    "  }\n" \
    "  if(jb.x<0 || (dbg.x!=0 && dbg.x!=4))return true;\n" \
    "  if(dbg.x==0 && jb.z>0){\n" \
    "    uint per=max(1u,(uint)jb.z),i=vertex/per;\n" \
    "    uint prior=fl.Load(((uint)dbg.y+i)*4);\n" \
    "    if(prior==0xffffffff)return false;\n" \
    "    c=thisStream[(uint)jb.y+vertex];\n" \
    "    p=oldStream[(uint)(worldMode.w>0?worldMode.w:jb.y)+prior*per+vertex%per];\n" \
    "    return true;\n" \
    "  }\n" \
    "  return fl.Load((" OM_EXPAND(OM_BAD) "+(uint)jb.x)*4)==0;\n" \
    "}\n"

// Classify same-index pairs in all batches. For small rigid groups, cache
// camera-corrected translations. Rescue a jump only if the other slot has
// also jumped, both spatial searches agree uniquely, and the orientations
// match. A small animated batch can also be matched relative to the
// moving camera. Only select complete vertices already transformed by the
// previous frame's own bone pool. Never transplant a bone or an index.
static const char om_record_cs[] =
    "struct J { uint cur,prev,n,stride,slot;float3 dcam;float fpx;uint base,resolve,pad; };\n"
    "StructuredBuffer<J> jobs:register(t0);\n"
    "ByteAddressBuffer cur:register(t1),prev:register(t2);\n"
    "RWByteAddressBuffer flags:register(u0);\n"
    "groupshared float3 now[64],old[64];\n"
    "groupshared uint unstable[64];\n"
    "float peak(float3 v){v=abs(v);return max(v.x,max(v.y,v.z));}\n"
    "void compare(J j,uint i,uint h,out float3 cpos,out float3 ppos,out float r,out float m){\n"
    "  uint a=(j.cur+i*j.stride)*4,b=(j.prev+h*j.stride)*4;\n"
    "  r=0;\n"
    "  [unroll]for(uint k=0;k<3;k++){\n"
    "    float4 c=asfloat(cur.Load4(a+k*16)),p=asfloat(prev.Load4(b+k*16));\n"
    "    float3 d=c.xyz-p.xyz;\n"
    "    r=all(isfinite(d))?max(r,peak(d)):1e10;\n"
    "    cpos[k]=c.w;ppos[k]=p.w;\n"
    "  }\n"
    "  float3 d=cpos-ppos+j.dcam;\n"
    "  m=all(isfinite(d))?peak(d):1e10;\n"
    "}\n"
    "// Two possible reference frames for an occupant. Demand one and only\n"
    "// one compatible slot across BOTH frames, in both search directions.\n"
    "float separation(J j,uint i,uint k){\n"
    "    float3 d=now[i]-old[k];\n"
    "    float w=peak(d);\n"
    "    if(j.resolve!=2)return w;\n"
    "    float3 c=now[i]-j.dcam;\n"
    "    if(any((asuint(c)&0x7f800000u)==0x7f800000u) || any((asuint(old[k])&0x7f800000u)==0x7f800000u) ||\n"
    "       dot(c,c)>100 || dot(old[k],old[k])>100)return 1e10;\n"
    "    return peak(j.dcam)>.18 && peak(j.dcam)<3 ? min(w,peak(d-j.dcam)):w;\n"
    "}\n"
    "uint lookup(J j,uint i){\n"
    "  uint found=0xffffffff;\n"
    "  [loop]for(uint k=0;k<j.n;k++){\n"
    "    if(separation(j,i,k)<=(j.resolve==2?.22:.125)){\n"
    "      if(found!=0xffffffff || !unstable[k])return 0xffffffff;\n"
    "      found=k;\n"
    "    }\n"
    "  }\n"
    "  if(found==0xffffffff)return found;\n"
    "  [loop]for(uint l=0;l<j.n;l++)\n"
    "    if(l!=i && separation(j,l,found)<=(j.resolve==2?.22:.125))return 0xffffffff;\n"
    "  return found;\n"
    "}\n"
    "[numthreads(64,1,1)]void cs(uint3 g:SV_GroupID,uint t:SV_GroupIndex){\n"
    "  J j=jobs[g.x];\n"
    "  uint f=0,failed=0,moved=0;\n"
    "  float rx=0,mx=0,px=0;\n"
    "  bool solve=j.resolve==1 ? j.n<=64 : j.resolve==2 && j.n<=16;\n"
    "  bool nearby=false;\n"
    "  float3 c=0,p=0;float r=0,m=0;\n"
    "  if(solve){ if(t<j.n){\n"
    "    compare(j,t,t,c,p,r,m);\n"
    "    now[t]=c+j.dcam;old[t]=p;\n"
    "    nearby=j.resolve==2 && dot(c,c)<=100 && dot(c,c)>.0025;\n"
    "    unstable[t]=!(r<=.2 && m<=(nearby?.20:.5));\n"
    "  }\n"
    "  GroupMemoryBarrierWithGroupSync(); }\n"
    "  [loop]for(uint i=t;i<j.n;i+=64){\n"
    "    uint h=i;\n"
    "    if(!solve)compare(j,i,i,c,p,r,m);\n"
    "    rx=max(rx,r);mx=max(mx,m);\n"
    "    if(!(r<=.2 && m<=(nearby?.20:.5))){\n"
    "      h=0xffffffff;\n"
    "      if(solve && (j.resolve==1 || nearby)){\n"
    "        h=lookup(j,i);\n"
    "        if(h!=0xffffffff){\n"
    "          compare(j,i,h,c,p,r,m);\n"
    "          bool verified=j.resolve==2 ? (r<=.07 && separation(j,i,h)<=.155):(r<=.06 && m<=.125);\n"
    "          if(!verified)h=0xffffffff;\n"
    "          else ++moved;\n"
    "        }\n"
    "      }\n"
    "    }\n"
    "    if(j.base!=0)flags.Store((j.base+i)*4,h);\n"
    "    if(h==0xffffffff){f|=2;failed++;}\n"
    "    else{\n"
    "      if(r>1e-6 || m>2e-4)f|=1;\n"
    "      px=max(px,(r+m)/max(length(c),.5)*j.fpx);\n"
    "    }\n"
    "  }\n"
    "  uint o;\n"
    "  if(f)flags.InterlockedOr(j.slot*4,f,o);\n"
    "  if(failed)flags.InterlockedAdd((" OM_EXPAND(OM_BAD) "+g.x)*4,failed,o);\n"
    "  if(moved)flags.InterlockedAdd(" OM_EXPAND(OM_RECOVERED) "*4,moved,o);\n"
    "  if(moved && j.resolve==2 && j.base!=0)flags.InterlockedAdd(" OM_EXPAND(OM_NEAR_RECOVERED) "*4,moved,o);\n"
    "  if(f&1)flags.InterlockedAdd(" OM_EXPAND(OM_STATS) "*4,1,o);\n"
    "  if(f&2)flags.InterlockedAdd(" OM_EXPAND((OM_STATS+1u)) "*4,1,o);\n"
    "  if(rx>0)flags.InterlockedMax((8192+j.slot)*4,asuint(rx),o);\n"
    "  if(mx>0)flags.InterlockedMax((16384+j.slot)*4,asuint(mx),o);\n"
    "  if(px>0)flags.InterlockedMax((" OM_EXPAND(OM_PIX) "+g.x)*4,asuint(px),o);\n"
    "}\n";
