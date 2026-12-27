#pragma once

// Screen-space lifetime of an occluder, transported by the exposed sky.
// Never feed prior COLOR back into the image. A blade may be long gone
// before DLAA's dark silhouette falls outside a 3x3 neighborhood bound.
// k.w = 2 seeds a new history. k.w = 3 continues a consecutive pair.
#define SKY_HISTORY_HLSL \
    "Texture2D<float> rasterDepth:register(t4);Texture2D<float4> lastCover:register(t5);\n" \
    "RWTexture2D<unorm float4> nextCover:register(u1);\n" \
    "cbuffer SkyCamera:register(b1){row_major float4x4 view,meta;float2 dims,jit;}\n" \
    "float3 revealed(int2 p,int2 m,float2 mv,float3 result,float3 target,float3 span,out float nextAge){nextAge=0;\n" \
    "  if(k.w<2)return result;\n" \
    "  bool clear=rasterDepth[p]>=(meta[1].y>=.995?meta[1].y:1)-2./16777215. && weapon[p].a<=0;\n" \
    "  float2 q=p+.5+mv+meta[0].xy-jit;\n" \
    "  float age=0;\n" \
    "  if(clear && k.w>=3 && meta[0].z>0 && all(q>=0) && all(q<dims))\n" \
    "    age=lastCover[int2(q)].r;\n" \
    "  nextAge=clear?max(0.,age-16./255.):1;\n" \
    "  if(age<=0)return result;\n" \
    "  // Dark night-vision grain is usually several code values wide.\n" \
    "  // Ignore real edges, textured sky, and mixed 3x3 coverage.\n" \
    "  float spread=max(span.x,max(span.y,span.z));\n" \
    "  float flat=1-smoothstep(6./255.,15./255.,spread), agreement=0;\n" \
    "  if(spread>20./255. || any(p<1) || any(p>=m))return result;\n" \
    "  [unroll]for(int y=-1;y<=1;y++)[unroll]for(int x=-1;x<=1;x++){\n" \
    "    int2 n=p+int2(x,y);\n" \
    "    if(rasterDepth[n]<(meta[1].y>=.995?meta[1].y:1)-2./16777215. || weapon[n].a>0)return result;\n" \
    "    agreement+=all(abs(scene[n].rgb-target)<5./255.);\n" \
    "  }\n" \
    "  // Ignore a single off-center grain outlier, never a line or a central glint.\n" \
    "  if(agreement>=8 && all(abs(scene[p].rgb-target)<5./255.))flat=1;\n" \
    "  float3 gap=abs(result-target);\n" \
    "  float unsupported=smoothstep(.55/255.,1.85/255.,max(gap.x,max(gap.y,gap.z)));\n" \
    "  return lerp(result,target,flat*unsupported*smoothstep(0,.6,age));\n" \
    "}\n"

// Two RGBA8 surfaces (28.13 MiB total at 1440p). Lazy allocation; the normal
// spatial filter remains usable if the device cannot supply the views.
