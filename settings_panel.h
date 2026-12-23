#pragma once
#include <windows.h>
#include <d3d11.h>
#include <stdint.h>

typedef struct {
    void (*sr)(int mode);
    void (*fg)(int frames);
    void (*motion)(int mode);
    void (*cap)(int choice);
    void (*preset)(int choice);
    void (*sharp)(int choice);
    void (*record)(int choice);
    void (*vsync)(int on);
    void (*fps)(int on);
    void (*tech)(int sr, int fg);
    void (*jtest)(int mode);
} FgpApply;

// F11 callbacks queue changes for the next frame. The panel owns its graphics resources.
void fgp_set_msaa(unsigned samples);
void fgp_set_preset(int choice);
void fgp_set_presets_available(int on);
void fgp_set_sharp(int choice);
void fgp_set_vsync(int on);
void fgp_set_vsync_available(int on);
void fgp_set_vsync_driver(int v);
void fgp_set_key(int vk, const wchar_t *name);
void fgp_set_fps_counter(int corner);
void fgp_motion_state(int mode,int fallback);
void fgp_set_fg(int fg);
void fgp_set_tech(int sr, int fg);
void fgp_set_sr_choices(int n);
void fgp_record(int enabled,int warm);
void fgp_deactivate(void);
void fgp_requested(int sr,int fg);
void fgp_set_effective(int sr);
void fgp_set_refresh(unsigned hz);
void fgp_di8_created(void *di);
int fgp_mouse_found(void);
void fgp_set_cap(int choice, unsigned fps);
void fgp_capture_note(int number, int status, int limit);
void fgp_release(void);
int fgp_init(ID3D11Device *dev, ID3D11DeviceContext *ctx, UINT bw, UINT bh, DXGI_FORMAT fmt, int sr, int fg, int motion, FgpApply apply);
void fgp_set_note(const wchar_t *note);
void fgp_set_sr_mask(unsigned mask);
void fgp_set_sr(int mode);
int fgp_move_device(ID3D11Device *dev, ID3D11DeviceContext *ctx, UINT bw, UINT bh);
void fgp_set_fps(double game, double shown, double p99_ms);
void fgp_transition(ID3D11Resource *bb);
void fgp_frame(ID3D11Resource *backbuffer, HWND hwnd);
void fgp_raw_input(RAWINPUT *ri);

#ifdef FGB_DEV
void fgp_test_open(int open);
void fgp_test_drop(int row);
void fgp_test_choose(int row, int value);
int fgp_test_state(int row);
void fgp_test_keys(int focus);
int fgp_test_button(int row, int value, int *x, int *y);
void fgp_test_cursor(float *x, float *y);
void fgp_test_game_mouse(LONG dx, LONG dy, int btn, LONG seen[2], int *seen_btn);
float fgp_test_scale(void);
int fgp_test_enabled(int row, int value);
#endif
