#pragma once
// Native timestamp comparison. No third-party runtime or game required.
static void read_profile(ID3D11Query *q,void *dst,UINT bytes){
    HRESULT hr; ULONGLONG timeout=GetTickCount64()+3000;
    do{
        hr=ID3D11DeviceContext_GetData(g_ctx,(ID3D11Asynchronous*)q,dst,bytes,0);
        CHECK(SUCCEEDED(hr) && GetTickCount64()<=timeout);
        if(hr!=S_OK)Sleep(1);
    }while(hr!=S_OK);
}
#ifdef OM_PROFILE
static void profile_classifier(void){
    enum {N=4096,REPS=6};
    ID3D11Query *q[3];
    for(int i=0;i<3;i++){
        D3D11_QUERY_DESC d={i?D3D11_QUERY_TIMESTAMP:D3D11_QUERY_TIMESTAMP_DISJOINT,0};
        OK(ID3D11Device_CreateQuery(g_dev,&d,&q[i]));
    }
    ID3D11ComputeShader *cs=shader(om_record_cs);
    ID3D11DeviceContext_CSSetShader(g_ctx,cs,NULL,0);
    UINT sizes[]={1,5,16,64,65,97};
    static OmJob jobs[N];
    static float values[N][97][12];
    for(unsigned j=0;j<N;j++)for(unsigned i=0;i<97;i++){
        values[j][i][0]=values[j][i][5]=values[j][i][10]=1;
        values[j][i][3]=i*.5f;
        values[j][i][11]=8.f;
    }
    ID3D11ShaderResourceView *views[3]={0};
    ID3D11Buffer *a=make_records(sizeof values,0,0,values,&views[1]);
    ID3D11Buffer *b=make_records(sizeof values,0,0,values,&views[2]);
    ID3D11Buffer *dst=make_records(OM_GPU_WORDS*4,0,1,NULL,NULL);
    ID3D11UnorderedAccessView *out=record_output(dst,OM_GPU_WORDS),*none=NULL;
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&out,NULL);
    for(unsigned k=0;k<sizeof sizes/sizeof *sizes;k++){
        unsigned n=sizes[k];
        for(UINT j=0;j<N;j++)jobs[j]=(OmJob){j*97*12,j*97*12,n,12,j%32,{.015f,0,0},500,OM_FLN+n*j,n>1 && n<=64,0};
        ID3D11Buffer *buf=make_records(sizeof jobs,sizeof(OmJob),0,jobs,&views[0]);
        ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,3,views);
        double samples[7];
        for(int r=-2;r<7;r++){
            ID3D11DeviceContext_Begin(g_ctx,(ID3D11Asynchronous*)q[0]);
            ID3D11DeviceContext_End(g_ctx,(ID3D11Asynchronous*)q[1]);
            for(unsigned i=0;i<REPS;i++)ID3D11DeviceContext_Dispatch(g_ctx,N,1,1);
            ID3D11DeviceContext_End(g_ctx,(ID3D11Asynchronous*)q[2]);
            ID3D11DeviceContext_End(g_ctx,(ID3D11Asynchronous*)q[0]);
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d;UINT64 t[2];
            read_profile(q[0],&d,sizeof d);
            for(int i=0;i<2;i++)read_profile(q[i+1],&t[i],8);
            if(r<0)continue;
            CHECK(!d.Disjoint && d.Frequency);
            double us=1e6*(t[1]-t[0])/d.Frequency/REPS;
            int i=r;
            for(;i && samples[i-1]>us;i--)samples[i]=samples[i-1];
            samples[i]=us;
        }
        printf("4096 jobs x %u records, median %.3f us, min %.3f max %.3f\n",n,samples[3],samples[0],samples[6]);
        ID3D11ShaderResourceView_Release(views[0]);ID3D11Buffer_Release(buf);
    }
    ID3D11ShaderResourceView *nulls[3]={NULL};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx,0,3,nulls);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx,0,1,&none,NULL);
    ID3D11ShaderResourceView_Release(views[1]);ID3D11ShaderResourceView_Release(views[2]);
    ID3D11UnorderedAccessView_Release(out);ID3D11Buffer_Release(a);ID3D11Buffer_Release(b);ID3D11Buffer_Release(dst);
    for(int i=0;i<3;i++)ID3D11Query_Release(q[i]);
    ID3D11ComputeShader_Release(cs);
}

#endif
