// Frame bridge, game side (dev only; DLSS_PLAN plan B, AGENT_LOG 94/95): on the game's own D3D11 device, the frame's
// HUD-less colour, depth (R32F), camera motion vectors (RG16F, pixels, previous minus current) and the final colour go
// into textures shared by name with the 64-bit helper (helper64.exe bridge), which presents them through NVIDIA
// Streamline with DLSS Frame Generation into the game's window. Protocol: dlss/proof/fgb_proto.h.
// fgb_hudless() runs where the UI is about to start (the entry of stage +0x1C9A900 in Attila), fgb_present() at Present.
// With DLSS SR on (fgb_set_sr; AGENT_LOG 96) the game renders render_w x render_h into the top-left of its targets with
// the sub-pixel offset fgb_jitter() gives (the caller shifts its viewports), and fgb_hudless() puts the helper's DLSS
// output (full size) into the back buffer before the UI is drawn.
#define COBJMACROS
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "fgb_proto.h"
#include "view_history.h"
#include "world_depth.h"
#include "history_callback.h"

static const GUID iid_dxgi_resource1 = {0x30961379, 0x4609, 0x4a41, {0x99, 0x8e, 0x54, 0xfe, 0x56, 0x7e, 0xe0, 0xc1}};
static const GUID iid_device5 = {0x8ffde202, 0xa0e7, 0x45df, {0x9e, 0x01, 0xe8, 0x37, 0x80, 0x1b, 0x5e, 0xa0}};
static const GUID iid_context4 = {0x917600da, 0xf58c, 0x4c33, {0x98, 0xd8, 0x3e, 0x15, 0xb3, 0x90, 0xfa, 0x24}};
static const GUID iid_fence = {0xaffde9d1, 0x1df7, 0x4bb7, {0x8a, 0x34, 0x0f, 0x46, 0x25, 0x1d, 0xab, 0x80}};

static ID3D11Device *g_dev;
static ID3D11DeviceContext *g_ctx;
static ID3D11DeviceContext4 *g_ctx4;
static ID3D11Fence *g_fence, *g_fsr, *g_fdone;   // game: 2n+1 / 2n+2; helper SR queue: n+1; helper present queue: n+1
static ID3D11Texture2D *g_final, *g_hud, *g_d32, *g_mv, *g_srout[2], *g_dcopy;
static UINT g_gpu_vendor;          // the game's adapter (fgb_start): the panel's choices
static wchar_t g_gpu_name[128];
static ID3D11UnorderedAccessView *g_d32_uav, *g_mv_uav;
static ID3D11ShaderResourceView *g_dcopy_srv, *prior_depth_srv;
static ID3D11Texture2D *prior_depth;
static float prior_jx, prior_jy;
static int prior_valid;
static ID3D11ComputeShader *g_cs;
static ID3D11Buffer *g_cb;
static HANDLE g_handles[9], g_map, g_wake, g_wake2, g_helper;   // wake: the helper SR thread, wake2: its present thread
static FgbShared *g_sh;
static HWND g_hwnd;           // the game's window (the helper presents into it)
static UINT g_w, g_h, g_dw, g_dh;
static uint32_t g_n;          // the frame being built
static int g_hud_done, g_waited, g_live, g_hud_post;   // g_hud_post: this frame's HUD-less image after SR is the game's (fgb_hud_post)
static uint32_t g_vsync_off;   // the player turned V-Sync off (fgb_set_vsync)
static double g_vpd[16], g_prev_vpd[16]; static unsigned g_vpd_n = ~0u;   // the game side's vp in double (fgb_set_vpd), frame g_n's
// The helper's view-projections, both about this frame's eye (the world origin moved there): it makes frame generation's
// clipToPrevClip from them in float, and with Arma's camera ~6,500 units out that came 5-35 px off every frame (still
// scenery shook on generated frames only - grass, a door; DLSS took this side's double vectors); about the eye 0.001 px
// (the same motion: prev x T x inv(vp x T) = prev x inv(vp)). Eye: where clip x, y, w are 0 (rows 0, 1, 3).
// shortcut: AMD FSR's cameraPosition (from these in the helper) is then the origin every frame; upgrade if FSR's frame
// generation is seen to need the world position (send it beside the matrices)
void fgb_set_vpd(const double vp[16]) { memcpy(g_vpd, vp, sizeof g_vpd); g_vpd_n = g_n; }
void fgb_camera_rel(const double *vp, const double *prev, float *vp_out, float *prev_out) {
    const double *r[3] = {vp, vp + 4, vp + 12};
    double a[3][3], b[3], e[3] = {0};
    for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) a[i][j] = r[i][j]; b[i] = -r[i][3]; }
    double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                 a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    if (det > 1e-30 || det < -1e-30)
        for (int k = 0; k < 3; k++) {
            double t[3][3];
            for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) t[i][j] = j == k ? b[i] : a[i][j];
            e[k] = (t[0][0] * (t[1][1] * t[2][2] - t[1][2] * t[2][1]) - t[0][1] * (t[1][0] * t[2][2] - t[1][2] * t[2][0]) +
                    t[0][2] * (t[1][0] * t[2][1] - t[1][1] * t[2][0])) / det;
        }
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 3; j++) { vp_out[i * 4 + j] = (float)vp[i * 4 + j]; prev_out[i * 4 + j] = (float)prev[i * 4 + j]; }
        vp_out[i * 4 + 3] = (float)(vp[i * 4] * e[0] + vp[i * 4 + 1] * e[1] + vp[i * 4 + 2] * e[2] + vp[i * 4 + 3]);
        prev_out[i * 4 + 3] = (float)(prev[i * 4] * e[0] + prev[i * 4 + 1] * e[1] + prev[i * 4 + 2] * e[2] + prev[i * 4 + 3]);
    }
}
// the latency cap: at the end of frame n the CPU waits for the GPU to finish frame n - 1 (fence 2n), so the game queues at
// most one frame (as the driver's "max frame latency 1"; user 2026-11-02: "the camera becomes sluggish" when the GPU is
// the limit). fgb_set_latency_cap; cost and waits in fgb_latency_stats.
static int g_lat_cap = 1;
static HANDLE g_lat_ev;
static double g_lat_ms;
static unsigned g_lat_waits, g_lat_frames;
static int g_have_prev;
static unsigned g_pace_timeouts;
static int g_sr;              // DLSS SR on
static UINT g_rw, g_rh;       // render size (the top-left of the targets)
static float g_jx, g_jy;      // this frame's jitter (render pixels, x right, y down)
static uint32_t g_preset;     // DLSS preset (NVIDIA's number, 0 = its default per mode)
// Sharpening of the DLSS output (games with DLSS built in ship one: NVIDIA took it out of DLSS; Rome 2 DLSS_LOG 45 / 46):
// AMD FidelityFX's RCAS (robust contrast-adaptive sharpening, MIT licence) as a compute pass, from the output into
// g_sharp, then into the back buffer and back into the shared output (frame generation tells the UI from the scene by
// comparing that with the final image: a sharpened final against an unsharpened copy would look like UI everywhere).
// g_sharpness: RCAS's con.x (exp2(-stops)), 0 off.
static ID3D11ComputeShader *g_sharp_cs;
static ID3D11Texture2D *g_sharp;
static ID3D11UnorderedAccessView *g_sharp_uav;
static ID3D11ShaderResourceView *g_srout_srv[2];
static ID3D11Buffer *g_sharp_cb;
static float g_sharpness;
static ID3D11ShaderResourceView *g_scene_srv, *g_motion_srv, *g_gl_d32_srv;
static int scene_depth_view(void){
    return g_gl_d32_srv || (g_d32 && SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,
        (ID3D11Resource*)g_d32,NULL,&g_gl_d32_srv)));
}
static int g_world_filter;
static unsigned g_filtered_frames;
static void (*g_log)(const char *fmt, ...);
static int g_reset_next;
static int discontinuity;
// depth -> R32F and camera motion vectors from depth: previous pixel = (prev_vp x inv(vp)) x ndc, the product made on the
// CPU in double (fgb_make_vectors): the two steps in float on the GPU moved a still picture 0.1-0.35 px at far depth
// with the camera ~1000 units from the origin (Rome 2 battle, sweep 2026-11-02), and FSR smeared and lost its history.
// A viewport shifted left / up by the jitter leaves the last column / row of the render undrawn (measured on an RTX 5090:
// every pixel of it, at any jitter below 0): its depth is taken from the one before (jit_edge_fill does the colour)
static WorldRange world_range={0,1}, previous_range={0,1};
static float eye_near=.07f,prior_eye_near=.07f;
void fgb_set_eye_near(float value){
    eye_near=value>0 && isfinite(value)?value:1.f;
    // Reject a discontinuous clip step immediately. Check smaller changes
    // against both real camera matrices once the transform is available.
    if(g_world_filter && g_have_prev && clip_jump(eye_near,prior_eye_near))g_reset_next=1;
}
void fgb_set_world_range(float lo,float hi){world_range=(WorldRange){lo,hi};}
#include "foreground_motion.h"
static const char *cs_src =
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
    "  if(inHand(rawZ,pad[1].xy)){mv[id.xy]=geometry(int2(s),rawZ);return;}\n"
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

void fgb_world_filter(int on) {
    if(on!=g_world_filter && g_live)g_reset_next=1;
    g_world_filter = on;
}
unsigned fgb_filtered_frames(void) { return g_filtered_frames; }
static unsigned g_sharp_frames;
// The per-object pass leaves holes inside moving units: shields, lances and dithered parts keep the camera's motion
// (in-game capture, AGENT_LOG 161), and AMD FSR's upscaler smears there (DLSS forgives it). After the pass, a pixel
// without motion of its own takes the nearest one with it (rings 1, 2, 3, 4, 8, 12 pixels, 8 directions) at nearly the
// same depth: linear depth within 3 % (1 - d is proportional to 1 / z for this depth). cam: the camera-only vectors from
// before the pass, obj: after it.
// Positive means a rigid rotation. Negative stores signed previous
// inverse depth from an actual skinned pose. Zero is unclassified.
// The depth-tested object replay writes it alongside the winning vector.
static ID3D11RenderTargetView *rotation_rtv;
static ID3D11ShaderResourceView *rotation_srv;
static UINT rotation_frame=~0u;
ID3D11RenderTargetView *fgb_rotation_target(void){
    static int failed;
    if(failed)return NULL;
    if(!rotation_rtv){
        ID3D11Texture2D *tex=NULL;
        D3D11_TEXTURE2D_DESC d={g_w,g_h,1,1,DXGI_FORMAT_R16_FLOAT,{1,0},D3D11_USAGE_DEFAULT,
            D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE,0,0};
        failed=FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&tex)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)tex,NULL,&rotation_srv)) ||
            FAILED(ID3D11Device_CreateRenderTargetView(g_dev,(ID3D11Resource*)tex,NULL,&rotation_rtv));
        if(tex)ID3D11Texture2D_Release(tex);
        if(failed){
            if(rotation_srv)ID3D11ShaderResourceView_Release(rotation_srv);
            rotation_srv=NULL;g_log("World 23 rotation mask unavailable");return NULL;
        }
    }
    static const float zero[4]={0};
    ID3D11DeviceContext_ClearRenderTargetView(g_ctx,rotation_rtv,zero);
    rotation_frame=g_n;
    return rotation_rtv;
}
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
static ID3D11ComputeShader *g_fill_cs;
static ID3D11Texture2D *g_mvcam, *g_mvobj;
static ID3D11ShaderResourceView *g_mvcam_srv, *g_mvobj_srv;
static ID3D11Buffer *g_fill_cb;
static unsigned g_fill_frames;
static float g_fill_unitk = 0.5f;   // moving units in FSR's reactive mask (bridgetest unitk=)
// AMD FSR's reactive mask (AGENT_LOG 163; AMD's guide: objects without usable motion - particles, smoke, alpha-blended
// parts - marked up to 0.9 so FSR leans on the current frame there). Attila draws its transparent effects in one stage
// (+0x1C99FB8) into the HDR scene after lighting: the scene is copied at that stage's entry (opaque only) and compared
// at the next stage's entry; where the effects changed it, the mask rises with the change relative to the brightness.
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
static ID3D11Texture2D *g_react, *g_opq, *g_cur;   // the mask (shared with the helper), the scene before / after the effects
static ID3D11UnorderedAccessView *g_react_uav;
static ID3D11RenderTargetView *g_react_rtv;   // bridgetest react
static ID3D11ShaderResourceView *g_opq_srv, *g_cur_srv;
static ID3D11ComputeShader *g_react_cs;
static ID3D11Buffer *g_react_cb;
// the mask's floor (AGENT_LOG 183): relative changes below it are not marked - Attila's haze over the distance changed
// the whole background a little and FSR Quality lost half its detail there; fgb_set_react_floor (fsrtest.txt "rfloor=")
static float g_react_floor;
static int g_fill_mode = 2;   // the reticle fill's outline (gli_src near: 0, 1, 2): 2, the lines alone - in game (RHS's
// ladder) the nearest native: half 2 px's difference, its flicker, the target clear between the bars, no white edge past native's
void fgb_set_react_floor(float f) { g_react_floor = f < 0 ? 0 : f > 0.95f ? 0.95f : f; }
static ID3D11Resource *g_react_hdr;   // the scene texture seen at the stage entry
static HANDLE g_react_handle;
static unsigned g_react_begun = ~0u, g_react_frame = ~0u, g_react_frames;
static unsigned g_gl_react_frames;   // frames the scope glass went into the mask (gun_glass_fill)
// The UI layer for frame generation (DLSS_LOG 60; NVIDIA's DLSS-G guide: a HUD-less image AND a UI buffer are "critical"
// for UI quality, with user interface recomposition the HUD and the scene are interpolated apart): premultiplied colour
// and alpha of everything laid over the HUD-less image - the game's UI draws after the HUD-less point, drawn again into it
// by bridgeprobe.c. Final = UI.rgb + (1 - UI.a) x HUD-less. Shared as "ui"; cleared at each HUD-less point (and at a
// Present without one); a helper without it never opens it.
static ID3D11Texture2D *g_ui;
static ID3D11RenderTargetView *g_ui_rtv;
static HANDLE g_ui_handle;
static int g_own_draw;   // our own draws through the game's context: not the game's UI
#include "world_compute.h"
#include "phase_bias.h"
#include "sky_history.h"
static const char sharp_src[] =
    "Texture2D<float4> src : register(t0);\n"
    "Texture2D<float2> velocity : register(t3);\n"
    "Texture2D<float4> weapon : register(t2);\n"
    "Texture2D<float4> scene : register(t1);\n"
    "RWTexture2D<float4> dst : register(u0);\n"
    "cbuffer c : register(b0) { float4 k; }\n"
    "Texture2D<float> tracked:register(t7);\n"
    "Texture2D<float4> phaseBias:register(t6);\n"
    SKY_HISTORY_HLSL
    "float3 at(int2 p, int2 m) { return src[clamp(p, int2(0, 0), m)].rgb; }\n"
    // At native resolution compare the reconstruction with the actual input
    // around the output pixel. Undo the projection shift when sampling it.
    "float3 raw(int2 p, int2 m) { return scene[clamp(p, int2(0,0), m)].rgb; }\n"
    "float lum(float3 v) { return dot(v, float3(.2126,.7152,.0722)); }\n"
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
    "  if(bright>0 && detail>0 && missing>0 && dot(mv,mv)<256 && weapon[p].a==0){\n"
    "    float2 ends=ridge.x>ridge.y?float2(lum(y),lum(v)):float2(lum(x),lum(u));\n"
    "    float2 contrast=(bg-ends)*sign(bg-lum(c));\n"
    "    float continuity=smoothstep(.06,.22,min(contrast.x,contrast.y));\n"
    // A one-pixel diagonal wire continues through opposite corners.
    // Require contrast on both sides so ordinary edges stay antialiased.
    "    float diag=min(max(lum(a),lum(xy)),max(lum(b),lum(h)));\n"
    "    if(min(ridge.x,ridge.y)>.15 && lum(c)<bg)continuity=max(continuity,smoothstep(.12,.35,bg-diag));\n"
    "    weight+=.54*bright*continuity*detail*missing*smoothstep(.035,.18,abs(diff)); }\n"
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
    "  result=revealed(p,m,mv,result,(c+x+y+xy+u+v+a+b+h-lo-hi)/7,hi-lo);\n"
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
    "  if (k.w > 0) result = recover(p,m,e4.rgb,result);\n"
    "  dst[p] = float4(saturate(result), e4.a);\n"
    "}\n";
static unsigned g_sr_frames, g_sr_timeouts, g_sr_slow;   // g_sr_slow: DLSS outputs that came after over 250 ms (logged, first 20)
static double g_sr_wait_ms, g_sr_wait_max;

static DWORD WINAPI watchdog(void *arg);
static HANDLE g_helper_job, g_watchdog;
// Streamline reports ready before it builds the first network. Both waits
// must allow this work, including on F11 restarts at a nonzero frame number.
static uint32_t g_first_frame, g_first_sr = UINT32_MAX;
static void note_first_sr(uint32_t n) {
    // Arma may present menus before the first 3D scene.
    if (__atomic_load_n(&g_first_sr, __ATOMIC_RELAXED) == UINT32_MAX)
        __atomic_store_n(&g_first_sr, n, __ATOMIC_RELEASE);
}
static unsigned stall_limit_ms(uint32_t done) {
    return (done == g_first_frame || done == __atomic_load_n(&g_first_sr, __ATOMIC_ACQUIRE)) ? 15000u : 3000u;
}

static wchar_t g_cmd[3 * MAX_PATH + 64];   // the helper's command line (kept for a restart)
static volatile DWORD g_present_tid;   // the thread that presents (the game's main thread), for the watchdog

int fgb_active(void) { return g_live && g_sh && !g_sh->error && WaitForSingleObject(g_helper, 0) == WAIT_TIMEOUT; }

static int inverse4(const double *m, double *out) {   // Gauss-Jordan, row-major
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 8; c++) a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r);
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++) if (fabs(a[r][c]) > fabs(a[p][c])) p = r;
        if (fabs(a[p][c]) < 1e-12) return 0;
        for (int k = 0; k < 8; k++) { double t = a[c][k]; a[c][k] = a[p][k]; a[p][k] = t; }
        double d = a[c][c];
        for (int k = 0; k < 8; k++) a[c][k] /= d;
        for (int r = 0; r < 4; r++) {
            if (r == c) continue;
            double f = a[r][c];
            for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k];
        }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) out[r * 4 + c] = a[r][c + 4];
    return 1;
}

// one fence per signaller (a fence's value must only grow): this context, the helper's SR queue, its present queue; made
// again for a helper started by an F11 switch: when the old helper's D3D12 device goes, Windows completes its shared fences
// for good (UINT64_MAX), and every GPU wait between the game and the new helper would pass at once (AGENT_LOG 166). f: the
// frame the new helper starts at (game fence 2f, helper fences f)
static wchar_t g_fence_names[3][64];
static int make_fences(uint32_t f) {
    ID3D11Device5 *d5 = NULL;
    if (FAILED(ID3D11Device_QueryInterface(g_dev, &iid_device5, (void **)&d5))) return 0;
    ID3D11Fence **fences[3] = {&g_fence, &g_fsr, &g_fdone};
    int ok = 1;
    for (int i = 0; i < 3 && ok; i++) {
        if (*fences[i]) { ID3D11Fence_Release(*fences[i]); *fences[i] = NULL; }
        if (g_handles[i]) { CloseHandle(g_handles[i]); g_handles[i] = NULL; }
        ok = SUCCEEDED(ID3D11Device5_CreateFence(d5, i ? f : 2ull * f, D3D11_FENCE_FLAG_SHARED, &iid_fence, (void **)fences[i])) &&
             SUCCEEDED(ID3D11Fence_CreateSharedHandle(*fences[i], NULL, GENERIC_ALL, g_fence_names[i], &g_handles[i]));
    }
    ID3D11Device5_Release(d5);
    return ok;
}

static ID3D11Texture2D *shared_tex(UINT w, UINT h, DXGI_FORMAT f, UINT bind, const wchar_t *name, HANDLE *keep) {
    D3D11_TEXTURE2D_DESC d = {w, h, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, bind, 0,
                              D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE};
    ID3D11Texture2D *t = NULL;
    IDXGIResource1 *r1 = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &t))) return NULL;
    if (FAILED(ID3D11Texture2D_QueryInterface(t, &iid_dxgi_resource1, (void **)&r1)) ||
        FAILED(IDXGIResource1_CreateSharedHandle(r1, NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, name, keep))) {
        if (r1) IDXGIResource1_Release(r1);
        ID3D11Texture2D_Release(t);
        return NULL;
    }
    IDXGIResource1_Release(r1);
    return t;
}

// dev test (fgbridge_on.txt "fakegpu20" / "fakegpu40"): the helper treats the GPU as allowing limit - 1 generated frames
static uint32_t g_fg_test_limit;
void fgb_set_fg_test_limit(uint32_t limit) { g_fg_test_limit = limit; }
// dev test (fgbridge_on.txt "fakeamd"): the game's GPU is treated as not NVIDIA
static int g_test_not_nvidia;
void fgb_set_test_not_nvidia(int on) { g_test_not_nvidia = on; }
// AMD FSR (FSR_PLAN F5): FgbShared::tech, 0 NVIDIA only, 1 auto (DLSS / DLSS-G where the GPU has them, AMD FSR for the
// rest), 2 AMD FSR for both (settings.txt technology=fsr, fgbridge_on.txt forcefsr; any GPU that is not NVIDIA)
static uint32_t g_tech = 1;
void fgb_set_tech(unsigned tech) { g_tech = tech; }
// what runs: 0 none, 1 NVIDIA, 2 AMD FSR (a helper without FGB_CAP_FSR leaves 0 there: NVIDIA's)
unsigned fgb_sr_backend(void) { return g_sh && g_sh->helper_ok ? (g_sh->sr_backend ? g_sh->sr_backend : 1) : 0; }
unsigned fgb_fg_backend(void) { return g_sh && g_sh->helper_ok && g_sh->fg_max ? (g_sh->fg_backend ? g_sh->fg_backend : 1) : 0; }
// AMD's files in the add-on (the helper's folder): without them the bridge stays NVIDIA only
static int amd_files(const wchar_t *helper_exe) {
    wchar_t p[MAX_PATH];
    const wchar_t *s = wcsrchr(helper_exe, L'\\');
    int n = s ? (int)(s - helper_exe) : 0;
    if (_snwprintf(p, MAX_PATH, L"%.*ls%lsamd_fidelityfx_loader_dx12.dll", n, helper_exe, n ? L"\\" : L"") < 0) return 0;
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

static void start_watchdog(void) {
    g_watchdog = CreateThread(NULL, 0, watchdog, g_helper, 0, NULL);
    if (!g_watchdog) g_log("frame bridge: watchdog unavailable (%lu)", GetLastError());
}

// Called after requesting quit, or after a failed launch. Do not close a
// handle under a pending wait, or let an old watchdog touch new fences.
static int retire_helper(DWORD grace_ms) {
    int exited = 1;
    if (g_helper && WaitForSingleObject(g_helper, grace_ms) != WAIT_OBJECT_0) {
        TerminateProcess(g_helper, 1);
        exited = WaitForSingleObject(g_helper, 1000) == WAIT_OBJECT_0;
    }
    if (g_watchdog) {
        if (WaitForSingleObject(g_watchdog, 2000) != WAIT_OBJECT_0) {
            g_log("frame bridge: watchdog still busy - keeping its handles, restart cancelled");
            return 0;
        }
        CloseHandle(g_watchdog);
        g_watchdog = NULL;
    }
    if (g_helper) { CloseHandle(g_helper); g_helper = NULL; }
    if (g_helper_job) { CloseHandle(g_helper_job); g_helper_job = NULL; }
    return exited;
}

// the helper: helper64.exe bridge <pid> <streamline dir> <log dir>, killed with this process (job object); waits up to
// 30 s for it to be ready (fgb_start, fgb_restart), as the Total War add-ons: a first start on a new GPU / driver (NGX
// cache, DLSS models from a slow disk) took over 10 s on an RTX 5070, the old limit, and the bridge stayed off with no
// F11 panel (Discord "No F11 menu")
static int launch_helper(int append) {
    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {0};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job && !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li)) {
        CloseHandle(job);
        job = NULL;
    }
    STARTUPINFOW si = {.cb = sizeof si};
    PROCESS_INFORMATION pi;
    // CreateProcessW may modify its command line. Keep the original for F11 restarts.
    wchar_t cmd[_countof(g_cmd) + 8];
    wcscpy(cmd, g_cmd);
    if (append) wcscat(cmd, L" append");
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        g_log("frame bridge: helper not started (%lu) - off", GetLastError());
        if (job) CloseHandle(job);
        return 0;
    }
    if (job && !AssignProcessToJobObject(job, pi.hProcess)) {
        CloseHandle(job);
        job = NULL;
    }
    if (!job) g_log("frame bridge: helper job unavailable, automatic cleanup on game crash unavailable");
    g_helper_job = job;
    g_helper = pi.hProcess;
    DWORD resumed = ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    if (resumed == (DWORD)-1) {
        g_log("frame bridge: could not resume helper");
        retire_helper(0);
        return 0;
    }
    // by the clock (Sleep(1) lasts 15.6 ms at Windows' default timer, so counting sleeps would take far longer)
    ULONGLONG t0 = GetTickCount64();
    while (!g_sh->helper_ok && !g_sh->error && GetTickCount64() - t0 < 30000 && WaitForSingleObject(g_helper, 0) == WAIT_TIMEOUT)
        Sleep(1);
    unsigned ms = (unsigned)(GetTickCount64() - t0);
    if (!g_sh->helper_ok || g_sh->error || WaitForSingleObject(g_helper, 0) != WAIT_TIMEOUT) {
        retire_helper(0);
        g_log("frame bridge: helper did not start Streamline in %u ms - off (see its log)", ms);
        return 0;
    }
    __atomic_store_n(&g_first_sr, UINT32_MAX, __ATOMIC_RELEASE);
    g_first_frame = __atomic_load_n(&g_sh->done, __ATOMIC_ACQUIRE);
    g_log("frame bridge: helper ready in %u ms", ms);
    return 1;
}

int fgb_start(ID3D11Device *dev, ID3D11DeviceContext *ctx, HWND hwnd, UINT w, UINT h, DXGI_FORMAT fmt, const wchar_t *helper_exe,
              const wchar_t *sl_dir, const wchar_t *log_dir, uint32_t fg_frames, void (*log)(const char *fmt, ...)) {
    g_log = log;
    // NVIDIA only (DLSS runs on NVIDIA RTX GPUs): the game's own adapter is checked before anything is made or started, so
    // on an AMD or Intel GPU (or a laptop whose game runs on the integrated GPU) the game runs exactly as without the bridge
    IDXGIDevice *xd = NULL; IDXGIAdapter *ad = NULL; DXGI_ADAPTER_DESC adesc;
    static const GUID iid_dxgi_device = {0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}};
    HRESULT ahr = ID3D11Device_QueryInterface(dev, &iid_dxgi_device, (void **)&xd);
    if (SUCCEEDED(ahr)) ahr = IDXGIDevice_GetAdapter(xd, &ad);
    if (SUCCEEDED(ahr)) ahr = IDXGIAdapter_GetDesc(ad, &adesc);
    if (ad) IDXGIAdapter_Release(ad);
    if (xd) IDXGIDevice_Release(xd);
    if (FAILED(ahr)) { log("frame bridge: the game's GPU could not be identified - off"); return 0; }
    g_gpu_vendor = adesc.VendorId;
    lstrcpynW(g_gpu_name, adesc.Description, 128);
    if ((adesc.VendorId != 0x10DE || g_test_not_nvidia) && g_tech && amd_files(helper_exe)) {
        log("frame bridge: the game runs on a GPU that is not NVIDIA (vendor 0x%04X%s) - AMD FSR for upscaling and frame generation",
            adesc.VendorId, g_test_not_nvidia ? ", test" : "");
        g_tech = 2;
    } else
    if (adesc.VendorId != 0x10DE || g_test_not_nvidia) {
        log("frame bridge: the game runs on a GPU that is not NVIDIA (vendor 0x%04X%s) - off, the game renders as usual", adesc.VendorId,
            g_test_not_nvidia ? ", test" : "");
        return 0;
    }
    g_dev = dev; g_ctx = ctx; g_w = w; g_h = h;
    ID3D11Device_AddRef(dev);
    ID3D11DeviceContext_AddRef(ctx);
    ID3D11Device5 *d5 = NULL;
    if (FAILED(ID3D11DeviceContext_QueryInterface(ctx, &iid_context4, (void **)&g_ctx4)) ||
        FAILED(ID3D11Device_QueryInterface(dev, &iid_device5, (void **)&d5))) { log("frame bridge: no D3D11.4 device - off"); return 0; }
    DWORD pid = GetCurrentProcessId();
    wchar_t n[11][64];
    static const wchar_t *const what[11] = {L"map", L"wake", L"fence", L"fsr", L"fdone", L"final", L"hudless", L"depth", L"mvec",
                                            L"srout0", L"srout1"};
    for (int i = 0; i < 11; i++) _snwprintf(n[i], 64, L"Local\\fgb_%lu_%ls", (unsigned long)pid, what[i]);
    ID3D11Device5_Release(d5);
    for (int i = 0; i < 3; i++) lstrcpynW(g_fence_names[i], n[2 + i], 64);
    int ok = make_fences(0);
    UINT ro = D3D11_BIND_SHADER_RESOURCE, rw = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    ok = ok && (g_final = shared_tex(w, h, fmt, ro, n[5], &g_handles[3])) && (g_hud = shared_tex(w, h, fmt, ro, n[6], &g_handles[4])) &&
         (g_d32 = shared_tex(w, h, DXGI_FORMAT_R32_FLOAT, rw, n[7], &g_handles[5])) &&
         (g_mv = shared_tex(w, h, DXGI_FORMAT_R16G16_FLOAT, rw | D3D11_BIND_RENDER_TARGET, n[8], &g_handles[6])) &&   // + the motion pass
         (g_srout[0] = shared_tex(w, h, fmt, rw, n[9], &g_handles[7])) && (g_srout[1] = shared_tex(w, h, fmt, rw, n[10], &g_handles[8])) &&
         SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)g_d32, NULL, &g_d32_uav)) &&
         SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)g_mv, NULL, &g_mv_uav));
    if (!ok) { log("frame bridge: shared fence / textures not created - off"); return 0; }
    pD3DCompile comp = (pD3DCompile)(void *)GetProcAddress(LoadLibraryExA("d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32), "D3DCompile");
    ID3DBlob *b = NULL, *err = NULL;
    if (!comp || FAILED(comp(cs_src, strlen(cs_src), "fgb", NULL, NULL, "cs", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err)) ||
        FAILED(ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g_cs))) {
        log("frame bridge: compute shader not built - off");
        return 0;
    }
    ID3D10Blob_Release(b);
    g_rw = w; g_rh = h;
    hand_init(comp);
    phase_init(comp);
    // FG motion must also work in a vehicle before the first gun redraw.
    if(!scene_depth_view())log("World 23 scene depth view unavailable");
    D3D11_BUFFER_DESC cbd = {144, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    if (FAILED(ID3D11Device_CreateBuffer(dev, &cbd, NULL, &g_cb))) return 0;
    {   // the sharpening pass: without it the output goes out as DLSS made it
        D3D11_TEXTURE2D_DESC sd = {w, h, 1, 1, fmt, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, 0};
        D3D11_BUFFER_DESC sbd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        int sok = world_compute("fgbsharp",sharp_src,"cs",D3DCOMPILE_OPTIMIZATION_LEVEL3,&g_sharp_cs) &&
                  SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &sd, NULL, &g_sharp)) &&
                  SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)g_sharp, NULL, &g_sharp_uav)) &&
                  SUCCEEDED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_srout[0], NULL, &g_srout_srv[0])) &&
                  SUCCEEDED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_srout[1], NULL, &g_srout_srv[1])) &&
                  SUCCEEDED(ID3D11Device_CreateBuffer(dev, &sbd, NULL, &g_sharp_cb));
        if (sok && FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_hud, NULL, &g_scene_srv)))
            log("frame bridge: World scene comparison unavailable");
        if (sok && FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_mv, NULL, &g_motion_srv)))
            log("frame bridge: motion edge correction unavailable");
        if (!sok) { g_sharp_cs = NULL; log("frame bridge: sharpening not available (back buffer format %u)", fmt); }
    }
    {   // the hole fill after the per-object pass (fill_src): the two copies of the vectors it reads
        D3D11_TEXTURE2D_DESC md = {w, h, 1, 1, DXGI_FORMAT_R16G16_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        D3D11_BUFFER_DESC fbd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        ID3DBlob *fb = NULL;
        int fok = SUCCEEDED(comp(fill_src, strlen(fill_src), "fgbfill", NULL, NULL, "cs", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &fb, NULL)) &&
                  SUCCEEDED(ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(fb), ID3D10Blob_GetBufferSize(fb), NULL, &g_fill_cs)) &&
                  SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &md, NULL, &g_mvcam)) && SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &md, NULL, &g_mvobj)) &&
                  SUCCEEDED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_mvcam, NULL, &g_mvcam_srv)) &&
                  SUCCEEDED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_mvobj, NULL, &g_mvobj_srv)) &&
                  SUCCEEDED(ID3D11Device_CreateBuffer(dev, &fbd, NULL, &g_fill_cb));
        if (fb) ID3D10Blob_Release(fb);
        if (!fok) { g_fill_cs = NULL; log("frame bridge: motion vector hole fill not available"); }
    }

    {   // the reactive mask for AMD FSR (react_src): shared as "react"; an older helper does not open it
        wchar_t rn[64];
        _snwprintf(rn, 64, L"Local\\fgb_%lu_react", (unsigned long)pid);
        D3D11_BUFFER_DESC rbd = {32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        ID3DBlob *rb = NULL;
        int rok = (g_react = shared_tex(w, h, DXGI_FORMAT_R8_UNORM, rw | D3D11_BIND_RENDER_TARGET, rn, &g_react_handle)) &&
                  SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)g_react, NULL, &g_react_uav)) &&
                  SUCCEEDED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)g_react, NULL, &g_react_rtv)) &&
                  SUCCEEDED(comp(react_src, strlen(react_src), "fgbreact", NULL, NULL, "cs", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &rb, NULL)) &&
                  SUCCEEDED(ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(rb), ID3D10Blob_GetBufferSize(rb), NULL, &g_react_cs)) &&
                  SUCCEEDED(ID3D11Device_CreateBuffer(dev, &rbd, NULL, &g_react_cb));
        if (rb) ID3D10Blob_Release(rb);
        if (!rok) { g_react_cs = NULL; log("frame bridge: AMD FSR reactive mask not available"); }
        else { float z[4] = {0}; ID3D11DeviceContext_ClearUnorderedAccessViewFloat(ctx, g_react_uav, z); }
    }
    {
        wchar_t un[64];
        _snwprintf(un, 64, L"Local\\fgb_%lu_ui", (unsigned long)pid);
        if (!(g_ui = shared_tex(w, h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, un, &g_ui_handle)) ||
            FAILED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)g_ui, NULL, &g_ui_rtv))) {
            g_ui_rtv = NULL;
            log("frame bridge: UI layer for frame generation not available");
        } else { float z[4] = {0}; ID3D11DeviceContext_ClearRenderTargetView(ctx, g_ui_rtv, z); }
    }
    // each named object must be new: one made first by another process under our name would be read and written by us
    int taken = 0;
    g_map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(FgbDisplayMap), n[0]);
    taken |= GetLastError() == ERROR_ALREADY_EXISTS;
    g_sh = g_map && !taken ? MapViewOfFile(g_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(FgbDisplayMap)) : NULL;
    g_wake = CreateEventW(NULL, FALSE, FALSE, n[1]);
    taken |= GetLastError() == ERROR_ALREADY_EXISTS;
    wchar_t n2[72];
    _snwprintf(n2, 72, L"%ls2", n[1]);
    g_wake2 = CreateEventW(NULL, FALSE, FALSE, n2);
    taken |= GetLastError() == ERROR_ALREADY_EXISTS;
    if (taken) { log("frame bridge: a shared object with the bridge's name already exists - off"); return 0; }
    if (!g_sh || !g_wake || !g_wake2) return 0;
    memset(g_sh, 0, sizeof(FgbDisplayMap));
    ((FgbExtended*)g_sh)->magic=FGB_SNAPSHOT_MAGIC;
    ((FgbDisplayMap*)g_sh)->display_magic=FGB_DISPLAY_MAGIC;
    g_sh->width = w; g_sh->height = h; g_sh->format = fmt; g_sh->hwnd = (uint32_t)(UINT_PTR)hwnd;
    g_hwnd = hwnd;
    g_sh->luid_lo = adesc.AdapterLuid.LowPart; g_sh->luid_hi = adesc.AdapterLuid.HighPart;
    g_sh->fg_frames = fg_frames;
    g_sh->render_w = g_rw; g_sh->render_h = g_rh; g_sh->sr_on = g_sr; g_sh->sr_preset = g_preset; g_sh->vsync_off = g_vsync_off;
    g_sh->fg_test_limit = g_fg_test_limit;
    g_sh->tech = g_tech;
    g_sh->proto = FGB_PROTO;

    // the helper (launch_helper)
    if (swprintf(g_cmd, _countof(g_cmd), L"\"%ls\" bridge %lu \"%ls\" \"%ls\"", helper_exe, (unsigned long)pid, sl_dir, log_dir) < 0) return 0;
    if (!launch_helper(0)) return 0;
    g_live = 1;
    start_watchdog();
    if (fg_frames > g_sh->fg_max) {   // NVIDIA's rules for this GPU (the helper asked Streamline)
        log("frame bridge: frame generation %ux asked, this GPU allows %ux at most - using that", fg_frames + 1, g_sh->fg_max + 1);
        g_sh->fg_frames = g_sh->fg_max;
    }
    log("frame bridge on: %ux%u format %u, frame generation %ux (this GPU allows %s)", w, h, fmt, g_sh->fg_frames + 1,
        !g_sh->fg_max ? "none" : g_sh->fg_max == 1 ? "2x" : g_sh->fg_max == 2 ? "up to 3x" : "up to 4x");
    static const char *const be[3] = {"none", "NVIDIA DLSS", "AMD FSR"};
    log("frame bridge: upscaling %s, frame generation %s%s", be[fgb_sr_backend() % 3], be[fgb_fg_backend() % 3],
        g_tech && !(g_sh->helper_caps & FGB_CAP_FSR) ? " (the add-on's helper is older and has no AMD FSR)" : "");
    return 1;
}

void fgb_set_fg(uint32_t frames_to_generate) { if (g_sh) g_sh->fg_frames = frames_to_generate > g_sh->fg_max ? g_sh->fg_max : frames_to_generate; }
unsigned fgb_fg_max(void) { return g_sh ? g_sh->fg_max : 0; }   // generated frames this GPU allows (0 = none)

// per-object motion (fgmotion.c): draws over the camera motion vectors, after the camera pass and before the inputs are
// published; gets the game's depth and this frame's jitter
static int (*g_motion_pass)(ID3D11Resource *depth, float jx, float jy);
void fgb_set_motion(int (*pass)(ID3D11Resource *depth, float jx, float jy)) { g_motion_pass = pass; }
ID3D11UnorderedAccessView *fgb_depth_uav(void) { return g_d32_uav; }
ID3D11Texture2D *fgb_depth_tex(void) { return g_d32; }   // the depth DLSS / FSR get (the motion pass: a scope glass's world behind)
ID3D11Texture2D *fgb_mv_texture(void) { return g_mv; }
// the UI layer's target for the game's draws after this frame's HUD-less point (NULL: none, or one of our own draws)
ID3D11RenderTargetView *fgb_ui_rtv(void) { return g_live && g_hud_done && !g_own_draw ? g_ui_rtv : NULL; }
ID3D11Texture2D *fgb_ui_tex(void) { return g_ui; }
ID3D11Texture2D *fgb_final_tex(void) { return g_final; }
ID3D11Texture2D *fgb_dlss_in(void) { return g_hud; }
ID3D11Texture2D *fgb_react_tex(void) { return g_react; }   // AMD FSR's reactive mask (the probe)
unsigned fgb_gl_react_frames(void) { unsigned n = g_gl_react_frames; g_gl_react_frames = 0; return n; }
static ID3D11Texture2D *g_sr_last;   // DLSS / FSR's output this frame (before the gun layer's composite)
ID3D11Texture2D *fgb_sr_out(void) { return g_sr_last; }
void fgb_set_frame_limit(uint32_t us) { if (g_sh) g_sh->frame_limit_us = us; }   // NVIDIA Reflex frame limit (0 none)
// DLSS preset for every mode, NVIDIA's number (10..13 = J..M, 0 its default per mode); the helper applies it from the next frame
void fgb_set_preset(unsigned preset) { if(g_live && g_preset!=preset)g_reset_next=1; g_preset = preset; if (g_sh) g_sh->sr_preset = preset; }
int fgb_helper_has_presets(void) { return g_sh && (g_sh->helper_caps & FGB_CAP_PRESET); }   // an older add-on's helper: 0
// V-Sync of the helper's presents (on by default: its frames never get windowed G-Sync, and without V-Sync they tear);
// off = the player's choice (g_vsync_off, above). An older helper keeps V-Sync on.
void fgb_set_vsync(int on) { g_vsync_off = !on; if (g_sh) g_sh->vsync_off = g_vsync_off; }
int fgb_helper_has_vsync(void) { return g_sh && (g_sh->helper_caps & FGB_CAP_VSYNC); }
// NVIDIA's driver Vertical sync for the helper (it overrides the choice above): FgbShared::driver_vsync, 0 unknown
int fgb_driver_vsync(void) { return g_sh && g_sh->helper_ok ? (int)g_sh->driver_vsync : 0; }
// Sharpening of the DLSS output: RCAS's con (exp2(-stops)), 0 off. Takes effect from the next frame.
void fgb_set_sharpness(float con) { g_sharpness = con; }
unsigned fgb_sharp_frames(void) { return g_sharp_frames; }   // frames sharpened so far
// Each helper counts from zero. Carry the last total over an F11 switch
// so the panel's unsigned half-second delta cannot jump by 2^32.
static uint32_t g_shown_base;
unsigned fgb_shown(void) { return g_shown_base + (g_sh ? g_sh->shown : 0); }
static void restart_counter(void) {
    g_shown_base = fgb_shown();
    g_sh->shown = 0;
}

// DLSS SR on / off and the render size (<= the output size; equal = DLAA). Takes effect from the next frame.
void fgb_set_sr(int on, UINT render_w, UINT render_h) {
    if(g_live && (g_sr!=on || (on && (render_w!=g_rw || render_h!=g_rh))))g_reset_next=1;
    g_sr = on;
    g_rw = on ? render_w : g_w; g_rh = on ? render_h : g_h;
    if (g_sh) { g_sh->render_w = g_rw; g_sh->render_h = g_rh; g_sh->sr_on = on; }
}

static float halton(unsigned i, unsigned b) {
    float f = 1, r = 0;
    for (; i; i /= b) { f /= b; r += f * (i % b); }
    return r;
}

// this frame's sub-pixel offset in render pixels (x right, y down; 0 with SR off): Halton(2, 3), 8 x (output / render)^2
// phases (NVIDIA's DLSS guide), the same value the helper passes to DLSS as the jitter
void fgb_jitter(float *jx, float *jy) {
    if (!g_sr || !fgb_active()) { *jx = *jy = 0; return; }
    unsigned phases = (unsigned)(8.0f * ((float)g_w / g_rw) * ((float)g_h / g_rh) + 0.5f);
    unsigned i = g_n % (phases ? phases : 8) + 1;
    *jx = g_jx = halton(i, 2) - 0.5f;
    *jy = g_jy = halton(i, 3) - 0.5f;
}

void fgb_set_jitter(float jx, float jy) { g_jx = jx; g_jy = jy; }
void fgb_jitter_at(int d, float *jx, float *jy) {   // dev: the offset of the frame d frames from this one (the panel's Jitter Test)
    unsigned phases = (unsigned)(8.0f * ((float)g_w / g_rw) * ((float)g_h / g_rh) + 0.5f);
    if (!phases) phases = 8;
    unsigned i = (g_n % phases + phases + (unsigned)d) % phases + 1;
    *jx = halton(i, 2) - 0.5f;
    *jy = halton(i, 3) - 0.5f;
}   // dev: this frame's offset replaced (the panel's "No jitter")
UINT fgb_render_w(void) { return g_rw; }
UINT fgb_render_h(void) { return g_rh; }

// GPU time per frame (AGENT_LOG 109: 120-135 fps without the add-on, ~75 with it, zoomed in on a clump of soldiers, with
// per-object motion on or off): timestamps around the wait for the helper, the HUD-less step, the Present step and the
// frame end, read back 6 frames later without waiting (not ready = counted as not read).
enum { TQ_DIS, TQ_W0, TQ_W1, TQ_H1, TQ_P0, TQ_END, TQ_M0, TQ_MW, TQ_M1, TQ_N };   // M0 / M1: around the per-object motion pass, MW: after its trees and plants
static ID3D11Query *g_tq[8][TQ_N];
static int g_tq_set[8], g_tq_failed;
static UINT64 g_tq_prev_end;
static uint32_t g_tq_prev_f = (uint32_t)-2;
static double g_gpu_ms[4];   // frame interval, stalled waiting for the helper, HUD-less step, Present step
static double g_gpu_cum[4];  // the same, totals since the start (fgb_gpu_totals: callers take differences)
static unsigned g_gpu_cumn[4];
static unsigned g_gpu_n[4], g_gpu_lost;
static double g_mp_gpu, g_mp_cpu;   // the motion pass with its hole fill, totals since the start (ms; fgb_motion_cost)
static unsigned g_mp_gpu_n, g_mp_cpu_n;
static double g_mp_wind;   // of g_mp_gpu: the trees and plants (M0..MW; the rest is the models and the hole fill)
static unsigned g_mp_wind_n;
static unsigned g_wait_queued, g_wait_frames;   // wait_previous: GPU waits queued, frames

static void tq(int k) {
    unsigned s = g_n % 8;
    if (g_tq_failed) return;
    if (!g_tq[s][k]) {
        D3D11_QUERY_DESC d = {k == TQ_DIS ? D3D11_QUERY_TIMESTAMP_DISJOINT : D3D11_QUERY_TIMESTAMP, 0};
        if (FAILED(ID3D11Device_CreateQuery(g_dev, &d, &g_tq[s][k]))) { g_tq_failed = 1; return; }
    }
    if (k == TQ_DIS) { ID3D11DeviceContext_Begin(g_ctx, (ID3D11Asynchronous *)g_tq[s][k]); g_tq_set[s] = 0; }
    else ID3D11DeviceContext_End(g_ctx, (ID3D11Asynchronous *)g_tq[s][k]);
    g_tq_set[s] |= 1 << k;
}

static void tq_read(uint32_t f) {
    unsigned s = f % 8;
    int set = g_tq_set[s];
    g_tq_set[s] = 0;
    if ((set & 1 << TQ_DIS) == 0 || (set & 1 << TQ_END) == 0) return;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
    UINT64 t[TQ_N] = {0};
    int ok = ID3D11DeviceContext_GetData(g_ctx, (ID3D11Asynchronous *)g_tq[s][TQ_DIS], &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
             !dj.Disjoint && dj.Frequency;
    for (int k = 1; k < TQ_N && ok; k++)
        if (set & 1 << k) ok = ID3D11DeviceContext_GetData(g_ctx, (ID3D11Asynchronous *)g_tq[s][k], &t[k], 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
    if (!ok) { g_gpu_lost++; return; }
    double ms = 1000.0 / (double)dj.Frequency;
    if (g_tq_prev_f == f - 1) { g_gpu_ms[0] += (double)(t[TQ_END] - g_tq_prev_end) * ms; g_gpu_n[0]++; g_gpu_cum[0] += (double)(t[TQ_END] - g_tq_prev_end) * ms; g_gpu_cumn[0]++; }
    g_tq_prev_end = t[TQ_END];
    g_tq_prev_f = f;
    if ((set & 3 << TQ_W0) == 3 << TQ_W0) { g_gpu_ms[1] += (double)(t[TQ_W1] - t[TQ_W0]) * ms; g_gpu_n[1]++; }
    if (set & 1 << TQ_H1) { g_gpu_ms[2] += (double)(t[TQ_H1] - t[TQ_W1]) * ms; g_gpu_n[2]++; g_gpu_cum[2] += (double)(t[TQ_H1] - t[TQ_W1]) * ms; g_gpu_cumn[2]++; }
    if (set & 1 << TQ_P0) { g_gpu_ms[3] += (double)(t[TQ_END] - t[TQ_P0]) * ms; g_gpu_n[3]++; }
    if ((set & 1 << TQ_M0) && (set & 1 << TQ_M1)) { g_mp_gpu += (double)(t[TQ_M1] - t[TQ_M0]) * ms; g_mp_gpu_n++; }
    if ((set & 1 << TQ_M0) && (set & 1 << TQ_MW)) { g_mp_wind += (double)(t[TQ_MW] - t[TQ_M0]) * ms; g_mp_wind_n++; }
}
void fgb_motion_wind_cost(double *gpu_ms, unsigned *n) { *gpu_ms = g_mp_wind; *n = g_mp_wind_n; }   // totals, as fgb_motion_cost
void fgb_gpu_totals(double *interval_ms, unsigned *intervals, double *hud_ms, unsigned *huds) {   // totals: GPU frame interval, HUD-less step
    *interval_ms = g_gpu_cum[0]; *intervals = g_gpu_cumn[0]; *hud_ms = g_gpu_cum[2]; *huds = g_gpu_cumn[2];
}
// the per-object motion pass: GPU ms (frames timed), main-thread ms (frames), totals since the start - callers take differences
void fgb_motion_cost(double *gpu_ms, unsigned *gpu_n, double *cpu_ms, unsigned *cpu_n) {
    *gpu_ms = g_mp_gpu; *gpu_n = g_mp_gpu_n; *cpu_ms = g_mp_cpu; *cpu_n = g_mp_cpu_n;
}

// per frame averages since the last call: GPU frame interval, stall on the helper, HUD-less step, Present step (ms)
void fgb_gpu_stats(double ms[4], unsigned *frames, unsigned *lost) {
    for (int i = 0; i < 4; i++) { ms[i] = g_gpu_n[i] ? g_gpu_ms[i] / g_gpu_n[i] : 0; g_gpu_ms[i] = 0; }
    *frames = g_gpu_n[0]; *lost = g_gpu_lost;
    memset(g_gpu_n, 0, sizeof g_gpu_n); g_gpu_lost = 0;
}
void fgb_wait_stats(unsigned *queued, unsigned *frames) {   // GPU waits for the helper queued / frames (wait_previous)
    *queued = g_wait_queued; *frames = g_wait_frames;
    g_wait_queued = g_wait_frames = 0;
}

// the GPU must not overwrite the shared textures before the helper has copied the previous frame (fence 2n)
// AGENT_LOG 109: with a Wait in the game's queue every frame, the game ran ~75 fps where it ran 120-135 without the
// add-on, its main thread blocked in D3D11 calls 3x as long, and the GPU was half idle: the driver holds the game's
// commands behind the Wait. Usually the helper has read the frame long before: the Wait is only queued when it has not.
static void wait_previous(void) {
    if (g_waited) return;
    g_waited = 1;
    tq(TQ_DIS);
    if (!g_n) return;
    g_wait_frames++;
    if (ID3D11Fence_GetCompletedValue(g_fdone) >= g_n) { tq(TQ_W1); return; }   // the helper has read frame n-1 already
    g_wait_queued++;
    tq(TQ_W0);
    ID3D11DeviceContext4_Wait(g_ctx4, g_fdone, g_n);
    tq(TQ_W1);
}

// main-thread time of the bridge per frame (AGENT_LOG 102: the game ran at 40 fps with the bridge vs 110 without)
static LARGE_INTEGER g_cpu_qf;
static double g_hud_ms, g_present_ms, g_pace_ms;
static unsigned g_cpu_frames;
static double ms_since(LARGE_INTEGER t0) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    if (!g_cpu_qf.QuadPart) QueryPerformanceFrequency(&g_cpu_qf);
    return (double)(t.QuadPart - t0.QuadPart) * 1000.0 / g_cpu_qf.QuadPart;
}
void fgb_cpu_stats(double *hud_ms, double *present_ms, double *pace_ms, unsigned *frames) {
    *hud_ms = g_hud_ms; *present_ms = g_present_ms; *pace_ms = g_pace_ms; *frames = g_cpu_frames;
    g_hud_ms = g_present_ms = g_pace_ms = 0; g_cpu_frames = 0;
}
static void fgb_hudless_(ID3D11Resource *input, ID3D11Resource *backbuffer, ID3D11Resource *depth, const float vp[16]);
static void depth_upscale(void);
// after the render's copy into dst: with the viewport shifted left (jx < 0) / up (jy < 0) the render's last column / row
// was never drawn (the clear colour: DLSS kept it and smeared it into lines along the right edge while the camera moved;
// Rome 2's player report, measured here too); it gets the one before it from src
static void jit_edge_fill(ID3D11DeviceContext *ctx, ID3D11Resource *dst, ID3D11Resource *src, UINT rw, UINT rh, float jx, float jy) {
    UINT dx = jx < 0 && rw > 1, dy = jy < 0 && rh > 1;
    if (dx) {
        D3D11_BOX b = {rw - 2, 0, 0, rw - 1, rh - dy, 1};
        ID3D11DeviceContext_CopySubresourceRegion(ctx, dst, 0, rw - 1, 0, 0, src, 0, &b);
    }
    if (dy) {
        D3D11_BOX b = {0, rh - 2, 0, rw - dx, rh - 1, 1};
        ID3D11DeviceContext_CopySubresourceRegion(ctx, dst, 0, 0, rh - 1, 0, src, 0, &b);
    }
    if (dx && dy) {
        D3D11_BOX b = {rw - 2, rh - 2, 0, rw - 1, rh - 1, 1};
        ID3D11DeviceContext_CopySubresourceRegion(ctx, dst, 0, rw - 1, rh - 1, 0, src, 0, &b);
    }
}
// input: where the HUD-less colour is read (its top-left render-size corner); backbuffer: where DLSS SR's output goes.
// The same for games that render below native size into the corner of full-size targets (Rome 2); Arma 3 renders into
// render-sized targets and scales up into the back buffer itself, so its input is a render-sized image of its own.
void fgb_hudless_in(ID3D11Resource *input, ID3D11Resource *backbuffer, ID3D11Resource *depth, const float vp[16]) {
    LARGE_INTEGER t0;
    QueryPerformanceCounter(&t0);
    fgb_hudless_(input, backbuffer, depth, vp);
    if (g_tq_set[g_n % 8] & 1 << TQ_W1) tq(TQ_H1);
    g_hud_ms += ms_since(t0);
}
void fgb_hudless(ID3D11Resource *backbuffer, ID3D11Resource *depth, const float vp[16]) { fgb_hudless_in(backbuffer, backbuffer, depth, vp); }
// after the SR round trip and ReShade's effects on its output (bridgeprobe.c): the back buffer, still without the UI, is
// frame generation's HUD-less image (a helper without FGB_CAP_HUD_POST keeps its SR output: the effects only in the final)
void fgb_hud_post(ID3D11Resource *backbuffer) {
    if (!fgb_active() || !g_hud_done || !(g_sh->helper_caps & FGB_CAP_HUD_POST)) return;
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_hud, backbuffer);
    g_hud_post = 1;
}
// the hole fill around the per-object pass (fill_src): begin keeps the camera-only vectors, end fills the holes. Also
// called by bridgetest (boxmv) around its own object vectors.
void fgb_fill_begin(void) {
    if (g_tq_set[g_n % 8] & 1 << TQ_M0) tq(TQ_MW);   // the motion pass's trees and plants are done (fgb_motion_wind_cost)
    if (g_fill_cs) ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_mvcam, (ID3D11Resource *)g_mv); }

void fgb_fill_end(UINT rw, UINT rh) {
    if (!g_fill_cs) return;
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_mvobj, (ID3D11Resource *)g_mv);
    struct { UINT w, h; float tol, unitk; } k = {rw, rh, g_world_filter ? 0 : 0.03f, !g_world_filter && g_react_uav && fgb_sr_backend() == 2 ? g_fill_unitk : 0};
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)g_fill_cb, 0, NULL, &k, 0, 0);
    // the game's compute bindings in the slots used, put back afterwards
    ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
    ID3D11ShaderResourceView *osrv[4] = {0}; ID3D11UnorderedAccessView *ouav[3] = {0}; ID3D11Buffer *ocb[2] = {0}, *cb[2]={g_fill_cb,g_cb};
    ID3D11DeviceContext_CSGetShader(g_ctx, &ocs, oci, &onci);
    ID3D11DeviceContext_CSGetShaderResources(g_ctx, 0, 4, osrv);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(g_ctx, 0, 3, ouav);
    ID3D11DeviceContext_CSGetConstantBuffers(g_ctx, 0, 2, ocb);
    ID3D11ShaderResourceView *srv[4] = {g_mvcam_srv, g_mvobj_srv, prior_depth_srv,rotation_frame==g_n?rotation_srv:NULL};
    ID3D11UnorderedAccessView *uav[3] = {g_mv_uav, g_d32_uav, g_react_uav};
    ID3D11DeviceContext_CSSetShader(g_ctx, g_fill_cs, NULL, 0);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 4, srv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 3, uav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 2, cb);
    ID3D11DeviceContext_Dispatch(g_ctx, (rw + 7) / 8, (rh + 7) / 8, 1);
    ID3D11ShaderResourceView *nsrv[4] = {0};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 4, nsrv);
    ID3D11DeviceContext_CSSetShader(g_ctx, ocs, onci ? oci : NULL, onci);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 4, osrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 3, ouav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 2, ocb);
    if (ocs) ID3D11ComputeShader_Release(ocs);
    for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
    for (int i = 0; i < 4; i++) if (osrv[i]) ID3D11ShaderResourceView_Release(osrv[i]);
    for (int i = 0; i < 3; i++) if (ouav[i]) ID3D11UnorderedAccessView_Release(ouav[i]);
    for(int i=0;i<2;i++)if(ocb[i]) ID3D11Buffer_Release(ocb[i]);
    g_fill_frames++;
    if (k.unitk > 0) g_react_frame = g_n;   // the mask holds this frame's units: the HUD-less step keeps it
}
unsigned fgb_fill_frames(void) { return g_fill_frames; }   // frames whose holes were filled so far
// the reactive mask around Attila's transparent-effects stage (bridgeprobe.c bp_enter); only while AMD FSR upscales
static int react_copy(ID3D11Texture2D **t, ID3D11ShaderResourceView **srv, ID3D11Resource *src) {
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src, &d);
    if (*t) { D3D11_TEXTURE2D_DESC o; ID3D11Texture2D_GetDesc(*t, &o);
        if (o.Width != d.Width || o.Height != d.Height || o.Format != d.Format) { ID3D11ShaderResourceView_Release(*srv); ID3D11Texture2D_Release(*t); *t = NULL; *srv = NULL; } }
    if (!*t) {
        if (d.SampleDesc.Count != 1 || d.ArraySize != 1) return 0;
        d.MipLevels = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.CPUAccessFlags = 0; d.MiscFlags = 0;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, t))) { *t = NULL; return 0; }
        if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)*t, NULL, srv))) { ID3D11Texture2D_Release(*t); *t = NULL; return 0; }
    }
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)*t, 0, 0, 0, 0, src, 0, NULL);
    return 1;
}
void fgb_react_begin(ID3D11Resource *hdr) {
    if (!g_react_cs || !fgb_active() || fgb_sr_backend() != 2 || !hdr) return;
    if (!react_copy(&g_opq, &g_opq_srv, hdr)) return;
    if (g_react_hdr) ID3D11Resource_Release(g_react_hdr);
    g_react_hdr = hdr; ID3D11Resource_AddRef(hdr);
    g_react_begun = g_n;
}
void fgb_react_end(void) {
    if (g_react_begun != g_n || !g_react_hdr || !react_copy(&g_cur, &g_cur_srv, g_react_hdr)) return;
    wait_previous();   // the helper may still read the previous frame's mask
    UINT rw = g_sr ? g_rw : g_w, rh = g_sr ? g_rh : g_h;
    struct { UINT w, h; float scale, cap, floor_, pad[3]; } k = {rw, rh, 1.0f, 0.9f, g_react_floor, {0, 0, 0}};
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)g_react_cb, 0, NULL, &k, 0, 0);
    ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
    ID3D11ShaderResourceView *osrv[2] = {0}; ID3D11UnorderedAccessView *ouav = NULL; ID3D11Buffer *ocb = NULL;
    ID3D11DeviceContext_CSGetShader(g_ctx, &ocs, oci, &onci);
    ID3D11DeviceContext_CSGetShaderResources(g_ctx, 0, 2, osrv);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(g_ctx, 0, 1, &ouav);
    ID3D11DeviceContext_CSGetConstantBuffers(g_ctx, 0, 1, &ocb);
    ID3D11ShaderResourceView *srv[2] = {g_opq_srv, g_cur_srv};
    ID3D11DeviceContext_CSSetShader(g_ctx, g_react_cs, NULL, 0);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 2, srv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 1, &g_react_uav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &g_react_cb);
    ID3D11DeviceContext_Dispatch(g_ctx, (rw + 7) / 8, (rh + 7) / 8, 1);
    ID3D11ShaderResourceView *nsrv[2] = {0};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 2, nsrv);
    ID3D11DeviceContext_CSSetShader(g_ctx, ocs, onci ? oci : NULL, onci);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 2, osrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 1, &ouav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &ocb);
    if (ocs) ID3D11ComputeShader_Release(ocs);
    for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
    for (int i = 0; i < 2; i++) if (osrv[i]) ID3D11ShaderResourceView_Release(osrv[i]);
    if (ouav) ID3D11UnorderedAccessView_Release(ouav);
    if (ocb) ID3D11Buffer_Release(ocb);
    g_react_frame = g_n;
    g_react_frames++;
}
unsigned fgb_react_frames(void) { return g_react_frames; }   // frames with a mask made so far
// What this GPU can run of NVIDIA's (the F11 panel's choices and recommendation): DLSS upscaling on an RTX, DLSS frame
// generation on an RTX 40 / 50. While the NVIDIA path runs, the helper's own answer (fg_max) decides; otherwise the name.
// shortcut: the name test misses workstation cards named without a 4-digit number (RTX A6000, Ada ones), fine for
// GeForce players; ask the helper if a player with one reports it.
static int fgb_fg_backend_nv(void) { return g_sh && g_sh->fg_backend <= 1; }   // 0 (older helper) or 1: NVIDIA's
void fgb_gpu_caps(int *dlss_sr, int *dlss_fg) {
    const wchar_t *r = g_gpu_vendor == 0x10DE ? wcsstr(g_gpu_name, L"RTX") : NULL;
    *dlss_sr = r != NULL;
    *dlss_fg = 0;
    if (r) {
        const wchar_t *d = r + 3;
        while (*d == L' ') d++;
        *dlss_fg = d[0] >= L'4' && d[0] <= L'9' && d[1] >= L'0' && d[1] <= L'9' && d[2] >= L'0' && d[2] <= L'9' && d[3] >= L'0' && d[3] <= L'9';
    }
    if (g_sh && g_sh->helper_ok && g_sh->fg_max && fgb_fg_backend_nv()) *dlss_fg = 1;
}
const wchar_t *fgb_gpu_name(void) { return g_gpu_name; }
static unsigned g_mv_frame = ~0u, invalid_depth_frame=~0u;
static void clear_projection(void){
    static const float zero[4]={0},farZ[4]={1,1,1,1};
    ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g_ctx,g_d32_uav,farZ);
    ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g_ctx,g_mv_uav,zero);
    g_have_prev=prior_valid=sky.valid=0;
    invalid_depth_frame=g_n;
    g_reset_next=1;
}
static LARGE_INTEGER last_scene_tick;
static double scene_gap_ms(void) {
    LARGE_INTEGER now,freq;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    double ms=last_scene_tick.QuadPart ? (now.QuadPart-last_scene_tick.QuadPart)*1000./freq.QuadPart : 0;
    last_scene_tick=now;
    return ms;
}
static D3D11_TEXTURE2D_DESC g_dfail;   // the depth buffer the copy failed for: not tried (and logged) again every frame
// Round only the completed clip-to-clip transform. Rounding the two world
// translations first loses small changes, especially on nearby terrain.
static void camera_input(double cur[16], const float vp[16]) {
    if (g_vpd_n == g_n) memcpy(cur, g_vpd, sizeof g_vpd);
    else for (int i = 0; i < 16; i++) cur[i] = vp[i];
}
static int camera_transform(const double cur[16], const double prev[16], float out[16]) {
    double inv[16];
    if (!inverse4(cur, inv)) return 0;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double t = 0;
            for (int k = 0; k < 4; k++) t += prev[i * 4 + k] * inv[k * 4 + j];
            out[i * 4 + j] = (float)t;
        }
    return 1;
}
// This frame's depth copy for DLSS and motion vectors (camera, then the per-object pass): once per frame, at the first
// call - fgb_motion_vectors() (another mod's early effects, right after the scene's geometry) or the HUD-less point.
// Returns 1 if they are made. Before writing, the GPU waits until the helper has read the previous frame's.
int fgb_make_vectors(ID3D11Resource *depth, const float vp[16]) {
    if (!fgb_active()) return 0;
    if (g_mv_frame == g_n) return 1;
    double gap=scene_gap_ms();
    discontinuity=0;
    double cur[16];
    camera_input(cur, vp);
    const double *prev = g_have_prev ? g_prev_vpd : cur;
    // depth: own copy (the game's depth may be bound as the depth target right now), read as R24 by the compute pass
    D3D11_TEXTURE2D_DESC dd;
    wait_previous();
    if(!depth)goto novec;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)depth, &dd);
    if (!memcmp(&dd, &g_dfail, sizeof dd)) goto novec;
    // A same-size fallback can have different samples or format. A failed
    // CopyResource has no HRESULT and would silently replay old geometry.
    if ((dd.Format!=DXGI_FORMAT_R24G8_TYPELESS && dd.Format!=DXGI_FORMAT_D24_UNORM_S8_UINT) ||
        dd.SampleDesc.Count!=1 || dd.MipLevels!=1 || dd.ArraySize!=1) {
        g_dfail=dd;
        g_log("frame bridge: incompatible depth %u (samples %u, mips %u, layers %u), clearing projection",
            dd.Format,dd.SampleDesc.Count,dd.MipLevels,dd.ArraySize);
        goto novec;
    }
    int sr = g_sr;
    UINT rw = sr ? g_rw : g_w, rh = sr ? g_rh : g_h;
    float jx = sr ? g_jx : 0, jy = sr ? g_jy : 0;
    int reuse = prior_valid && g_have_prev && g_world_filter && !g_reset_next && g_mv_frame+1==g_n;
    prior_valid=0;
    if (!g_dcopy || dd.Width != g_dw || dd.Height != g_dh) {
        if(g_dcopy)g_reset_next=1;
        reuse=0;
        D3D11_TEXTURE2D_DESC game = dd;
        if(prior_depth_srv) ID3D11ShaderResourceView_Release(prior_depth_srv);
        if(prior_depth) ID3D11Texture2D_Release(prior_depth);
        prior_depth=NULL; prior_depth_srv=NULL; reuse=0;
        if (g_dcopy_srv) ID3D11ShaderResourceView_Release(g_dcopy_srv);
        if (g_dcopy) ID3D11Texture2D_Release(g_dcopy);
        g_dcopy = NULL; g_dcopy_srv = NULL;
        dd.MiscFlags = 0; dd.CPUAccessFlags = 0; dd.Usage = D3D11_USAGE_DEFAULT;
        dd.Format=DXGI_FORMAT_R24G8_TYPELESS;
        dd.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd = {0};
        sd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &dd, NULL, &g_dcopy)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_dcopy, &sd, &g_dcopy_srv))) {
            if (g_dcopy) ID3D11Texture2D_Release(g_dcopy);
            g_dcopy = NULL;
            g_dfail = game;
            g_log("frame bridge: depth format %u with %u samples not supported - no motion vectors", game.Format, game.SampleDesc.Count);
            goto novec;
        }
        // Alternate two raw depth copies. Neither weapon reconstruction nor
        // the helper's post-processing can change this previous-frame depth.
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev,&dd,NULL,&prior_depth)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)prior_depth,&sd,&prior_depth_srv))) {
            if(prior_depth) ID3D11Texture2D_Release(prior_depth);
            prior_depth=NULL; prior_depth_srv=NULL;
            g_log("World 12 previous depth unavailable, retaining camera reprojection");
        }
        g_dw = dd.Width; g_dh = dd.Height;
    }
    if(prior_depth_srv){
        ID3D11Texture2D *t=g_dcopy; g_dcopy=prior_depth; prior_depth=t;
        ID3D11ShaderResourceView *s=g_dcopy_srv; g_dcopy_srv=prior_depth_srv; prior_depth_srv=s;
    }
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_dcopy, depth);
    float reproj[16];
    if (!camera_transform(cur, prev, reproj)) goto novec;
    float jump=view_jump(reproj);
    discontinuity=g_world_filter && g_have_prev && history_break(jump,gap);
    int zoom=0;
    if(g_world_filter && g_have_prev && fabsf(prior_eye_near/eye_near-1.f)>=.06f){
        // Discard the local surface guesses during a zoom. The geometric
        // depth and camera motion remain valid for DLAA and interpolation.
        zoom=reuse && prior_depth_srv;
        reuse=0;
        if(!clip_continuous(reproj,eye_near,prior_eye_near,jump))g_reset_next=1;
    }
    if(discontinuity){
        static unsigned breaks;
        reuse=0;
        g_reset_next=1;
        if(++breaks<=12 || breaks%100==0)
            g_log("World 23 temporal reset %u at frame %u: %s, gap %.1f ms",breaks,g_n,gap>100?"stall":"view change",gap);
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) goto novec;
    float *c = m.pData;
    memcpy(c, reproj, sizeof reproj);
    memset(c+16,0,16*sizeof *c);
    c[20]=world_range.lo; c[21]=world_range.hi;
    c[22]=previous_range.lo; c[23]=previous_range.hi;
    c[24]=eye_near; c[25]=prior_eye_near; c[26]=prior_eye_near/eye_near;
    prior_eye_near=eye_near;
    previous_range=world_range;
    c[16]=prior_jx; c[17]=prior_jy; c[18]=reuse && prior_depth_srv;
    prior_jx=jx; prior_jy=jy;
    prior_valid=g_world_filter && rw==g_w && rh==g_h;
    if(!prior_valid)c[18]=0;
    c[19]=zoom && prior_valid && !g_reset_next;
    c[32] = (float)rw; c[33] = (float)rh; c[34] = jx; c[35] = jy;
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cb, 0);
    // the game's compute bindings in the slots we use, put back afterwards
    ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
    ID3D11ShaderResourceView *osrv[3] = {0}; ID3D11UnorderedAccessView *ouav[2] = {0}; ID3D11Buffer *ocb = NULL;
    ID3D11DeviceContext_CSGetShader(g_ctx, &ocs, oci, &onci);
    ID3D11DeviceContext_CSGetShaderResources(g_ctx, 0, 3, osrv);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(g_ctx, 0, 2, ouav);
    ID3D11DeviceContext_CSGetConstantBuffers(g_ctx, 0, 1, &ocb);
    ID3D11UnorderedAccessView *uav[2] = {g_d32_uav, g_mv_uav};
    // hand_estimate runs a separate compute dispatch. Bind the camera
    // shader *after* that pass, even if it skipped this frame.
    ID3D11ShaderResourceView *inputs[3]={g_dcopy_srv,prior_depth_srv,reuse ? hand_estimate(rw,rh) : NULL};
    ID3D11DeviceContext_CSSetShader(g_ctx, g_cs, NULL, 0);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 3, inputs);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, uav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &g_cb);
    ID3D11DeviceContext_Dispatch(g_ctx, (rw + 7) / 8, (rh + 7) / 8, 1);
    ID3D11DeviceContext_CSSetShader(g_ctx, ocs, onci ? oci : NULL, onci);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 3, osrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, ouav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &ocb);
    if (ocs) ID3D11ComputeShader_Release(ocs);
    for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
    for(int i=0;i<3;i++)if(osrv[i])ID3D11ShaderResourceView_Release(osrv[i]);
    for (int i = 0; i < 2; i++) if (ouav[i]) ID3D11UnorderedAccessView_Release(ouav[i]);
    if (ocb) ID3D11Buffer_Release(ocb);
    if (g_motion_pass) {
        LARGE_INTEGER q0, q1, qf;
        QueryPerformanceCounter(&q0);
        if (g_tq_set[g_n % 8] & 1 << TQ_DIS) tq(TQ_M0);
        if (g_motion_pass(depth, jx, jy)) fgb_fill_end(rw, rh);   // the pass calls fgb_fill_begin after its wind draws
        if (g_tq_set[g_n % 8] & 1 << TQ_M0) tq(TQ_M1);
        QueryPerformanceCounter(&q1); QueryPerformanceFrequency(&qf);
        g_mp_cpu += (double)(q1.QuadPart - q0.QuadPart) * 1000 / qf.QuadPart; g_mp_cpu_n++;
    }
    if (0) {
novec:;
        clear_projection();
        discontinuity=1;
    }
    fgb_camera_rel(cur, prev, (float *)g_sh->vp, (float *)g_sh->prev_vp);
    memcpy(g_prev_vpd, cur, sizeof cur);
    g_have_prev = invalid_depth_frame!=g_n;
    g_mv_frame = g_n;
    return 1;
}

// The gun layer (DLSS_LOG 63): DLSS and frame generation leave the gun alone. bridgeprobe.c redraws every camera-locked
// draw but the lens and the glass at the render size (as the game, jittered) and at the output size (unjittered), HDR.
// Laid over DLSS's output and into the UI layer (frame generation pastes it as it is): where the output-size gun is,
// Arma's own finished gun (the HUD-less input at the render size, its jitter undone, only the gun's pixels, the same
// surface as the output pixel) times the detail the output size adds over its own 3x3 average, through Arma's local
// tone curve (measured from its finished gun against the render-size HDR). Arma's post-processing stays Arma's.
static ID3D11ShaderResourceView *g_gl_in[4], *g_gl_hud_srv;
static unsigned g_gl_frame = ~0u, g_gl_frames;
// the scope lens over white and black (bridgeprobe.c): [0] [1] render size, [2] [3] output size
static ID3D11ShaderResourceView *g_lr_in[4]; static unsigned g_lr_frame = ~0u;
static ID3D11PixelShader *g_lr_ps; static ID3D11BlendState *g_lr_bs_mul, *g_lr_bs_ui;
static int g_gl_fail;
static ID3D11VertexShader *g_gl_vs; static ID3D11PixelShader *g_gl_ps; static ID3D11Buffer *g_gl_cb;
static ID3D11BlendState *g_gl_bs; static ID3D11RasterizerState *g_gl_rs; static ID3D11DepthStencilState *g_gl_dss;
static ID3D11RenderTargetView *g_gl_bb_rtv; static ID3D11Resource *g_gl_bb;
static const char gl_src[] =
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
    "bool vis(int2 q) { float z = Dr.Load(int3(q, 0)); return z < 1 && abs(z - Dg.Load(int3(q, 0))) < 0.01 && Hr.Load(int3(q, 0)).a > 0.5; }\n"
    "float lum(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }\n"
    "float4 ps(float4 p : SV_Position) : SV_Target {\n"
    "  int2 o = int2(p.xy); float4 hoc = Ho.Load(int3(o, 0)); if (hoc.a <= 1.0 / 255) discard;\n"   // the clear glass: DLSS's world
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
    "  for (int a = -1; a <= 2; a++) for (int b = -1; b <= 2; b++) { int2 q = i0 + int2(b, a);\n"
    "    if (!vis(q) || abs(Dr.Load(int3(q, 0)) - zo) > tol) continue;\n"
    "    float3 lq = L.Load(int3(q, 0)).rgb, hq = Hr.Load(int3(q, 0)).rgb;\n"
    "    float x = log(lum(hq) + 1e-3), y = log(lum(lq) + 1e-3); sx += x; sy += y; sxx += x * x; sxy += x * y; n += 1;\n"
    "    float2 dq = abs(float2(q) - u); float wt = max(0, 1.5 - dq.x) * max(0, 1.5 - dq.y) + 1e-4; l += wt * lq; h += wt * hq; w += wt; }\n"
    "  l /= w; h /= w;\n"
    "  float3 hc = Ho.Load(int3(o, 0)).rgb, ha = 0; float na = 0;\n"
    "  for (int a = -2; a <= 2; a++) for (int b = -2; b <= 2; b++) { float zq = Do.Load(int3(o, 0), int2(b, a));\n"
    "    if (zq < 1 && abs(zq - zo) <= tol) { float wt = (3 - abs(a)) * (3 - abs(b)); ha += wt * Ho.Load(int3(o, 0), int2(b, a)).rgb; na += wt; } }\n"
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
    "bool seen(int2 q) { float z = Dr.Load(int3(q, 0)); return z < 1 && abs(z - Dg.Load(int3(q, 0))) < 0.01; }\n"
    // a glass's reticle: a thin line standing out of the glass around it (its alpha over the least in its 7x7 by more
    // than 0.3) - the smooth glass (RHS 3D's eyepiece: a picture of the world over the whole lens, its rim near opaque)
    // stays in what DLSS gets, with the world's motion (taken out and laid back, the 4K redraw scrambled its picture at the
    // lens's edge and unblending it washed the middle out grey)
    // (a glass over the opaque gun - alpha between 1 and 2 around - is the gun's: its opaque part filled, as before)
    "bool glass(int2 q) { float a = Hr.Load(int3(q, 0)).a; if (a > 0.3 && a <= 1 && seen(q)) { float m = 1; bool gb = false;\n"
    "    for (int y = -3; y <= 3; y++) for (int x = -3; x <= 3; x++) { float an = Hr.Load(int3(q + int2(x, y), 0)).a;\n"
    "      m = min(m, saturate(an)); gb = gb || (an > 1.001 && an < 1.999); }\n"
    "    if (gb ? a > 0.5 : a - m > 0.3) return true; }\n"
    "  return ret(q); }\n"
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
    "bool near(int2 q) { if (glass(q)) return true;\n"
    "  for (int i = 0; i < 4; i++) { int2 e = i == 0 ? int2(1, 0) : i == 1 ? int2(-1, 0) : i == 2 ? int2(0, 1) : int2(0, -1);\n"
    "    if (k.w < 1.5 && glass(q + e)) return true;\n"
    "    if (k.w < 0.5 ? glass(q + 2 * e) : k.w < 1.5 && glass(q + 2 * e) && halo(q, q - e)) return true; }\n"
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
    "  int stepX=min(48,6*(1+int(i-49)/2));\n"
    "  return i<49 ? localStep(i) : int2((i&1)?stepX:-stepX,0);}\n"
    "uint score(int2 center,int2 delta,uint lane){\n"
    "  if(priorGun[center+delta].a<1.999)return 0xffffffff;\n"
    "  float err=.005*(abs(delta.x)+abs(delta.y));\n"
    "  [unroll] for(int i=-1;i<=1;i++) [unroll] for(int j=-1;j<=1;j++) {\n"
    "    int2 q=center+int2(i,j)*3;\n"
    "    err+=min(.25,abs(feature(gunOut[q])-feature(priorGun[q+delta]))); }\n"
    "  return err<.45 ? (((uint)(err*65536)<<7)|lane) : 0xffffffff; }\n"
    "[numthreads(8, 8, 1)] void cs(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex) {\n"
    "  int2 center=int2(id.xy/8)*8+4;\n"
    "  if(lane==0){best=0xffffffff;fine=0xffffffff;} GroupMemoryBarrierWithGroupSync();\n"
    "  if(lane<63 && gunOut[center].a>=1.999) {\n"
    "    uint cost=score(center,offsetFor(lane),lane);\n"
    "    if(lane<28)cost=min(cost,score(center,offsetFor(lane+63),lane+63));\n"
    "    if(cost!=0xffffffff)InterlockedMin(best,cost);\n"
    "  } GroupMemoryBarrierWithGroupSync();\n"
    "  uint win=best&127; int2 move=offsetFor(win);\n"
    "  if(win>=49 && win<91 && lane<49){\n"
    "    uint cost=score(center,move+localStep(lane),lane); if(cost!=0xffffffff)InterlockedMin(fine,cost);\n"
    "  } GroupMemoryBarrierWithGroupSync();\n"
    "  if(fine!=0xffffffff)move+=localStep(fine&63);\n"
    "  if (id.x >= (uint)k.x || id.y >= (uint)k.y) return;\n"
    "  float4 c = world(int2(id.xy));\n"
    "  int2 p=int2(id.xy);\n"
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
    "  O[id.xy] = c; }\n";
static ID3D11ComputeShader *g_gli_cs; static ID3D11Texture2D *g_gli_tmp; static unsigned g_gl_react_frames; static ID3D11UnorderedAccessView *g_gli_uav;
static ID3D11Texture2D *g_gl_orig; static ID3D11ShaderResourceView *g_gl_orig_srv; static unsigned g_gl_orig_n = ~0u;   // Arma's picture before the fill
// while scoped, the lens (a see-through glass of the gun layer: its alpha up to 1) in the UI layer too, as the finished
// picture shows it: frame generation pastes the UI layer over its in-between frames as the next real frame has it, and
// the scope's ring and reticle were in it while the world through the lens was interpolated - half a frame behind: with
// the rifle's sway (0.7-1 px a frame, the probe) they shook against each other (in game, only with frame generation)
static const char lp_src[] =
    "Texture2D<float4> Ho : register(t0);\n"
    "Texture2D<float4> B : register(t1);\n"
    "float4 ps(float4 p : SV_Position) : SV_Target { int2 o = int2(p.xy); float a = Ho.Load(int3(o, 0)).a;\n"
    "  if (a <= 0.004 || a > 1) discard; return float4(B.Load(int3(o, 0)).rgb, 1); }\n";
static ID3D11PixelShader *g_lp_ps; static ID3D11Texture2D *g_lp_bb; static ID3D11ShaderResourceView *g_lp_srv; static int g_lp_fail;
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
static int gl_init(void) {
    pD3DCompile comp = (pD3DCompile)(void *)GetProcAddress(LoadLibraryExA("d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32), "D3DCompile");
    ID3DBlob *vb = NULL, *pb = NULL;
    D3D11_BLEND_DESC bd = {0};   // premultiplied over: the gun (alpha 1) replaces, a glass by its coverage (the UI layer's alpha too)
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_RASTERIZER_DESC rsd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, FALSE};
    D3D11_DEPTH_STENCIL_DESC dd = {0};
    D3D11_BUFFER_DESC kd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    int ok = comp && SUCCEEDED(comp(gl_src, strlen(gl_src), "fgbgl", NULL, NULL, "vs", "vs_5_0", 0, 0, &vb, NULL)) &&
             SUCCEEDED(comp(gl_src, strlen(gl_src), "fgbgl", NULL, NULL, "ps", "ps_5_0", 0, 0, &pb, NULL)) &&
             SUCCEEDED(ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &g_gl_vs)) &&
             SUCCEEDED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_gl_ps)) &&
             SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &kd, NULL, &g_gl_cb)) &&
             SUCCEEDED(ID3D11Device_CreateBlendState(g_dev, &bd, &g_gl_bs)) &&
             SUCCEEDED(ID3D11Device_CreateRasterizerState(g_dev, &rsd, &g_gl_rs)) &&
             SUCCEEDED(ID3D11Device_CreateDepthStencilState(g_dev, &dd, &g_gl_dss)) &&
             SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_hud, NULL, &g_gl_hud_srv)) &&
             scene_depth_view();
    if (pb) { ID3D10Blob_Release(pb); pb = NULL; }
    if (ok) {   // the lens's reticle: the output multiplied (colour x src), the UI layer black with coverage
        D3D11_BLEND_DESC m = {0}, u = {0};
        m.RenderTarget[0].BlendEnable = TRUE;
        m.RenderTarget[0].SrcBlend = D3D11_BLEND_ZERO; m.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_COLOR; m.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        m.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO; m.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; m.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        m.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        u = m;
        u.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        u.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; u.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        if (!(SUCCEEDED(comp(lr_src, strlen(lr_src), "fgblr", NULL, NULL, "ps", "ps_5_0", 0, 0, &pb, NULL)) &&
              SUCCEEDED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_lr_ps)) &&
              SUCCEEDED(ID3D11Device_CreateBlendState(g_dev, &m, &g_lr_bs_mul)) && SUCCEEDED(ID3D11Device_CreateBlendState(g_dev, &u, &g_lr_bs_ui)))) {
            g_lr_ps = NULL;
            g_log("frame bridge: a scope lens's reticle over DLSS NOT built");
        }
    }
    if (vb) ID3D10Blob_Release(vb);
    if (pb) ID3D10Blob_Release(pb);
    if (ok) {   // the fill (a typed UAV of the HUD-less format; without one the glass stays in what DLSS gets)
        D3D11_TEXTURE2D_DESC hd;
        ID3D11Texture2D_GetDesc(g_hud, &hd);
        UINT fs = 0;
        ID3D11Device_CheckFormatSupport(g_dev, hd.Format, &fs);
        D3D11_TEXTURE2D_DESC td = {hd.Width, hd.Height, 1, 1, hd.Format, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, 0},
                             od = {hd.Width, hd.Height, 1, 1, hd.Format, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        ID3DBlob *cb = NULL;
        if (!((fs & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) &&
              SUCCEEDED(comp(gli_src, strlen(gli_src), "fgbgli", NULL, NULL, "cs", "cs_5_0", 0, 0, &cb, NULL)) &&
              SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev, ID3D10Blob_GetBufferPointer(cb), ID3D10Blob_GetBufferSize(cb), NULL, &g_gli_cs)) &&
              SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_gli_tmp)) &&
              SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev, (ID3D11Resource *)g_gli_tmp, NULL, &g_gli_uav)) &&
              SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &od, NULL, &g_gl_orig)) &&
              SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_gl_orig, NULL, &g_gl_orig_srv)))) {
            g_gli_cs = NULL;
            g_log("frame bridge: the scope glass's opaque part stays in what DLSS / FSR get (HUD-less format %u)", hd.Format);
        }
        if (cb) ID3D10Blob_Release(cb);
    }
    g_log("frame bridge: gun layer composite %s", ok ? "ready" : "NOT built");
    return ok;
}
void fgb_gun_layer(ID3D11ShaderResourceView *cr, ID3D11ShaderResourceView *dr, ID3D11ShaderResourceView *co, ID3D11ShaderResourceView *dout) {
    g_gl_in[0] = cr; g_gl_in[1] = dr; g_gl_in[2] = co; g_gl_in[3] = dout; g_gl_frame = g_n;
}
unsigned fgb_gun_layer_frames(void) { unsigned n = g_gl_frames; g_gl_frames = 0; return n; }
void fgb_lens_layer(ID3D11ShaderResourceView *w1r, ID3D11ShaderResourceView *w0r, ID3D11ShaderResourceView *w1o, ID3D11ShaderResourceView *w0o) {
    g_lr_in[0] = w1r; g_lr_in[1] = w0r; g_lr_in[2] = w1o; g_lr_in[3] = w0o; g_lr_frame = g_n;
}
// aiming through a scope (bridgeprobe.c's scope_tick). The lens's motion was measured from its picture while scoped
// (block matching, DLSS_LOG 66): removed - it cost frame rate and the scope still swam under DLSS
static int g_scoped;
void fgb_set_scoped(int on) { g_scoped = on; }
void fgb_set_fill_mode(int m) { g_fill_mode = m < 0 || m > 2 ? 2 : m; }
// before DLSS / FSR: the glass's opaque part out of the HUD-less input (the game's compute bindings put back)
static unsigned g_sky_passes;
unsigned fgb_sky_passes(void) { return g_sky_passes; }
static ID3D11ShaderResourceView *early_rgb, *early_z;
static unsigned early_n = ~0u, separated_n = ~0u;
void fgb_background(ID3D11ShaderResourceView *rgb, ID3D11ShaderResourceView *z) {
    early_rgb=rgb; early_z=z; early_n=g_n;
}
static ID3D11Texture2D *gun_history;
static ID3D11ShaderResourceView *gun_history_srv;
static unsigned gun_history_n;
static int gun_history_valid;
static ID3D11Resource *gun_history_source(void) {
    ID3D11Resource *src=NULL;
    ID3D11ShaderResourceView_GetResource(g_gl_in[2],&src);
    if (!src) return NULL;
    static int failed;
    if (!gun_history && !failed) {
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src,&d);
        d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&gun_history)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource *)gun_history,NULL,&gun_history_srv))) {
            failed=1;
            if (gun_history) { ID3D11Texture2D_Release(gun_history); gun_history=NULL; }
            g_log("World: weapon history unavailable, keeping opaque motion stationary");
        }
    }
    return src;
}
static void gun_glass_fill(UINT rw, UINT rh) {
    if ((g_gl_frame != g_n && g_lr_frame != g_n) || g_gl_fail) return;
    if (!g_gl_ps && !gl_init()) { g_gl_fail = 1; return; }
    if (!g_gli_cs) return;
    ID3D11DeviceContext *c = g_ctx;
    int rm = g_react_uav && fgb_sr_backend() == 2 && g_gl_frame == g_n;   // FSR: the scope glass in its reactive mask
    float k[4] = {(float)rw, (float)rh, rm ? 1.0f : 0.0f, (float)g_fill_mode};
    ID3D11DeviceContext_UpdateSubresource(c, (ID3D11Resource *)g_gl_cb, 0, NULL, k, 0, 0);
    ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
    ID3D11ShaderResourceView *osrv[13] = {0}; ID3D11UnorderedAccessView *ouav[4] = {0}; ID3D11Buffer *ocb[2] = {0};
    ID3D11DeviceContext_CSGetShader(c, &ocs, oci, &onci);
    ID3D11DeviceContext_CSGetShaderResources(c, 0, 13, osrv);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(c, 0, 4, ouav);
    ID3D11DeviceContext_CSGetConstantBuffers(c, 0, 2, ocb);
    int gl = g_gl_frame == g_n, lr = g_lr_frame == g_n;
    int sky = gl && g_world_filter && rw == g_w && rh == g_h && g_gl_in[2] && g_gl_in[3];
    if (sky) g_sky_passes++;
    int use = sky && invalid_depth_frame!=g_n && g_dcopy_srv && g_cb && g_mv_uav && g_d32_uav;
    if (use) separated_n=g_n;
    int background=use && early_n==g_n && early_z;
    ID3D11Resource *source=use ? gun_history_source() : NULL;
    ID3D11ShaderResourceView *field=use && prior_valid && hand.valid && hand.frame==g_n && !g_reset_next && !discontinuity ? hand.view : NULL;
    ID3D11ShaderResourceView *in[13] = {g_gl_hud_srv, gl ? g_gl_in[0] : NULL, gl ? g_gl_in[1] : NULL, use ? g_dcopy_srv : g_gl_d32_srv, lr ? g_lr_in[0] : NULL, lr ? g_lr_in[1] : NULL,
        sky ? g_gl_in[2] : NULL, sky ? g_gl_in[3] : NULL, background ? early_rgb : NULL, background ? early_z : NULL,
        source && !g_reset_next && !discontinuity && gun_history_valid && gun_history_n+1==g_n ? gun_history_srv : NULL,field,field ? prior_depth_srv : NULL};
    ID3D11DeviceContext_CSSetShader(c, g_gli_cs, NULL, 0);
    ID3D11DeviceContext_CSSetShaderResources(c, 0, 13, in);
    ID3D11UnorderedAccessView *uv[4] = {g_gli_uav, rm ? g_react_uav : NULL, use ? g_d32_uav : NULL, use ? g_mv_uav : NULL};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c, 0, 4, uv, NULL);
    ID3D11Buffer *cb[2]={g_gl_cb,use ? g_cb : NULL};
    ID3D11DeviceContext_CSSetConstantBuffers(c, 0, 2, cb);
    ID3D11DeviceContext_Dispatch(c, (rw + 7) / 8, (rh + 7) / 8, 1);
    if (rm) { g_react_frame = g_n; g_gl_react_frames++; }   // the mask holds this frame's glass (kept for the helper)
    ID3D11ShaderResourceView *nsrv[13] = {0}; ID3D11UnorderedAccessView *nuav[4] = {0};
    ID3D11DeviceContext_CSSetShaderResources(c, 0, 13, nsrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c, 0, 4, nuav, NULL);
    if (source) {
        if (gun_history) {
            ID3D11DeviceContext_CopyResource(c,(ID3D11Resource *)gun_history,source);
            gun_history_n=g_n; gun_history_valid=1;
        }
        ID3D11Resource_Release(source);
    }
    D3D11_BOX box = {0, 0, 0, rw, rh, 1};
    ID3D11DeviceContext_CopySubresourceRegion(c, (ID3D11Resource *)g_gl_orig, 0, 0, 0, 0, (ID3D11Resource *)g_hud, 0, &box);   // kept for the composite
    g_gl_orig_n = g_n;
    ID3D11DeviceContext_CopySubresourceRegion(c, (ID3D11Resource *)g_hud, 0, 0, 0, 0, (ID3D11Resource *)g_gli_tmp, 0, &box);
    ID3D11DeviceContext_CSSetShader(c, ocs, onci ? oci : NULL, onci);
    ID3D11DeviceContext_CSSetShaderResources(c, 0, 13, osrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(c, 0, 4, ouav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(c, 0, 2, ocb);
    if (ocs) ID3D11ComputeShader_Release(ocs);
    for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
    for (int i = 0; i < 13; i++) if (osrv[i]) ID3D11ShaderResourceView_Release(osrv[i]);
    for (int i = 0; i < 4; i++) if (ouav[i]) ID3D11UnorderedAccessView_Release(ouav[i]);
    for (int i=0;i<2;i++) if (ocb[i]) ID3D11Buffer_Release(ocb[i]);
}
// a full-screen draw of ps into each target with its blend state (inputs t0.., constants k); the game's state put back
static void fs_draw(ID3D11RenderTargetView *const *t, ID3D11BlendState *const *tb, int nt, ID3D11PixelShader *pso,
                    ID3D11ShaderResourceView *const *in, int nin, const float k[4]) {
    ID3D11DeviceContext *c = g_ctx;
    ID3D11DeviceContext_UpdateSubresource(c, (ID3D11Resource *)g_gl_cb, 0, NULL, k, 0, 0);
    ID3D11RenderTargetView *rtv[8] = {0}; ID3D11DepthStencilView *dsv = NULL;
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, rtv, &dsv);
    D3D11_VIEWPORT vp[16]; UINT nvp = 16;
    ID3D11DeviceContext_RSGetViewports(c, &nvp, vp);
    ID3D11RasterizerState *rs = NULL; ID3D11DepthStencilState *dss = NULL; UINT sref = 0; ID3D11BlendState *bs = NULL; FLOAT bf[4]; UINT bm;
    ID3D11VertexShader *vs = NULL; ID3D11PixelShader *ps = NULL; ID3D11GeometryShader *gs = NULL; ID3D11HullShader *hs = NULL; ID3D11DomainShader *ds = NULL;
    ID3D11InputLayout *il = NULL; D3D11_PRIMITIVE_TOPOLOGY topo; ID3D11ShaderResourceView *srv[7] = {0}; ID3D11Buffer *pcb = NULL;
    ID3D11DeviceContext_RSGetState(c, &rs);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &dss, &sref);
    ID3D11DeviceContext_OMGetBlendState(c, &bs, bf, &bm);
    ID3D11DeviceContext_VSGetShader(c, &vs, NULL, NULL);
    ID3D11DeviceContext_PSGetShader(c, &ps, NULL, NULL);
    ID3D11DeviceContext_GSGetShader(c, &gs, NULL, NULL);
    ID3D11DeviceContext_HSGetShader(c, &hs, NULL, NULL);
    ID3D11DeviceContext_DSGetShader(c, &ds, NULL, NULL);
    ID3D11DeviceContext_IAGetInputLayout(c, &il);
    ID3D11DeviceContext_IAGetPrimitiveTopology(c, &topo);
    ID3D11DeviceContext_PSGetShaderResources(c, 0, 7, srv);
    ID3D11DeviceContext_PSGetConstantBuffers(c, 0, 1, &pcb);

    D3D11_VIEWPORT full = {0, 0, (float)g_w, (float)g_h, 0, 1};
    ID3D11ShaderResourceView *ns[7] = {0};
    for (int i = 0; i < nin && i < 7; i++) ns[i] = in[i];
    g_own_draw = 1;
    ID3D11DeviceContext_RSSetViewports(c, 1, &full);
    ID3D11DeviceContext_RSSetState(c, g_gl_rs);
    ID3D11DeviceContext_OMSetDepthStencilState(c, g_gl_dss, 0);
    ID3D11DeviceContext_VSSetShader(c, g_gl_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, pso, NULL, 0);
    ID3D11DeviceContext_GSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_HSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(c, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 7, ns);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 1, &g_gl_cb);
    for (int i = 0; i < nt; i++) {
        ID3D11DeviceContext_OMSetBlendState(c, tb[i], NULL, 0xFFFFFFFF);
        ID3D11DeviceContext_OMSetRenderTargets(c, 1, &t[i], NULL);
        ID3D11DeviceContext_Draw(c, 3, 0);
    }
    g_own_draw = 0;

    UINT nrt = 0;
    for (UINT i = 0; i < 8; i++) if (rtv[i]) nrt = i + 1;
    ID3D11DeviceContext_OMSetRenderTargets(c, nrt, rtv, dsv);
    ID3D11DeviceContext_RSSetViewports(c, nvp, vp);
    ID3D11DeviceContext_RSSetState(c, rs);
    ID3D11DeviceContext_OMSetDepthStencilState(c, dss, sref);
    ID3D11DeviceContext_OMSetBlendState(c, bs, bf, bm);
    ID3D11DeviceContext_VSSetShader(c, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, ps, NULL, 0);
    ID3D11DeviceContext_GSSetShader(c, gs, NULL, 0);
    ID3D11DeviceContext_HSSetShader(c, hs, NULL, 0);
    ID3D11DeviceContext_DSSetShader(c, ds, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(c, il);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, topo);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 7, srv);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 1, &pcb);
#define REL(x) if (x) (x)->lpVtbl->Release(x)
    for (int i = 0; i < 8; i++) REL(rtv[i]);
    REL(dsv); REL(rs); REL(dss); REL(bs); REL(vs); REL(ps); REL(gs); REL(hs); REL(ds); REL(il); REL(pcb);
    for (int i = 0; i < 7; i++) REL(srv[i]);
#undef REL
}
static int gl_targets(ID3D11Resource *backbuffer, ID3D11RenderTargetView **t) {   // the back buffer (if any), the UI layer
    if (backbuffer && backbuffer != g_gl_bb) {
        if (g_gl_bb_rtv) ID3D11RenderTargetView_Release(g_gl_bb_rtv);
        g_gl_bb_rtv = NULL; g_gl_bb = backbuffer;
        if (FAILED(ID3D11Device_CreateRenderTargetView(g_dev, backbuffer, NULL, &g_gl_bb_rtv))) g_gl_bb_rtv = NULL;
    }
    int nt = 0;
    if (backbuffer && g_gl_bb_rtv) t[nt++] = g_gl_bb_rtv;
    if (g_ui_rtv) t[nt++] = g_ui_rtv;
    return nt;
}
// this frame's gun layer over the back buffer (SR: DLSS's output there; NULL natively - the game drew the gun itself) and
// into the UI layer
static void gun_composite(ID3D11Resource *backbuffer, UINT rw, UINT rh, float jx, float jy) {
    if (g_gl_frame != g_n || g_gl_fail) return;
    if (!g_gl_ps && !gl_init()) { g_gl_fail = 1; return; }
    ID3D11RenderTargetView *t[2];
    int nt = gl_targets(backbuffer, t);
    if (!nt) return;
    ID3D11BlendState *tb[2] = {g_gl_bs, g_gl_bs};
    float k[4] = {(float)rw / g_w, (float)rh / g_h, jx, jy};
    // shortcut: without the fill (no typed UAV of the HUD-less format) both pictures are the one DLSS got - the glass
    // laid over the glass still in it (darker); every D3D11.0 GPU has typed UAVs of Arma's formats
    ID3D11ShaderResourceView *in[7] = {g_gl_orig_n == g_n ? g_gl_orig_srv : g_gl_hud_srv, g_gl_in[0], g_gl_in[1], g_gl_in[2], g_gl_in[3], separated_n == g_n ? g_dcopy_srv : g_gl_d32_srv, g_gl_hud_srv};
    fs_draw(t, tb, nt, g_gl_ps, in, 7, k);
    g_gl_frames++;
}
// a scope lens's reticle (DLSS_LOG 64), from the lens drawn over white and over black at the output size: how much of the
// world shows through each pixel against the most in its 9x9 (the lens's own shading cancels) - the output multiplied by
// it (the world DLSS made, darkened where the reticle is), the UI layer given black with the rest as coverage (frame
// generation pastes it)
static void lens_reticle(ID3D11Resource *backbuffer) {
    if (g_lr_frame != g_n || g_gl_fail) return;
    if (!g_gl_ps && !gl_init()) { g_gl_fail = 1; return; }
    if (!g_lr_ps) return;
    ID3D11RenderTargetView *t[2];
    int nt = gl_targets(backbuffer, t);
    if (!nt) return;
    ID3D11BlendState *tb[2] = {backbuffer && g_gl_bb_rtv ? g_lr_bs_mul : g_lr_bs_ui, g_lr_bs_ui};
    float k[4] = {0};
    fs_draw(t, tb, nt, g_lr_ps, g_lr_in + 2, 2, k);
}

static void lens_paste(ID3D11Resource *backbuffer) {
    if (!g_scoped || !backbuffer || !g_ui_rtv || g_gl_frame != g_n || g_gl_fail || g_lp_fail || !g_gl_in[2]) return;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)backbuffer, &d);
    if (g_lp_bb) {
        D3D11_TEXTURE2D_DESC e;
        ID3D11Texture2D_GetDesc(g_lp_bb, &e);
        if (e.Width != d.Width || e.Height != d.Height || e.Format != d.Format) {
            ID3D11ShaderResourceView_Release(g_lp_srv); ID3D11Texture2D_Release(g_lp_bb); g_lp_srv = NULL; g_lp_bb = NULL;
        }
    }
    if (!g_lp_ps) {
        pD3DCompile comp = (pD3DCompile)(void *)GetProcAddress(LoadLibraryExA("d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32), "D3DCompile");
        ID3DBlob *pb = NULL;
        if (!comp || FAILED(comp(lp_src, strlen(lp_src), "fgblp", NULL, NULL, "ps", "ps_5_0", 0, 0, &pb, NULL)) ||
            FAILED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_lp_ps))) {
            g_lp_ps = NULL; g_lp_fail = 1; g_log("frame bridge: the scope lens in the UI layer NOT built");
        }
        if (pb) ID3D10Blob_Release(pb);
        if (g_lp_fail) return;
    }
    if (!g_lp_bb) {
        d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc.Count = 1; d.SampleDesc.Quality = 0; d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.CPUAccessFlags = 0; d.MiscFlags = 0;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &g_lp_bb)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_lp_bb, NULL, &g_lp_srv))) {
            if (g_lp_bb) ID3D11Texture2D_Release(g_lp_bb);
            g_lp_bb = NULL; g_lp_srv = NULL; g_lp_fail = 1; g_log("frame bridge: the scope lens in the UI layer: no copy of the back buffer"); return;
        }
    }
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_lp_bb, backbuffer);
    ID3D11RenderTargetView *t[1] = {g_ui_rtv}; ID3D11BlendState *tb[1] = {g_gl_bs};
    ID3D11ShaderResourceView *in[2] = {g_gl_in[2], g_lp_srv};
    float k[4] = {0};
    fs_draw(t, tb, 1, g_lp_ps, in, 2, k);
}

static ID3D11ShaderResourceView *rider_labels(void);
static void recover_scene(UINT rw,UINT rh,float jx,float jy,int filter,int scale_fallback,int fallback) {
    float k[4] = {g_sharpness, jx, jy, (float)filter};
    if(scale_fallback){k[0]=0;k[1]=(float)rw;k[2]=(float)rh;k[3]=-1;}
    int track=filter && g_motion_srv && g_dcopy_srv && prior_valid && !fallback && sky_init();
    if(track){
        k[3]=(sky.valid && sky.frame+1==g_n && !discontinuity && !g_reset_next)?3:2;
        sky.frame=g_n;
    }
    sky.valid=track;
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)g_sharp_cb, 0, NULL, k, 0, 0);
    ID3D11ComputeShader *ocs = NULL; ID3D11ClassInstance *oci[D3D11_SHADER_MAX_INTERFACES]; UINT onci = _countof(oci);
    ID3D11ShaderResourceView *osrv[8] = {0}; ID3D11UnorderedAccessView *ouav[2] = {0}; ID3D11Buffer *ocb[2] = {0};
    ID3D11DeviceContext_CSGetShader(g_ctx, &ocs, oci, &onci);
    ID3D11DeviceContext_CSGetShaderResources(g_ctx, 0, 8, osrv);
    ID3D11DeviceContext_CSGetUnorderedAccessViews(g_ctx, 0, 2, ouav);
    ID3D11DeviceContext_CSGetConstantBuffers(g_ctx, 0, 2, ocb);
    ID3D11ShaderResourceView *bias=filter && prior_valid && !fallback && g_dcopy_srv ? phase_measure() : NULL;
    ID3D11DeviceContext_CSSetShader(g_ctx, g_sharp_cs, NULL, 0);
    ID3D11ShaderResourceView *inputs[8] = {g_srout_srv[g_n % 2], (filter || scale_fallback) ? g_scene_srv : NULL,
        filter && g_gl_frame == g_n && !g_gl_fail ? g_gl_in[2] : NULL, filter ? g_motion_srv : NULL,
        track ? g_dcopy_srv : NULL, k[3]==3 ? sky.read[1-(g_n&1)] : NULL,bias,
        filter && prior_valid && !fallback?rider_labels():NULL};
    ID3D11UnorderedAccessView *outputs[2]={g_sharp_uav,track?sky.write[g_n&1]:NULL};
    ID3D11Buffer *constants[2]={g_sharp_cb,track?g_cb:NULL};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 8, inputs);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, outputs, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 2, constants);
    ID3D11DeviceContext_Dispatch(g_ctx, (g_w + 7) / 8, (g_h + 7) / 8, 1);
    ID3D11ShaderResourceView *nsrv[8] = {0};
    ID3D11UnorderedAccessView *nuav[2] = {0};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 8, nsrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, nuav, NULL);
    ID3D11DeviceContext_CSSetShader(g_ctx, ocs, onci ? oci : NULL, onci);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 8, osrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, ouav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 2, ocb);
    if (ocs) ID3D11ComputeShader_Release(ocs);
    for (UINT i = 0; i < onci; i++) if (oci[i]) ID3D11ClassInstance_Release(oci[i]);
    for (int i = 0; i < 8; i++) if (osrv[i]) ID3D11ShaderResourceView_Release(osrv[i]);
    for (int i=0;i<2;i++) {
        if(ouav[i])ID3D11UnorderedAccessView_Release(ouav[i]);
        if(ocb[i])ID3D11Buffer_Release(ocb[i]);
    }
}

#include "rider_motion.h"
#include "overlay_guard.h"

static void fgb_hudless_(ID3D11Resource *input, ID3D11Resource *backbuffer, ID3D11Resource *depth, const float vp[16]) {
    if (!fgb_active()) return;
    wait_previous();
    if (g_react_uav && g_react_frame != g_n) { float z[4] = {0}; ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g_ctx, g_react_uav, z); }   // no effects stage this frame
    if (g_ui_rtv) { float z[4] = {0}; ID3D11DeviceContext_ClearRenderTargetView(g_ctx, g_ui_rtv, z); }   // the UI drawn after this point
    int sr = g_sr;
    UINT rw = sr ? g_rw : g_w, rh = sr ? g_rh : g_h;
    float jx = sr ? g_jx : 0, jy = sr ? g_jy : 0;
    D3D11_BOX box = {0, 0, 0, rw, rh, 1};
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)g_hud, 0, 0, 0, 0, input, 0, &box);
    jit_edge_fill(g_ctx, (ID3D11Resource *)g_hud, input, rw, rh, jx, jy);
    int obscured=sr && overlay_poll();
    if (!fgb_make_vectors(depth, vp)) return;
    gun_glass_fill(rw, rh);   // a scope glass's reticle out of what DLSS / FSR get (the gun layer lays it back)
    rider_frame(rw,rh);
    if(discontinuity){
        // Discard all vectors after the object and weapon passes. Retain
        // the new scene as a valid reference for the following frame.
        static const float zero[4]={0};
        ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g_ctx,g_mv_uav,zero);
    }
    g_hud_done = 1;
    if (!sr) { gun_composite(NULL, rw, rh, 0, 0); lens_reticle(NULL); lens_paste(backbuffer); return; }   // native: the game drew the gun - into the UI layer only
    // DLSS SR round trip: inputs ready (2n+1) -> the helper's DLSS output n % 2 (SR fence n+1) -> into the back buffer, then the UI
    g_sh->jitter_x = jx; g_sh->jitter_y = jy;
    ID3D11DeviceContext4_Signal(g_ctx4, g_fence, 2ull * g_n + 1);
    ID3D11DeviceContext_Flush(g_ctx);
    note_first_sr(g_n);
    if(g_sh->helper_caps & FGB_CAP_RESET_RING)
        g_sh->reset=fgb_reset_put(g_sh->reset,g_n,g_reset_next||discontinuity);
    fgb_snapshot(g_sh,g_n,obscured?FGB_COVERED:FGB_SCENE,g_reset_next||discontinuity);
    __atomic_store_n(&g_sh->sr_frames, g_n + 1, __ATOMIC_RELEASE);
    SetEvent(g_wake);
    SetEvent(g_wake2);
    // the GPU wait below must never wait for a helper that is gone (a D3D11 fence cannot be signalled from the CPU):
    // Wait for the helper to take the input. Its queue signals n+1 after submission.
    LARGE_INTEGER q0, q1, qf;
    QueryPerformanceCounter(&q0);
    QueryPerformanceFrequency(&qf);
    // A slow frame is not a dead helper: the helper waits for its earlier DLSS passes on the GPU, so a GPU stall (the
    // driver compiling ReShade's shaders when its effects load; Rome 2 1.8: a player lost DLSS "after ReShade loaded")
    // delays it. 6.9.0 gave up after 250 ms; now only when the helper has failed or exited, or after the watchdog deadline.
    double waited = 0;
    unsigned limit_ms = stall_limit_ms(__atomic_load_n(&g_sh->done, __ATOMIC_ACQUIRE));
    if (stall_limit_ms(g_n) > limit_ms) limit_ms = stall_limit_ms(g_n);
    for (int i = 0; __atomic_load_n(&g_sh->sr_done, __ATOMIC_ACQUIRE) < g_n + 1; i++) {
        // Avoid a clock read and floating-point division on every spin.
        // Poll every sleep during a long stall, since Sleep(1) can take 15 ms.
        if (!g_sh->error && (i & 63) != 0 && waited <= 20) {
            if (i < 2000) YieldProcessor(); else Sleep(0);
            continue;
        }
        QueryPerformanceCounter(&q1);
        waited = (q1.QuadPart - q0.QuadPart) * 1000.0 / qf.QuadPart;
        if (g_sh->error || waited > limit_ms || WaitForSingleObject(g_helper, 0) != WAIT_TIMEOUT) {
            g_sr_timeouts++;
            g_log("frame bridge: no DLSS output from the helper for frame %u (%.0f ms, helper %s) - bridge off", g_n, waited,
                  g_sh->error ? "failed" : WaitForSingleObject(g_helper, 0) != WAIT_TIMEOUT ? "gone" : "running");
            TerminateProcess(g_helper, 1);   // avoid another 5 s waiting for a frozen helper in fgb_stop
            g_live = 0;
            return;
        }
        if (i < 2000) YieldProcessor(); else Sleep(waited > 20 ? 1 : 0);
    }
    QueryPerformanceCounter(&q1);
    double ms = (q1.QuadPart - q0.QuadPart) * 1000.0 / qf.QuadPart;
    if (ms > 250 && g_sr_slow++ < 20) g_log("frame bridge: DLSS output for frame %u came after %.0f ms (the GPU was busy) - kept going", g_n, ms);
    g_sr_wait_ms += ms;
    if (ms > g_sr_wait_max) g_sr_wait_max = ms;
    g_sr_frames++;
    ID3D11DeviceContext4_Wait(g_ctx4, g_fsr, g_n + 1);
    int fallback=(g_sh->helper_caps & FGB_CAP_SNAPSHOT) && ((FgbExtended*)g_sh)->frame[g_n%4].failed;
    if(fallback){
        static unsigned failures;
        if(++failures<=8 || failures%100==0)g_log("World 23 SR fallback at frame %u (%u failures)",g_n,failures);
        g_reset_next=1;g_have_prev=prior_valid=gun_history_valid=0;
        if(rw==g_w && rh==g_h)
            ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)g_srout[g_n%2],(ID3D11Resource*)g_hud);
        else if(!g_sharp_cs || !g_scene_srv){
            g_log("World 23 SR fallback unavailable, bridge off");
            g_live=0;return;
        }
    }
    int filter = g_world_filter && rw == g_w && rh == g_h && g_scene_srv;
    int scale_fallback=fallback && (rw!=g_w || rh!=g_h);
    if ((g_sharpness > 0 || filter || scale_fallback) && g_sharp_cs) {   // the game's compute bindings in the slots used, put back afterwards
        recover_scene(rw,rh,jx,jy,filter,scale_fallback,fallback);
        ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_srout[g_n % 2], (ID3D11Resource *)g_sharp);   // frame generation's HUD-less image
        ID3D11DeviceContext_CopyResource(g_ctx, backbuffer, (ID3D11Resource *)g_sharp);
        if (g_sharpness > 0) g_sharp_frames++;
        if (filter) g_filtered_frames++;
    } else ID3D11DeviceContext_CopyResource(g_ctx, backbuffer, (ID3D11Resource *)g_srout[g_n % 2]);
    g_sr_last = g_srout[g_n % 2];
    gun_composite(backbuffer, rw, rh, jx, jy);   // the gun over DLSS's output (and into the UI layer)
    lens_reticle(backbuffer);   // a scope lens's reticle over it
    lens_paste(backbuffer);   // while scoped, the lens into the UI layer too (with its ring and reticle)
    if (rw < g_w || rh < g_h) depth_upscale();
}

// Below native size (AGENT_LOG 103) the game's depth buffer holds the scene shrunk into its top-left corner, but what the
// game draws after the HUD-less point is full size and depth tested against it (unit icons, outlines: half of the unit
// icons were hidden with Performance). So the depth goes back to full size here: a full-screen pass writes each pixel's
// depth from the copy taken above (nearest render pixel), stencil and colour untouched.
static const char up_src[] =
    "Texture2D<float> d : register(t0);\n"
    "cbuffer c : register(b1) { float4 pad[8]; float4 sz; }\n"
    "float4 vs(uint i : SV_VertexID) : SV_Position { float2 t = float2((i << 1) & 2, i & 2); return float4(t * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
    "float ps(float4 p : SV_Position) : SV_Depth { uint w, h; d.GetDimensions(w, h); return d.Load(int3(p.xy * sz.xy / float2(w, h), 0)); }\n";
static ID3D11VertexShader *g_up_vs;
static ID3D11PixelShader *g_up_ps;
static ID3D11DepthStencilState *g_up_dss;
static ID3D11RasterizerState *g_up_rs;
static int g_up_failed;
static unsigned g_up_frames;

static void depth_upscale(void) {
    if (g_up_failed || !g_dcopy_srv) return;
    if (!g_up_vs) {
        pD3DCompile comp = (pD3DCompile)(void *)GetProcAddress(LoadLibraryExA("d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32), "D3DCompile");
        ID3DBlob *v = NULL, *f = NULL;
        D3D11_DEPTH_STENCIL_DESC dd = {TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_ALWAYS, FALSE, 0, 0, {0}, {0}};
        D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, FALSE};
        if (!comp || FAILED(comp(up_src, strlen(up_src), "fgb_up", NULL, NULL, "vs", "vs_5_0", 0, 0, &v, NULL)) ||
            FAILED(comp(up_src, strlen(up_src), "fgb_up", NULL, NULL, "ps", "ps_5_0", 0, 0, &f, NULL)) ||
            FAILED(ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(v), ID3D10Blob_GetBufferSize(v), NULL, &g_up_vs)) ||
            FAILED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(f), ID3D10Blob_GetBufferSize(f), NULL, &g_up_ps)) ||
            FAILED(ID3D11Device_CreateDepthStencilState(g_dev, &dd, &g_up_dss)) || FAILED(ID3D11Device_CreateRasterizerState(g_dev, &rd, &g_up_rs))) {
            g_log("frame bridge: depth upscale pass not built - the UI may be hidden below native size");
            g_up_failed = 1;
        }
        if (v) ID3D10Blob_Release(v);
        if (f) ID3D10Blob_Release(f);
        if (g_up_failed) return;
    }
    ID3D11DeviceContext *c = g_ctx;
    ID3D11RenderTargetView *rtv[8] = {0}; ID3D11DepthStencilView *dsv = NULL;
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, rtv, &dsv);
    if (!dsv) { for (int i = 0; i < 8; i++) if (rtv[i]) ID3D11RenderTargetView_Release(rtv[i]); return; }
    D3D11_VIEWPORT vp[16]; UINT nvp = 16;
    ID3D11DeviceContext_RSGetViewports(c, &nvp, vp);
    ID3D11RasterizerState *rs = NULL; ID3D11DepthStencilState *dss = NULL; UINT sref = 0;
    ID3D11VertexShader *vs = NULL; ID3D11PixelShader *ps = NULL; ID3D11GeometryShader *gs = NULL; ID3D11HullShader *hs = NULL; ID3D11DomainShader *ds = NULL;
    ID3D11InputLayout *il = NULL; D3D11_PRIMITIVE_TOPOLOGY topo; ID3D11ShaderResourceView *srv = NULL; ID3D11Buffer *cb = NULL;
    ID3D11DeviceContext_RSGetState(c, &rs);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &dss, &sref);
    ID3D11DeviceContext_VSGetShader(c, &vs, NULL, NULL);
    ID3D11DeviceContext_PSGetShader(c, &ps, NULL, NULL);
    ID3D11DeviceContext_GSGetShader(c, &gs, NULL, NULL);
    ID3D11DeviceContext_HSGetShader(c, &hs, NULL, NULL);
    ID3D11DeviceContext_DSGetShader(c, &ds, NULL, NULL);
    ID3D11DeviceContext_IAGetInputLayout(c, &il);
    ID3D11DeviceContext_IAGetPrimitiveTopology(c, &topo);
    ID3D11DeviceContext_PSGetShaderResources(c, 0, 1, &srv);
    ID3D11DeviceContext_PSGetConstantBuffers(c, 1, 1, &cb);

    D3D11_VIEWPORT full = {0, 0, (float)g_w, (float)g_h, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(c, 0, NULL, dsv);
    ID3D11DeviceContext_RSSetViewports(c, 1, &full);
    ID3D11DeviceContext_RSSetState(c, g_up_rs);
    ID3D11DeviceContext_OMSetDepthStencilState(c, g_up_dss, 0);
    ID3D11DeviceContext_VSSetShader(c, g_up_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, g_up_ps, NULL, 0);
    ID3D11DeviceContext_GSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_HSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(c, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &g_dcopy_srv);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 1, 1, &g_cb);
    ID3D11DeviceContext_Draw(c, 3, 0);
    if (!g_up_frames++) g_log("frame bridge: depth buffer back to full size after DLSS (render %ux%u)", g_rw, g_rh);

    UINT nrt = 0;
    for (UINT i = 0; i < 8; i++) if (rtv[i]) nrt = i + 1;
    ID3D11DeviceContext_OMSetRenderTargets(c, nrt, rtv, dsv);
    ID3D11DeviceContext_RSSetViewports(c, nvp, vp);
    ID3D11DeviceContext_RSSetState(c, rs);
    ID3D11DeviceContext_OMSetDepthStencilState(c, dss, sref);
    ID3D11DeviceContext_VSSetShader(c, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, ps, NULL, 0);
    ID3D11DeviceContext_GSSetShader(c, gs, NULL, 0);
    ID3D11DeviceContext_HSSetShader(c, hs, NULL, 0);
    ID3D11DeviceContext_DSSetShader(c, ds, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(c, il);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, topo);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &srv);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 1, 1, &cb);
    for (int i = 0; i < 8; i++) if (rtv[i]) ID3D11RenderTargetView_Release(rtv[i]);
    ID3D11DepthStencilView_Release(dsv);
#define REL(x) if (x) (x)->lpVtbl->Release(x)
    REL(rs); REL(dss); REL(vs); REL(ps); REL(gs); REL(hs); REL(ds); REL(il); REL(srv); REL(cb);
#undef REL
}

void fgb_sr_stats(unsigned *frames, unsigned *timeouts, double *wait_avg_ms, double *wait_max_ms) {
    *frames = g_sr_frames; *timeouts = g_sr_timeouts;
    *wait_avg_ms = g_sr_frames ? g_sr_wait_ms / g_sr_frames : 0; *wait_max_ms = g_sr_wait_max;
    g_sr_frames = 0; g_sr_wait_ms = g_sr_wait_max = 0;
}

// The helper keeps a small ring of per-frame tokens. A slow present must
// never let the producer lap it. Spin briefly, then sleep during long stalls.
static int pace_previous(uint32_t target) {
    if (__atomic_load_n(&g_sh->done, __ATOMIC_ACQUIRE) >= target) return 1;
    ULONGLONG start = GetTickCount64();
    unsigned limit = stall_limit_ms(target - 1);
    int slow = 0;
    for (unsigned i = 0; __atomic_load_n(&g_sh->done, __ATOMIC_ACQUIRE) < target; i++) {
        if (g_sh->error) return 0;
        if (slow || (i & 1023) == 1023) {
            ULONGLONG elapsed = GetTickCount64() - start;
            if (elapsed >= limit || WaitForSingleObject(g_helper, 0) != WAIT_TIMEOUT)
                return __atomic_load_n(&g_sh->done, __ATOMIC_ACQUIRE) >= target;
            slow = elapsed >= 20;
        }
        if (i < 200) YieldProcessor(); else Sleep(slow ? 1 : 0);
    }
    return 1;
}

#include "fg_compose.h"
// The HUD-less color was copied earlier. Pack depth and final vectors
// after any FG correction, before the helper can read the shared textures.
static HistoryPack pack_history;
void fgb_history_callback(HistoryPack pack){pack_history=pack;}
void fgb_present(ID3D11Resource *backbuffer) {
    if (!fgb_active()) return;
    g_present_tid = GetCurrentThreadId();
    LARGE_INTEGER t0, tp;
    QueryPerformanceCounter(&t0);
    wait_previous();
    tq(TQ_P0);
    if (!g_hud_done) {
        // Menu/loading frames own the same shared depth and motion textures.
        // Clear *after* the helper has finished reading the preceding frame.
        clear_projection();
        g_sh->jitter_x=g_sh->jitter_y=0;
        memcpy((void*)g_sh->prev_vp,(const void*)g_sh->vp,sizeof g_sh->vp);
        ID3D11DeviceContext_CopyResource(g_ctx,(ID3D11Resource*)g_hud,backbuffer);
    }
    if (!g_hud_done && g_ui_rtv) { float z[4] = {0}; ID3D11DeviceContext_ClearRenderTargetView(g_ctx, g_ui_rtv, z); }   // and no UI apart from it
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_final, backbuffer);
    compose.compared=0;
    int covered=g_hud_done && g_sr && (g_sh->helper_caps&FGB_CAP_OVERLAY) &&
        ((FgbExtended*)g_sh)->frame[g_n%4].scene==FGB_COVERED;
    uint32_t requested=g_hud_done && g_sr ? fgb_display(g_sh,g_n).fg : g_sh->fg_frames;
    uint32_t frame_fg=covered || (!g_hud_done && (g_sh->helper_caps&FGB_CAP_SNAPSHOT))?0:requested;
    overlay_sample(g_sr_last==g_srout[g_n%2]?g_srout_srv[g_n%2]:NULL);
    if(g_world_filter && g_hud_done && g_ui_rtv && frame_fg && fgb_fg_backend_nv() &&
       g_sr && !g_hud_post && g_rw==g_w && g_rh==g_h && g_sr_last==g_srout[g_n%2])
        compose_frame(g_srout_srv[g_n%2]);
    if(pack_history){
        unsigned passes=((g_reset_next || discontinuity || !g_hud_done)?WORLD_RESET:0) |
                        (covered?WORLD_COVERED:0) | (!g_hud_done?WORLD_NO_SCENE:0) |
                        (rider_labels()?WORLD_RIDER:0) | (sweep_view()?WORLD_SWEEP:0) |
                        (hand.valid && hand.frame==g_n ? WORLD_HAND_PASS:0) |
                        (sky.valid && sky.frame==g_n ? WORLD_SKY_PASS:0) |
                        (compose.compared?WORLD_FG_COMPARE:0) |
                        (invalid_depth_frame==g_n ? WORLD_NO_DEPTH:0);
        pack_history(compose.compared?g_mvobj_srv:NULL,frame_fg,passes,
            rider_labels(),sweep_view(),requested,rider_labels()?g_dcopy_srv:NULL);
    }
    tq(TQ_END);
    if (!g_tq_failed && g_tq[g_n % 8][TQ_DIS]) ID3D11DeviceContext_End(g_ctx, (ID3D11Asynchronous *)g_tq[g_n % 8][TQ_DIS]);
    if (g_n >= 6) tq_read(g_n - 6);
    ID3D11DeviceContext4_Signal(g_ctx4, g_fence, 2ull * g_n + 2);
    ID3D11DeviceContext_Flush(g_ctx);
    if (g_lat_cap && g_n) {
        g_lat_frames++;
        if (ID3D11Fence_GetCompletedValue(g_fence) < 2ull * g_n && (g_lat_ev || (g_lat_ev = CreateEventW(NULL, FALSE, FALSE, NULL))) &&
            SUCCEEDED(ID3D11Fence_SetEventOnCompletion(g_fence, 2ull * g_n, g_lat_ev))) {
            LARGE_INTEGER tl;
            QueryPerformanceCounter(&tl);
            WaitForSingleObject(g_lat_ev, 100);   // a GPU that stopped (device lost) must not hang the game
            g_lat_ms += ms_since(tl);
            g_lat_waits++;
        }
    }
    if(g_sh->helper_caps & FGB_CAP_RESET_RING){
        if(!g_hud_done || !g_sr)
            g_sh->reset=fgb_reset_put(g_sh->reset,g_n,!g_hud_done || g_reset_next || discontinuity);
    } else g_sh->reset = !g_hud_done || g_reset_next;
    if(!g_hud_done || !g_sr)
        fgb_snapshot(g_sh,g_n,g_hud_done,!g_hud_done||g_reset_next||discontinuity);
    g_reset_next = !g_hud_done || !g_have_prev;
    // frame generation's HUD-less image after SR: the game's own (fgb_hud_post) or the helper's SR output
    uint32_t bit = 1u << (g_n % 32);
    g_sh->hud_post = g_hud_post && g_hud_done ? g_sh->hud_post | bit : g_sh->hud_post & ~bit;
    // a frame without the scene (menu, pause, loading): the next one counts the camera as not moved, not as moved
    // since the last scene frame, seconds ago (one frame of huge wrong motion vectors: a smear after every menu)
    if (!g_hud_done || !g_have_prev) {gun_history_valid=compose.valid=sky.valid=0;last_scene_tick.QuadPart=0;}
    __atomic_store_n(&g_sh->frames, g_n + 1, __ATOMIC_RELEASE);
    SetEvent(g_wake);
    SetEvent(g_wake2);
    QueryPerformanceCounter(&tp);
    if (!pace_previous(g_n)) {
        g_pace_timeouts++;
        g_log("frame bridge: previous present %u did not complete - falling back", g_n);
        g_live = 0;
    }
    g_pace_ms += ms_since(tp);
    g_present_ms += ms_since(t0);
    g_cpu_frames++;
    g_n++;
    g_hud_done = g_waited = g_hud_post = 0;
    g_jx = g_jy = 0;   // a frame that never asked fgb_jitter() is not jittered
}

unsigned fgb_frames(void) { return g_n; }
void fgb_set_latency_cap(int on) { g_lat_cap = on; }
void fgb_latency_stats(double *wait_ms, unsigned *waits, unsigned *frames) {   // totals since the start: callers take differences
    *wait_ms = g_lat_ms; *waits = g_lat_waits; *frames = g_lat_frames;
}
unsigned fgb_pace_timeouts(void) { return g_pace_timeouts; }

// The game's GPU waits on the helper's fences (wait_previous, the DLSS pickup in fgb_hudless) end only when the helper
// signals them. With the helper gone (quit mid-frame, crashed) they would hang the game's GPU (driver reset): the fences
// are signalled past any frame here, through a D3D12 device on the game's GPU (a D3D11 fence has no CPU Signal).
static void release_gpu_waits(void) {
    static const GUID iid_dxgi_device = {0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}};
    static const GUID iid_d3d12_device = {0x189819f1, 0x1db6, 0x4b57, {0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7}};
    static const GUID iid_d3d12_fence = {0x0a753dcf, 0xc4d8, 0x4b91, {0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76}};
    HMODULE m = LoadLibraryExA("d3d12.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    PFN_D3D12_CREATE_DEVICE create = m ? (PFN_D3D12_CREATE_DEVICE)(void *)GetProcAddress(m, "D3D12CreateDevice") : NULL;
    IDXGIDevice *xd = NULL; IDXGIAdapter *ad = NULL; ID3D12Device *d = NULL;
    int n = 0;
    if (create && SUCCEEDED(ID3D11Device_QueryInterface(g_dev, &iid_dxgi_device, (void **)&xd)) && SUCCEEDED(IDXGIDevice_GetAdapter(xd, &ad)) &&
        SUCCEEDED(create((IUnknown *)ad, D3D_FEATURE_LEVEL_11_0, &iid_d3d12_device, (void **)&d))) {
        HANDLE fences[2] = {g_handles[1], g_handles[2]};   // fsr, fdone
        for (int i = 0; i < 2; i++) {
            ID3D12Fence *f = NULL;
            if (fences[i] && SUCCEEDED(ID3D12Device_OpenSharedHandle(d, fences[i], &iid_d3d12_fence, (void **)&f))) {
                n += SUCCEEDED(ID3D12Fence_Signal(f, 1ull << 62));
                ID3D12Fence_Release(f);
            }
        }
        ID3D12Device_Release(d);
    }
    if (ad) IDXGIAdapter_Release(ad);
    if (xd) IDXGIDevice_Release(xd);
    if (m) FreeLibrary(m);
    g_log("frame bridge: %d of 2 helper fences released for the game's GPU", n);
}

// ---- Watchdog (AGENT_LOG 108: the game froze leaving a battle, Windows closed it as not responding). A helper that stops
// finishing frames leaves the game's GPU waiting for it for good (wait_previous), and the game's next Present then blocks:
// nothing on the main thread can notice. This thread does: a frame handed over and nothing finished by the deadline -> the
// helper is stopped and its fences released, the game's GPU goes on, and its next Present finds the helper gone (bridge
// off, fallback). It logs where the main thread is then, and once per stall when the game stops presenting for 5 s.
static void log_thread_stack(DWORD tid, const char *what) {
    HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, tid);
    if (!t) return;
    static UINT_PTR stack[4096];
    unsigned n = 0;
    UINT_PTR eip = 0;
    CONTEXT c = {.ContextFlags = CONTEXT_CONTROL};
    // only a copy while it is suspended: it may hold the loader or heap lock (module lookups and logging come after)
    if (SuspendThread(t) != (DWORD)-1) {
        MEMORY_BASIC_INFORMATION mb;
        if (GetThreadContext(t, &c) && VirtualQuery((void *)(UINT_PTR)c.Rsp, &mb, sizeof mb) && mb.State == MEM_COMMIT) {
            UINT_PTR end = (UINT_PTR)mb.BaseAddress + mb.RegionSize, k = (end - c.Rsp) / sizeof stack[0];
            n = (unsigned)(k < 4096 ? k : 4096);
            memcpy(stack, (void *)(UINT_PTR)c.Rsp, n * sizeof stack[0]);
            eip = c.Rip;
        }
        ResumeThread(t);
    }
    CloseHandle(t);
    char out[1200];
    int len = 0, found = 0;
    out[0] = 0;
    for (unsigned i = 0; i <= n && found < 24 && len < (int)sizeof out - 80; i++) {
        UINT_PTR v = i ? stack[i - 1] : eip;   // first where it is, then module pointers on its stack (likely return addresses)
        HMODULE m = NULL;
        char name[MAX_PATH];
        if (v < 0x10000 || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                               (LPCSTR)v, &m) || !GetModuleFileNameA(m, name, MAX_PATH))
            continue;
        const char *b = strrchr(name, '\\');
        len += snprintf(out + len, sizeof out - len, " %s+0x%X", b ? b + 1 : name, (unsigned)(v - (UINT_PTR)m));
        found++;
    }
    g_log("frame bridge watchdog: %s; main thread at%s", what, n ? out : " ? (no context)");
}
static DWORD WINAPI watchdog(void *arg) {
    HANDLE process = (HANDLE)arg;
    uint32_t done0 = g_first_frame, n0 = 0;
    int stuck = 0, still = 0;
    for (;;) {   // retire_helper joins us before replacing the process
        DWORD state = WaitForSingleObject(process, 250);
        if (state != WAIT_TIMEOUT) {
            // A crash between sr_done and GPU submission can strand a GPU
            // wait even before the first Present. The render thread may be blocked.
            if (state == WAIT_OBJECT_0 && g_dev && __atomic_load_n(&g_sh->frames, __ATOMIC_ACQUIRE) != FGB_QUIT) {
                g_log("frame bridge watchdog: unexpected helper exit");
                release_gpu_waits();
            }
            break;
        }
        uint32_t f = __atomic_load_n(&g_sh->frames, __ATOMIC_ACQUIRE), d = __atomic_load_n(&g_sh->done, __ATOMIC_ACQUIRE);
        uint32_t n = __atomic_load_n(&g_n, __ATOMIC_RELAXED);
        if (f == FGB_QUIT) break;
        stuck = f > d && d == done0 ? stuck + 1 : 0;   // counted in samples: a sleep / resume of the PC is one sample
        still = n == n0 ? still + 1 : 0;
        done0 = d; n0 = n;
        if (still == 20 && g_present_tid) log_thread_stack(g_present_tid, "the game has not presented for 5 s");
        if (stuck >= (int)(stall_limit_ms(d) / 250)) {
            char what[160];
            snprintf(what, sizeof what, "the helper has finished nothing for %u s (frames handed over %u, finished %u, DLSS SR %u/%u) - helper stopped, DLSS off",
                     stall_limit_ms(d) / 1000, f, d, g_sh->sr_frames, g_sh->sr_done);
            TerminateProcess(process, 1);
            WaitForSingleObject(process, 1000);
            if (g_present_tid) log_thread_stack(g_present_tid, what);   // where it waits, before it can go on
            else g_log("frame bridge watchdog: %s", what);
            release_gpu_waits();   // the game's GPU goes on; it may have been all that held the main thread
            break;
        }
    }
    return 0;
}

// The F11 switch of upscaler / frame generation while the game runs (AGENT_LOG 165): at the end of a Present, once the
// helper has finished every frame handed over, it is stopped and a new one started on the same shared objects with the
// new technology; it goes on from the frame the old one stopped at (FGB_CAP_RESTART). The game waits for it (about a
// second; the picture holds meanwhile). 1 switched, 0 not possible (an older helper: from the next game start), -1 the
// new helper did not start (the bridge is off then, as after a helper crash).
static HWND g_sw_wnd;   // the window of a helper started by an F11 switch (fgb_restart)
static LRESULT CALLBACK fb_child_proc(HWND h, UINT m, WPARAM w, LPARAM l);
int fgb_can_restart(void) { return fgb_active() && (g_sh->helper_caps & FGB_CAP_RESTART); }
// the helper's fences at all ones: Windows completes a lost D3D12 device's shared fences for good (a GPU reset of the
// helper, AGENT_LOG 166 / 173; RenoDX hit it too); every wait between game and helper would pass, frames out of order
int fgb_fences_lost(void) {
    return fgb_active() && g_fsr && g_fdone && (ID3D11Fence_GetCompletedValue(g_fsr) == UINT64_MAX || ID3D11Fence_GetCompletedValue(g_fdone) == UINT64_MAX);
}
int fgb_restart(unsigned tech) {
    if (!fgb_can_restart()) return 0;
    uint32_t f = __atomic_load_n(&g_sh->frames, __ATOMIC_ACQUIRE);
    for (ULONGLONG t0 = GetTickCount64(); __atomic_load_n(&g_sh->done, __ATOMIC_ACQUIRE) < f;) {
        if (!fgb_active() || GetTickCount64() - t0 >= 2000) {
            g_log("frame bridge: helper did not finish frame %u before switch - falling back", f);
            return -1;
        }
        Sleep(1);
    }
    ID3D11DeviceContext_Flush(g_ctx);
    __atomic_store_n(&g_sh->frames, FGB_QUIT, __ATOMIC_RELEASE);
    SetEvent(g_wake);
    SetEvent(g_wake2);
    if (!retire_helper(5000)) { g_live = 0; return -1; }
    // a fresh window for the new helper's swapchain: on the game window Windows refuses another process' swapchain once the
    // old helper had one there (0x80070005 for a plain flip swapchain too, AGENT_LOG 166). A child over the client area,
    // click-through like the fallback's. shortcut: it keeps its size if the game window changes size; follow WM_SIZE if a
    // player who switches and then resizes reports a cut picture
    if (g_sw_wnd) { DestroyWindow(g_sw_wnd); g_sw_wnd = NULL; }
    {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = fb_child_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"fgb_switch";
        RegisterClassW(&wc);
        RECT rc = {0};
        GetClientRect(g_hwnd, &rc);
        g_sw_wnd = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"fgb_switch", L"", WS_CHILD | WS_VISIBLE, 0, 0, rc.right, rc.bottom, g_hwnd, NULL,
                                   wc.hInstance, NULL);
        if (!g_sw_wnd) { g_log("frame bridge: switch window not made (%lu)", GetLastError()); g_live = 0; release_gpu_waits(); return -1; }
        g_sh->hwnd = (uint32_t)(UINT_PTR)g_sw_wnd;
    }
    restart_counter();
    g_sh->helper_ok = 0; g_sh->error = 0; g_sh->helper_caps = 0; g_sh->fg_max = 0; g_sh->driver_vsync = 0;
    g_sh->sr_backend = g_sh->fg_backend = 0;
    g_tech = tech; g_sh->tech = tech;
    if (!make_fences(f)) { g_log("frame bridge: switch fences not made - off"); g_live = 0; return -1; }
    g_sh->done = f;   // the new helper starts here
    __atomic_store_n(&g_sh->frames, f, __ATOMIC_RELEASE);
    g_reset_next = 1;   // no DLSS / FSR history across the switch
    if (!launch_helper(1)) { g_live = 0; release_gpu_waits(); return -1; }
    start_watchdog();
    if (g_sh->fg_frames > g_sh->fg_max) g_sh->fg_frames = g_sh->fg_max;
    static const char *const be[3] = {"none", "NVIDIA DLSS", "AMD FSR"};
    g_log("frame bridge: switched - upscaling %s, frame generation %s (frame generation up to %ux)", be[fgb_sr_backend() % 3],
          be[fgb_fg_backend() % 3], g_sh->fg_max + 1);
    return 1;
}

void fgb_stop(void) {
    static int stopped;
    if (!g_sh || stopped) return;
    stopped = 1;
    __atomic_store_n(&g_sh->frames, FGB_QUIT, __ATOMIC_RELEASE);
    SetEvent(g_wake);
    SetEvent(g_wake2);
    g_live = 0;
    retire_helper(5000);
    release_gpu_waits();
}
// n bytes of a loaded DLL as its file on disk has them (addr inside the DLL), and the file's own base address (the
// loaded header's ImageBase is rewritten to where the DLL is loaded). 0 if anything does not fit.
static int file_bytes(const void *addr, void *out, DWORD n, HMODULE *mod, UINT_PTR *file_base) {
    HMODULE m = NULL;
    wchar_t path[MAX_PATH];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)addr, &m) ||
        !GetModuleFileNameW(m, path, MAX_PATH))
        return 0;
    const unsigned char *b = (const unsigned char *)m;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(b + ((const IMAGE_DOS_HEADER *)b)->e_lfanew);
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    DWORD rva = (DWORD)((const unsigned char *)addr - b), off = 0, got = 0, got2 = 0;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++)
        if (rva >= sec[i].VirtualAddress && rva + n <= sec[i].VirtualAddress + sec[i].SizeOfRawData)
            off = rva - sec[i].VirtualAddress + sec[i].PointerToRawData;
    HANDLE f = off ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    if (f == INVALID_HANDLE_VALUE) return 0;
    if (SetFilePointer(f, (LONG)off, NULL, FILE_BEGIN) != off || !ReadFile(f, out, n, &got, NULL)) got = 0;
    DWORD base_at = (DWORD)((const unsigned char *)&nt->OptionalHeader.ImageBase - b);
    if (SetFilePointer(f, (LONG)base_at, NULL, FILE_BEGIN) != base_at || !ReadFile(f, file_base, sizeof *file_base, &got2, NULL)) got2 = 0;
    CloseHandle(f);
    *mod = m;
    return got == n && got2 == sizeof *file_base;
}

// The function a vtable slot held before anyone hooked it: the vtable entry as the DLL file has it, moved to where the
// DLL is loaded. NULL if anything does not fit.
void *fgb_vt_original(void **vt, size_t slot) {
    HMODULE m = NULL, fm = NULL;
    UINT_PTR v = 0, file_base = 0;
    if (!file_bytes(&vt[slot], &v, sizeof v, &m, &file_base)) return NULL;
    UINT_PTR fn = (UINT_PTR)v - file_base + (UINT_PTR)m;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)fn, &fm) || fm != m)
        return NULL;
    return (void *)fn;
}

// A Windows function as it is in its DLL: fn itself when its first bytes are as in the DLL file, NULL when another mod has
// put a jump over them (6.3.2 test: dxgi's Present started with E9 and led through the UI mod back into our Present hook;
// the caller then logs it and calls the hooked function). 64-bit DXGI has no "mov edi,edi" hot-patch start that the
// 32-bit version could rebuild past the jump, so here it only tells intact from hooked (Arma 3).
void *fgb_unhooked(void *fn) {
    unsigned char disk[12];
    HMODULE m = NULL;
    UINT_PTR file_base = 0;
    if (!fn || !file_bytes(fn, disk, sizeof disk, &m, &file_base)) return NULL;
    return memcmp(fn, disk, sizeof disk) ? NULL : fn;
}

void fgb_test_kill_helper(void) { if (g_helper) TerminateProcess(g_helper, 1); }   // bridgetest killhelper
#ifdef FGB_TESTS
void fgb_test_lose_fences(void) {   // bridgetest lose=F: the helper's fences at all ones, as a lost GPU device leaves them
    ID3D11DeviceContext4_Signal(g_ctx4, g_fsr, UINT64_MAX);
    ID3D11DeviceContext4_Signal(g_ctx4, g_fdone, UINT64_MAX);
    ID3D11DeviceContext_Flush(g_ctx);
}
#endif
#ifdef FGB_TESTS   // test-only: undocumented ntdll calls that malware scanners flag (the Workshop held 6.5.2 / 6.6.1 for review)
void fgb_test_freeze_helper(void) {   // bridgetest freezehelper: alive but finishing nothing (the 2026-10-28 hang)
    LONG(NTAPI *suspend)(HANDLE) = (LONG(NTAPI *)(HANDLE))(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtSuspendProcess");
    if (g_helper && suspend) suspend(g_helper);
}
static DWORD WINAPI resume_later(void *ms) {
    Sleep((DWORD)(UINT_PTR)ms);
    LONG(NTAPI *resume)(HANDLE) = (LONG(NTAPI *)(HANDLE))(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtResumeProcess");
    if (g_helper && resume) resume(g_helper);
    return 0;
}
void fgb_test_pause_helper(unsigned ms) {   // bridgetest slowhelper: a GPU stall that delays the helper's DLSS output
    fgb_test_freeze_helper();
    HANDLE t = CreateThread(NULL, 0, resume_later, (void *)(UINT_PTR)ms, 0, NULL);
    if (t) CloseHandle(t);
}
unsigned fgb_test_sr_slow(void) { return g_sr_slow; }
#endif

// ---- After the bridge, while the game's swapchain sits on a hidden window (the helper died, the back buffer changed
// size, or a new swapchain after a settings change): each frame is copied into a swapchain of our own, so the game does
// not look frozen. It is on a child window covering the game's client area: a swapchain on the game's window itself
// after the helper's is never shown (bridgetest killhelper / stophelper: flip or blit, presents succeed, the window keeps
// the helper's last frame). create: the factory's original CreateSwapChain (the game's factory slot is hooked), NULL =
// the factory's own.
static IDXGISwapChain *g_fb_sc;
static HWND g_fb_wnd;
static RECT g_fb_rc;
static D3D11_TEXTURE2D_DESC g_fb_src;
static unsigned g_fb_tries;
// the device of the frames shown: the game's back buffer's (a settings change may come with a new D3D11 device; copying
// its back buffer with the first device's context removed the device, 6.3.2 test: 7204 of 7205 presents 0x887A0005)
static ID3D11Device *g_fb_dev;
static ID3D11DeviceContext *g_fb_ctx;
IDXGISwapChain *fgb_fallback_sc(void) { return g_fb_sc; }
HWND fgb_fallback_window(void) { return g_fb_wnd; }
void fgb_fallback_close(void) {
    if (g_fb_sc) IDXGISwapChain_Release(g_fb_sc);
    if (g_fb_wnd) DestroyWindow(g_fb_wnd);
    if (g_fb_ctx) ID3D11DeviceContext_Release(g_fb_ctx);
    if (g_fb_dev) ID3D11Device_Release(g_fb_dev);
    g_fb_sc = NULL;
    g_fb_wnd = NULL;
    g_fb_ctx = NULL;
    g_fb_dev = NULL;
}
typedef HRESULT(STDMETHODCALLTYPE *fgb_create_sc_fn)(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **);
static LRESULT CALLBACK fb_child_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    return m == WM_NCHITTEST ? HTTRANSPARENT : DefWindowProcW(h, m, w, l);   // the mouse goes to the game's window under it
}
static IDXGISwapChain *fb_create(const D3D11_TEXTURE2D_DESC *s, fgb_create_sc_fn create) {
    static const GUID iid_dxgi_device = {0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}};
    static const GUID iid_factory = {0x7b7166ec, 0x21c7, 0x44ae, {0xb2, 0x1a, 0xc9, 0xae, 0x32, 0x1a, 0xe3, 0x69}};
    IDXGIDevice *xd = NULL; IDXGIAdapter *ad = NULL; IDXGIFactory *f = NULL; IDXGISwapChain *sc = NULL;
    HRESULT hr = ID3D11Device_QueryInterface(g_fb_dev, &iid_dxgi_device, (void **)&xd);
    if (SUCCEEDED(hr)) hr = IDXGIDevice_GetAdapter(xd, &ad);
    if (SUCCEEDED(hr)) hr = IDXGIAdapter_GetParent(ad, &iid_factory, (void **)&f);
    if (SUCCEEDED(hr)) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = fb_child_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"fgb_fallback";
        RegisterClassW(&wc);
        GetClientRect(g_hwnd, &g_fb_rc);
        g_fb_wnd = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"fgb_fallback", L"", WS_CHILD | WS_VISIBLE, 0, 0, g_fb_rc.right, g_fb_rc.bottom,
                                   g_hwnd, NULL, wc.hInstance, NULL);
        if (!g_fb_wnd) hr = HRESULT_FROM_WIN32(GetLastError());
    }
    if (SUCCEEDED(hr)) {
        if (!create) create = f->lpVtbl->CreateSwapChain;
        // flip model (the window's other swapchain, the helper's, was flip too); its buffers take no _SRGB format
        DXGI_FORMAT ff = s->Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? DXGI_FORMAT_R8G8B8A8_UNORM
                       : s->Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ? DXGI_FORMAT_B8G8R8A8_UNORM : s->Format;
        DXGI_SWAP_CHAIN_DESC d = {{s->Width, s->Height, {0, 1}, ff, 0, 0}, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, 2, g_fb_wnd, TRUE,
                                  DXGI_SWAP_EFFECT_FLIP_DISCARD, 0};
        hr = create(f, (IUnknown *)g_fb_dev, &d, &sc);
        if (FAILED(hr)) {   // a format flip model does not take: a blit swapchain
            d.BufferDesc.Format = s->Format; d.BufferCount = 1; d.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            hr = create(f, (IUnknown *)g_fb_dev, &d, &sc);
        }
        if (SUCCEEDED(hr)) IDXGIFactory_MakeWindowAssociation(f, g_fb_wnd, DXGI_MWA_NO_WINDOW_CHANGES);   // the game runs its window
    }
    if (FAILED(hr)) {
        sc = NULL;
        if (g_fb_wnd) DestroyWindow(g_fb_wnd);
        g_fb_wnd = NULL;
        g_log("frame bridge: the mod's own swapchain on the game window failed (0x%08lx), retrying", hr);
    }
    if (f) IDXGIFactory_Release(f);
    if (ad) IDXGIAdapter_Release(ad);
    if (xd) IDXGIDevice_Release(xd);
    return sc;
}
// src: the game's back buffer. Returns the swapchain to present (the caller presents it), or NULL: not this frame.
IDXGISwapChain *fgb_fallback_frame(ID3D11Resource *src, fgb_create_sc_fn create) {
    static const GUID iid_resource = {0xdc8e63f3, 0xd12b, 0x4952, {0xb4, 0x7b, 0x5e, 0x45, 0x02, 0x6a, 0x86, 0x2d}};
    D3D11_TEXTURE2D_DESC s;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src, &s);
    ID3D11Device *dev = NULL;
    ID3D11Resource_GetDevice(src, &dev);
    if (s.SampleDesc.Count != 1 || !dev) {
        if (dev) ID3D11Device_Release(dev);
        return NULL;
    }
    if (g_fb_sc && (s.Width != g_fb_src.Width || s.Height != g_fb_src.Height || s.Format != g_fb_src.Format || dev != g_fb_dev)) {
        if (dev != g_fb_dev) g_log("frame bridge: the game's frames come from another D3D11 device now - the mod's swapchain follows");
        fgb_fallback_close();
    }
    if (!g_fb_sc) {
        if (g_fb_tries++ % 120) { ID3D11Device_Release(dev); return NULL; }   // after a failure: again in 120 frames
        if (g_fb_dev) ID3D11Device_Release(g_fb_dev);
        if (g_fb_ctx) ID3D11DeviceContext_Release(g_fb_ctx);
        g_fb_dev = dev;   // the reference GetDevice gave
        ID3D11Device_GetImmediateContext(dev, &g_fb_ctx);
        dev = NULL;
        if (!(g_fb_sc = fb_create(&s, create))) return NULL;
        g_fb_src = s;
        g_fb_tries = 0;
        g_log("frame bridge: the game's frames now go to its window through the mod's own swapchain (%ux%u)", s.Width, s.Height);
    }
    if (dev) ID3D11Device_Release(dev);
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    if (rc.right != g_fb_rc.right || rc.bottom != g_fb_rc.bottom) {   // the game resized its window: the child follows
        g_fb_rc = rc;
        MoveWindow(g_fb_wnd, 0, 0, rc.right, rc.bottom, FALSE);
    }
    ID3D11Resource *bb = NULL;
    if (FAILED(IDXGISwapChain_GetBuffer(g_fb_sc, 0, &iid_resource, (void **)&bb))) return NULL;
    ID3D11DeviceContext_CopyResource(g_fb_ctx, bb, src);
    ID3D11Resource_Release(bb);
    return g_fb_sc;
}
