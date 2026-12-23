#pragma once
// Inline mesh/draw keys remain compact. Projection and transform bytes
// survive the next frame unchanged. Hash collisions only cost a cache miss.
static float transforms[2][OM_RECORDS][60];
static Projection projections[2][OM_RECORDS],projection_on_gpu[2];
static unsigned projection_count[2],projection_valid;
static UINT16 projection_index[2][1024],projection_recent[2];
static ID3D11Buffer *projection_cb[2];
static uint64_t projection_saved,uploads_saved,projection_uploads;
static void projection_reset(int me){
    memset(projection_index[me],0,sizeof projection_index[me]);
    projection_count[me]=projection_recent[me]=0;
}
static const float *projection_note(int me,const float *f){
    unsigned i=projection_recent[me];
    if(i && !memcmp(f,projections[me][i-1],sizeof(Projection))){
        projection_saved++;return projections[me][i-1];
    }
    // All bytes are compared before sharing. A small direct index is
    // enough to keep scrambled scope / scene / weapon writes hot.
    uint32_t key=0;
    for(unsigned j=0;j<28;j++){
        uint32_t b;memcpy(&b,f+j,sizeof b);key=(key^b)*16777619u;
    }
    unsigned h=key>>22;
    i=projection_index[me][h];
    if(!i || memcmp(f,projections[me][i-1],sizeof(Projection))){
        // Only called once an object has been accepted into this bank.
        i=++projection_count[me];
        memcpy(projections[me][i-1],f,sizeof(Projection));
        projection_index[me][h]=(UINT16)i;
    }else projection_saved++;
    projection_recent[me]=(UINT16)i;
    return projections[me][i-1];
}
static void projection_bind(ID3D11DeviceContext *c,unsigned index,const float *src){
    if(!(projection_valid&(1u<<index)) || memcmp(projection_on_gpu[index],src,sizeof(Projection))){
        ORIG(upd_fn,S_UPD,c)(c,(ID3D11Resource*)projection_cb[index],0,NULL,src,0,0);
        memcpy(projection_on_gpu[index],src,sizeof(Projection));
        projection_valid|=1u<<index;
        projection_uploads++;
    }else uploads_saved++;
    ORIG(cbs_fn,S_VSCB,c)(c,2,1,&projection_cb[index]);
}
