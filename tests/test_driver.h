#pragma once
// WARP is selected explicitly. Vendor integration always uses hardware.
#ifdef FGB_WARP
#define TEST_DRIVER D3D_DRIVER_TYPE_WARP
#else
#define TEST_DRIVER D3D_DRIVER_TYPE_HARDWARE
#endif
