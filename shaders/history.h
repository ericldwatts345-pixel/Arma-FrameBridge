#pragma once

static const char hist_shader[]=
    "Texture2D<float4> A,B; Texture2D<float> Z; Texture2D<float2> V,BeforeFG; RWTexture2D<uint4> O;"
    "Texture2D<float4> finalColor : register(t5), hud : register(t6);"
    "Texture2D<float> choice:register(t7);Texture2D<float4> plate:register(t8);"
    "Texture2D<float> raster:register(t9);"
    "Texture2D<float4> interior:register(t10);"
    "cbuffer Params { uint2 size; uint2 render; row_major float4x4 repro; float2 jitter; float layers,worldMin; };"
    "uint rgb(float3 c){uint3 b=round(saturate(c)*255);return b.b|(b.g<<8)|(b.r<<16);}"
    "[numthreads(8,8,1)] void cs(uint3 id:SV_DispatchThreadID){"
    "uint2 t=id.xy;if(any(t>=size))return; float2 uv=(t+.5)/size; uint2 screen; B.GetDimensions(screen.x,screen.y);"
    // Save the exact fit in the same asynchronous staging copy.
    "if(t.y==0 && t.x<4)O[uint2(t.x,size.y+(layers>0?((size.y+3)/4):0)+(size.y+15)/16)]=asuint(interior[t]);"
    // Four BGRA samples fit in one extra uint4. Pack below the unchanged
    // raw frame and read it back with the same non-blocking map. Each row
    // is padded to four samples so odd aspect ratios cannot cross rows.
    "if(layers>0 && t.x*4<size.x){"
    "  uint4 block=0; uint stride=(size.x+3)/4;"
    "  [unroll]for(uint i=0;i<4;i++){uint2 s=uint2(t.x*4+i,t.y);"
    "    uint2 tap=(s+.5)/size*screen;"
    "    if(s.x<size.x)block[i]=rgb(finalColor[tap].rgb)|(uint(round(hud[tap].a*255))<<24);}"
    "  O[uint2(t.x+(t.y%4)*stride,size.y+t.y/4)]=block;}"
    // One byte per sample in decisions.bin. Low three bits identify
    // the pre-SR choice, bit 3 a separated FG pixel, bit 4 a newly visible
    // background, bits 5/6 a hidden/visible pose and bit 7 a pre-repair
    // speed over 15% of render width. Pack 16 consecutive bytes in a uint4.
    "if(t.x*16<size.x){uint4 labels=0;uint stride=(size.x+15)>>4;"
    "  [unroll]for(uint k=0;k<16;k++){uint2 s=uint2(t.x*16+k,t.y);"
    "    uint2 tap=(s+.5)/size*render;"
    "    if(s.x<size.x){uint label=uint(round(choice[tap]*255));"
    "      if(round(plate[tap].a*255)>=18)label|=8;"
    "      labels[k>>2]|=label<<((k&3)*8);}}"
    "  O[uint2(t.x+(t.y&15)*stride,size.y+(layers>0?((size.y+3)>>2):0)+(t.y>>4))]=labels;}"
    "uint2 p=uv*render,q=uv*screen; float2 v=V[p]; float z=Z[p];"
    "float2 xy=(p+.5-jitter)/render*float2(2,-2)+float2(-1,1); float4 r=mul(repro,float4(xy,z,1));"
    "float2 cam=(r.xy/r.w-xy)*float2(.5,-.5)*render;"
    "uint f=(!all(isfinite(v))||!isfinite(z)||z<0||z>1)?1:0;"
    "if(length(v)>.15*render.x)f|=2;"
    "[unroll] for(uint i=0;i<2;i++){uint2 s=min(p+uint2(i,1-i),render-1);"
    "if(abs(Z[s]-z)>.002)f|=4; if(length(V[s]-v)>12)f|=8;}"
    "if(r.w<=0||!all(isfinite(cam))||length(cam-v)>32)f|=16;"
    "if(z>.5 && z<.98 && length(cam)>.08*render.x && length(v)<.04*render.x)f|=64;"
    "float3 a=A[p].rgb,b=B[q].rgb; if(any(abs(a-b)>.3))f|=32;"
    "if(any(V[p]!=BeforeFG[p]))f|=128;"
    // Store speed before the FG-only adjustments in the unused byte.
    // log2 encoding in sixteenths keeps the existing raw record layout.
    "uint speed=uint(round(16*log2(1+min(length(BeforeFG[p]),8191.))));"
    // A separated sky ray has known tagged Z=1. Use its staging word
    // to carry the displaced D24 sample and provenance to the writer.
    // The sign bit also disambiguates near world Z from real hand depth.
    // Restore the original positive tagged depth before writing .raw.
    "uint packedZ=z==0?0:asuint(z);"
    "if(worldMin>=0 && !(f&1) && interior[uint2(0,0)].x==0){"
    "  if(z==1){uint state=uint(round(plate[p].a*255));"
    "    if((state>=18 && state<24) || state==30 || state==31)"
    "      packedZ=0x80000000u|(state<<24)|uint(round(saturate(raster[p])*16777215.));"
    "  }else if(z<worldMin && raster[p]+2./16777215.>=worldMin)packedZ|=0x80000000u;"
    // A replaced hand ray has raster Z below the viewport, and the
    // revealed layer has normalized Z above .35. Disjoint from near world
    // (< .05) and sky (separated). Drop this flag before writing the frame.
    "  else if(z>.35 && z<.991 && raster[p]+2./16777215.<worldMin && plate[p].a<17.5/255.)packedZ|=0x80000000u;"
    "}"
    "O[t]=uint4(rgb(a)|(speed<<24),rgb(b)|(f<<24),packedZ,f32tof16(v.x)|(f32tof16(v.y)<<16));}";
