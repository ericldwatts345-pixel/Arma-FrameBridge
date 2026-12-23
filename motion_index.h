#pragma once

// Keep the ordinary draw-order chain for short lists and the common
// unshuffled case. Build a spatial hierarchy only on a slow query of a
// long list. Each box encloses exact float positions and the largest
// permitted motion radius. No quantized key decides a match.
#define SPATIAL_MIN 32
typedef struct {
    float lo[3],hi[3],reach;
    unsigned short begin,end,left,right,first,last,parent,remaining;
} SpatialNode;
typedef struct {
    unsigned short length[OM_HASH],root[OM_HASH],ids[OM_RECORDS],leaf[OM_RECORDS];
    SpatialNode nodes[OM_RECORDS+1];
    int used,count;
} SpatialBank;
typedef enum { NEAR_POSE,MOVING_NEAREST,ANY_OTHER } SpatialKind;
typedef struct {
    const OmObj *object,*except;
    const float *point;
    int floor,bank,found;
    float best;
    SpatialKind kind;
} SpatialQuery;
static SpatialBank spatial[2];
static unsigned spatial_peak;
static uint64_t spatial_queries,spatial_candidates;
_Static_assert(OM_RECORDS<65535,"Spatial offsets");
static void spatial_clear(int bank){
    SpatialBank *b=&spatial[bank];
    b->used=b->count=0;
    memset(b->length,0,sizeof b->length);
    memset(b->root,0,sizeof b->root);
}
static void spatial_add(int bank,unsigned h){
    SpatialBank *b=&spatial[bank];
    if(++b->length[h]>spatial_peak)spatial_peak=b->length[h];
    // An unusual late draw after motion submission invalidates a built
    // index. The chain remains authoritative for the rest of that bank.
    if(b->root[h])b->root[h]=65535;
}
static float spatial_dist(const OmObj *a,const float *p){
    float x=a->t[0]-p[0],y=a->t[1]-p[1],z=a->t[2]-p[2];
    return x*x+y*y+z*z;
}
static unsigned spatial_build(SpatialBank *b,OmObj *obj,int l,int r){
    unsigned root=++b->used;
    SpatialNode *n=b->nodes+root;
    unsigned first=b->ids[l];
    *n=(SpatialNode){.begin=(unsigned short)l,.end=(unsigned short)r,.first=first,.last=first};
    memcpy(n->lo,obj[first].t,sizeof n->lo);
    memcpy(n->hi,n->lo,sizeof n->hi);
    for(int i=l;i<r;i++){
        unsigned ix=b->ids[i];
        if(ix<n->first)n->first=ix;
        if(ix>n->last)n->last=ix;
        float lim=2*obj[ix].mv+.2f;
        if(lim*lim>n->reach)n->reach=lim*lim;
        for(int k=0;k<3;k++){
            float v=obj[ix].t[k];
            if(v<n->lo[k])n->lo[k]=v;
            if(v>n->hi[k])n->hi[k]=v;
        }
    }
    // At least four entries per leaf. Limit depth even with duplicates,
    // outliers and already sorted submissions.
    if(r-l<12){
        for(int i=l;i<r;i++){
            b->leaf[b->ids[i]]=root;
            n->remaining+=!obj[b->ids[i]].used;
        }
        return root;
    }
    int axis=0;
    for(int k=1;k<3;k++)if(n->hi[k]-n->lo[k]>n->hi[axis]-n->lo[axis])axis=k;
    float pivot=.5f*n->lo[axis]+.5f*n->hi[axis];
    int m=l;
    for(int i=l;i<r;i++)if(obj[b->ids[i]].t[axis]<pivot){
        unsigned short a=b->ids[m];b->ids[m++]=b->ids[i];b->ids[i]=a;
    }
    if(m-l<(r-l)/3 || r-m<(r-l)/3)m=(l+r)/2;
    n->left=spatial_build(b,obj,l,m);
    n->right=spatial_build(b,obj,m,r);
    b->nodes[n->left].parent=b->nodes[n->right].parent=root;
    n->remaining=b->nodes[n->left].remaining+b->nodes[n->right].remaining;
    return root;
}
static SpatialNode *spatial_tree(int bank,unsigned h){
    SpatialBank *b=&spatial[bank];
    unsigned count=b->length[h];
    if(count<SPATIAL_MIN || b->root[h]==65535)return NULL;
    if(b->root[h])return b->nodes+b->root[h];
    int start=b->count;
    if(count>(unsigned)(OM_RECORDS-start))return NULL;
    for(int i=g_om_head[bank][h];i>=0;i=g_om_obj[bank][i].next){
        if(b->count-start>=(int)count)return NULL;
        b->ids[b->count++]=i;
        const float *p=g_om_obj[bank][i].t;
        if(!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2])){
            b->root[h]=65535;return NULL;
        }
    }
    if(b->count-start!=(int)count)return NULL;
    b->root[h]=spatial_build(b,g_om_obj[bank],start,b->count);
    return b->nodes+b->root[h];
}
static void spatial_consume(OmObj *p,int bank,unsigned h){
    p->used=1;
    SpatialBank *b=&spatial[bank];
    if(!b->root[h] || b->root[h]==65535)return;
    unsigned i=b->leaf[p-g_om_obj[bank]];
    for(;i;i=b->nodes[i].parent)b->nodes[i].remaining--;
}
static float spatial_bound(const SpatialNode *n,const float *p){
    float d=0;
    for(int k=0;k<3;k++){
        float v=p[k]<n->lo[k]?n->lo[k]-p[k]:p[k]>n->hi[k]?p[k]-n->hi[k]:0;
        d+=v*v;
    }
    return d;
}
static void spatial_search(SpatialQuery *q,const SpatialNode *n,float bound){
    if((!n->remaining && q->kind!=ANY_OTHER) || n->last<q->floor || (q->kind==MOVING_NEAREST && bound>=n->reach))return;
    // In the original near-pose pass the FIRST sub-0.1mm hit wins.
    // All other equal distances also use the earliest draw, regardless
    // of which child box the search visited first.
    float cutoff=q->best;
    if(q->kind==NEAR_POSE && cutoff<1.e-8f)cutoff=1.e-8f;
    if(bound>cutoff || (q->found>=0 && n->first>=q->found &&
       (bound>=q->best || (q->kind==NEAR_POSE && q->best<1.e-8f))))return;
    SpatialBank *b=&spatial[q->bank];
    if(n->left){
        const SpatialNode *a=b->nodes+n->left,*c=b->nodes+n->right;
        float x=spatial_bound(a,q->point),y=spatial_bound(c,q->point);
        if(x>y || (x==y && c->first<a->first)){
            const SpatialNode *tmp=c;c=a;a=tmp;
            float t=x;x=y;y=t;
        }
        spatial_search(q,a,x);
        if(q->kind!=ANY_OTHER || q->found<0)spatial_search(q,c,y);
        return;
    }
    spatial_candidates+=n->end-n->begin;
    for(int i=n->begin;i<n->end;i++){
        int ix=b->ids[i];
        OmObj *o=&g_om_obj[q->bank][ix];
        if(ix<q->floor || o==q->except || (q->kind!=ANY_OTHER && o->used))continue;
        float d=spatial_dist(o,q->point);
        if(!(d<cutoff || (d==q->best && q->found>=0 && ix<q->found)))continue;
        if(!om_same_mesh(q->object,o))continue;
        if(q->kind==ANY_OTHER){q->found=ix;return;}
        if(q->kind==NEAR_POSE){
            if(!pose_same(&q->object->pose,&o->pose))continue;
            if(q->best<1.e-8f && ix>=q->found)continue;
        }else{
            float lim=2*o->mv+.2f;
            if(!(d<lim*lim))continue;
        }
        q->best=d;q->found=ix;
        cutoff=(q->kind==NEAR_POSE && d<1.e-8f)?1.e-8f:d;
    }
}
static OmObj *spatial_find(int bank,SpatialNode *root,const OmObj *o,const float *point,const OmObj *except,int first,SpatialKind kind){
    spatial_queries++;
    SpatialQuery q={o,except,point,first,bank,-1,kind==MOVING_NEAREST?400.f:OM_PAIR_NEAR,kind};
    spatial_search(&q,root,spatial_bound(root,point));
    return q.found<0?NULL:&g_om_obj[bank][q.found];
}
