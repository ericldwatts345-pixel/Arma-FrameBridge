#pragma once

// The sign bit is internal to the GPU staging copy. A near-world marker
// has Z below .05, a revealed hand layer has Z above .35, and separated
// sky has bit 3 set. Keep .raw and W23Z readable by existing tools.
typedef struct { unsigned samples,extreme,repaired,fast; } HandStats;
static inline int decode_hand(HandStats *stats,unsigned *word,unsigned action,unsigned flags){
    if((action&8) || !(*word>>31) || (*word&0x7fffffffu)<0x3e800000u)return 0;
    *word&=0x7fffffffu;
    stats->samples++;
    stats->extreme+=(flags>>1)&1;
    if((action&7)==3){
        stats->repaired++;
        stats->fast+=(action>>7)&1;
    }
    return 1;
}
