// Check every byte of every stage and force lookups with bad identities.
// Does not require a display adapter or the vendor DLLs.
#define COBJMACROS
#include <windows.h>
#include <stdio.h>
#include <math.h>
#include "../shader_programs.h"
#include "../shaders/catalog.h"
#define CHECK(c) do{if(!(c)){fprintf(stderr,"Shader check failed at line %d (%s)\n",__LINE__,#c);return 1;}}while(0)
int main(void){
    pD3DCompile native=fgb_compiler();
    CHECK(native);
    size_t bytes=0;
    for(unsigned i=0;i<_countof(jobs);i++){
        const FixedShader *s=jobs+i;
        ID3DBlob *a=NULL,*b=NULL,*errors=NULL;
        CHECK(SUCCEEDED(fgb_compile(s->src,strlen(s->src),s->name,NULL,NULL,s->entry,s->profile,s->flags,0,&a,&errors)));
        CHECK(a && !errors);
        CHECK(SUCCEEDED(native(s->src,strlen(s->src),s->name,NULL,NULL,s->entry,s->profile,s->flags,0,&b,&errors)));
        if(errors){puts((const char*)ID3D10Blob_GetBufferPointer(errors));ID3D10Blob_Release(errors);}
        size_t length=ID3D10Blob_GetBufferSize(a);
        CHECK(length && b && length==ID3D10Blob_GetBufferSize(b));
        CHECK(!memcmp(ID3D10Blob_GetBufferPointer(a),ID3D10Blob_GetBufferPointer(b),length));
        bytes+=length;
        ID3D10Blob_Release(a);ID3D10Blob_Release(b);
    }
    ProgramCounts c=fgb_program_counts();
    CHECK(c.hits==_countof(jobs) && c.misses==0);
    printf("%ld D3D11 programs matched, %zu bytes checked\n",c.hits,bytes);
    const FixedShader *s=jobs;
    char *changed=malloc(strlen(s->src)+2);
    CHECK(changed);strcpy(changed,s->src);strcat(changed,"\n");
    for(int j=0;j<6;j++){
        ID3DBlob *b=NULL,*errors=NULL;
        const char *src=j==0?changed:s->src;
        const D3D_SHADER_MACRO def[]={{"ARG","1"},{NULL,NULL}};
        HRESULT hr=fgb_compile(src,strlen(src),j==1?"renamed":s->name,j==2?def:NULL,NULL,j==3?"absent":s->entry,
            j==4?"ps_5_0":s->profile,j==5?0:s->flags,0,&b,&errors);
        if(j==3 || j==4){CHECK(FAILED(hr) && !b && errors);}
        else CHECK(SUCCEEDED(hr) && b);
        if(b)ID3D10Blob_Release(b);
        if(errors)ID3D10Blob_Release(errors);
    }
    free(changed);
    CHECK(fgb_program_counts().hits==c.hits && fgb_program_counts().misses==6);
    puts("Source, name, defines, entry, stage and flags all bypassed mismatched blobs");
    return 0;
}
