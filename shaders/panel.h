#pragma once

static const char p_src[] =
    "Texture2D<float4> t : register(t0);\n"
    "void vs(uint i : SV_VertexID, out float4 p : SV_Position, out float2 uv : UV) {\n"
    "  uv = float2((i << 1) & 2, i & 2); p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
    "float4 ps(float4 p : SV_Position, float2 uv : UV) : SV_Target { uint w, h; t.GetDimensions(w, h); return t.Load(int3(uv * float2(w, h), 0)); }\n";
