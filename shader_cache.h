#pragma once
// D3D11 loader threads publish complete shader records. Bytecode with
// identical bytes shares an immutable body, while the immediate context
// alone owns the device-specific stream-output shader. A render-frame
// grace period lets the last draw finish before retiring a replaced body.
#define SHADER_SLOTS 8192
#define SHADER_BUDGET (64u*1024u*1024u)
typedef struct ShaderBody ShaderBody;
struct ShaderBody {
    ShaderBody *next;
    SIZE_T len;
    uint64_t sum,serial;
    unsigned users,canon;
    int skinned,failed;
    ID3D11Device *device;
    ID3D11GeometryShader *gs;
    unsigned char bytes[];
};
typedef struct {
    const void *vs;
    ShaderBody *body;
    unsigned canon;
    int skinned;
    uint64_t sum,serial;
} ShaderRecord;
static ShaderRecord g_omvs[SHADER_SLOTS],current_vs;
static ShaderBody *shader_index[SHADER_SLOTS],*retired_bodies;
static uint64_t shader_serial,body_sum[SHADER_SLOTS];
static SIZE_T shader_bytes;
static unsigned shader_slots,free_body[SHADER_SLOTS],free_count;
static int shader_closed;
static SRWLOCK shader_lock=SRWLOCK_INIT;
static unsigned body_bucket(uint64_t sum){return (unsigned)(sum^(sum>>32))&(SHADER_SLOTS-1);}
static int record_slot(const void *vs){
    unsigned i=((uint32_t)((UINT_PTR)vs>>4)*2654435761u)>>19;
    for(unsigned k=0;k<SHADER_SLOTS;k++,i=(i+1)&(SHADER_SLOTS-1))
        if(!g_omvs[i].vs || g_omvs[i].vs==vs)return (int)i;
    return -1;
}
static void retire_body(ShaderBody *b){
    if(!b || --b->users)return;
    ShaderBody **slot=shader_index+body_bucket(b->sum);
    while(*slot && *slot!=b)slot=&(*slot)->next;
    if(*slot)*slot=b->next;
    b->next=retired_bodies;retired_bodies=b;
}
static void om_vs_add(const void *vs,const void *bytes,SIZE_T len,uint64_t sum){
    if(!vs)return;
    AcquireSRWLockExclusive(&shader_lock);
    int slot=shader_closed?-1:record_slot(vs);
    if(slot<0)goto done;
    ShaderBody *body=NULL;
    if(bytes && len && len<=SHADER_BUDGET-sizeof(*body)){
        unsigned key=body_bucket(sum);
        for(body=shader_index[key];body;body=body->next)
            if(body->sum==sum && body->len==len && !memcmp(body->bytes,bytes,len))break;
        if(!body && shader_bytes+sizeof(*body)+len<=SHADER_BUDGET && (free_count || shader_slots<SHADER_SLOTS)){
            body=malloc(sizeof(*body)+len);
            if(body){
                memset(body,0,sizeof(*body));
                body->len=len;body->sum=sum;body->serial=++shader_serial;
                body->canon=shader_slots<SHADER_SLOTS?shader_slots++:free_body[--free_count];
                memcpy(body->bytes,bytes,len);
                for(SIZE_T j=0;j+12<=len;j++)if(body->bytes[j]=='B' && !memcmp(body->bytes+j,"BLENDINDICES",12)){
                    body->skinned=1;break;
                }
                body->next=shader_index[key];shader_index[key]=body;
                body_sum[body->canon]=sum;
                shader_bytes+=sizeof(*body)+len;
            }
        }
    }
    if(body)body->users++;
    retire_body(g_omvs[slot].body);
    // A failed replacement must also invalidate the old address.
    g_omvs[slot]=(ShaderRecord){vs,body,body?body->canon:0,body?body->skinned:0,sum,body?body->serial:0};
done:
    ReleaseSRWLockExclusive(&shader_lock);
}
static int shader_lookup(const void *vs,ShaderRecord *out){
    if(!vs)return -1;
    AcquireSRWLockShared(&shader_lock);
    int slot=record_slot(vs);
    if(slot>=0 && g_omvs[slot].vs==vs)*out=g_omvs[slot];
    else slot=-1;
    ReleaseSRWLockShared(&shader_lock);
    return slot;
}
static int om_vs_find(const void *vs){ShaderRecord record;return shader_lookup(vs,&record);}
static int bind_vertex_shader(const void *vs){
    int index=shader_lookup(vs,&current_vs);
    if(index<0 || !current_vs.body){current_vs=(ShaderRecord){0};return -1;}
    return index;
}
static unsigned long long mc_vs_sum(const void *vs){
    ShaderRecord record;
    return shader_lookup(vs,&record)<0?0:record.sum;
}
static unsigned long long canonical_sum(unsigned index){
    AcquireSRWLockShared(&shader_lock);
    unsigned long long value=body_sum[index];
    ReleaseSRWLockShared(&shader_lock);
    return value;
}
static void shader_collect(int shutdown){
    AcquireSRWLockExclusive(&shader_lock);
    if(shutdown && !shader_closed){
        shader_closed=1;
        for(unsigned k=0;k<SHADER_SLOTS;k++){
            retire_body(g_omvs[k].body);
            // Keep scalar identities for the final diagnostic report.
            g_omvs[k].body=NULL;
        }
    }
    ShaderBody *retired=retired_bodies;
    retired_bodies=NULL;
    for(ShaderBody *b=retired;b;b=b->next){
        free_body[free_count++]=b->canon;
        shader_bytes-=sizeof(*b)+b->len;
    }
    ReleaseSRWLockExclusive(&shader_lock);
    while(retired){
        ShaderBody *next=retired->next;
        if(current_vs.body==retired){current_vs=(ShaderRecord){0};g_om_vi=-1;}
        if(retired->gs)ID3D11GeometryShader_Release(retired->gs);
        free(retired);
        retired=next;
    }
}
static ID3D11GeometryShader *om_gs(int index){
    ShaderBody *b=current_vs.body;
    if(!b || index!=g_om_vi)return NULL;
    if(b->device!=g_dev){
        if(b->gs)ID3D11GeometryShader_Release(b->gs);
        b->gs=NULL;b->failed=0;b->device=g_dev;
    }
    if(!b->gs && !b->failed){
        D3D11_SO_DECLARATION_ENTRY out={0,"SV_Position",0,0,4,0};
        UINT stride=16;
        if(FAILED(ID3D11Device_CreateGeometryShaderWithStreamOutput(g_dev,b->bytes,b->len,&out,1,&stride,1,
              D3D11_SO_NO_RASTERIZED_STREAM,NULL,&b->gs))){
            b->failed=1;
            g_log("motion: no stream output for shader %016llx, keeping camera motion",(unsigned long long)b->sum);
        }
    }
    return b->gs;
}
