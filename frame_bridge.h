#pragma once
#include <windows.h>
#include <d3d11.h>
#include <stdint.h>
#include "frame_consumers.h"
#include "history_callback.h"

typedef HRESULT(STDMETHODCALLTYPE *fgb_create_sc_fn)(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **);

// Resource views are borrowed on the rendering thread until the next frame or teardown.
void fgb_set_vpd(const double vp[16]);
void fgb_camera_rel(const double *vp, const double *prev, float *vp_out, float *prev_out);
void fgb_set_eye_near(float value);
void fgb_set_world_range(float lo,float hi);
void fgb_world_filter(int on);
unsigned fgb_filtered_frames(void);
ID3D11RenderTargetView *fgb_rotation_target(void);
void fgb_set_react_floor(float f);
int fgb_active(void);
void fgb_check_late_sr(void);
void fgb_set_tech(unsigned tech);
unsigned fgb_sr_backend(void);
unsigned fgb_fg_backend(void);
int fgb_start(ID3D11Device *dev, ID3D11DeviceContext *ctx, HWND hwnd, UINT w, UINT h, DXGI_FORMAT fmt, const wchar_t *helper_exe,
              const wchar_t *sl_dir, const wchar_t *log_dir, uint32_t fg_frames, void (*log)(const char *fmt, ...));
void fgb_set_fg(uint32_t frames_to_generate);
unsigned fgb_fg_max(void);
void fgb_set_motion(int (*pass)(ID3D11ShaderResourceView *depth, float jx, float jy));
ID3D11UnorderedAccessView *fgb_depth_uav(void);
ID3D11Texture2D *fgb_depth_tex(void);
ID3D11Texture2D *fgb_mv_texture(void);
FrameWork fgb_work(void);
int fgb_consumers(unsigned flags);
void fgb_ui_incomplete(void);
ID3D11RenderTargetView *fgb_ui_rtv(void);
ID3D11Texture2D *fgb_ui_tex(void);
ID3D11Texture2D *fgb_final_tex(void);
ID3D11Texture2D *fgb_dlss_in(void);
ID3D11Texture2D *fgb_react_tex(void);
unsigned fgb_gl_react_frames(void);
ID3D11Texture2D *fgb_sr_out(void);
ID3D11Texture2D *fgb_previous_sr(void);
void fgb_set_limit_auto(int on);
void fgb_set_frame_limit(uint32_t us);
void fgb_set_preset(unsigned preset);
int fgb_helper_has_presets(void);
void fgb_set_vsync(int on);
int fgb_helper_has_vsync(void);
int fgb_driver_vsync(void);
void fgb_set_sharpness(float con);
unsigned fgb_sharp_frames(void);
unsigned fgb_shown(void);
void fgb_set_sr(int on, UINT render_w, UINT render_h);
void fgb_jitter(float *jx, float *jy);
void fgb_set_jitter(float jx, float jy);
void fgb_jitter_at(int d, float *jx, float *jy);
UINT fgb_render_w(void);
UINT fgb_render_h(void);
void fgb_motion_wind_cost(double *gpu_ms, unsigned *n);
void fgb_gpu_totals(double *interval_ms, unsigned *intervals, double *hud_ms, unsigned *huds);
void fgb_motion_cost(double *gpu_ms, unsigned *gpu_n, double *cpu_ms, unsigned *cpu_n);
void fgb_gpu_stats(double ms[4], unsigned *frames, unsigned *lost);
void fgb_wait_stats(unsigned *queued, unsigned *frames);
void fgb_cpu_stats(double *hud_ms, double *present_ms, double *pace_ms, unsigned *frames);
void fgb_hudless_in(ID3D11Resource *input, ID3D11Resource *backbuffer, ID3D11Resource *depth, const float vp[16]);
void fgb_hudless(ID3D11Resource *backbuffer, ID3D11Resource *depth, const float vp[16]);
void fgb_hud_post(ID3D11Resource *backbuffer);
void fgb_fill_begin(UINT rw,UINT rh);
void fgb_fill_end(UINT rw, UINT rh);
unsigned fgb_fill_frames(void);
void fgb_react_begin(ID3D11Resource *hdr);
void fgb_react_end(void);
unsigned fgb_react_frames(void);
void fgb_gpu_caps(int *dlss_sr, int *dlss_fg);
const wchar_t *fgb_gpu_name(void);
int fgb_make_vectors(ID3D11Resource *depth, const float vp[16]);
void fgb_gun_layer(ID3D11ShaderResourceView *cr, ID3D11ShaderResourceView *dr, ID3D11ShaderResourceView *co, ID3D11ShaderResourceView *dout);
unsigned fgb_gun_layer_frames(void);
int fgb_share_near_replay(void);
void fgb_lens_layer(ID3D11ShaderResourceView *w1r, ID3D11ShaderResourceView *w0r, ID3D11ShaderResourceView *w1o, ID3D11ShaderResourceView *w0o);
void fgb_set_scoped(int on);
void fgb_set_fill_mode(int m);
unsigned fgb_sky_passes(void);
void fgb_background(ID3D11ShaderResourceView *rgb, ID3D11ShaderResourceView *z);
void fgb_sr_stats(unsigned *frames, unsigned *timeouts, double *wait_avg_ms, double *wait_max_ms);
void fgb_history_callback(HistoryPack pack);
void fgb_present(ID3D11Resource *backbuffer);
unsigned fgb_frames(void);
void fgb_set_latency_cap(int on);
void fgb_latency_stats(double *wait_ms, unsigned *waits, unsigned *frames);
unsigned fgb_pace_timeouts(void);
int fgb_can_restart(void);
int fgb_fences_lost(void);
int fgb_switch_begin(unsigned tech);
int fgb_switch_poll(void);
int fgb_restart(unsigned tech);
void fgb_stop(void);
void *fgb_vt_original(void **vt, size_t slot);
void *fgb_unhooked(void *fn);
HRESULT fgb_fallback_status(void);
IDXGISwapChain *fgb_fallback_sc(void);
HWND fgb_fallback_window(void);
void fgb_fallback_close(void);
IDXGISwapChain *fgb_fallback_frame(ID3D11Resource *src, fgb_create_sc_fn create);

#ifdef FGB_DEV
void fgb_set_fg_test_limit(uint32_t limit);
void fgb_set_test_not_nvidia(int on);
void fgb_test_loss(int mode);
#endif
