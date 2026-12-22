#pragma once

// Learn a screen-fixed 8x8 reconstruction residual from THIS frame. No
// pattern, exposure or scene color is stored across frames. Two disjoint
// sets of low-contrast sky patches have to measure the same phase. The
// input is an independent veto against removing a real periodic feature.
static const char phase_patches[] =
    "Texture2D<float4> aa:register(t0),raw:register(t1);\n"
    "Texture2D<float> depth:register(t2);\n"
    "RWTexture2D<float4> patches:register(u0);\n"
    "groupshared float4 values[64];\n"
    "groupshared uint reject;\n"
    "float y3(float3 c){return dot(c,float3(.2126,.7152,.0722));}\n"
    "[numthreads(8,8,1)]void cs(uint3 group:SV_GroupID,uint3 thread:SV_GroupThreadID,uint i:SV_GroupIndex){\n"
    "  uint2 size;aa.GetDimensions(size.x,size.y);\n"
    "  // Stratify within each cell. Fixed spacing alone aliases other post\n"
    "  // effects (e.g. an 80 px interval at 1440p).\n"
    "  uint h=group.x*2654435761u+group.y*2246822519u;\n"
    "  h^=h>>16;h*=3266489917u;h^=h>>13;\n"
    "  float2 fraction=.05+.9*float2(h&255,(h>>8)&255)/255.;\n"
    "  uint2 start=uint2((float2(group.xy)+fraction)*(size/8)/float2(32,18))*8;\n"
    "  uint2 p=start+thread.xy;\n"
    "  if(!i)reject=0;\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  float3 a=aa[p].rgb;\n"
    "  float v=y3(raw[p].rgb);\n"
    "  if(depth[p]<.9999999 || any(abs(a-aa[start+4].rgb)>16./255.) ||\n"
    "     abs(v-y3(raw[start+4].rgb))>20./255.)InterlockedOr(reject,1);\n"
    "  values[i]=float4(a,v+1./255.);\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(any(thread.xy>=4))return;\n"
    "  uint t=thread.y*16+thread.x*2;\n"
    "  uint row=(group.x/16)*288+group.y*16+group.x%16;\n"
    "  patches[uint2(thread.x+thread.y*4,row)]=reject?0:(values[t]+values[t+1]+values[t+8]+values[t+9])*.25;\n"
    "}\n";
static const char phase_reduce[] =
    "Texture2D<float4> patches:register(t0);\n"
    "RWTexture2D<float4> coeff:register(u0);\n"
    "groupshared float4 parts[128],data[32],mean[2];\n"
    "groupshared uint counts[8];\n"
    "groupshared float gain;\n"
    "float y3(float3 c){return dot(c,float3(.2126,.7152,.0722));}\n"
    "[numthreads(16,8,1)]void cs(uint3 id:SV_GroupThreadID,uint i:SV_GroupIndex){\n"
    "  uint side=id.y/4,bin=id.x;\n"
    "  float4 total=0;uint n=0;\n"
    "  [loop]for(uint k=288*side+id.y%4;k<288*(side+1);k+=4){\n"
    "    float4 obs=patches[uint2(bin,k)];\n"
    "    total+=obs;n+=obs.w>0;\n"
    "  }\n"
    "  parts[i]=total;if(!bin)counts[id.y]=n;\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(!(id.y%4)){\n"
    "    uint h=side*4;\n"
    "    float count=counts[h]+counts[h+1]+counts[h+2]+counts[h+3];\n"
    "    data[side*16+bin]=(parts[i]+parts[i+16]+parts[i+32]+parts[i+48])/max(1.,count);\n"
    "  }\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(i<2){\n"
    "    float4 dc=0;\n"
    "    [unroll]for(uint j=0;j<16;j++)dc+=data[16*i+j];\n"
    "    mean[i]=dc/16;\n"
    "  }\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(!i){\n"
    "    uint left=counts[0]+counts[1]+counts[2]+counts[3];\n"
    "    uint right=counts[4]+counts[5]+counts[6]+counts[7];\n"
    "    float xx=0,yy=0,xy=0,input=0;\n"
    "    [unroll]for(uint k=0;k<16;k++){\n"
    "      float4 a=data[k]-mean[0],b=data[k+16]-mean[1];\n"
    "      float x=y3(a.rgb)*255,y=y3(b.rgb)*255,s=(a.w+b.w)*127.5;\n"
    "      xx+=x*x;yy+=y*y;xy+=x*y;input+=s*s;\n"
    "    }\n"
    "    float amplitude=sqrt(min(xx,yy)/16);\n"
    "    float coherence=xy*2/max(.0001,xx+yy);\n"
    "    gain=min(left,right)>=24?smoothstep(.24,.55,amplitude)*smoothstep(.70,.93,coherence)*\n"
    "        (1-smoothstep(.15,.55,sqrt(input/16)/max(amplitude,.01))):0;\n"
    "  }\n"
    "  GroupMemoryBarrierWithGroupSync();\n"
    "  if(!id.y){\n"
    "    float3 dc=(mean[0].rgb+mean[1].rgb)*.5;\n"
    "    float3 bias=(data[bin].rgb+data[bin+16].rgb)*.5-dc;\n"
    "    coeff[uint2(bin%4,bin/4)]=gain>0?float4(clamp(bias*gain,-4./255.,4./255.),y3(dc)):0;\n"
    "  }\n"
    "}\n";

static struct {
    ID3D11ShaderResourceView *in[2];
    ID3D11UnorderedAccessView *out[2];
    ID3D11ComputeShader *cs[2];
    int failed;
} phase;

static int phase_init(pD3DCompile compile){
    if(phase.failed || phase.cs[1])return !phase.failed;
    for(int i=0;i<2;i++){
        const char *s=i?phase_reduce:phase_patches;
        ID3DBlob *code=NULL,*errors=NULL;
        ID3D11Texture2D *texture=NULL;
        D3D11_TEXTURE2D_DESC d={i?4u:16u,i?4u:576u,1,1,DXGI_FORMAT_R16G16B16A16_FLOAT,
            {1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS,0,0};
        int ok=compile && SUCCEEDED(compile(s,strlen(s),"phase",NULL,NULL,"cs","cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors)) &&
            SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev,&d,NULL,&texture)) &&
            SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev,(ID3D11Resource*)texture,NULL,&phase.in[i])) &&
            SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(g_dev,(ID3D11Resource*)texture,NULL,&phase.out[i])) &&
            SUCCEEDED(ID3D11Device_CreateComputeShader(g_dev,ID3D10Blob_GetBufferPointer(code),
                ID3D10Blob_GetBufferSize(code),NULL,&phase.cs[i]));
        if(texture)ID3D11Texture2D_Release(texture);
        if(code)ID3D10Blob_Release(code);
        if(!ok && g_log)g_log("World 23 phase calibration unavailable %s",errors?(const char*)ID3D10Blob_GetBufferPointer(errors):"");
        if(errors)ID3D10Blob_Release(errors);
        if(!ok){
            for(int k=0;k<=i;k++){
                if(phase.in[k])ID3D11ShaderResourceView_Release(phase.in[k]);
                if(phase.out[k])ID3D11UnorderedAccessView_Release(phase.out[k]);
                if(phase.cs[k])ID3D11ComputeShader_Release(phase.cs[k]);
            }
            memset(&phase,0,sizeof phase);phase.failed=1;return 0;
        }
    }
    if(g_log)g_log("World 23 phase calibration ready");
    return 1;
}

// Uses only the slots saved for the surrounding recovery dispatch.
static ID3D11ShaderResourceView *phase_measure(void){
    if(!phase.cs[1] || g_w<256 || g_h<144)return NULL;
    ID3D11UnorderedAccessView *none=NULL;
    ID3D11ShaderResourceView *inputs[]={g_srout_srv[g_n%2],g_scene_srv,g_dcopy_srv};
    for(int i=0;i<2;i++){
        ID3D11DeviceContext_CSSetShader(g_ctx,phase.cs[i],NULL,0);
        ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,i?1:3,i?phase.in:inputs);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&phase.out[i],NULL);
        ID3D11DeviceContext_Dispatch(g_ctx,i?1:32,i?1:18,1);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&none,NULL);
    }
    return phase.in[1];
}
