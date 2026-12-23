#pragma once
#include <windows.h>

int ar_init(const unsigned char *base, unsigned size, void (*log)(const char *fmt, ...));
void ar_current(UINT *w,UINT *h);
int ar_set(UINT w, UINT h, UINT cur_w, UINT cur_h);
int ar_hook_settings(unsigned char *fn, int (*want)(UINT *w, UINT *h), void (*log)(const char *fmt, ...));
unsigned ar_settings_overrides(void);

#ifdef FGB_DEV
void ar_test_fn(void *fn);
#endif
