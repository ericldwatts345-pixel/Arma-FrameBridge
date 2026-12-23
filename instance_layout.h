#pragma once
// Describe only layouts whose instance record we can prove. A single
// float4 can be replayed as opaque position data. Only three rows at
// offsets 0/16/32 may enter the affine transform classifier.
typedef struct {int mesh,instance;UINT extent;int affine;} InstanceLayout;
typedef struct {
    const void *il;
    InstanceLayout shape;
    UINT n;
    D3D11_INPUT_ELEMENT_DESC e[32];
    char name[32][24];
} McIl;
static McIl g_mcil[2048];
static SRWLOCK layout_lock=SRWLOCK_INIT;
static InstanceLayout inspect_layout(const D3D11_INPUT_ELEMENT_DESC *e,UINT n){
    InstanceLayout bad={-1,-1,0,0},out=bad;
    UINT rows=0,end=0;
    if(!e || !n || n>32)return bad;
    for(UINT i=0;i<n;i++){
        int slot=(int)e[i].InputSlot;
        if(slot<0 || slot>=D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT)return bad;
        if(e[i].InputSlotClass==D3D11_INPUT_PER_VERTEX_DATA){
            if(e[i].InstanceDataStepRate || (out.mesh!=-1 && out.mesh!=slot))return bad;
            out.mesh=slot;
            continue;
        }
        if(e[i].InputSlotClass!=D3D11_INPUT_PER_INSTANCE_DATA || e[i].InstanceDataStepRate!=1 ||
           (out.instance!=-1 && out.instance!=slot))return bad;
        out.instance=slot;
        UINT offset=e[i].AlignedByteOffset;
        if(offset==D3D11_APPEND_ALIGNED_ELEMENT)offset=end;
        if(offset>=2048 || offset%4)return bad;
        if(offset<48){
            if(e[i].Format!=DXGI_FORMAT_R32G32B32A32_FLOAT || offset%16 || (rows&(1u<<(offset/16))))return bad;
            rows|=1u<<(offset/16);
            end=offset+16;
        }else{
            // Additional attributes follow (and cannot overlap) the transform.
            UINT bytes=0;
            switch(e[i].Format){
            case DXGI_FORMAT_R32G32B32A32_FLOAT:case DXGI_FORMAT_R32G32B32A32_UINT:bytes=16;break;
            case DXGI_FORMAT_R32G32B32_FLOAT:bytes=12;break;
            case DXGI_FORMAT_R32G32_FLOAT:case DXGI_FORMAT_R16G16B16A16_FLOAT:bytes=8;break;
            case DXGI_FORMAT_R32_FLOAT:case DXGI_FORMAT_R32_UINT:case DXGI_FORMAT_R8G8B8A8_UNORM:
            case DXGI_FORMAT_R8G8B8A8_UINT:case DXGI_FORMAT_R16G16_FLOAT:bytes=4;break;
            default:return bad;
            }
            end=offset+bytes;
        }
        if(out.extent<end)out.extent=end;
    }
    if(out.mesh<0 || out.instance<0 || out.mesh==out.instance || (rows!=7 && !(rows==1 && out.extent==16)))return bad;
    out.affine=rows==7;
    return out;
}
static McIl *layout_slot(const void *il){
    if(!il)return NULL;
    unsigned i=(unsigned)(((uint32_t)((UINT_PTR)il>>4)*2654435761u)>>21);
    for(unsigned k=0;k<2048;k++,i=(i+1)&2047)if(!g_mcil[i].il || g_mcil[i].il==il)return g_mcil+i;
    return NULL;
}
static void publish_layout(const void *il,const D3D11_INPUT_ELEMENT_DESC *e,UINT n){
    McIl ready={.il=il,.shape=inspect_layout(e,n)};
    if(e && n<=_countof(ready.e)){
        ready.n=n;
        for(unsigned i=0;i<n;i++){
            ready.e[i]=e[i];ready.e[i].SemanticName=NULL;
            snprintf(ready.name[i],sizeof ready.name[i],"%s",e[i].SemanticName?e[i].SemanticName:"");
        }
    }
    AcquireSRWLockExclusive(&layout_lock);
    McIl *slot=layout_slot(il);
    if(slot)*slot=ready;
    ReleaseSRWLockExclusive(&layout_lock);
}
static int lookup_layout(const void *il,InstanceLayout *shape,McIl *capture){
    AcquireSRWLockShared(&layout_lock);
    McIl *slot=layout_slot(il);
    int ok=slot && slot->il==il;
    if(ok && shape)*shape=slot->shape;
    if(ok && capture)*capture=*slot;
    ReleaseSRWLockShared(&layout_lock);
    return ok;
}
