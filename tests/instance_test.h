// Exercise the same classifier and vertex lookup as the motion replay.
// Data stays on the D3D11 device between the two dispatches.
#include "../instance_motion.h"
static ID3D11Buffer *make_records(UINT bytes,UINT stride,int writable,const void *data,ID3D11ShaderResourceView **view) {
    UINT raw=!stride && writable>=0;
    D3D11_BUFFER_DESC bd={bytes,writable<0?D3D11_USAGE_STAGING:D3D11_USAGE_DEFAULT,
        writable<0?0:D3D11_BIND_SHADER_RESOURCE|(writable?D3D11_BIND_UNORDERED_ACCESS:0),
        writable<0?D3D11_CPU_ACCESS_READ:0,raw?D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS:
        (stride?D3D11_RESOURCE_MISC_BUFFER_STRUCTURED:0),stride};
    ID3D11Buffer *buf=NULL;
    D3D11_SUBRESOURCE_DATA init={data,0,0};
    OK(ID3D11Device_CreateBuffer(g_dev,&bd,data?&init:NULL,&buf));
    if(view){
        D3D11_SHADER_RESOURCE_VIEW_DESC d={DXGI_FORMAT_R32_TYPELESS,D3D11_SRV_DIMENSION_BUFFEREX,{{0}}};
        d.BufferEx.NumElements=bytes/4;d.BufferEx.Flags=D3D11_BUFFEREX_SRV_FLAG_RAW;
        OK(ID3D11Device_CreateShaderResourceView(g_dev,RES(buf),stride?NULL:&d,view));
    }
    return buf;
}
static ID3D11UnorderedAccessView *record_output(ID3D11Buffer *buffer,UINT words) {
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud={DXGI_FORMAT_R32_TYPELESS,D3D11_UAV_DIMENSION_BUFFER,{{0}}};
    ud.Buffer.NumElements=words;ud.Buffer.Flags=D3D11_BUFFER_UAV_FLAG_RAW;
    ID3D11UnorderedAccessView *out=NULL;
    OK(ID3D11Device_CreateUnorderedAccessView(g_dev,RES(buffer),&ud,&out));
    return out;
}
static void record_lookup(ID3D11ShaderResourceView *flags,UINT base) {
    // Simulate a replay with a large, nonzero stream offset. Check both
    // ends of a swap, the unchanged middle, and a rejected triangle.
    const char source[]=
        "ByteAddressBuffer fl:register(t1);RWByteAddressBuffer output:register(u0);\n"
        "cbuffer params:register(b0){float2 jit,dbg;float4 jb,worldMode;}\n"
        OM_RECORD_VS
        "[numthreads(16,1,1)]void cs(uint t:SV_GroupIndex){if(t>=15)return;\n"
        " float4 a=0,b=0;bool ok=selectRecord(t,a,b);\n"
        " output.Store2(8*t,ok?uint2(a.x,b.x):uint2(0,0));}\n";
    ID3D11ComputeShader *cs=shader(source);
    enum { OFFSET=560,NUM=OFFSET+32 };
    float stream[NUM][4]={0};
    ID3D11Buffer *data[2];
    ID3D11ShaderResourceView *views[4]={flags,NULL,NULL,NULL},*nulls[4]={0};
    for(int s=0;s<2;s++){
        for(int i=0;i<NUM;i++)stream[i][0]=(float)(1000*s+i);
        data[s]=make_records(sizeof stream,0,0,stream,NULL);
        D3D11_SHADER_RESOURCE_VIEW_DESC sd={DXGI_FORMAT_R32G32B32A32_FLOAT,D3D11_SRV_DIMENSION_BUFFER,{{0}}};
        sd.Buffer.NumElements=NUM;
        OK(ID3D11Device_CreateShaderResourceView(g_dev,RES(data[s]),&sd,&views[s+2]));
    }
    ID3D11Buffer *gpu=make_records(32*4,0,1,NULL,NULL),*cpu=make_records(32*4,0,-1,NULL,NULL);
    ID3D11UnorderedAccessView *out=record_output(gpu,32),*none=NULL;
    ID3D11DeviceContext_CSSetShader(g_ctx,cs,NULL,0);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,1,4,views);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx,0,1,&g_cb);
    for(int pass=0;pass<4;pass++){
        float params[36]={0,0,0,pass==1?OM_FLN:(float)base,pass==1?0:pass==3?-1:1,OFFSET,3,0};
        if(pass>=2)params[11]=26;
        ID3D11DeviceContext_UpdateSubresource(g_ctx,RES(g_cb),0,NULL,params,0,0);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&out,NULL);
        ID3D11DeviceContext_Dispatch(g_ctx,1,1,1);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&none,NULL);
        ID3D11DeviceContext_CopyResource(g_ctx,RES(cpu),RES(gpu));
        D3D11_MAPPED_SUBRESOURCE result;
        OK(ID3D11DeviceContext_Map(g_ctx,RES(cpu),0,D3D11_MAP_READ,0,&result));
        const UINT *values=result.pData;
        for(int i=0;i<15;i++){
            if(pass==1 && i<3){CHECK(!values[2*i] && !values[2*i+1]);continue;}
            int mapped=(pass&1)?i:i<3?i+12:i>=12?i-12:i;
            CHECK(values[2*i]==(UINT)(OFFSET+i) && values[2*i+1]==(UINT)(1000+(pass>=2?26:OFFSET)+mapped));
        }
        ID3D11DeviceContext_Unmap(g_ctx,RES(cpu),0);
    }
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,1,4,nulls);
    for(int s=0;s<2;s++){ID3D11ShaderResourceView_Release(views[s+2]);ID3D11Buffer_Release(data[s]);}
    ID3D11ComputeShader_Release(cs);ID3D11Buffer_Release(gpu);ID3D11Buffer_Release(cpu);
    ID3D11UnorderedAccessView_Release(out);
}
static void records_test(void) {
    enum {COUNT=97,JOBS=18,STRIDE=16,WORDS=OM_FLN+COUNT*JOBS};
    float cur[JOBS][COUNT][STRIDE]={0},prev[JOBS][COUNT][STRIDE]={0};
    OmJob jobs[JOBS]={0};
    UINT used=0;
    for(UINT j=0;j<JOBS;j++){
        UINT n=j==0?COUNT:j==14?1:j==15?16:j==16?64:j==17?65:5;
        jobs[j]=(OmJob){j*COUNT*STRIDE,j*COUNT*STRIDE,n,STRIDE,j,{.25f,0,0},500,
            om_map_allocate(&used,n),j!=2,0};
        for(UINT i=0;i<n;i++){
            prev[j][i][0]=prev[j][i][5]=prev[j][i][10]=1;
            prev[j][i][3]=i*2;prev[j][i][11]=5;
            memcpy(cur[j][i],prev[j][i],48);
            cur[j][i][3]-=.25f;
        }
    }
    // A single bad record must not kill its neighbors 32, 64 or 96 away.
    cur[0][0][3]+=50;
    for(UINT j=1;j<6;j++){cur[j][0][3]+=8;cur[j][4][3]-=8;}
    prev[3][2][3]=8;  // ambiguous prior
    cur[4][2][3]=8-.25f;  // ambiguous current
    cur[5][0][0]=-1; // wrong orientation
    cur[6][2][3]=NAN;
    // The results are only whole records with existing previous bones.
    // 7..13 use the same animated resolver with positive and negative cases.
    for(int j=7;j<=13;j++)jobs[j].resolve=2;
    // 7: two soldiers change places in the draw order with 8 cm of motion.
    cur[7][0][3]+=8.08f;cur[7][4][3]-=7.92f;
    // 8: the camera and all five occupants move 85 cm in world coordinates.
    jobs[8].dcam[0]=.85f;
    for(int i=0;i<5;i++)cur[8][i][3]=prev[8][i][3];
    // 9: a different record is just as plausible in the other frame.
    jobs[9].dcam[0]=2;
    for(int i=0;i<5;i++)cur[9][i][3]=prev[9][i][3];
    // 10: the same apparent positions far away must not qualify.
    jobs[10].dcam[0]=.85f;
    for(int i=0;i<5;i++){
        cur[10][i][3]=prev[10][i][3];
        cur[10][i][11]=prev[10][i][11]=45;
    }
    // 11: incompatible basis, 12: one source with two possible owners.
    cur[11][0][3]+=8;cur[11][4][3]-=8;cur[11][0][5]=-1;
    cur[12][0][3]+=8;cur[12][4][3]-=8;cur[12][2][3]=cur[12][0][3];
    // 13: close slot exchange that the old half-meter test accepted as identity.
    jobs[13].dcam[0]=0;
    prev[13][1][3]=.41f;
    for(int i=0;i<5;i++)cur[13][i][3]=prev[13][i][3];
    cur[13][0][3]=.41f;cur[13][1][3]=0;
    used=OM_MAP_RECORDS-3;
    CHECK(!om_map_allocate(&used,4) && used==OM_MAP_RECORDS-3);
    CHECK(om_map_allocate(&used,3)==OM_GPU_WORDS-3 && !om_map_allocate(&used,1));
    ID3D11ShaderResourceView *in[3]={0},*flags=NULL;
    ID3D11Buffer *buf[3];
    buf[0]=make_records(sizeof jobs,sizeof(OmJob),0,jobs,&in[0]);
    buf[1]=make_records(sizeof cur,0,0,cur,&in[1]);
    buf[2]=make_records(sizeof prev,0,0,prev,&in[2]);
    ID3D11Buffer *gpu=make_records(WORDS*4,0,1,NULL,&flags);
    ID3D11Buffer *cpu=make_records(WORDS*4,0,-1,NULL,NULL);
    ID3D11UnorderedAccessView *out=record_output(gpu,WORDS),*none=NULL;
    UINT zero[4]={0},poison[4]={0xdeadbeef,0xdeadbeef,0xdeadbeef,0xdeadbeef};
    ID3D11UnorderedAccessView *prefix=record_output(gpu,OM_FLN);
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_ctx,out,poison);
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_ctx,prefix,zero);
    ID3D11UnorderedAccessView_Release(prefix);
    ID3D11ComputeShader *classify=shader(om_record_cs);
    ID3D11DeviceContext_CSSetShader(g_ctx,classify,NULL,0);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,3,in);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&out,NULL);
    ID3D11DeviceContext_Dispatch(g_ctx,JOBS,1,1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&none,NULL);
    ID3D11DeviceContext_CopyResource(g_ctx,RES(cpu),RES(gpu));
    D3D11_MAPPED_SUBRESOURCE result;
    OK(ID3D11DeviceContext_Map(g_ctx,RES(cpu),0,D3D11_MAP_READ,0,&result));
    const UINT *w=result.pData;
    CHECK(w[OM_BAD]==1 && w[OM_FLN]==UINT_MAX);
    for(UINT i=1;i<COUNT;i++)CHECK(w[OM_FLN+i]==i);
    CHECK(w[OM_BAD+1]==0 && w[jobs[1].base]==4 && w[jobs[1].base+4]==0);
    CHECK(w[OM_BAD+2]==2 && w[jobs[2].base]==UINT_MAX);
    CHECK(w[jobs[3].base]==UINT_MAX && w[jobs[4].base]==UINT_MAX);
    CHECK(w[jobs[5].base]==UINT_MAX && w[jobs[6].base+2]==UINT_MAX);
    CHECK(w[jobs[7].base]==4 && w[jobs[7].base+4]==0);
    for(UINT i=0;i<5;i++)CHECK(w[jobs[8].base+i]==i && w[jobs[10].base+i]==UINT_MAX);
    CHECK(w[jobs[9].base]==UINT_MAX && w[jobs[9].base+2]==UINT_MAX);
    CHECK(w[jobs[11].base]==UINT_MAX && w[jobs[12].base]==UINT_MAX);
    CHECK(w[jobs[13].base]==1 && w[jobs[13].base+1]==0);
    CHECK(w[OM_NEAR_RECOVERED]==11 && w[OM_RECOVERED]==16);
    for(unsigned j=14;j<JOBS;j++){
        CHECK(w[OM_BAD+j]==0);
        for(unsigned i=0;i<jobs[j].n;i++)CHECK(w[jobs[j].base+i]==i);
    }
    CHECK(w[WORDS-1]==0xdeadbeef);
    ID3D11DeviceContext_Unmap(g_ctx,RES(cpu),0);
    record_lookup(flags,jobs[1].base);
    for(int i=0;i<3;i++){ID3D11Buffer_Release(buf[i]);ID3D11ShaderResourceView_Release(in[i]);}
    ID3D11Buffer_Release(cpu);ID3D11Buffer_Release(gpu);ID3D11ShaderResourceView_Release(flags);
    ID3D11UnorderedAccessView_Release(out);ID3D11ComputeShader_Release(classify);
    puts("Per-record GPU rejection, reordering, ambiguity, skinned protection and table limits passed");
}
