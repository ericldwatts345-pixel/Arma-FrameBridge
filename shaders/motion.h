#pragma once
#include "../instance_motion.h"
#include "../world_depth.h"

static const char msdepth_src[]="Texture2DMS<float> Z; RWTexture2D<float> O;"
    "[numthreads(8,8,1)] void cs(uint3 p:SV_DispatchThreadID){uint w,h,n;Z.GetDimensions(w,h,n);"
    "if(p.x>=w||p.y>=h)return;float z=1;for(uint i=0;i<n;i++)z=min(z,Z.Load(p.xy,i));O[p.xy]=z;}";

static const char object_src[] =
    "cbuffer B : register(b0) { float2 jit, dbg; float locked, tol, w_, h_; float4 vpr; float4 jb; row_major float4x4 rp; float4 worldMode; };\n"   // jb.x: the draw's job, -1 none; rp: the camera's reprojection (om_vp_note)
    "ByteAddressBuffer fl : register(t1);\n"
    OM_RECORD_VS
    OM_REPLAY_HLSL
    "RWByteAddressBuffer dv : register(u2);\n"   // omdbg 4: per segment (jb.y) pixels off the camera; their summed px, x, y   // dbg: omdbg mode, the checksum's bits   // vpr: the viewport (x, y, w, h)
    "Texture2D<float> dep : register(t0);\n"
    "Texture2D<float4> glc : register(t2);\n"   // the gun layer (render size): alpha 2 opaque, up to 1 see-through glass (jb.w: this frame's)
    // c / p: this and last frame's clip positions from the game's own (unjittered) projections; the pixel it lands on is
    // the game's: c with the jitter the glue gave its projection (jit_patch: clip.xy += (2 jx / w, -2 jy / h) clip.w)
    "void vs(float4 c : POSITION0, float4 p : POSITION1, uint vertex : SV_VertexID, out float4 o : SV_Position, out float4 cc : CUR, out float4 q : PREV) {\n"
    "  if(!selectRecord(vertex,c,p)){o=float4(0,0,0,-1);cc=q=0;return;}\n"
    "  o = c; o.xy += float2(2 * jit.x / w_, -2 * jit.y / h_) * c.w; cc = c; q = p;\n"
    // a previous place far beyond where the camera alone takes this one (over 6 % of the width in a frame) is a wrong
    // pairing, not motion - Arma's soldiers' caps, holsters and belts got 466-1096 px (DLSS_LOG 52): the camera's then
    "  float4 r = mul(rp, float4(c.xyz / c.w, 1));\n"
    "  if (worldMode.z==0 && locked == 0 && jb.y>=0 && c.w > 1e-4 && p.w > 1e-4 && r.w > 1e-6 && length((p.xy / p.w - r.xy / r.w) * float2(w_, h_) * 0.5) > 0.06 * w_) q = r * c.w;\n"
    "}\n"
    "float2 px(float4 v) { return vpr.xy + float2(v.x / v.w * 0.5 + 0.5, 0.5 - v.y / v.w * 0.5) * vpr.zw; }\n"
    "float2 ps(float4 o : SV_Position, float4 cc : CUR, float4 q : PREV, out float rigid : SV_Target1) : SV_Target0 { rigid=jb.y<0?1:0;\n"
    // not the visible surface: depth equal within 2 steps of 24 bits - camera-locked draws too (the weapon and hands
    // write their depth; untested, Arma's sky dome counted as camera-locked and painted the whole screen)
    "  if (dbg.x != 2 && abs(dep[uint2(o.xy)] - o.z) > tol) discard;\n"
    "  if (worldMode.z>0 && dep[uint2(o.xy)]>=worldMode.y-2./16777215.) discard;\n"
    // the weapon's see-through glass (RHS 3D's eyepiece: the gun's depth over the whole lens) keeps the world's motion
    // the camera pass gave it - the weapon's own painted over it: walking, the world in the scope slid 10-16 px a frame
    // while DLSS was told the gun's 1-5 (the probe): the whole picture in the scope swam
    "  if (locked != 0 && jb.w > 0) { float ga = glc[uint2(o.xy)].a; if (ga > 0.004 && ga <= 1) discard; }\n"
    "  if (dbg.x > 0 && dbg.x < 4) return float2(fmod(dbg.y, 2048), floor(dbg.y / 2048));\n"
    // Keep the camera or mask vector when a surface crosses the eye plane.
    "  if (!(q.w > 1e-5 && cc.w > 1e-5)) discard;\n"
    "  float2 v = px(q) - px(cc), measured=v;\n"
    "  if(worldMode.z>0 && locked==0 && jb.y>=0){\n"
    "    float3 n=cc.xyz/cc.w; float4 r=mul(rp,float4(n,1)),a=mul(rp,float4(n.xy,1,1));\n"
    "    if(r.w>1e-5 && a.w>.5 && a.w<2)v=validateReplay(v,px(r)-px(cc),px(a)-px(cc),w_);\n"
    "  }\n"
    "  if(worldMode.x>0 && all(v==measured) && q.z>0 && q.z<q.w)rigid=q.z/q.w-1;\n"
    "  if (!all(abs(v) <= float2(w_,h_))) discard;\n"
    // against the camera's motion; camera-locked (the weapon, hands): against none, as it moves with the camera
    "  if (dbg.x == 4) { float4 r = mul(rp, float4(cc.xyz / cc.w, 1)); float d = locked != 0 ? length(v) : r.w > 1e-6 ? length(v - (px(r) - px(cc))) : 0;\n"
    "    if (d > jb.z) { uint s = (uint)jb.y * 16; dv.InterlockedAdd(s, 1); dv.InterlockedAdd(s + 4, (uint)(min(d, 1000) * 16));\n"
    "      dv.InterlockedAdd(s + 8, (uint)o.x); dv.InterlockedAdd(s + 12, (uint)o.y); } }\n"
    "  return v; }\n";   // render pixels, previous minus current, no jitter in either (fgbridge.c's convention)

static const char owner_src[] =
    "struct S { uint start, n, skip, pad_; };\n"
    "StructuredBuffer<S> segs : register(t0);\n"
    "Buffer<float4> cur : register(t1);\n"
    "Buffer<float4> prev : register(t2);\n"
    "cbuffer B : register(b0) { row_major float4x4 reproj; float2 size; float nseg, pad_; };\n"
    "RWByteAddressBuffer own : register(u0);\n"
    // a vertex's own motion: where it was minus where the camera alone would have taken its current place (render px)
    "[numthreads(64, 1, 1)] void cs(uint3 g : SV_GroupID, uint t : SV_GroupIndex) {\n"
    "  S sg = segs[g.x]; if (sg.skip) return; float mx = 0;\n"
    "  for (uint i = t; i < sg.n; i += 64) {\n"
    "    float4 c = cur[sg.start + i], q = prev[sg.pad_ + i];\n"
    "    if (c.w <= 1e-4 || q.w <= 1e-4) continue;\n"
    "    float4 p = mul(reproj, float4(c.xyz / c.w, 1)); if (p.w <= 1e-6) continue;\n"
    "    float2 d = (q.xy / q.w - p.xy / p.w) * size * 0.5; mx = max(mx, length(d)); }\n"
    "  uint o; if(mx>0)own.InterlockedMax(g.x * 4, asuint(mx), o); }\n";

static const char weapon_src[] =
    "float mask(float4 p : SV_Position) : SV_Target { return p.z; }\n"   // only the position: links with any game vertex shader
    "float lensmask(float4 p : SV_Position) : SV_Target { return -p.z; }\n"   // the lens: its depth negated (MIN: it wins)
    WORLD_DEPTH_HLSL
    "cbuffer L : register(b0) { row_major float4x4 rp; float2 size; float2 jit; float4 lmo; };\n"
    "Texture2D<float> m : register(t0);\n"
    "Texture2D<float> dep : register(t1);\n"
    "Texture2D<float> wdp : register(t2);\n"
    "Texture2D<float4> gla : register(t3);\n"
    "RWTexture2D<float2> mv : register(u0);\n"
    "RWTexture2D<float> dz : register(u1);\n"   // the depth DLSS gets: behind a scope's glass the world's (DLSS_LOG 66)
    // the camera-locked draw is the visible surface: its depth is the scene's within 2 steps of 24 bits (a hidden
    // one - Arma's sky dome under a near-plane projection, behind everything - zeroed the whole screen's camera motion)
    "[numthreads(8, 8, 1)] void apply(uint3 id : SV_DispatchThreadID) {\n"
    "  if(any(id.xy>=(uint2)size))return;\n"
    "  float z = m.Load(int3(id.xy, 0)), d = dep.Load(int3(id.xy, 0));\n"
    // a see-through glass the visible surface (the gun layer's alpha up to 1: RHS 3D's eyepiece, the gun's depth over
    // the whole lens): RHS 3D moves Arma's main camera onto the scope (useModelOptics 0, memoryPointCamera
    // "opticview_3d"), so the lens is the world through it - the camera's motion at the world's depth behind the glass
    // (the depth before the gun). The camera pass took the glass's depth (0.0095): 10-184 px a frame walking where the
    // lens moved 0-2; at the world's depth within ~1 px in 35 frames (the probe, DLSS_LOG 66). Whether or not the
    // camera-locked mask matched there (in game it did not: the rule under it never ran). Its rim (the vignette, fixed
    // to the scope and so to the camera): toward 0 as the glass turns solid
    // shortcut: things moving on their own behind the glass get the camera's motion only (the per-object pass tests the glass's depth)
    // Only the lens's window: glass 6 px all round (thin rings of the scope's rim - its body, not a window - gave DLSS the
    // world there: a red rim lower right, a black patch on the left, in game) and short of solid (alpha 0.8: the dark
    // vignette fixed to the scope); the rest as before (camera-locked: 0, its own depth)
    "  if (lmo.y > 0 && id.x < (uint)size.x && id.y < (uint)size.y) { float ga = gla.Load(int3(id.xy, 0)).a;\n"
    "    bool win = ga > 0.004 && ga <= 0.8;\n"
    "    for (int e = 0; e < 4 && win; e++) { int2 o = int2(e == 0 ? 6 : e == 1 ? -6 : 0, e == 2 ? 6 : e == 3 ? -6 : 0); float gn = gla.Load(int3(int2(id.xy) + o, 0)).a; win = gn > 0.004 && gn <= 1; }\n"
    "    if (win) {\n"
    "    float2 c = float2(id.xy) + 0.5 - jit, n = float2(c.x / size.x * 2 - 1, 1 - c.y / size.y * 2);\n"
    "    float worldRaw=wdp.Load(int3(id.xy,0)); if(inHand(worldRaw,lmo.zw)){mv[id.xy]=0;return;} float wz = clipDepth(worldRaw,lmo.zw); float4 w = mul(rp, float4(n, wz, 1)); w.xy = w.w > 1e-6 ? w.xy / w.w : n;\n"
    "    dz[id.xy] = wz;\n"
    "    mv[id.xy] = (float2((w.x * 0.5 + 0.5) * size.x, (0.5 - w.y * 0.5) * size.y) - c) * saturate((1 - ga) * 2); return; }\n"
    // the rest of the glass (its rim rings, the dark vignette): the gun's, still - the camera-locked rule below never
    // matches under the glass in game, so they fell to the camera's motion: 2-10 px a frame on a rim standing still,
    // DLSS dragging it (the rim flickered 5-11 against native's 1-3, the probe)
    "    if (ga > 0.004 && ga <= 1) { mv[id.xy] = 0; return; } }\n"
    // A camera-locked sky dome writes the far clear value. It follows
    // eye rotation. The camera pass has also already separated the
    // hand projection and matched its motion where possible.
    "  if (z >= 0) { if (lmo.z>0 && (d>=lmo.w-2./16777215. || inHand(d,lmo.zw))) return; if (z < 1.5 && abs(d - z) <= 2.0 / 16777215) mv[id.xy] = 0; return; }\n"
    "  if (abs(d + z) > 2.0 / 16777215 || id.x >= (uint)size.x || id.y >= (uint)size.y) return;\n"
    "  float2 cur = float2(id.xy) + 0.5 - jit, ndc = float2(cur.x / size.x * 2 - 1, 1 - cur.y / size.y * 2);\n"
    "  float4 q = mul(rp, float4(ndc, 0.9999, 1)); q.xy = q.w > 1e-6 ? q.xy / q.w : ndc;\n"
    "  float2 mvl = float2((q.x * 0.5 + 0.5) * size.x, (0.5 - q.y * 0.5) * size.y) - cur;\n"   // without a map: far scenery
    "  mv[id.xy] = all(abs(mvl) <= size) ? mvl : 0; }\n";

static const char scaled_src[] =
    "float4 vs(uint i : SV_VertexID) : SV_Position { float2 t = float2((i << 1) & 2, i & 2); return float4(t * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
    "Texture2D<float4> t0 : register(t0);\n"
    "float4 ps(float4 p : SV_Position) : SV_Target { return saturate(t0.Load(int3(p.xy, 0))); }\n";
