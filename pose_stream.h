#pragma once

// Store the previous draw's actual post-animation clip positions. Rendering
// yesterday's skeleton with today's morph constants/vertices is not equivalent.
// Both streams are already SRVs. Flip their roles at the frame boundary.
// Ordinary paired replays grow up from zero in both streams. Eligible poses
// grow down from the end of the current stream. On the other side a cache
// miss can seed a pair with a normal second replay below the retained poses.
// Only the current tail survives the flip. All offsets here are bytes.
typedef struct {
    UINT current, previous, seeds, limit, groups;
} PoseSpace;
typedef struct {
    UINT now, old;
    int keep, hit;
} PoseRange;

// One eighth is the conservative target. The preceding frame tells us
// how much of BOTH streams was live, including poses from two generations
// and second draws on a miss. Lend up to one more eighth while retaining
// an eighth of the observed slack for other draws. No new GPU allocation.
static UINT pose_limit(const PoseSpace *s,UINT capacity){
    return s->limit && s->limit<=capacity/4 ? s->limit:capacity/8;
}
static PoseSpace pose_next(const PoseSpace *s,UINT capacity,UINT used){
    UINT limit=capacity/8;
    if(used && used<=capacity && s->current<=used && s->previous<=capacity && s->seeds<=capacity-s->previous){
        UINT back=capacity-s->previous-s->seeds,front=used-s->current;
        if(front<=back){
            UINT room=capacity-used;
            if(back-front<room)room=back-front;
            if(room>limit)limit=room<capacity/4?room:capacity/4;
        }
    }
    return (PoseSpace){.previous=s->current,.limit=limit&~15u};
}
static int pose_group_fits(const PoseSpace *s,UINT capacity,UINT bytes){
    UINT group=pose_limit(s,capacity)/2;
    return bytes && s->groups<=group && bytes<=group-s->groups;
}

static int pose_plan(PoseSpace *s, UINT capacity, UINT used, UINT bytes, int want, UINT saved, PoseRange *r) {
    if(!bytes || (bytes&15) || used>capacity || s->current>used || bytes>capacity-used ||
       s->previous>capacity || s->seeds>capacity-s->previous) return 0;
    UINT front=used-s->current;
    UINT back=capacity-s->previous-s->seeds;
    if(back<front)return 0;
    int hit=want && saved && !(saved&15) && saved>=capacity-s->previous && saved<=capacity-bytes;
    // A hit uses the retained range directly. Under sudden pressure
    // stop adding extra seeds before taking space from normal replays.
    UINT limit=pose_limit(s,capacity);
    if(!hit && (capacity-used-bytes<capacity/8 || back-front<capacity/8))limit=capacity/8;
    if(want && s->current+bytes<=limit && (hit || bytes<=back-front)){
        s->current+=bytes;
        if(!hit)s->seeds+=bytes;
        *r=(PoseRange){capacity-s->current,hit?saved:back-bytes,1,hit};
        return 1;
    }
    if(bytes>back-front)return 0;
    *r=(PoseRange){front,front,0,0};
    return 1;
}

typedef struct {
    const void *mesh,*indices,*layout;
    UINT stride,offset,indexOffset,format;
    UINT saved;
} PoseKey;

// These are identity tokens only. They never outlive the one-frame pair.
static int pose_key(ID3D11DeviceContext *c,PoseKey *key,int slot,int indexed){
    ID3D11Buffer *mesh=NULL,*ib=NULL;
    ID3D11InputLayout *il=NULL;
    DXGI_FORMAT fmt=DXGI_FORMAT_UNKNOWN;
    ID3D11DeviceContext_IAGetVertexBuffers(c,slot==0?1:0,1,&mesh,&key->stride,&key->offset);
    ID3D11DeviceContext_IAGetInputLayout(c,&il);
    key->indexOffset=0;
    if(indexed)ID3D11DeviceContext_IAGetIndexBuffer(c,&ib,&fmt,&key->indexOffset);
    key->mesh=mesh;key->indices=ib;key->layout=il;key->format=(UINT)fmt;
    if(il)ID3D11InputLayout_Release(il);
    if(ib)ID3D11Buffer_Release(ib);
    if(mesh)ID3D11Buffer_Release(mesh);
    if(!mesh || !il || !key->stride || (indexed && !ib)){
        key->mesh=NULL;
        return 0;
    }
    return 1;
}
static int pose_same(const PoseKey *a,const PoseKey *b){
    return a->mesh && a->mesh==b->mesh && a->indices==b->indices && a->layout==b->layout &&
           a->stride==b->stride && a->offset==b->offset && a->format==b->format &&
           a->indexOffset==b->indexOffset;
}
static UINT pose_match(const PoseKey *a,const PoseKey *b){
    return b->saved && pose_same(a,b) ? b->saved : 0;
}
static PoseSpace poses;
static UINT poseHits,poseGroups,poseSeeds,poseFallback,posePeak,poseBypassed,poseRelief;
static UINT poseExtra,poseExtraHits;
static unsigned long long poseVertices;
