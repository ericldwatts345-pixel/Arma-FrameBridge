#pragma once
#include "../world_depth.h"
#include "foreground_motion.h"
#include "sky_history.h"

static const char cs_src[] =
    WORLD_DEPTH_HLSL
    "cbuffer B : register(b0) { row_major float4x4 reproj; row_major float4x4 pad; float2 size; float2 jitter; };\n"
    // pad[0] holds the previous jitter and a valid-history bit.
    "Texture2D<float> lastSurface : register(t1);\n"
    "Texture2D<float4> handField : register(t2);\n"
    "Texture2D<float> dep : register(t0);\n"
    HAND_GATHER_HLSL("dep")
    "bool agrees(float2 pos,float z) {\n"
    "  pos+=pad[0].xy; if(any(pos<0)||any(pos>=size)||z<=0||z>=1)return false;\n"
    "  return abs(clipDepth(lastSurface[uint2(pos)],pad[1].zw)-z)<.05*(1-z); }\n"
    "RWTexture2D<float> d32 : register(u0);\n"
    "RWTexture2D<float2> mv : register(u1);\n"
    "[numthreads(8, 8, 1)] void cs(uint3 id : SV_DispatchThreadID) {\n"
    "  if (id.x >= (uint)size.x || id.y >= (uint)size.y) return;\n"
    "  uint2 s = id.xy;\n"
    "  if (jitter.x < 0 && s.x == (uint)size.x - 1 && s.x) s.x--;\n"
    "  if (jitter.y < 0 && s.y == (uint)size.y - 1 && s.y) s.y--;\n"
    // The weapon has a separate projection. Applying the main camera
    // translation to this reserved slice produces motion of 1000+ pixels.
    "  float rawZ=dep[s], z=clipDepth(rawZ,pad[1].xy);\n"
    "  d32[id.xy] = z;\n"
    "  if(inHand(rawZ,pad[1].xy)){mv[id.xy]=pad[3].w>0?0:geometry(int2(s),rawZ);return;}\n"
    "  float2 cur = float2(id.xy) + 0.5 - jitter;\n"   // where this pixel's surface is without the jitter
    "  float2 ndc = float2(cur.x / size.x * 2 - 1, 1 - cur.y / size.y * 2);\n"
    "  float4 p = mul(reproj, float4(ndc, z, 1));\n"
    "  if (!(p.w > 1e-6)) { mv[id.xy] = 0; return; } p.xy /= p.w;\n"
    "  float2 prev = float2((p.x * 0.5 + 0.5) * size.x, (0.5 - p.y * 0.5) * size.y);\n"
    "  float2 v = prev-cur;\n"
    // A cockpit moving with the camera can have enormous translation parallax
    // under the static-world assumption. Keep full reprojection whenever its
    // predicted depth is supported. Rotate only if the near surface persists.
    "  if(pad[0].z>0 && z>.50 && z<.98 && dot(v,v)>.0064*size.x*size.x && !agrees(prev,p.z/p.w)) {\n"
    "    float4 sky=mul(reproj,float4(ndc,1,1));\n"
    "    if(sky.w>.5 && sky.w<2) {\n"
    "      float2 rot=(sky.xy/sky.w-ndc)*float2(.5,-.5)*size;\n"
    "      if(dot(rot,rot)<.0016*size.x*size.x && agrees(cur+rot,1-(1-z)*(pad[2].z>0?pad[2].z:1)/sky.w)) v=rot;\n"
    "    }\n"
    "  }\n"
    "  mv[id.xy] = all(abs(v) <= size) ? v : 0; }\n";

static const char fill_src[] =
    WORLD_DEPTH_HLSL
    "Texture2D<float2> cam : register(t0);\n"
    "Texture2D<float2> obj : register(t1);\n"
    "RWTexture2D<float2> dst : register(u0);\n"
    "RWTexture2D<float> dep : register(u1);\n"
    "RWTexture2D<unorm float> rct : register(u2);\n"
    "cbuffer c : register(b0) { uint2 size; float tol; float unitk; }\n"
    // Recheck after object rasterization. Rejected object pairs can have
    // rewritten a previously corrected cockpit vector with camera parallax.
    "Texture2D<float> oldDepth : register(t2); Texture2D<float> rigid : register(t3);\n"
    "cbuffer history : register(b1) { row_major float4x4 rp; row_major float4x4 meta; float2 dims,jitter; }\n"
    "bool supported(float2 q,float z,float eps){\n"
    "  q+=meta[0].xy; return all(q>=0)&&all(q<float2(size))&&z>0&&z<1&&abs(clipDepth(oldDepth[int2(q)],meta[1].zw)-z)<eps*(1-z); }\n"
    "bool cabin(int2 p,float2 v,float z,out float2 rot){\n"
    "  rot=0; float limit=.08*size.x, start=min(limit,max(24.,.015*size.x));\n"
    "  if(meta[0].z<=0 || z<=.5 || z>=.985 || dot(v,v)<=start*start)return false;\n"
    "  float2 xy=p+.5-jitter,ndc=xy/size*float2(2,-2)+float2(-1,1);\n"
    "  float4 sky=mul(rp,float4(ndc,1,1)),s=mul(rp,float4(ndc,z,1));\n"
    "  if(sky.w<=.5||sky.w>=2||abs(s.w)<1e-5)return false;\n"
    "  float2 scale=float2(.5,-.5)*size, raw=(s.xy/s.w-ndc)*scale;\n"
    "  rot=(sky.xy/sky.w-ndc)*scale;\n"
    "  if(length(rot)>=limit*.5 || length(raw)<=start || length(raw-rot)<=start)return false;\n"
    // Thin cabin struts can fall between prior samples. Try the actual
    // bilinear footprint only on a static-world vector, with tight depth
    // agreement and no plausible match at the translated location.
    "  float inv=(1-z)*(meta[2].z>0?meta[2].z:1),target=1-inv/sky.w;\n"
    // A second seat at approximately the same camera distance is not
    // support for a translated point when its predicted depth changed.
    "  if(length(raw-v)>min(4.,.2*limit))return false;\n"
    "  if(length(raw-v)<min(3.,.1*limit) && length(rot)<.20*length(raw-rot) && length(rot)<.25*limit &&\n"
    "     !(s.w>0 && supported(xy+v,s.z/s.w,.05)) && (abs(s.w-1)>.15 || !supported(xy+v,1-inv,.025))){\n"
    "    float2 q=xy+rot, f=frac(q+meta[0].xy-.5);\n"
    "    float2 origin=q-f; float total=0;\n"
    "    [unroll] for(int i=0;i<4;i++){\n"
    "      int2 o=int2(i&1,i>>1); float2 w=1-abs(f-o);\n"
    "      if(supported(origin+o,target,.012))total+=w.x*w.y; }\n"
    "    if(total>=(length(v)>limit?.24:.70))return true; }\n"
    "  if(length(v)<=limit||length(raw)<=limit||length(raw-rot)<=limit||z>=.98)return false;\n"
    "  if(supported(xy+v,1-inv,.10)||(s.w>0 && supported(xy+v,s.z/s.w,.05)))return false;\n"
    "  return supported(xy+rot,target,.025); }\n"
    "bool own(int2 q) { return any(abs(obj[q] - cam[q]) > 0.05); }\n"
    "[numthreads(8, 8, 1)] void cs(uint3 id : SV_DispatchThreadID) {\n"
    "  int2 p = int2(id.xy);\n"
    "  if (id.x >= size.x || id.y >= size.y) return;\n"
    "  if(rigid[p]!=0)return; float2 rot; if(tol==0 && cabin(p,obj[p],dep[p],rot)){dst[p]=rot;return;}\n"
    "  if (own(p)) { if (unitk > 0) rct[p] = max(rct[p], unitk); return; }\n"
    "  float zp = 1 - dep[p];\n"
    "  if (zp <= 0) return;\n"
    // World mode only. An enclosed one-pixel gap needs two supporting
    // samples on the same surface, moving together relative to the camera.
    // Never extend motion out from one side into newly revealed scenery.
    "  if (tol == 0) {\n"
    "    const int2 axis[4] = {int2(1,0),int2(0,1),int2(1,1),int2(1,-1)};\n"
    "    if (any(p == 0) || any(id.xy+1 >= size)) return;\n"
    "    float2 result = 0; int votes = 0;\n"
    "    [unroll] for (int i=0; i<4; ++i) {\n"
    "      int2 a = p-axis[i], b = p+axis[i];\n"
    "      float2 va = obj[a]-cam[a], vb = obj[b]-cam[b];\n"
    "      if (max(length(va),length(vb))>max(8.,.08*size.x)) continue;\n"
    "      if (dot(va,vb) < .04 || any(abs(va-vb) > .35)) continue;\n"
    "      float2 z = 1-float2(dep[a],dep[b]);\n"
    "      if (any(abs(z-zp) > .01*zp) || abs(z.x+z.y-2*zp) > .004*zp) continue;\n"
    "      float2 v = (va+vb)*.5;\n"
    "      if (votes && any(abs(result/max(votes,1)-v) > .5)) return;\n"
    "      result += v; votes++;\n"
    "    }\n"
    "    if (votes) dst[p] = cam[p] + result/max(votes,1); return;\n"
    "  }\n"
    "  const int2 dir[8] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1), int2(1, 1), int2(-1, -1), int2(1, -1), int2(-1, 1) };\n"
    "  const int ring[6] = { 1, 2, 3, 4, 8, 12 };\n"
    "  [loop] for (int r = 0; r < 6; r++) {\n"
    "    float best = tol; float2 v = 0;\n"
    "    [unroll] for (int k = 0; k < 8; k++) {\n"
    "      int2 q = p + dir[k] * ring[r];\n"
    "      if (q.x < 0 || q.y < 0 || q.x >= (int)size.x || q.y >= (int)size.y || !own(q)) continue;\n"
    "      float e = abs((1 - dep[q]) / zp - 1);\n"
    "      if (e < best) { best = e; v = obj[q]; }\n"
    "    }\n"
    "    if (best < tol) { dst[p] = v; if (unitk > 0) rct[p] = max(rct[p], unitk); return; }\n"
    "  }\n"
    "}\n";

static const char react_src[] =
    "Texture2D<float3> opq : register(t0);\n"
    "Texture2D<float3> cur : register(t1);\n"
    "RWTexture2D<unorm float> dst : register(u0);\n"
    "cbuffer c : register(b0) { uint2 size; float scale, cap; float floor_; float3 pad; }\n"
    "[numthreads(8, 8, 1)] void cs(uint3 id : SV_DispatchThreadID) {\n"
    "  if (id.x >= size.x || id.y >= size.y) return;\n"
    "  float3 a = opq[id.xy], b = cur[id.xy], d = abs(b - a);\n"
    "  float l = max(max(max(a.r, a.g), a.b), max(max(b.r, b.g), b.b));\n"
    "  float r = max(max(d.r, d.g), d.b) / (l + 0.05);\n"
    "  dst[id.xy] = min(cap, saturate(scale * (r - floor_) / (1 - floor_)));\n"
    "}\n"
;

// Measure the part of the previous pixel footprint on the same surface.
// A single rounded depth turns visibility on and off as the jitter moves
// across a seam. Interpolate visibility, never the two surfaces' depths.
#define CABIN_VISIBILITY \
    "float visiblePart(Texture2D<float> z,float2 q,float w,float d){\n" \
    "  int2 i=int2(floor(q-.5));float2 f=frac(q-.5);\n" \
    "  float4 a=float4(z[i],z[i+int2(1,0)],z[i+int2(0,1)],z[i+1]);\n" \
    "  float4 error=abs((.010-a)*(10000.*w)-d)/max(.095,d);\n" \
    "  float4 ok=1-smoothstep(.012,.045,error);\n" \
    "  return lerp(lerp(ok.x,ok.y,f.x),lerp(ok.z,ok.w,f.x),f.y);\n" \
    "}\n"

static const char sharp_src[] =
    CABIN_VISIBILITY
    "Texture2D<float4> src : register(t0);\n"
    "Texture2D<float2> velocity : register(t3);\n"
    "Texture2D<float4> weapon : register(t2);\n"
    "Texture2D<float4> scene : register(t1);\n"
    "RWTexture2D<float4> dst : register(u0);\n"
    "cbuffer c : register(b0) { float4 k; }\n"
    "Texture2D<float> tracked:register(t7);\n"
    "Texture2D<float4> cabinPose:register(t8);\n"
    "Texture2D<float> lastInterior:register(t9);\n"
    "Texture2D<float4> phaseBias:register(t6);\n"
    SKY_HISTORY_HLSL
    "float3 at(int2 p, int2 m) { return src[clamp(p, int2(0, 0), m)].rgb; }\n"
    // At native resolution compare the reconstruction with the actual input
    // around the output pixel. Undo the projection shift when sampling it.
    "float3 raw(int2 p, int2 m) { return scene[clamp(p, int2(0,0), m)].rgb; }\n"
    "float lum(float3 v) { return dot(v, float3(.2126,.7152,.0722)); }\n"
    "// Recover one-pixel wires in the line's moving coordinate system. Require\n"
    "// five finite samples along the line and clear sky on both sides. Spend\n"
    "// only missing cross-section coverage, without temporal RGB feedback.\n"
    "float3 filament(int2 p,int2 m,float3 aa,float3 prior,float2 jitter,float c,float4 adj){\n"
    "  int2 X=int2(1,0),Y=int2(0,1),q=p;\n"
    "  float low=c;\n"
    "  if(adj.x<low){q=p+X;low=adj.x;}\n"
    "  if(adj.y<low){q=p-X;low=adj.y;}\n"
    "  if(adj.z<low){q=p+Y;low=adj.z;}\n"
    "  if(adj.w<low){q=p-Y;low=adj.w;}\n"
    "  float clear=(meta[1].y>=.995?meta[1].y:1)-2./16777215.;\n"
    "  if(any(q<2) || any(q>m-2) || rasterDepth[q]>=clear || weapon[q].a>0)return prior;\n"
    "  float2 axis=max(float2(lum(scene[q+X].rgb),lum(scene[q+Y].rgb)),float2(lum(scene[q-X].rgb),lum(scene[q-Y].rgb)));\n"
    "  float2 diag=max(float2(lum(scene[q+X+Y].rgb),lum(scene[q+X-Y].rgb)),float2(lum(scene[q-X-Y].rgb),lum(scene[q-X+Y].rgb)));\n"
    "  int2 t=min(axis.x,axis.y)<=min(diag.x,diag.y)?(axis.x<axis.y?X:Y):(diag.x<diag.y?X+Y:X-Y);\n"
    "  int2 n=t.y==0?Y:X;\n"
    "  if(min(rasterDepth[q+n],rasterDepth[q-n])<clear ||\n"
    "     max(max(rasterDepth[q-t],rasterDepth[q+t]),max(rasterDepth[q-2*t],rasterDepth[q+2*t]))>=clear)return prior;\n"
    "  if(max(weapon[q-n].a,weapon[q+n].a)>0)return prior;\n"
    "  float3 skyA=scene[q+n].rgb,skyB=scene[q-n].rgb,ink=scene[q].rgb;\n"
    "  float3 background=.5*(skyA+skyB);\n"
    "  float light=lum(background),delta=light-low;\n"
    "  float worst=max(min(min(axis.x,axis.y),min(diag.x,diag.y)),\n"
    "                  max(lum(scene[q+2*t].rgb),lum(scene[q-2*t].rgb)));\n"
    "  if(light<.75 || light-worst<.20 || delta<.25 || any(abs(skyA-skyB)>.09))return prior;\n"
    "  float2 motion=velocity[q];\n"
    "  float2 dm=motion-.5*(velocity[q+n]+velocity[q-n]);\n"
    "  // A spinning rotor or flying particle moving independently of the\n"
    "  // background is handled by the motion separation passes.\n"
    "  float trust=(1-smoothstep(16,256,dot(dm,dm)))*smoothstep(.20,.42,light-worst);\n"
    "  float3 profile=float3(lum(src[q-n].rgb),lum(src[q].rgb),lum(src[q+n].rgb));\n"
    "  float area=dot(saturate((light-profile)/delta),float3(1,1,1));\n"
    "  float cover=saturate(1-abs(dot(float2(p-q)+jitter,float2(-t.y,t.x))));\n"
    "  float3 target=lerp(background,ink,cover);\n"
    "  float missing=1-smoothstep(.12,.90,area);\n"
    "  return lerp(prior,lerp(aa,target,.73*missing),trust*missing);\n"
    "}\n"
    "\n"
    "// Accumulate *measured coverage* of subpixel silhouettes, never filtered\n"
    "// color. G and B are this and the preceding exposure, A is the skylight.\n"
    "// Each observation expires even when reprojection lands on itself.\n"
    "// Translate the 25 metre tip threshold into this viewport's depth\n"
    "// range. The same tree can span a 14x change in raw inverse depth\n"
    "// during a single camera move. Keep the aerial mode's narrow band.\n"
    "float tipBand(){\n"
    " float nearPlane=meta[2].x,span=meta[1].y-meta[1].x;\n"
    " return nearPlane>0 && nearPlane<2 ? .04*nearPlane*(span>.9?span:1) : .0028;\n"
    "}\n"
    "bool strandTap(int2 p,float farZ,float light){\n"
    " float z=rasterDepth[p];\n"
    " return z>farZ-max(.028,tipBand()) && z<farZ && weapon[p].a<=0 && lum(scene[p].rgb)<light-.038;\n"
    "}\n"
    "float2 strandMeasure(int2 p,int2 s,float2 f,float farZ,float light,float4 taps){\n"
    " int2 q=p,X=int2(1,0),Y=int2(0,1);\n"
    " float unit=taps.x;\n"
    " if(taps.y<unit){q=p+s.x*X;unit=taps.y;}\n"
    " if(taps.z<unit){q=p+s.y*Y;unit=taps.z;}\n"
    " if(taps.w<unit){q=p+s;unit=taps.w;}\n"
    " if(!strandTap(q,farZ,light))return 0;\n"
    " bool horiz=rasterDepth[q+Y]>=farZ && rasterDepth[q-Y]>=farZ;\n"
    " bool vert=rasterDepth[q+X]>=farZ && rasterDepth[q-X]>=farZ;\n"
    " if(!horiz && !vert)return 0;\n"
    " int2 t=horiz?X:Y;\n"
    " // At a one-pixel stair step, use the actual diagonal as the tangent.\n"
    " if(horiz && vert){\n"
    "  float a=min(lum(scene[q+X+Y].rgb),lum(scene[q-X-Y].rgb));\n"
    "  float b=min(lum(scene[q+X-Y].rgb),lum(scene[q-X+Y].rgb));\n"
    "  t=a<b?X+Y:X-Y;\n"
    " }\n"
    " int2 n=horiz?Y:X;\n"
    " if(!strandTap(q-t,farZ,light) && !strandTap(q+t,farZ,light))return 0;\n"
    " if(max(weapon[q+n].a,weapon[q-n].a)>0)return 0;\n"
    " float3 left=scene[q-n].rgb,right=scene[q+n].rgb;\n"
    " if(any(abs(left-right)>.095))return 0;\n"
    " float skyLum=lum((left+right)*.5);\n"
    " float2 dv=velocity[q]-.5*(velocity[q+n]+velocity[q-n]);\n"
    " if(dot(dv,dv)>12 || skyLum-unit<.045)return 0;\n"
    " float cover=saturate(1-abs(dot(float2(p-q)+s*f,float2(-t.y,t.x))));\n"
    " return float2((skyLum-unit)*cover,skyLum);\n"
    "}\n"
    "// A subpixel horizontal rail can alias out for more than two phases.\n"
    "// Only bridge a hole that was actually occupied recently. Require a\n"
    "// continuous support below, parallel segments on BOTH sides, matching\n"
    "// material, depth and motion, and clear sky above and below the rail.\n"
    "bool railEnd(int2 p,int side,float farZ,float support,float light,out float3 ink,out int dist,out int row){\n"
    " int2 y=int2(0,1);\n"
    " ink=0;dist=row=0;\n"
    " [loop]for(int i=2;i<=48;i+=3){\n"
    "  int2 q=p+int2(side*i,0);\n"
    "  if(rasterDepth[q-y]<farZ)q-=y;\n"
    "  else if(rasterDepth[q]>=farZ)q+=y;\n"
    "  if(abs(rasterDepth[q]-support)>.00085 || rasterDepth[q]>=farZ ||\n"
    "     rasterDepth[q-y]<farZ || max(rasterDepth[q+y],rasterDepth[q+2*y])<farZ || weapon[q].a>0)continue;\n"
    "  int2 r=q+int2(side,0);\n"
    "  if(!strandTap(r,farZ,light) || abs(rasterDepth[r]-support)>.00085 ||\n"
    "     rasterDepth[r-y]<farZ || max(rasterDepth[r+y],rasterDepth[r+2*y])<farZ)continue;\n"
    "  float3 a=scene[q].rgb,b=scene[r].rgb;\n"
    "  if(any(abs(a-b)>.14) || light-lum(a)<.05 || length(velocity[q]-velocity[p])>3)continue;\n"
    "  ink=.5*(a+b);dist=i;row=q.y-p.y;return true;\n"
    " }\n"
    " return false;\n"
    "}\n"
    "float3 railRepair(int2 p,float farZ,float light,float3 value,float age){\n"
    " int2 y=int2(0,1),foot=p+6*y;\n"
    " float z=rasterDepth[foot];\n"
    " if(z<farZ-.016 || z>farZ-.00035 || weapon[foot].a>0 ||\n"
    "    rasterDepth[p-y]<farZ || max(rasterDepth[p+y],rasterDepth[p+2*y])<farZ ||\n"
    "    abs(rasterDepth[foot+int2(8,0)]-z)>.0005 || abs(rasterDepth[foot-int2(8,0)]-z)>.0005)return value;\n"
    " // The history of a subpixel line can land one row away as jitter\n"
    " // changes. Use the support's motion for this search, even in a gap.\n"
    " if(age<=.22){\n"
    "  int2 old=int2(p+.5+velocity[foot]+meta[0].xy-jit);\n"
    "  float seen=max(lastCover[old].r,max(lastCover[old-y].r,lastCover[old+y].r));\n"
    "  if(seen<.5 && max(lastCover[old-int2(3,0)].g,lastCover[old+int2(3,0)].g)<.04)return value;\n"
    " }\n"
    " float3 a,b;int l,r,u,v;\n"
    " if(!railEnd(p,-1,farZ,z,light,a,l,u) || !railEnd(p,1,farZ,z,light,b,r,v) ||\n"
    "    abs(u-v)>1 || l+r>64 || any(abs(a-b)>.145))return value;\n"
    " float3 shade=max(0,scene[p].rgb-lerp(a,b,float(l)/(l+r)));\n"
    " float deficit=lum(shade);\n"
    " if(deficit<.05 || deficit>.52)return value;\n"
    " float have=max(0,light-lum(value));\n"
    " return value-shade*saturate(.71*(1-abs(lerp(float(u),float(v),float(l)/(l+r))-k.z))-have/deficit);\n"
    "}\n"
    "// The stored coverage is in unjittered output space. Use the motion\n"
    "// of the surviving twig, not the sky seen through a hole in the twig.\n"
    "float3 priorStroke(int2 p,int2 m,float2 v){\n"
    " float2 q=float2(p)+v;\n"
    " int2 o=int2(floor(q));\n"
    " if(any(o<0) || any(o>=m))return 0;\n"
    " float2 w=frac(q);\n"
    " float3 r0=lastCover[o].gba,r1=lastCover[o+int2(1,0)].gba;\n"
    " float3 r2=lastCover[o+int2(0,1)].gba,r3=lastCover[o+1].gba;\n"
    " float3 prev=lerp(lerp(r0,r1,w.x),lerp(r2,r3,w.x),w.y);\n"
    " prev.z=max(max(r0.z,r1.z),max(r2.z,r3.z));\n"
    " return prev;\n"
    "}\n"
    "static const int2 steps[8]={int2(1,0),int2(-1,0),int2(0,1),int2(0,-1),\n"
    "                            int2(1,1),int2(-1,-1),int2(1,-1),int2(-1,1)};\n"
    "int2 strokeSupport(int2 p,float farZ,float light){\n"
    " [loop]for(int d=1;d<=4;d++){\n"
    "  [loop]for(int i=0;i<8;i++){\n"
    "   int2 q=p+d*steps[i];\n"
    "   if(strandTap(q,farZ,light))return q;\n"
    "  }\n"
    " }\n"
    " // Across a longer gap, only accept a pair of horizontal anchors.\n"
    " int2 l=p,r=p;\n"
    " [loop]for(int j=6;j<=42;j+=6){\n"
    "  int2 s=int2(j,0);\n"
    "  if(strandTap(p-s,farZ,light))l=p-s;\n"
    "  if(strandTap(p+s,farZ,light))r=p+s;\n"
    "  if(l.x<p.x && r.x>p.x)return l;\n"
    " }\n"
    " return p;\n"
    "}\n"
    "// Distant, alpha-tested branches can alternate between black pinpoints\n"
    "// and clear sky. Share contrast with the last exposure only at sparse\n"
    "// tips. An uninterrupted wire keeps its original subpixel profile.\n"
    "bool twigTip(int2 p,float z,float farZ,float2 v){\n"
    " float band=tipBand();\n"
    " if(z>=farZ || z<farZ-band)return false;\n"
    " float tolerance=min(.107*band,.30*(farZ-z));\n"
    " int sky=0;bool neighbor=false;\n"
    " [unroll]for(int i=0;i<8;i++){\n"
    "  int2 d=steps[i],q=p+d;\n"
    "  float a=rasterDepth[q],b=rasterDepth[p+2*d];\n"
    "  if(a>=farZ){\n"
    "   if(weapon[q].a>0 || length(v-velocity[q])>3)return false;\n"
    "   sky++;\n"
    "  }else if(!(i&1) && rasterDepth[p-d]<farZ && b<farZ && rasterDepth[p-2*d]<farZ)return false;\n"
    "  neighbor=neighbor || abs(a-z)<tolerance || abs(b-z)<tolerance;\n"
    " }\n"
    " return sky>=4 && neighbor;\n"
    "}\n"
    "float3 strands(int2 p,int2 m,float2 mv,float3 value,float3 aa,float age,float light,\n"
    "               float4 taps,int2 s,float2 f,uint label){\n"
    " float farZ=(meta[1].y>=.995?meta[1].y:1)-2./16777215.;\n"
    " float3 outData=0;\n"
    " float z=rasterDepth[p];\n"
    " [branch]if(light>.65 && all(p>=3) && all(p<=m-3) && weapon[p].a<=0 &&\n"
    "            (label&7)!=7 && !(label&96) && dot(mv,mv)<4096 && z>farZ-max(.028,tipBand())){\n"
    "  float darkest=min(min(taps.x,taps.y),min(taps.z,taps.w));\n"
    "  float2 observed=0;\n"
    "  [branch]if(light-darkest>.044)observed=strandMeasure(p,s,f,farZ,light,taps);\n"
    "  bool continuous=k.w>=3 && meta[0].z>0;\n"
    "  bool tip=false;\n"
    "  [branch]if(z<farZ && light-taps.x>.04)tip=twigTip(p,z,farZ,mv);\n"
    "  [branch]if(observed.x>.004){\n"
    "   // Spend only missing coverage. A correctly resolved wire takes priority.\n"
    "   outData=float3(observed.x,0,observed.y);\n"
    "   float lack=observed.x-max(0,observed.y-lum(aa));\n"
    "   float need=max(0,observed.x-(observed.y-lum(value)));\n"
    "   float absent=smoothstep(.39,.82,need/max(.01,observed.x));\n"
    "   value-=min(.34,need)*.76*smoothstep(.012,.068,lack)*absent;\n"
    "  }\n"
    "  [branch]if(tip){\n"
    "   float ink=max(0,light-lum(value));\n"
    "   outData=float3(ink,0,light);\n"
    "   if(continuous && ink>.02){\n"
    "    float3 last=priorStroke(p,m,mv);\n"
    "    float target=abs(last.z-light)<.075?last.x:0;\n"
    "    value+=clamp(.45*(ink-target),-.035,.15);\n"
    "   }\n"
    "  }else if(continuous && observed.x<=.004 && light-taps.x<.032 && z>=farZ){\n"
    "   if(rasterDepth[p+int2(0,6)]<farZ)value=railRepair(p,farZ,light,value,age);\n"
    "   float3 prev=priorStroke(p,m,mv);\n"
    "   [branch]if(prev.x+prev.y>.008 || (age>.75 && light-darkest>.04)){\n"
    "    int2 q=strokeSupport(p,farZ,light);\n"
    "    if(any(q!=p) && length(velocity[q]-mv)<3.5){\n"
    "     prev=priorStroke(p,m,velocity[q]);\n"
    "     bool distant=rasterDepth[q]>farZ-tipBand();\n"
    "     float amount=distant?max(prev.x*.45,prev.y*.27):max(prev.x*.74,prev.y*.48);\n"
    "     if(amount>.009 && abs(prev.z-light)<.075){\n"
    "      outData=float3(0,prev.x,light);\n"
    "      float need=max(0,amount-max(0,light-lum(value)));\n"
    "      value-=min(distant?.16:.24,need)*(1-smoothstep(.02,.075,abs(prev.z-light)));\n"
    "     }\n"
    "    }\n"
    "   }\n"
    "  }\n"
    " }\n"
    " nextCover[p]=float4(age,outData);\n"
    " return value;\n"
    "}\n"
    "\n"
    // Depth gating uses the reprojected distance, not raw z differences.
    // A passenger can uncover a wall even if both occupy the near viewport.
    "float3 interiorColor(int2 p,int2 m,float3 sharpened,bool solved){\n"
    "  int2 s=int2(k.y<0?-1:1,k.z<0?-1:1); float2 f=abs(k.yz);\n"
    "  float3 c=raw(p,m),x=raw(p+int2(s.x,0),m),y=raw(p+int2(0,s.y),m),xy=raw(p+s,m);\n"
    "  float3 center=lerp(lerp(c,x,f.x),lerp(y,xy,f.x),f.y);\n"
    // On near surfaces sky coverage and stroke channels stay zero. The
    // remaining byte records unjittered input luminance, zero for no data.
    // Never accumulate previous RGB or feed reconstructed values back.
    "  float light=lum(center);\n"
    "  if(k.w>=2)nextCover[p]=float4(0,0,0,(1+254*light)/255.);\n"
    "  if(!solved || k.w<2)return center;\n"
    "  float d=(.010-rasterDepth[p])*10000.;\n"
    "  float2 ray=(p+.5-jit-.5*dims)*float2(1,-1)/(.5*dims.x*max(meta[3].x,.3));\n"
    "  float w=dot(cabinPose[int2(3,0)],float4(ray,1,d));\n"
    "  float2 q=p+.5-jit+velocity[p]+meta[0].xy;\n"
    "  if(any(q<0)||any(q>=dims)||w<.2)return center;\n"
    "  float seen=visiblePart(lastInterior,q,w,d);\n"
    "  if(seen<=.08)return center;\n"
    "  float3 lo=min(min(c,x),min(y,xy)),hi=max(max(c,x),max(y,xy));\n"
    "  float3 u=raw(p-int2(s.x,0),m),v=raw(p-int2(0,s.y),m);\n"
    "  float3 a=raw(p-s,m),b=raw(p+int2(s.x,-s.y),m),h=raw(p+int2(-s.x,s.y),m);\n"
    "  lo=min(lo,min(min(u,v),min(a,min(b,h)))); hi=max(hi,max(max(u,v),max(a,max(b,h))));\n"
    "  float3 limit=.007+.035*(hi-lo);\n"
    "  float3 value=clamp(sharpened,lo-limit,hi+limit);\n"
    "  float keep=smoothstep(.08,.9,seen);\n"
    // A moving highlight, shadow or sleeve can change color without a
    // meaningful depth step. Reject a trail only on the old side of the
    // current value and outside the current subpixel footprint's spread.
    "  float err=lum(value)-light;\n"
    "  [branch]if(k.w>=3 && abs(err)>.012){\n"
    "    float4 last=lastCover[int2(p+.5+velocity[p])];\n"
    "    float past=(last.a*255.-1)/254.;\n"
    "    float4 dev=float4(lum(c),lum(x),lum(y),lum(xy))-light;\n"
    "    dev*=dev;\n"
    "    float sigma=sqrt(lerp(lerp(dev.x,dev.y,f.x),lerp(dev.z,dev.w,f.x),f.y));\n"
    "    float oldSide=(past-light)*sign(err);\n"
    "    if(last.a>0 && all(last.rgb==0))\n"
    "      keep*=1-smoothstep(.030,.115,oldSide-sigma)*smoothstep(.012,.060,abs(err)-1.5*sigma);\n"
    "  }\n"
    "  return lerp(center,value,keep);\n"
    "}\n"
    "float3 recover(int2 p, int2 m, float3 aa, float3 sharpened) {\n"
    "  int2 s = int2(k.y < 0 ? -1 : 1, k.z < 0 ? -1 : 1); float2 f = abs(k.yz);\n"
    "  float3 c = raw(p,m), x = raw(p+int2(s.x,0),m), y = raw(p+int2(0,s.y),m), xy = raw(p+s,m);\n"
    "  float3 u = raw(p-int2(s.x,0),m), v = raw(p-int2(0,s.y),m);\n"
    // A complete 3x3 footprint keeps the bounds independent of the jitter quadrant.
    "  float3 a = raw(p-s,m), b = raw(p+int2(s.x,-s.y),m), h = raw(p+int2(-s.x,s.y),m);\n"
    "  float3 lo = min(min(c,xy),min(min(x,y),min(u,v))); lo = min(lo,min(a,min(b,h)));\n"
    "  float3 hi = max(max(c,xy),max(max(x,y),max(u,v))); hi = max(hi,max(a,max(b,h)));\n"
    "  float4 phase=phaseBias[(p>>1)&3];\n"
    "  if(phase.w>0 && weapon[p].a<=0){\n"
    "    float level=lum(c)/max(.001,phase.w);\n"
    "    float match=smoothstep(.32,.90,level)*(1-smoothstep(1.35,2.,level));\n"
    "    float3 bias=phase.rgb*match*(1-smoothstep(.035,.14,lum(hi-lo)));\n"
    "    aa=saturate(aa-bias);sharpened-=bias;\n"
    "  }\n"
    // Constrain unsupported colors to the nearest valid color. In a smooth bright
    // region, remove even faint afterimages without redrawing the silhouette.
    "  float3 bounded = clamp(aa,lo,hi), miss = abs(aa-bounded);\n"
    "  float bright = smoothstep(.78,.97,lum(hi));\n"
    "  float glare = bright*(1-smoothstep(.04,.20,lum(hi-lo)));\n"
    "  float stale = smoothstep(.012,lerp(.075,.032,glare),max(miss.r,max(miss.g,miss.b)));\n"
    "  float3 base = lerp(lerp(sharpened,aa,bright),bounded,stale);\n"
    // A dark echo one pixel outside the output-size silhouette can survive
    // neighborhood clipping because the real weapon is still in the 3x3 box.
    // Require a bright center with three bright neighbors and no glass coverage.
    "  if (lum(c) > .72 && lum(c-aa) > .04 && weapon[p].a == 0) {\n"
    "    float edge = max(max(weapon[p+int2(1,0)].a,weapon[p-int2(1,0)].a),max(weapon[p+int2(0,1)].a,weapon[p-int2(0,1)].a));\n"
    "    float4 ls = float4(lum(x),lum(y),lum(u),lum(v));\n"
    "    float support = dot(smoothstep(.62,.80,ls),float4(1,1,1,1));\n"
    "    if (edge > 1) base = lerp(base,c,smoothstep(2,3,support)*smoothstep(.04,.28,lum(c-aa))*smoothstep(.72,.88,lum(c)));\n"
    "  }\n"
    // Recover only missing lines/points. When DLAA already resolved some
    // contrast, preserve its subpixel coverage instead of painting over it.
    "  float2 d = float2(lum(c-x),lum(c-y)), e = float2(lum(c-u),lum(c-v));\n"
    "  float2 ridge = max(min(d,e),min(-d,-e));\n"
    "  float detail = smoothstep(.055,.22,max(ridge.x,ridge.y));\n"
    // Integrate the missing feature over a pixel with a quadratic B-spline.
    // This limits changes in apparent thickness across Halton phases.
    "  float2 mid = .75-f*f, pos = .5*(.5+f)*(.5+f), neg = 1-mid-pos;\n"
    "  float3 cur = (c*mid.x+x*pos.x+u*neg.x)*mid.y + (y*mid.x+xy*pos.x+h*neg.x)*pos.y\n"
    "             + (v*mid.x+b*pos.x+a*neg.x)*neg.y;\n"
    "  float diff = lum(cur-aa);\n"
    "  float2 pair = float2(lum(x+u),lum(y+v))*.5;\n"
    "  float bg = ridge.x > ridge.y ? pair.x : pair.y;\n"
    "  float coverage = (lum(aa)-bg)*sign(lum(c)-bg)/max(.055,abs(lum(c)-bg));\n"
    "  float missing = 1-smoothstep(.02,.25,coverage);\n"
    "  float spot = smoothstep(.055,.22,min(ridge.x,ridge.y));\n"
    "  float weight = (.65+.08*spot)*detail*missing*smoothstep(.035,.18,abs(diff))*(1-bright);\n"
    // A subpixel mast against sky was explicitly excluded by (1-bright).
    // Require a continuing line, weak reconstructed contrast and a quiet
    // motion field. A lone glint or a moving silhouette is insufficient.
    "  float2 mv = velocity[p];\n"
    "  if(bright>0 && detail>0 && missing>0 && lum(c)<bg && weapon[p].a==0){\n"
    "    float2 ends=ridge.x>ridge.y?float2(lum(y),lum(v)):float2(lum(x),lum(u));\n"
    "    float2 contrast=(bg-ends)*sign(bg-lum(c));\n"
    "    float continuity=smoothstep(.06,.22,min(contrast.x,contrast.y));\n"
    // A one-pixel diagonal wire continues through opposite corners.
    // Require contrast on both sides so ordinary edges stay antialiased.
    "    float diag=min(max(lum(a),lum(xy)),max(lum(b),lum(h)));\n"
    "    if(min(ridge.x,ridge.y)>.15 && lum(c)<bg)continuity=max(continuity,smoothstep(.12,.35,bg-diag));\n"
    "    weight+=.54*bright*continuity*detail*missing*smoothstep(.035,.18,abs(diff))*(1-smoothstep(64,576,dot(mv,mv))); }\n"
    "  float3 result = lerp(base,cur,weight);\n"
    // A 3x3 color box can admit a trail on either side of a moving edge.
    // Only reduce temporal weight when a fast vector and a motion boundary
    // coincide with a large current-frame discrepancy. Preserve uniform pans.
    // Transparent blades leave faint bands inside their swept area even
    // where adjacent vectors agree. Require extreme speed and smooth input.
    "  if(dot(mv,mv)>65536 && weapon[p].a==0){\n"
    "    float flat=1-smoothstep(.025,.12,lum(hi-lo));\n"
    "    result=lerp(result,cur,.85*flat*smoothstep(.008,.045,abs(diff))); }\n"
    "  if (abs(diff) > .05 && weapon[p].a == 0) {\n"
    "    float2 dl = velocity[max(p-int2(1,0),0)] - mv, dr = velocity[min(p+int2(1,0),m)] - mv;\n"
    "    float2 du = velocity[max(p-int2(0,1),0)] - mv, dd = velocity[min(p+int2(0,1),m)] - mv;\n"
    "    float split = max(max(dot(dl,dl),dot(dr,dr)),max(dot(du,du),dot(dd,dd)));\n"
    "    float reactive = smoothstep(9,225,split)*smoothstep(.05,.24,abs(diff));\n"
    // The captured rotor crossed a nearly stationary sky with a 1000 px
    // velocity discontinuity. Tighten only the disagreeing boundary pixels.
    "    float extreme = smoothstep(16384,147456,split);\n"
    "    result = lerp(result,lerp(cur,c,.25+.2*extreme*(1-smoothstep(.1,.45,max(f.x,f.y)))),(.81+.16*extreme)*reactive); }\n"
    // Trim the two most extreme values per channel to avoid injecting
    // isolated grain into freshly uncovered sky.
    "  float nextAge;result=revealed(p,m,mv,result,(c+x+y+xy+u+v+a+b+h-lo-hi)/7,hi-lo,nextAge);\n"
    "  // A color box cannot reject a dark echo when both sides of the edge\n"
    "  // are in the 3x3 footprint. At a measured occlusion, reveal or rotor,\n"
    "  // use the current exposure only when both spatial estimates disagree\n"
    "  // with the reconstruction in the same direction. Retain subpixel AA\n"
    "  // for intermediate edge coverage, thin lines and the weapon.\n"
    "  uint label=uint(round(tracked[p]*255));\n"
    "  if(((label&7)==7 || (label&48)) && weapon[p].a<=0){\n"
    "    float3 now=lerp(lerp(c,x,f.x),lerp(y,xy,f.x),f.y);\n"
    "    float a0=lum(now-aa),a1=lum(cur-aa);\n"
    "    float evidence=min(abs(a0),abs(a1));\n"
    "    float trust=a0*a1>0?smoothstep(.045,.21,evidence):0;\n"
    "    if((label&48) && meta[2].x<2 && (label&7)==0){\n"
    "        // A uniform and the ground can have the same luminance. Only\n"
    "        // shorten history where both current filters place the old\n"
    "        // color outside their interval. A single blend preserves hue.\n"
    "        float3 d0=now-aa,d1=cur-aa;\n"
    "        float3 agree=min(abs(d0),abs(d1))*step(.0001,d0*d1);\n"
    "        float color=smoothstep(.055,.205,max(agree.r,max(agree.g,agree.b)));\n"
    "        trust=max(color,a0*a1>0?smoothstep(.027,.155,evidence):0);\n"
    "    }\n"
    "    result=lerp(result,lerp(cur,now,.72),trust*((label&7)==7?.92:.84));\n"
    "    // Under a distant camera, a white highlight over green foliage can\n"
    "    // leave a colored edge with almost no luma difference. Require two\n"
    "    // current estimates to agree per channel before shortening history.\n"
    "    if((label&16) && meta[2].x>=2 && max(hi.r,max(hi.g,hi.b))>.85){\n"
    "        float3 d0=now-aa,d1=cur-aa;\n"
    "        float3 agree=smoothstep(.085,.32,min(abs(d0),abs(d1)))*step(.0001,d0*d1);\n"
    "        float support=max(agree.r,max(agree.g,agree.b));\n"
    "        // A shared weight keeps the hue of the visible surface.\n"
    "        result=lerp(result,lerp(cur,now,.64),.76*support);\n"
    "    }\n"
    "  }\n"
    // Independent RGB extrema can preserve a saturated trail on a neutral
    // wall. Limit channel differences only if the input itself is neutral.
    // Reuse the jitter-oriented taps. Pose, reveal and rotor labels take priority.
    "  [branch]if(k.w>=2 && bright>0 && lum(hi-lo)>.25 && weapon[p].a<=0 && !(label&0x37)){\n"
    "    float2 horiz=float2(lum(x),lum(u)),vert=float2(lum(y),lum(v));\n"
    "    result=filament(p,m,aa,result,k.yz,lum(c),float4(s.x>0?horiz:horiz.yx,s.y>0?vert:vert.yx)); }\n"
    "  [branch]if(k.w>=2)result=strands(p,m,mv,result,aa,nextAge,lum(hi),float4(lum(c),lum(x),lum(y),lum(xy)),s,f,label);\n"
    "  float3 chroma = max(abs(c-c.gbr),max(abs(hi-hi.gbr),abs(lo-lo.gbr)));\n"
    "  float neutral = 1-smoothstep(.015,.06,max(chroma.x,max(chroma.y,chroma.z)));\n"
    "  float tint = abs((result.r-result.b)-(cur.r-cur.b));\n"
    "  float3 grey = lum(result)+(cur-lum(cur));\n"
    "  return lerp(result,grey,neutral*smoothstep(.09,.25,tint)*(1-smoothstep(.02,.08,abs(cur.r-cur.b)))); }\n"
    "[numthreads(8, 8, 1)] void cs(uint3 id : SV_DispatchThreadID) {\n"
    "  uint w, h; src.GetDimensions(w, h);\n"
    "  if (id.x >= w || id.y >= h) return;\n"
    "  int2 p = int2(id.xy), m = int2(w - 1, h - 1);\n"
    "  if(k.w<0){int2 n=int2(k.yz);float2 u=(p+.5)*k.yz/float2(w,h)-.5;\n"
    "    int2 a=clamp(int2(floor(u)),0,n-1),b=clamp(int2(floor(u))+1,0,n-1);float2 t=frac(u);\n"
    "    dst[p]=lerp(lerp(scene[a],scene[int2(b.x,a.y)],t.x),lerp(scene[int2(a.x,b.y)],scene[b],t.x),t.y);return;}\n"
    "  float4 e4 = src[p]; float3 result = e4.rgb;\n"
    "  if (k.x > 0) {\n"
    "  float3 b = at(p + int2(0, -1), m), d = at(p + int2(-1, 0), m), f = at(p + int2(1, 0), m), hh = at(p + int2(0, 1), m);\n"
    "  float3 mn4 = min(min(b, d), min(f, hh)), mx4 = max(max(b, d), max(f, hh));\n"
    "  float3 hitMin = min(mn4, e4.rgb) / (4.0 * mx4 + 1e-6), hitMax = (1.0 - max(mx4, e4.rgb)) / (4.0 * mn4 - 4.0 - 1e-6);\n"
    "  float3 lobeRGB = max(-hitMin, hitMax);\n"
    "  float lobe = max(-0.1875, min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0)) * k.x;\n"
    "  result = (lobe * (b + d + f + hh) + e4.rgb) / (4.0 * lobe + 1.0); }\n"
    "  if(k.w>0){\n"
    "    float2 interior=cabinPose[uint2(0,0)].xy;\n"
    "    [branch]if(interior.x>0 && (k.w<2 || rasterDepth[p]<.010001))result=interiorColor(p,m,result,interior.y>0);\n"
    "    else result=recover(p,m,e4.rgb,result);\n"
    "  }\n"
    "  dst[p] = float4(saturate(result), e4.a);\n"
    "}\n";

static const char gl_src[] =
    "Texture2D<float4> cabinPose:register(t8);\n"
    "Texture2D<float4> glow : register(t7);\n"
    "Texture2D<float4> L : register(t0);\n"   // Arma's finished picture, render size (top left)
    "Texture2D<float4> Hr : register(t1);\n"  // the gun at the render size, HDR (the game's jitter)
    "Texture2D<float> Dr : register(t2);\n"   // its depth (1: no gun)
    "Texture2D<float4> Ho : register(t3);\n"  // the gun at the output size, HDR, unjittered
    "Texture2D<float> Do : register(t4);\n"
    "Texture2D<float> Dg : register(t5);\n"   // the game's depth (render size): a redrawn draw the game hides (Arma's sky dome
    "Texture2D<float4> F : register(t6);\n"   // under a near-plane projection) is not the gun. F: Arma's picture as DLSS got it (the glass filled out)
    "cbuffer c : register(b0) { float4 k; };\n"   // k: render / output size, jitter
    "float4 vs(uint i : SV_VertexID) : SV_Position { float2 t = float2((i << 1) & 2, i & 2); return float4(t * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
    // the gun's depths (~0.01) are far from the world's (0.9+): a range, not an exact match (in game a step or two apart)
    "bool vis(int2 q) { uint w,h; Dr.GetDimensions(w,h); if(any(uint2(q)>=uint2(w,h)))return false; float z = Dr.Load(int3(q, 0)); return z < 1 && abs(z - Dg.Load(int3(q, 0))) < 0.01 && Hr.Load(int3(q, 0)).a > 0.5; }\n"
    "float lum(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }\n"
    "float4 ps(float4 p : SV_Position) : SV_Target {\n"
    // The cabin already went through reconstruction. Pasting the near
    // redraw here would both erase it and mark the entire scene as UI.
    "  if(cabinPose[uint2(0,0)].x>0)discard;\n"
    "  int2 o=int2(p.xy); float4 hoc=Ho[o];\n"
    "  uint2 extent; glow.GetDimensions(extent.x,extent.y);\n"
    "  if(extent.x && hoc.a<=1){\n"
    "    uint2 dims; L.GetDimensions(dims.x,dims.y);\n"
    "    int2 q=o-int2(dims/2)+int2(extent/2);\n"
    "    if(all(uint2(q)<extent)){\n"
    "      float2 j=k.zw; int2 off=int2(floor(j)); float2 f=frac(j); q+=off;\n"
    "      float4 v=lerp(lerp(glow[q],glow[q+int2(1,0)],f.x),\n"
    "                    lerp(glow[q+int2(0,1)],glow[q+1],f.x),f.y);\n"
    "      if(v.a>0)return v;\n"
    "    }\n"
    "  }\n"
    "  if(hoc.a<=1.0/255)discard;\n"   // the clear glass: DLSS's world
    "  float zo = Do.Load(int3(o, 0));\n"
    "  float2 u = p.xy * k.xy + k.zw - 0.5; int2 i0 = (int2)floor(u); float2 f = u - i0;\n"
    // a scope glass (its reticle lines, a dark rim; alpha up to 1): the output-size redraw laid over by its coverage
    // (premultiplied: the game's own blend), its colour through Arma's colour ratio (finished over HDR) of the visible
    // render-size pixels around. The glass's own part of Arma's colour: the picture minus the world through it (the
    // filled picture x (1 - a)) - over the picture alone the world behind a black line counted as the line's (in game:
    // RHS's reticle white, the sky over ~0). All of it, by its own unjittered coverage (the fill took it out of DLSS's
    // picture; a gate on the fill's jittered pixels nearby switched the reticle's soft edges on and off - in game: flicker)
    // Only its reticle (a thin line over the glass around: alpha over the least in its 9x9 output pixels), by its own
    // coverage over that glass; the smooth glass is DLSS's (as the fill left it in)
    // A glass over the opaque gun (alpha between 1 and 2 around: a sight's glass on its body) is the gun's: all of it
    "  if (hoc.a <= 1 || zo >= 1) {\n"
    "    float ca = saturate(hoc.a), am = ca, ag = ca; bool gb = false;\n"
    "    for (int y = -4; y <= 4; y++) for (int x = -4; x <= 4; x++) { float an = Ho.Load(int3(o + int2(x, y), 0)).a;\n"
    "      am = min(am, saturate(an)); gb = gb || (an > 1.001 && an < 1.999); if (an <= 1.001) ag = min(ag, an); }\n"
    // a plain glass pixel next to one over the gun (RHS's top post: its core the gun's under the glass, 0.71 glass either
    // side the same as the plain glass around; not an opaque line) is the glass, DLSS's: as the gun's its 0.71 of near white went over DLSS's glare -
    // two bright lines with a dark core at the lens's top (in game; native: the post lost in the glare)
    // (the glass along the lens's rim by the scope's body too: over 8 frames as near native as before, no more flicker)
    "    if (gb && ca < 0.999 && ca - ag <= 0.3) discard;\n"
    "    if (gb) am = 0; else if (ca - am <= 0.3) discard;\n"
    "    float t = gb ? ca : saturate((ca - am) / max(1 - am, 1e-3));\n"
    // the line's colour: Arma's line pixels minus the world through them (the fill's) - its own finished colour times its
    // coverage - over that coverage (a ratio to the redraw's own near-black line jumped with the slightest sway: the sky
    // through the line in game). Each tap weighted by how much the line shows in Arma's picture there (it against the
    // world the fill put in): where Arma's render-size line has a gap that frame the tap gave the sky's colour - white
    // strips on the crosshair's arms in game (twice vanilla's flicker); none showing near: the redraw's own colour.
    // A glass over the gun: through the redraw's colour, as the gun's
    "    float3 gl = 0, gh = 0, gw = 0; float gc = 0, ws = 0;\n"
    "    for (int a = -3; a <= 3; a++) for (int b = -3; b <= 3; b++) { int2 q = i0 + int2(b, a); if (!vis(q)) continue;\n"
    "      float4 hq = Hr.Load(int3(q, 0)); float aq = saturate(hq.a); if (!gb && aq - am <= 0.3) continue;\n"
    "      float3 lq = L.Load(int3(q, 0)).rgb, fq = F.Load(int3(q, 0)).rgb, nq = max(lq - fq * (1 - aq), 0);\n"
    "      float wq = abs(lum(lq) - lum(fq)); gl += nq; gh += hq.rgb; gc += aq; gw += wq * nq / max(aq, 1e-3); ws += wq; }\n"
    "    float3 col = gb ? min(hoc.rgb / ca * (gl + 1e-3) / (gh + 1e-3), 1) : lerp(saturate(hoc.rgb / ca), saturate(gw / max(ws,1e-5)), smoothstep(.005,.045,ws));\n"
    "    return float4(col * t, t); }\n"
    "  float dmin = 1;\n"
    "  for (int a = -1; a <= 2; a++) for (int b = -1; b <= 2; b++) { int2 q = i0 + int2(b, a); if (vis(q)) dmin = min(dmin, abs(Dr.Load(int3(q, 0)) - zo)); }\n"
    "  if (dmin >= 1) discard;\n"   // no visible gun pixel near: DLSS's
    "  float tol = dmin * 2 + 2.0 / 16777215;\n"   // the same surface as this output pixel (two gun parts are not mixed)
    // Arma's colour only smoothed: the jittered render-size picture averaged over the footprint (tent, ~2.5 render px, the
    // same surface) - per pixel it shimmered with the jitter (in game: the gun's edges flickered twice native's); the shape
    // and fine detail from the unjittered output-size redraw (its pixel over its own average over the same footprint)
    "  float3 l = 0, h = 0; float w = 0, sx = 0, sy = 0, sxx = 0, sxy = 0, n = 0;\n"
    "  for (int uy = -1; uy <= 2; uy++) for (int ux = -1; ux <= 2; ux++) { int2 q = i0 + int2(ux, uy);\n"
    "    if (!vis(q) || abs(Dr.Load(int3(q, 0)) - zo) > tol) continue;\n"
    "    float3 lq = L.Load(int3(q, 0)).rgb, hq = Hr.Load(int3(q, 0)).rgb;\n"
    "    float x = log(lum(hq) + 1e-3), y = log(lum(lq) + 1e-3); sx += x; sy += y; sxx += x * x; sxy += x * y; n += 1;\n"
    "    float2 dq = abs(float2(q) - u); float wt = max(0, 1.5 - dq.x) * max(0, 1.5 - dq.y) + 1e-4; l += wt * lq; h += wt * hq; w += wt; }\n"
    "  l /= w; h /= w;\n"
    "  float3 hc = Ho.Load(int3(o, 0)).rgb, ha = 0; float na = 0;\n"
    "  [unroll] for (int dy = -2; dy <= 2; dy++) [unroll] for (int dx = -2; dx <= 2; dx++) { float zq = Do.Load(int3(o, 0), int2(dx, dy));\n"
    "    if (zq < 1 && abs(zq - zo) <= tol) { float wt = (3 - abs(dy)) * (3 - abs(dx)); ha += wt * Ho.Load(int3(o, 0), int2(dx, dy)).rgb; na += wt; } }\n"
    "  ha /= na;\n"
    "  float vx = sxx / n - (sx / n) * (sx / n), g = vx > 1e-4 ? clamp((sxy / n - (sx / n) * (sy / n)) / vx, 0, 1) : 1;\n"
    "  float3 r = clamp((hc + 1e-3) / (ha + 1e-3), 0.25, 4);\n"
    // the output-size redraw is trusted only where it agrees with the render-size one around this pixel: a shader that
    // reads one of Arma's screen-size buffers by pixel position reads the wrong place at the output size (in game: the
    // grass from the screen's lower right printed on the gun)
    "  float agree = saturate(1 - abs(log((lum(ha) + 1e-3) / (lum(h) + 1e-3))) / 0.2); r = lerp(1, r, agree);\n"
    // In clipped glare the final picture no longer has the contrast of the
    // untonemapped redraw. Do not stamp dark detail back into blown highlights.
    "  g *= 1 - smoothstep(0.80, 0.98, lum(l));\n"
    "  return float4(saturate(l * pow(r, g)), 1); }\n";

static const char gli_src[] =   // a scope glass's opaque part (render size: the layer's alpha 0.5..1, visible) filled from
    CABIN_VISIBILITY
    "Texture2D<float4> I : register(t0);\n"   // the nearest pixels without it (rings of 1-4) in the HUD-less input: DLSS / FSR
    "Texture2D<float4> Hr : register(t1);\n"  // must not keep a reticle line in its history (in game: a trail); the layer
    "Texture2D<float> Dr : register(t2);\n"   // lays it back over their output
    "Texture2D<float> Dg : register(t3);\n"
    "Texture2D<float4> W1 : register(t4);\n"   // the lens over white / black (render size): its reticle where little world shows
    "Texture2D<float4> W0 : register(t5);\n"
    "RWTexture2D<float4> O : register(u0);\n"
    // AMD FSR's reactive mask (shared with the helper): 0.9 over a see-through scope glass and its reticle - FSR then
    // trusts this frame there instead of its history (DLSS has no such input on its current models: under DLSS the
    // lens's picture, moving with the rifle's sway, swam). k.z: written (FSR upscaling)
    "RWTexture2D<float> RM : register(u1);\n"
    "cbuffer c : register(b0) { float4 k; };\n"   // xy: the render size
    "float wgt(int2 q) { float4 a = W1.Load(int3(q, 0)); if (a.a <= 0.01) return -1; return dot(a.rgb - W0.Load(int3(q, 0)).rgb, float3(0.2126, 0.7152, 0.0722)); }\n"
    "bool ret(int2 q) { float w = wgt(q); if (w < -0.5) return false; float wr = 0;\n"
    "  for (int a = -3; a <= 3; a++) for (int b = -3; b <= 3; b++) wr = max(wr, wgt(q + int2(b, a)));\n"
    "  return wr > 1e-3 && w < 0.5 * wr; }\n"
    "bool seen(int2 q) { if(any(uint2(q)>=(uint2)k.xy))return false; float z = Dr.Load(int3(q, 0)); return z < 1 && abs(z - Dg.Load(int3(q, 0))) < 0.01; }\n"
    // a glass's reticle: a thin line standing out of the glass around it (its alpha over the least in its 7x7 by more
    // than 0.3) - the smooth glass (RHS 3D's eyepiece: a picture of the world over the whole lens, its rim near opaque)
    // stays in what DLSS gets, with the world's motion (taken out and laid back, the 4K redraw scrambled its picture at the
    // lens's edge and unblending it washed the middle out grey)
    // (a glass over the opaque gun - alpha between 1 and 2 around - is the gun's: its opaque part filled, as before)
    "bool glass(int2 q) { bool mask=false; float a = Hr.Load(int3(q, 0)).a; if (a > 0.3 && a <= 1 && seen(q)) { float m = 1; bool gb = false;\n"
    "    for (int y = -3; y <= 3; y++) for (int x = -3; x <= 3; x++) { float an = Hr.Load(int3(q + int2(x, y), 0)).a;\n"
    "      m = min(m, saturate(an)); gb = gb || (an > 1.001 && an < 1.999); }\n"
    "    mask=gb ? a > 0.5 : a - m > 0.3; }\n"
    "  if(!mask)mask=ret(q);return mask; }\n"
    "float4 world(int2 q) { return I.Load(int3(q, 0)); }\n"
    // The opaque silhouette otherwise appears twice, in the temporal input
    // and again in the unjittered overlay. Extend smooth distant sky only
    // under pixels that the final redraw covers, keeping the original for it.
    "Texture2D<float4> gunOut : register(t6);\n"
    "Texture2D<float> depthOut : register(t7);\n"
    "Texture2D<float4> before : register(t8);\n"
    "Texture2D<float> beforeZ : register(t9);\n"
    "Texture2D<float4> priorGun : register(t10);\n"
    "Texture2D<float4> handField : register(t11);\n"
    "Texture2D<float> lastSurface : register(t12);\n"
    "Texture2D<float4> cabinPose : register(t13);\n"
    "RWTexture2D<float> worldZ : register(u2);\n"
    "RWTexture2D<float2> worldMV : register(u3);\n"
    "cbuffer Camera : register(b1) { row_major float4x4 rp; row_major float4x4 pad; float2 size; float2 jitter; };\n"
    // Anchor the earlier scene to nearby post-processed color from the
    // same depth layer. Avoid extrapolating across a material discontinuity.
    WORLD_DEPTH_HLSL
    HAND_GATHER_HLSL("Dg")
    "bool separate(int2 p, out float3 rgb) {\n"
    "  rgb=0; float z=beforeZ[p]; if (!(z>.5 && z<=1)) return false;\n"
    "  float4 hdr=before[p]; float3 pre=hdr.rgb; bool sky=z>=.99999;\n"
    // Arma's depth prepass can leave a constant clear color under the weapon.
    "  bool hole=hdr.a==.5 && pre.r>1;\n"
    "  if (!sky && (!all(pre>=0) || !any(pre>.0001))) return false;\n"
    "  float2 cur=p+.5-jitter, ndc=cur/size*float2(2,-2)+float2(-1,1);\n"
    "  float projected=clipDepth(z,pad[1].xy);float4 prev=mul(rp,float4(ndc,projected,1)); if (!(prev.w>1e-6)) return false;\n"
    "  float2 mv=(prev.xy/prev.w-ndc)*float2(.5,-.5)*size; if (!all(abs(mv)<=size)) return false;\n"
    "  const int2 dir[4]={int2(1,0),int2(-1,0),int2(0,1),int2(0,-1)};\n"
    "  bool found=false; [loop] for (int r=2; !found && r<=(sky?128:32); r*=2) {\n"
    "    [loop] for (int i=0;!found && i<4;i++) {\n"
    "      int2 q=p+r*dir[i]; if (any(q<0)||any(q>=int2(size))||Hr[q].a>.001||gunOut[q].a>.001) continue;\n"
    // A depth-only weapon prepass can have no color attachment. A pair of
    // exposed sky samples is sufficient, even at dusk. Supply all three inputs.
    "      if (sky) {\n"
    "        int2 t=q+dir[i]*2; if (any(t<0)||any(t>=int2(size))) continue;\n"
    "        if (min(min(beforeZ[q],beforeZ[t]),min(Dg[q],Dg[t]))<.99999 || max(Hr[t].a,gunOut[t].a)>.001) continue;\n"
    "        float3 a=world(q).rgb,b=world(t).rgb; if (any(abs(a-b)>.035)) continue;\n"
    "        rgb=(a+b)*.5; found=true; continue;\n"
    "      }\n"
    "      float tol=max(.00002,(1-projected)*.06);\n"
    "      if (abs(beforeZ[q]-z)>tol || abs(Dg[q]-z)>tol) continue;\n"
    "      if (hole) {\n"
    "        int2 t=q+2*dir[i]; if(r>16 || any(t<0) || any(t>=int2(size))) continue;\n"
    "        if(max(Hr[t].a,gunOut[t].a)>.001 || abs(Dg[t]-z)>tol || abs(beforeZ[t]-z)>tol) continue;\n"
    "        float3 a=world(q).rgb,b=world(t).rgb; if(any(abs(a-b)>.045)) continue;\n"
    "        rgb=(a+b)*.5; found=true; continue;\n"
    "      }\n"
    "      float3 ref=before[q].rgb, gain=(pre+.001)/(ref+.001);\n"
    "      if (!all(gain>.72) || !all(gain<1.38)) continue;\n"
    "      rgb=saturate(world(q).rgb*sqrt(gain)); found=true; continue;\n"
    "    } } if(found){worldZ[p]=projected;worldMV[p]=mv;}\n"
    "  return found; }\n"
    // the reticle with its outline (RHS's: a black line between white pixels): what lies within 2 px of it - filled from
    // only the line, its white outline was the fill's source: DLSS got a white crosshair, showing through wherever our
    // line was thin or missed a frame (the probe: DLSS's own output white on the crosshair in every frame)
    // k.w, the outline (scope_fill.txt, live): 0 within 2 px; 1 within 1 px and the 2nd only where it is a halo (brighter
    // than the pixel past it - RHS's ladder: bars 3-5 px apart, the 2 px outline filled the whole ladder, the target behind
    // it smeared from 6 px away); 2 the lines alone
    "bool halo(int2 q, int2 f) { return dot(I.Load(int3(q, 0)).rgb, float3(0.2126, 0.7152, 0.0722)) > dot(I.Load(int3(f, 0)).rgb, float3(0.2126, 0.7152, 0.0722)) * 1.15 + 0.005; }\n"
    "bool near(int2 q) { bool marked=glass(q); if (marked || k.w>=1.5) return marked;\n"
    "  for (int i = 0; i < 4; i++) { int2 e = i == 0 ? int2(1, 0) : i == 1 ? int2(-1, 0) : i == 2 ? int2(0, 1) : int2(0, -1);\n"
    "    if (glass(q + e)) return true;\n"
    "    if (k.w < 0.5 ? glass(q + 2 * e) : glass(q + 2 * e) && halo(q, q - e)) return true; }\n"
    "  return false; }\n"
    // Match unjittered redraws, never the scene or HUD. Each lane tests
    // one displacement, with a small preference for a stationary weapon.
    "groupshared uint best, fine;\n"
    "float feature(float4 s) { float y=dot(abs(s.rgb),float3(.213,.715,.072)); return s.a<1.999 ? -1 : y/(.06+y); }\n"
    "int2 localStep(uint i){return int2(i%7,i/7)-3;}\n"
    // Preserve the horizontal range. Probe vertical and diagonal steps in a second wave.
    // Penalize distance and require prior opaque coverage at the match.
    "int2 offsetFor(uint i){\n"
    "  if(i>=75){uint j=i-75;int d=6*(1+int(j/4));return int2((j&1)?d:-d,(j&2)?d:-d);}\n"
    "  if(i>=63)return int2(0,((i&1)?6:-6)*(1+int((i-63)/2)));\n"
    "  int stepX=min(48,6*(1+int((i-49u)>>1u)));\n"
    "  return i<49 ? localStep(i) : int2((i&1)?stepX:-stepX,0);}\n"
    "uint score(int2 center,int2 delta,uint lane){\n"
    "  if(priorGun[center+delta].a<1.999)return 0xffffffff;\n"
    "  float err=.005*(abs(delta.x)+abs(delta.y));\n"
    "  [unroll] for(int i=-1;i<=1;i++) [unroll] for(int j=-1;j<=1;j++) {\n"
    "    int2 q=center+int2(i,j)*3;\n"
    "    err+=min(.25,abs(feature(gunOut[q])-feature(priorGun[q+delta]))); }\n"
    "  return err<.45 ? (((uint)(err*65536)<<7)|lane) : 0xffffffff; }\n"
    "void fillPixel(uint3 id,uint win,int2 move){\n"
    "  if (id.x >= (uint)k.x || id.y >= (uint)k.y) return;\n"
    "  float4 c = world(int2(id.xy));\n"
    "  int2 p=int2(id.xy);\n"
    "  float2 cabin=cabinPose[uint2(0,0)].xy;\n"
    "  [branch]if(cabin.x>0){\n"
    "    O[p]=c;\n"
    "    float d=(.010-Dg[p])*10000.;\n"
    "    if(d<=0 || d>=12.){\n"
    // Keep motion through a window, remapping only the exterior's clip
    // range to the stable near plane supplied to the helper.
    "      if(pad[3].w>0 && Dg[p]>=pad[1].x && pad[2].x>.001){\n"
    "        float z=clipDepth(Dg[p],pad[1].xy); worldZ[p]=saturate(1-(1-z)*.07/pad[2].x); }\n"
    "      return;\n"
    "    }\n"
    "    worldZ[p]=clamp(1.00007-.0700049*d,.01,.9999);\n"
    "    float2 xy=p+.5-jitter;\n"
    "    float2 ray=(xy-.5*size)*float2(1,-1)/(.5*size.x*max(pad[3].x,.3));\n"
    "    float4 v=float4(ray,1,d);\n"
    "    float3 s=float3(dot(cabinPose[int2(1,0)],v),dot(cabinPose[int2(2,0)],v),dot(cabinPose[int2(3,0)],v));\n"
    "    float2 q=.5*size+s.xy/max(.08,s.z)*float2(1,-1)*(.5*size.x*pad[3].y);\n"
    "    float2 motion=q-xy;\n"
    "    bool good=cabin.y>0 && s.z>.2 && all(abs(motion)<size);\n"
    "    worldMV[p]=good?motion:0;\n"
    "    if(k.z>0){\n"
    "      q+=pad[0].xy;\n"
    "      float seen=good && all(q>=0) && all(q<size)?visiblePart(lastSurface,q,s.z,d):0;\n"
    "      if(seen<.9)RM[p]=.9*(1-smoothstep(.08,.9,seen));\n"
    "    }\n"
    "    return;\n"
    "  }\n"
    // In Arma the camera pass can see the weapon's compressed depth as
    // nearby scenery. Never leave that vector on confirmed opaque coverage.
    "  bool solid=Hr[p].a>=1.999 && Dg[p]<.05 && size.x>0 && wgt(p)<0;\n"
    "  if(solid) {\n"
    "    int2 v=move;\n"
    // Reject a block's displacement on a newly revealed opaque optic
    // pixel when its own prior sample does not match the redraw.
    "    if(win==127 || gunOut[p].a<1.999 || priorGun[p+v].a<1.999 ||\n"
    "       abs(feature(gunOut[p])-feature(priorGun[p+v]))>.22) v=0;\n"
    "    float2 estimated=geometry(p,Dg[p]);\n"
    "    bool lowSignal=feature(gunOut[p])<.055;\n"
    "    worldMV[p]=(all(v==0)||lowSignal)&&any(estimated!=0)?estimated:float2(v);\n"
    "  }else if(size.x>0 && inHand(Dg[p],pad[1].xy) && wgt(p)<0 &&\n"
    "           (Hr[p].a<=.004 || Hr[p].a>1)){\n"
    "    float2 estimated=geometry(p,Dg[p]);if(any(estimated!=0))worldMV[p]=estimated; }\n"
    "  if (gunOut[p].a >= 1.999 && Hr[p].a >= 1.999 && (solid || (depthOut[p]<1 && seen(p) && wgt(p)<0))) {\n"
    "    float3 rgb; if (separate(p,rgb)) { O[p]=float4(rgb,c.a); return; }\n"
    "    O[p]=c; return; }\n"
    "  bool nr = near(int2(id.xy));\n"
    "  if (k.z > 0) { float a = Hr.Load(int3(id.xy, 0)).a; if (nr || (a > 0.004 && a <= 1 && seen(int2(id.xy)))) RM[id.xy] = 0.9; }\n"
    "  if (nr) { float4 s = 0; float n = 0;\n"
    "    for (int r = 1; r <= 6 && n == 0; r++) for (int dy = -r; dy <= r; dy++) for (int dx = -r; dx <= r; dx++) {\n"
    "      int2 q = int2(id.xy) + int2(dx, dy);\n"
    "      if (max(abs(dx), abs(dy)) != r || q.x < 0 || q.y < 0 || q.x >= (int)k.x || q.y >= (int)k.y || near(q)) continue;\n"
    "      s += world(q); n += 1; }\n"
    "    if (n > 0) c = s / n; }\n"
    "  O[id.xy] = c; }\n"
    "[numthreads(8, 8, 1)] void cs(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex) {\n"
    "  int2 center=int2(id.xy/8)*8+4;\n"
    "  if(lane==0){best=0xffffffff;fine=0xffffffff;} GroupMemoryBarrierWithGroupSync();\n"
    "  if(lane<63 && cabinPose[uint2(0,0)].x==0 && gunOut[center].a>=1.999) {\n"
    "    uint cost=score(center,offsetFor(lane),lane);\n"
    "    if(lane<28)cost=min(cost,score(center,offsetFor(lane+63),lane+63));\n"
    "    if(cost!=0xffffffff)InterlockedMin(best,cost);\n"
    "  } GroupMemoryBarrierWithGroupSync();\n"
    "  uint win=best&127; int2 move=offsetFor(win);\n"
    "  if(win>=49 && win<91 && lane<49){\n"
    "    uint cost=score(center,move+localStep(lane),lane); if(cost!=0xffffffff)InterlockedMin(fine,cost);\n"
    "  } GroupMemoryBarrierWithGroupSync();\n"
    "  if(fine!=0xffffffff)move+=localStep(fine&63);\n"
    "  fillPixel(id,win,move); }\n"
    "[numthreads(8,8,1)] void singleFrame(uint3 id:SV_DispatchThreadID){fillPixel(id,127,0);}\n";

static const char lp_src[] =
    "Texture2D<float4> Ho : register(t0);\n"
    "Texture2D<float4> B : register(t1);\n"
    "Texture2D<float4> cabinPose : register(t2);\n"
    "float4 ps(float4 p : SV_Position) : SV_Target { int2 o = int2(p.xy); float a = Ho.Load(int3(o, 0)).a;\n"
    "  if (a <= 0.004 || a > 1 || cabinPose[uint2(0,0)].x>0) discard; return float4(B.Load(int3(o, 0)).rgb, 1); }\n";

static const char lr_src[] =
    "Texture2D<float4> W1 : register(t0);\n"   // the lens over white (alpha -1: no lens)
    "Texture2D<float4> W0 : register(t1);\n"   // over black
    "float wgt(int2 q) { float4 a = W1.Load(int3(q, 0)); if (a.a <= 0.01) return -1; return dot(a.rgb - W0.Load(int3(q, 0)).rgb, float3(0.2126, 0.7152, 0.0722)); }\n"
    "float4 ps(float4 p : SV_Position) : SV_Target {\n"
    "  int2 o = int2(p.xy); float w = wgt(o); if (w < -0.5) discard;\n"
    "  float wr = 0; for (int a = -4; a <= 4; a++) for (int b = -4; b <= 4; b++) wr = max(wr, wgt(o + int2(b, a)));\n"
    "  if (wr <= 1e-4) discard;\n"
    "  float f = saturate(w / wr); if (f > 0.98) discard;\n"
    "  return float4(f, f, f, 1 - f); }\n";

static const char up_src[] =
    "Texture2D<float> d : register(t0);\n"
    "cbuffer c : register(b1) { float2 sourceSize; float2 inverseOutput; }\n"
    "float4 vs(uint i : SV_VertexID) : SV_Position { float2 t = float2((i << 1) & 2, i & 2); return float4(t * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
    "float ps(float4 p : SV_Position) : SV_Depth { uint2 q=(uint2)min(p.xy * sourceSize * inverseOutput,sourceSize-1);return d.Load(int3(q,0)); }\n";
