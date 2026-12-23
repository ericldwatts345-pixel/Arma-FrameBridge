#pragma once
// Diagnostic bits describe this frame's actual readers. The helper also
// supports early vector production, before the HUD-less entry point.
enum { READ_COLOR=1, READ_REACT=2, READ_TIMING=4, READ_STATS=8 };
typedef struct {
    int scene,ui,react,writeback,menu_copy,profile,statistics;
} FrameUses;
static inline FrameUses frame_uses(int snapshot,int sr,unsigned srBackend,unsigned fg,
                                   int nvidia,int watch,unsigned readers){
    int legacy=!snapshot, diagnostic=(readers&READ_COLOR)!=0;
    return (FrameUses){
        legacy || sr || fg || diagnostic,
        legacy || (fg && nvidia) || watch || diagnostic,
        (sr && srBackend==2) || (readers&READ_REACT),
        legacy || fg || watch || diagnostic,
        legacy || (readers&READ_REACT), // raw-input probes also request menu HUD
        (readers&READ_TIMING)!=0, (readers&READ_STATS)!=0
    };
}
typedef struct {
    unsigned scenes,ui,react,writeback,menu_copy,menu,filtered,glass,direct,quick,split,compose;
} FrameWork;
