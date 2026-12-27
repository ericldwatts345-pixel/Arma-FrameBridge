#pragma once

// A viewport maps projection depth to [MinDepth,MaxDepth]. The inverse
// projection expects the original value. Keep raw depth for D3D depth tests.
// Zeroed parameters, a full-range viewport and other depth layers pass through.
// Only classify depth before undoing the viewport transform. A low
// projection value AFTER normalization can still be real world geometry.
// D24 can round the endpoints just outside the range. Use the same two
// steps as inHand, otherwise a world-depth endpoint can bypass both paths.
#define WORLD_DEPTH_HLSL \
    "bool inHand(float z,float2 bounds){return z>=0 && z+2./16777215.<bounds.x && bounds.y>bounds.x;}\n" \
    "float clipDepth(float z,float2 bounds){\n" \
    "  if(bounds.y<=bounds.x || (bounds.x==0 && bounds.y==1) || z+2./16777215.<bounds.x || z>bounds.y+2./16777215.)return z;\n" \
    "  return saturate(1-(bounds.y-z)/(bounds.y-bounds.x)); }\n"

// Stored as independent columns, not a claim that a particular pixel changed.
enum { WORLD_RESET=1, WORLD_HAND_PASS=2, WORLD_SKY_PASS=4, WORLD_FG_COMPARE=8, WORLD_NO_DEPTH=16,
       WORLD_COVERED=32, WORLD_NO_SCENE=64, WORLD_RIDER=128, WORLD_SWEEP=256, WORLD_INTERIOR_VIEW=512 };

typedef struct { float lo,hi; } WorldRange;
typedef struct { WorldRange options[4]; unsigned counts[4],total; } RangeVotes;
static inline void range_vote(RangeVotes *votes,float lo,float hi){
    // Only a nearly full range is plausible for the main scene.
    if(!(lo>=0 && lo<=.05f && hi>=.995f && hi<=1))return;
    votes->total++;
    for(int i=0;i<4;i++){
        WorldRange r=votes->options[i];
        if(!votes->counts[i] || (lo==r.lo && hi==r.hi)){
            votes->options[i]=(WorldRange){lo,hi};
            votes->counts[i]++;
            break;
        }
    }
}
static inline WorldRange range_pick(const RangeVotes *votes){
    for(int i=0;i<4;i++)
        if(votes->counts[i]>=3 && 3*votes->counts[i]>=2*votes->total)return votes->options[i];
    return (WorldRange){0,1};
}
