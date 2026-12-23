#pragma once
#include <stdint.h>
// Per-call SDK observations. "count" can include frames from an earlier
// call on an asynchronous display pipeline. It is not a scan-out ID.
enum { COUNT_MISSING,COUNT_DXGI,COUNT_VENDOR,COUNT_ESTIMATE,COUNT_HIDDEN,COUNT_FAILED };
typedef struct {
    uint32_t kind,count,extra,reset;
    double present_ms;
} PresentCost;
