#pragma once
// An explicit developer build is required to accept test paths, marker
// files and emulated device capabilities. Manual builds default to release.
#if defined(FGB_DEV) && defined(FGB_RELEASE)
#error Select one build mode
#endif
#if !defined(FGB_DEV) && !defined(FGB_RELEASE)
#define FGB_RELEASE 1
#endif
#ifdef FGB_DEV
#define FGB_DEVELOPMENT 1
#else
#define FGB_DEVELOPMENT 0
#endif
