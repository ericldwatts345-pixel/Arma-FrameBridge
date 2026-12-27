#pragma once
#include "color.h"
#include "sight.h"
#include "motion.h"
#include "phase_bias.h"
#include "compose.h"
#include "history.h"
#include "overlay.h"
#include "panel.h"
#include "rider.h"
#include "cabin.h"

typedef struct {
    const char *name,*src,*entry,*profile;
    UINT flags;
} FixedShader;
#define CS(name,source,entry) {name,source,entry,"cs_5_0",0}
#define FAST(name,source,entry) {name,source,entry,"cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3}
#define VS(name,source) {name,source,"vs","vs_5_0",0}
#define PS(name,source,entry) {name,source,entry,"ps_5_0",0}
static const FixedShader jobs[]={
    FAST("fgb",cs_src,"cs"),FAST("fgbfill",fill_src,"cs"),FAST("fgbsharp",sharp_src,"cs"),
    FAST("fgbreact",react_src,"cs"),FAST("foreground",hand_src,"cs"),FAST("foreground",hand_src,"verify"),
    FAST("phase",phase_patches,"cs"),FAST("phase",phase_reduce,"cs"),
    FAST("estimate",rider_src,"estimate"),FAST("refine",rider_src,"refine"),FAST("fitRotor",rider_src,"fitRotor"),
    FAST("cabin-detect",cabin_src,"detect"),FAST("cabin-solve",cabin_src,"solve"),FAST("cabin-choose",cabin_src,"choose"),
    FAST("sight",sight_src,"locate"),FAST("sight",sight_src,"peel"),
    FAST("coverage",overlay_src,"coverage"),
    CS("fgbgli",gli_src,"cs"),CS("fgbgli",gli_src,"singleFrame"),
    CS("compose",compose_src,"cs"),CS("compose",compose_src,"measured"),
    CS("msDepth",msdepth_src,"cs"),CS("history",hist_shader,"cs"),
    CS("omcls",om_record_cs,"cs"),CS("omown",owner_src,"cs"),
    VS("om",object_src),PS("om",object_src,"ps"),
    PS("wm",weapon_src,"mask"),PS("wm",weapon_src,"lensmask"),CS("wm",weapon_src,"apply"),
    VS("lr",scaled_src),PS("lr",scaled_src,"ps"),
    VS("fgbgl",gl_src),PS("fgbgl",gl_src,"ps"),
    PS("fgblr",lr_src,"ps"),PS("fgblp",lp_src,"ps"),
    VS("fgb_up",up_src),PS("fgb_up",up_src,"ps"),
    VS("fgp",p_src),PS("fgp",p_src,"ps")
};
#undef CS
#undef FAST
#undef VS
#undef PS
