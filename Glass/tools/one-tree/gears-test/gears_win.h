/* SPDX-License-Identifier: MIT
 *
 * gears_win.h -- what main.c shares with window.c (Windows only). main.c
 * owns the process: the claim, the crash handlers, the failure paths, the
 * chain (Microsoft's runtime, our DLL, the device), the drawing and every
 * read-back. window.c adds only the window modes' refusal, the window, mode
 * 2's swap chain and mode 3's GDI blit.
 */
#ifndef GEARS_WIN_INCLUDED
#define GEARS_WIN_INCLUDED

#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>

#include "gears_core.h"

/* The device and what every mode draws with. */
struct gears_chain {
    IDXGIAdapter1 *adapter;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11InputLayout *layout;
    ID3D11Buffer *vb;
    ID3D11Buffer *cb[GEARS_NGEAR];
    UINT first[GEARS_NGEAR], count[GEARS_NGEAR]; /* each gear's vertices in vb */
    ID3D11RasterizerState *rs;
    ID3D11DepthStencilState *ds;
};

/* An off-screen target with its depth buffer and its staging copy: private
 * resources only (MiscFlags 0, no present binding). */
struct gears_target {
    UINT w, h;
    ID3D11Texture2D *tex, *depth, *stage;
    ID3D11RenderTargetView *rtv;
    ID3D11DepthStencilView *dsv;
};

/* window.c: modes 2 and 3. Reached only from wmain for their two starts. */
__attribute__((noreturn)) void gears_run_window(int mode);

/* main.c, for window.c */
extern int gears_win_argc;
void gears_win_phase(int phase);
/* <System32>\name by full path, the loaded module's path checked; 50 when not. */
HMODULE gears_win_load(const WCHAR *name);
FARPROC gears_win_export(HMODULE h, const char *name);
/* The image name, the environment, the runtime, the shaders, the adapter,
 * the device, its identity and the shared resources, with the shared codes. */
void gears_win_chain(struct gears_chain *c, const struct gears_scene *s);
/* Clears, then draws B, C, A at the driver angle. */
void gears_win_draw(struct gears_chain *c, const struct gears_scene *s, double driver, ID3D11RenderTargetView *rtv,
                    ID3D11DepthStencilView *dsv, UINT w, UINT h);
/* Mode 3: an off-screen target of w x h; one frame drawn into it, read back
 * (the deadline: GEARS_GDI_FRAME_WAIT_MS after its Flush) and turned into
 * the DIB's pixels (gears_dib_convert). Every other end has the shared codes. */
void gears_win_target(struct gears_chain *c, struct gears_target *t, UINT w, UINT h);
void gears_win_frame_dib(struct gears_chain *c, struct gears_target *t, const struct gears_scene *s, double driver,
                         uint8_t *dib, size_t cap);
/* Ends a window mode by gears_window_outcome: quit ends at once with 0;
 * anything else is printed and held like every failure of the window modes. */
__attribute__((noreturn)) void gears_win_end(enum gears_window_end end, int phase, const char *call, HRESULT hr);
__attribute__((noreturn)) void gears_win_fail(enum otest_outcome o, int phase, const char *cause, const char *call,
                                              int have_hr, HRESULT hr, const char *message);
/* The window modes' stall watchdog: when it wins the claim, prints a timeout
 * and ends the process with 40; returns when another writer has the claim. */
void gears_win_stalled(const char *message);
void gears_win_submitted(void);   /* a Present was issued: a later loss is 20 or 24 */
void gears_win_interactive(void); /* the refusal passed: a failure waits for Enter, up to 60 s */
void gears_win_say(const char *line); /* one line on stdout */

#endif /* GEARS_WIN_INCLUDED */
