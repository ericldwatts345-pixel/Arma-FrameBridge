#pragma once

static const char overlay_src[]=
    "Texture2D<float4> before:register(t0),hud:register(t1),shown:register(t2);\n"
    "RWTexture2D<uint> sampleCounts:register(u0);\n"
    "groupshared uint stats[7];\n"
    "// One small dispatch per rendered scene. A scope/NVG vignette can cover\n"
    "// the outside, a panel can cover the middle. Require both and real changes.\n"
    "[numthreads(16,16,1)] void coverage(uint3 t:SV_GroupThreadID,uint lane:SV_GroupIndex){\n"
    "    if(lane<7)stats[lane]=0;\n"
    "    GroupMemoryBarrierWithGroupSync();\n"
    "    uint2 size;shown.GetDimensions(size.x,size.y);\n"
    "    uint2 p=uint2((t.xy+.5)*(size/16.));\n"
    "    float4 ui=hud[p];\n"
    "    float3 gap=abs(before[p].rgb-shown[p].rgb);\n"
    "    if(ui.a>.91){\n"
    "        InterlockedAdd(stats[0],1);\n"
    "        if(any(gap>7./255.))InterlockedAdd(stats[1],1);\n"
    "        if(all(t.xy>=4) && all(t.xy<12))InterlockedAdd(stats[2],1);\n"
    "        InterlockedAdd(stats[3+(t.x>>3)+2*(t.y>>3)],1);\n"
    "    }\n"
    "    GroupMemoryBarrierWithGroupSync();\n"
    "    if(lane<7)sampleCounts[uint2(lane,0)]=stats[lane];\n"
    "}\n";
