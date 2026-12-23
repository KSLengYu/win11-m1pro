/* SPDX-License-Identifier: MIT
 *
 * gears_core.h -- the portable core of the gears test program
 * (aurora-gears-test.exe): everything that decides, with no Win32 call, so
 * every logic row of FAILURE-MODES.md is a host test (gears_core_tests.c, run
 * by run-host-tests.sh). main.c (mode 1) and window.c (mode 2) gather the
 * inputs on Windows and act.
 *
 * Shared with the off-screen test, linked from ../offscreen-test/otest_core.c
 * and not copied: the outcome codes and words, the environment refusal, the
 * adapter and path rules, the poll and failure classification, the one-writer
 * claim and the watchdog step (otest_core.h).
 *
 * Plain C11. No heap, no printf family, no math.h: the core has its own sin,
 * cos, atan2 and sqrt so the Mac and the J813 compute the same numbers.
 */
#ifndef GEARS_CORE_H
#define GEARS_CORE_H

#include <stddef.h>
#include <stdint.h>

#include "otest_core.h"

/* ---- names and sizes ----
 * The program's image name is the one constant agxw_agreement.h section 5
 * would add beside AGXW_AGREE_TEST_IMAGE when the coordinator admits this
 * program to the DLL's test gate. Until the agreement defines it, the value
 * below is used and the DLL refuses the process: D3D11CreateDevice fails and
 * the run ends 10 (no-device). Once the agreement defines it, its value wins
 * (main.c includes the agreement first; a different value here would not
 * compile). */
#ifndef AGXW_AGREE_GEARS_IMAGE
#define AGXW_AGREE_GEARS_IMAGE "aurora-gears-test.exe"
#endif
#define GEARS_W 256u             /* mode 1 target */
#define GEARS_H 256u
#define GEARS_ROW_BYTES (GEARS_W * 4u)
#define GEARS_PIXELS (GEARS_W * GEARS_H)
#define GEARS_PITCH_MAX 65536u
#define GEARS_WIN_W 800u         /* mode 2 client area */
#define GEARS_WIN_H 600u
#define GEARS_STEPS 8u           /* frames per tooth pitch of the driver gear */
#define GEARS_FRAMES_DEFAULT 96u
#define GEARS_FRAMES_MIN 9u      /* one period pair */
#define GEARS_FRAMES_MAX 1000u
#define GEARS_ARGC_MAX 7
#define GEARS_OUT_MAX 1024u      /* bytes of the --out value */
#define GEARS_MESSAGE_MAX 240u
#define GEARS_DLL_MAX 1024u
#define GEARS_RESULT_MAX 270336u /* 1000 frame lines at their longest, and the rest */
#define GEARS_DXBC_MAX 1024u
#define GEARS_CB_FLOATS 40u      /* 10 float4 */
#define GEARS_VERTEX_FLOATS 6u   /* position xyz, normal xyz */
#define GEARS_WINDOW_STALL_MS 10000u
#define GEARS_WINDOW_HOLD_MS 60000u
#define GEARS_GDI_W 640u          /* mode 3: the off-screen target and the client area */
#define GEARS_GDI_H 480u
#define GEARS_GDI_FRAME_WAIT_MS 10000u /* mode 3: one frame's read-back, at most */
#define GEARS_FRAME_PERIOD_US 16667u   /* the window modes: 60 frames a second */

/* ---- modes and arguments (rows 2, 18) ---- */
enum gears_mode {
    GEARS_MODE_OFFSCREEN = 1, /* --out <folder> [--frames n] [--timeout-ms n] */
    GEARS_MODE_WINDOW = 2,    /* no argument at all: a double-click; a swap chain */
    GEARS_MODE_GDI = 3        /* exactly "--gdi": read back, shown with GDI (C1) */
};

struct gears_args {
    int mode;
    int out_index;       /* argv index of the --out value, 0 when none */
    const char *out;
    uint32_t timeout_ms; /* OTEST_TIMEOUT_DEFAULT_MS unless given */
    uint32_t frames;     /* GEARS_FRAMES_DEFAULT unless given */
};

/* Which window mode each start gives: the coordinator's choice, to be made
 * with the user's answer on route C1. A flip is these two lines (empty: mode
 * 3; the flag "--swapchain"); the flag always gives the other window mode. */
#define GEARS_EMPTY_MODE GEARS_MODE_WINDOW /* an empty command line: a double-click */
#define GEARS_WINDOW_FLAG "--gdi"          /* the one argument that gives the other window mode */
#define GEARS_FLAG_MODE (GEARS_EMPTY_MODE == GEARS_MODE_WINDOW ? GEARS_MODE_GDI : GEARS_MODE_WINDOW)

/* 0 when good. An empty command line is GEARS_EMPTY_MODE; exactly
 * GEARS_WINDOW_FLAG is GEARS_FLAG_MODE; anything else is parsed as mode 1. On an error *why is a constant reason and
 * a->out/out_index are still set when --out itself was good. */
int gears_parse_args(int argc, char *const argv[], struct gears_args *a, const char **why);

/* ---- phases (in run order) ---- */
enum gears_phase {
    GEARS_PHASE_ARGS,
    GEARS_PHASE_OUTPUT,
    GEARS_PHASE_IMAGE_NAME,
    GEARS_PHASE_ENV,
    GEARS_PHASE_LOAD,
    GEARS_PHASE_SHADERS,
    GEARS_PHASE_ADAPTER,
    GEARS_PHASE_DEVICE,
    GEARS_PHASE_IDENTITY,
    GEARS_PHASE_RESOURCES,
    GEARS_PHASE_DRAW,
    GEARS_PHASE_FLUSH,
    GEARS_PHASE_WAIT,
    GEARS_PHASE_JUDGE,
    GEARS_PHASE_IMAGE,
    GEARS_PHASE_RESULT,
    GEARS_PHASE_WINDOW_CHECK, /* modes 2 and 3 only, never in a result file */
    GEARS_PHASE_WINDOW,
    GEARS_PHASE_PRESENT,
    GEARS_PHASE_BLIT,
    GEARS_PHASE_COUNT
};

const char *gears_phase_name(int phase); /* "unknown" outside the list */

/* ---- the window modes' refusal (rows 18, 52) ---- */
struct gears_window_facts {
    int extra_args;      /* arguments beyond the mode's own (none for mode 2, "--gdi" for mode 3) */
    int session_known;
    uint32_t session;
    int console_window;  /* GetConsoleWindow() != NULL */
    int stdin_console;   /* GetFileType(...) == FILE_TYPE_CHAR */
    int stdout_console;
    int stderr_console;
    int station_known;
    char station[64];    /* the process window station's name */
    int station_visible; /* WSF_VISIBLE */
    int desktop_known;
    char desktop[64];    /* the thread's desktop name */
};

/* NULL: the window mode may start. Otherwise a constant reason, the first that holds:
 * "arguments", "session-unknown", "session-0", "no-console-window",
 * "stdin-redirected", "stdout-redirected", "stderr-redirected",
 * "window-station-unknown", "window-station-not-winsta0",
 * "window-station-invisible", "desktop-unknown", "desktop-not-default". */
const char *gears_window_refusal(const struct gears_window_facts *f);
/* The first seven reasons only, from facts that need no user32.dll
 * (arguments, session, console window, standard handles): window.c asks this
 * before it loads user32.dll, so the guest agent's start is refused without
 * it. */
const char *gears_window_refusal_first(const struct gears_window_facts *f);

/* ---- math (row 32) ---- */
#define GEARS_PI 3.14159265358979323846
double gm_sqrt(double x);   /* x >= 0 */
double gm_sin(double x);    /* |x| < 1e6 */
double gm_cos(double x);
double gm_atan2(double y, double x);

/* ---- the scene (rows 28-31) ----
 * World units: module 1. Gear B (18 teeth) is the driver and a long pinion;
 * A (30) meshes with B behind, C (24) meshes with B in front and overlaps A.
 * Depth bands (larger z is nearer): A [-3,-1], C [-0.5,1.5], B [-3,1.5].
 * Mode 1: orthographic, straight down the axes. Mode 2: perspective, tilted.
 */
enum { GEARS_A = 0, GEARS_B = 1, GEARS_C = 2, GEARS_NGEAR = 3 };

enum gears_class { GC_BG = 0, GC_A = 1, GC_B = 2, GC_C = 3, GC_STRAY = 4 };
#define GEARS_CLASS_TOL 3 /* per channel, alpha included */

#define GEARS_PERIOD_PTS 19u /* one tooth period's outline, both ends */
#define GEARS_RING_SAMPLES 1440u
#define GEARS_BG_MAX 1024u
#define GEARS_DEPTH_MAX 1024u
#define GEARS_MESH_MAX 8192u /* vertices of one gear's mesh, at most */

struct gears_gear {
    uint32_t teeth;
    double rp, rb, ra, rf, pitch; /* pitch, base, tip, root radius; angular pitch */
    double cx, cy, z_back, z_front;
    double ratio, phase;          /* angle = ratio * driver + phase */
    double base[3];               /* linear base colour */
    double per_r[GEARS_PERIOD_PTS], per_a[GEARS_PERIOD_PTS]; /* polar outline, -pitch/2..+pitch/2, tooth at 0 */
    double area, perim;           /* of the outline, world units */
};

struct gears_scene {
    int mode;
    uint32_t w, h;
    struct gears_gear g[GEARS_NGEAR];
    double view_cx, view_cy, half; /* mode 1: the world square shown */
    double scale;                  /* mode 1: pixels per world unit */
    double proj[16];               /* world -> clip, row-major, clip = proj * (x,y,z,1) */
    double vrot[9];                /* world -> view rotation, for normals */
    double light[3];               /* view space, unit */
    double ambient, diffuse;
    uint8_t cls[4][4];             /* RGBA of GC_BG, GC_A, GC_B, GC_C */
    uint32_t hub_px[GEARS_NGEAR][2];
    uint32_t n_bg;
    uint16_t bg_pt[GEARS_BG_MAX][2];
    uint32_t n_depth;
    uint16_t depth_pt[GEARS_DEPTH_MAX][2];
    double ring_r[GEARS_NGEAR];
    uint8_t ring_use[GEARS_NGEAR][GEARS_RING_SAMPLES];
    uint32_t ring_periods[GEARS_NGEAR];
    uint32_t tol_cover[4];         /* indexed by class: BG, A, B, C */
    uint32_t period_limit;
};

/* mode: GEARS_MODE_OFFSCREEN (w, h ignored: GEARS_W x GEARS_H) or
 * GEARS_MODE_WINDOW (w x h). */
void gears_scene_init(struct gears_scene *s, int mode, uint32_t w, uint32_t h);
/* Mode 1's driver angle at a frame: frame * (2 pi / 18) / GEARS_STEPS. */
double gears_driver_angle(uint32_t frame);
double gears_gear_angle(const struct gears_scene *s, int gear, double driver);
/* The constant buffer of one gear's draw:
 *   [0..15]  world->clip rows (proj * translate(centre) * rotate_z(angle))
 *   [16..27] normal rows (vrot * rotate_z(angle)), w = 0
 *   [28..31] base colour, 1    [32..35] light, 0    [36..39] ambient, diffuse, 0, 0 */
void gears_constants(const struct gears_scene *s, int gear, double driver, float cb[GEARS_CB_FLOATS]);
/* The gear's triangles, unshared vertices (flat normals): front fan, walls,
 * back fan, in that order. Returns the vertex count; 0 when cap is short. */
uint32_t gears_mesh_vertices(const struct gears_scene *s, int gear);
uint32_t gears_mesh(const struct gears_scene *s, int gear, float *out, uint32_t cap_vertices);
/* The gear's front outline (exact polygon of the mesh) contains world (x,y). */
int gears_inside(const struct gears_scene *s, int gear, double driver, double x, double y);
/* Mode 1: the world point at a pixel's centre. */
void gears_pixel_centre(const struct gears_scene *s, uint32_t px, uint32_t py, double *x, double *y);
/* Mode 1: the class the pixel centre must show at that driver angle. */
int gears_expected_class(const struct gears_scene *s, double driver, uint32_t px, uint32_t py);
/* The class of an RGBA pixel (GC_STRAY when none within GEARS_CLASS_TOL). */
int gears_class_of(const struct gears_scene *s, const uint8_t rgba[4]);

/* ---- the judge (rows 33-42) ---- */
enum gears_check {
    GJ_BG,
    GJ_HUB_A, GJ_HUB_B, GJ_HUB_C,
    GJ_COVER_BG, GJ_COVER_A, GJ_COVER_B, GJ_COVER_C,
    GJ_STRAY,
    GJ_DEPTH,
    GJ_RING_A, GJ_RING_B, GJ_RING_C,
    GJ_PERIOD, /* cross-frame: frame k against k - GEARS_STEPS */
    GJ_STILL,  /* cross-frame: frame k against k - 1 */
    GJ_COUNT
};
const char *gears_check_name(int check); /* "bg", "hub-a", ... ; NULL outside */

#define GEARS_STRAY_MAX 16u
#define GEARS_RING_ERR_MAX_PM 30   /* thousandths of a pitch */
#define GEARS_RING_Q_MIN_PM 800u   /* |Z| / |Z expected|, thousandths */
#define GEARS_RING_Q_MAX_PM 1250u
#define GEARS_RING_OTHER_MAX 8u

struct gears_verdict {
    uint32_t fails;                /* 1u << enum gears_check */
    uint32_t count[5];             /* by class: BG, A, B, C, stray */
    uint32_t want[4];              /* expected count by class */
    uint32_t bg_bad, hub_bad[GEARS_NGEAR], depth_bad;
    int32_t ring_pm[GEARS_NGEAR];  /* measured minus expected, thousandths of a pitch */
    uint32_t ring_q_pm[GEARS_NGEAR];
    uint32_t ring_other[GEARS_NGEAR];
};

enum gears_judge_status {
    GEARS_JUDGED = 0,   /* v holds the per-frame checks */
    GEARS_NO_DATA,      /* data is NULL */
    GEARS_BAD_PITCH     /* pitch < GEARS_ROW_BYTES or > GEARS_PITCH_MAX */
};

/* Mode 1: the per-frame checks of one read-back frame (rows at data + y * pitch). */
enum gears_judge_status gears_judge_frame(const struct gears_scene *s, uint32_t frame, const uint8_t *data,
                                          uint32_t pitch, struct gears_verdict *v);
/* Pixels whose class differs between two frames (packed or pitched rows). */
uint32_t gears_frame_differ(const struct gears_scene *s, const uint8_t *a, uint32_t pitch_a, const uint8_t *b,
                            uint32_t pitch_b);
/* The same count between the analytic images of two frames. */
uint32_t gears_expected_differ(const struct gears_scene *s, uint32_t f1, uint32_t f2);
/* The still check's floor for the pair (f - 1, f): a quarter of the analytic change. */
uint32_t gears_still_floor(const struct gears_scene *s, uint32_t f);

/* ---- frames: checksum and image (rows 47, 48) ---- */
uint32_t gears_crc32_bytes(const uint8_t *p, size_t n); /* CRC-32 (IEEE 802.3) */
/* CRC-32 of the w*4 bytes of each of the h rows, top to bottom. */
uint32_t gears_crc32(const uint8_t *data, uint32_t w, uint32_t h, uint32_t pitch);
size_t gears_bmp_size(uint32_t w, uint32_t h);
/* 24-bit BI_RGB BMP, bottom-up, BGR, rows padded to 4. 0 when cap is short. */
size_t gears_bmp_encode(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t pitch, uint8_t *out, size_t cap);

/* ---- the shader containers (rows 22-27) ---- */
#define GEARS_DXBC_VS 1u /* program types of the version token */
#define GEARS_DXBC_PS 0u
/* The DXBC hash over container bytes 20..len. */
void gears_dxbc_hash(const uint8_t *container, size_t len, uint8_t out[16]);
/* The vertex and pixel shader containers. 0 when cap is short. */
size_t gears_dxbc_vs(uint8_t *out, size_t cap);
size_t gears_dxbc_ps(uint8_t *out, size_t cap);
/* NULL when the container keeps the structural rules and its hash; else the
 * first broken rule. */
const char *gears_dxbc_check(const uint8_t *b, size_t n, uint32_t program_type);
/* Nonzero when a container of n bytes takes the hash ending checked against
 * fxc (fewer than 56 bytes after the last whole 64-byte block). */
int gears_dxbc_tail_checked(size_t n);
/* The token encoder, exposed for the word-for-word host check. */
#define GEARS_SWZ(x, y, z, w) ((uint32_t)(x) | ((uint32_t)(y) << 2) | ((uint32_t)(z) << 4) | ((uint32_t)(w) << 6))
uint32_t gears_tok_op(uint32_t opcode, uint32_t length, uint32_t bits);
uint32_t gears_tok_mask(uint32_t type, uint32_t mask, uint32_t dims); /* 4-comp, mask mode */
uint32_t gears_tok_swz(uint32_t type, uint32_t swz, uint32_t dims);   /* 4-comp, swizzle mode */
uint32_t gears_tok_sel(uint32_t type, uint32_t comp, uint32_t dims);  /* 4-comp, select-1 mode */
uint32_t gears_tok_imm(uint32_t ncomp);                               /* immediate32, 1 or 4 values follow */
/* The input layout the vertex shader's signature asks for. */
extern const char gears_sem_position[]; /* "POSITION": R32G32B32_FLOAT at 0 */
extern const char gears_sem_normal[];   /* "NORMAL": R32G32B32_FLOAT at 12 */
/* The embedded HLSL (first form: compiled on the guest by System32 d3dcompiler_47.dll). */
extern const char gears_hlsl[];
extern const char gears_hlsl_vs_entry[];   /* "vs_main" */
extern const char gears_hlsl_ps_entry[];   /* "ps_main" */
extern const char gears_hlsl_vs_profile[]; /* "vs_5_0" */
extern const char gears_hlsl_ps_profile[]; /* "ps_5_0" */
/* NULL when the VS container's ISGN/ISG1 declares exactly POSITION and NORMAL
 * (index 0, sysval 0, float32, xyz, used) matching our input layout; else the
 * first mismatch (row 64). */
const char *gears_dxbc_check_vs_layout(const uint8_t *b, size_t n);

/* ---- the shader route: compile first, hand-assembled fallback (rows 61-65) ---- */
enum gears_shader_form {
    GEARS_SHADER_NONE = 0,
    GEARS_SHADER_COMPILED = 1, /* first form: D3DCompile from System32 d3dcompiler_47.dll */
    GEARS_SHADER_FALLBACK = 2  /* fallback: hand-assembled SM5 container */
};
const char *gears_shader_form_name(int form);                /* "compiled", "fallback", or "none" */
const char *gears_shaders_summary(int vs_form, int ps_form); /* "compiled", "fallback", "mixed", "partial", "none" */

enum gears_compiler_status {
    GEARS_COMPILER_OK = 0,
    GEARS_COMPILER_DLL_ABSENT = 1,
    GEARS_COMPILER_MISSING_EXPORT = 2
};

enum gears_shader_choose_status {
    GEARS_CHOOSE_OK = 0,
    GEARS_CHOOSE_LAYOUT_ERROR = 1, /* compiled VS ISGN disagrees with input layout: 50, no fallback */
    GEARS_CHOOSE_BOTH_FAILED = 2   /* compile unavailable/failed AND fallback invalid: 50 */
};

struct gears_shader_in {
    uint32_t program_type; /* GEARS_DXBC_VS or GEARS_DXBC_PS */
    enum gears_compiler_status compiler;
    uint32_t compiler_hr; /* LoadLibraryExW error HRESULT when compiler == DLL_ABSENT */
    uint32_t compile_hr;  /* D3DCompile HRESULT when compiler == OK */
    const uint8_t *compiled;
    size_t compiled_len;
    const char *compile_err; /* optional compiler error text */
    const uint8_t *fallback;
    size_t fallback_len;
};

struct gears_shader_choice {
    enum gears_shader_choose_status status;
    enum gears_shader_form form;
    const uint8_t *bytes;
    size_t len;
    uint8_t hash[16];
    int have_hash;
    const char *cause;  /* NULL on OK; "shader-layout" or "shader-container" on error */
    const char *detail; /* short constant reason for fallback or error */
};

/* Decides one shader (VS or PS): compiled first; falls back to the
 * hand-assembled container ONLY when d3dcompiler_47.dll is absent, lacks
 * D3DCompile, or D3DCompile failed / produced an invalid container. A
 * compiled VS whose ISGN does not match our input layout returns
 * GEARS_CHOOSE_LAYOUT_ERROR without falling back. */
enum gears_shader_choose_status gears_shader_choose(const struct gears_shader_in *in, struct gears_shader_choice *out);

/* Formats the shader-finding text for result.txt into buf (NUL-terminated).
 * Returns 0 (and empty buf) when both shaders used the compiled form. */
size_t gears_shader_finding_format(const struct gears_shader_choice *vs, const struct gears_shader_choice *ps,
                                   const struct gears_shader_in *vs_in, const struct gears_shader_in *ps_in,
                                   char *buf, size_t cap);

/* ---- one frame's record and the result text (rows 43-49) ---- */
#define GEARS_NONE 0xFFFFFFFFu

struct gears_rec {
    uint32_t frame, crc, us, fails;
    uint32_t count[5];            /* BG, A, B, C, stray */
    int32_t ring_pm[GEARS_NGEAR];
    uint32_t period_differ;       /* GEARS_NONE: no pair */
    uint32_t still_differ;        /* GEARS_NONE: no pair */
};

struct gears_result {
    enum otest_outcome outcome;
    int phase;
    const char *cause;
    const char *env_names; /* refused environment names */
    unsigned env_count;
    const char *call;
    int have_hr;
    uint32_t hr;
    int have_removed;
    uint32_t removed;
    int have_luid;
    uint32_t luid_high, luid_low;
    const char *dll;
    int have_session;
    uint32_t session;
    int have_run;
    uint32_t frames_asked, frames_done;
    int have_shaders;
    int vs_form, ps_form; /* enum gears_shader_form */
    uint8_t vs_hash[16], ps_hash[16];
    const char *shader_finding; /* non-NULL when fallback was used (reported even on pass) */
    const struct gears_rec *recs; /* recs[0..nrecs) */
    uint32_t nrecs;
    int have_period;
    uint32_t period_pairs, period_worst, period_limit, still_pairs, still_failed;
    int have_first_fail;
    uint32_t first_fail_frame, first_fail_checks;
    int have_last_image;
    uint32_t last_image_frame;
    int have_bad_image;
    uint32_t bad_image_frame;
    int have_exception;
    uint32_t exception_code;
    uint64_t exception_address;
    int have_wait;
    uint64_t wait_ms;
    uint32_t timeout_ms;
    uint64_t elapsed_ms;
    const char *marker;
    const char *message;
};

void gears_result_init(struct gears_result *r, enum otest_outcome o, int phase);

/* ---- a shader refused on the machine (row 27) ---- */
enum gears_shader_call {
    GEARS_CALL_VS = 0,    /* CreateVertexShader */
    GEARS_CALL_PS = 1,    /* CreatePixelShader */
    GEARS_CALL_LAYOUT = 2 /* CreateInputLayout (the vertex shader's signature) */
};
/* The result of a refused creation, before any Flush: 50 on a live device,
 * 22 when lost (otest_classify_failure); cause "shader-rejected"; call and hr
 * of the refusal; the removed reason; a message naming the shader, its form
 * ("compiled DXBC" or "fallback DXBC") and its container hash (or that the
 * call returned no object), written into msg. Sets r->phase to
 * GEARS_PHASE_RESOURCES; r's other fields are kept. */
void gears_shader_rejected(struct gears_result *r, int call, int form, uint32_t hr, uint32_t removed, int got_object,
                           const uint8_t hash[16], char *msg, size_t msg_cap);
/* The cause line of a frame that failed the judge: "nothing-drawn" when no
 * pixel is any gear's (a pipeline that was never built draws nothing), else
 * "checks-failed". */
const char *gears_judge_cause(const struct gears_verdict *v);
/* Writes the text and a NUL; returns its length without the NUL, or 0 (and
 * an empty buf) when it does not fit even without the frame lines, or the
 * outcome is not one. When only the frame lines do not fit they are left out
 * and a "frames-cut=" line says how many. Control characters become '?'. */
size_t gears_format(const struct gears_result *r, char *buf, size_t cap);
/* The fixed names inside the result folder. */
extern const char gears_result_name[];    /* "result.txt" */
extern const char gears_last_image_name[]; /* "last-frame.bmp" */
extern const char gears_bad_image_name[];  /* "first-bad-frame.bmp" */

/* ---- mode 3: the frame as a DIB, the pacing (rows 53, 54) ---- */
/* The 40-byte BITMAPINFOHEADER of a top-down 32-bit BI_RGB DIB (negative
 * height). 0 when cap is short or a size is 0; else 40. */
size_t gears_dib_header(uint32_t w, uint32_t h, uint8_t *out, size_t cap);
/* RGBA rows at pitch into the DIB's pixels: B, G, R, 0; rows packed at 4 * w,
 * top row first. Returns the bytes written; 0 when cap is short or the pitch
 * is below 4 * w. */
size_t gears_dib_convert(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t pitch, uint8_t *out, size_t cap);
/* How long to wait (microseconds) before the next frame; 0: draw now. When
 * it returns 0, *next_due_us becomes the due time of the frame after: a
 * period after the old due time, or a period after now when the frame is
 * late by a period or more (no catch-up burst). A clock behind the due time
 * by more than a period counts as due. */
uint64_t gears_pace(uint64_t now_us, uint64_t *next_due_us, uint32_t period_us);
/* The window modes' driver angle t microseconds after their start: one
 * pitch of B (20 degrees) every 0.4 s. */
double gears_window_driver(uint64_t t_us);

/* ---- how a window loop ends (rows 20, 55) ---- */
enum gears_window_end {
    GEARS_END_QUIT,        /* Esc or the close box: 0 */
    GEARS_END_POLL,        /* a frame's read-back ended otherwise: the shared wait outcome */
    GEARS_END_DEVICE_CALL, /* a device call failed: the shared failure classification */
    GEARS_END_BLIT,        /* the GDI blit failed on a visible window: 50 */
    GEARS_END_STALL        /* no frame for GEARS_WINDOW_STALL_MS: 40 */
};
/* hr and removed: the call's HRESULT and GetDeviceRemovedReason after it;
 * submitted: a Flush or Present has been issued; poll: the read-back's end
 * (GEARS_END_POLL only). */
enum otest_outcome gears_window_outcome(enum gears_window_end end, uint32_t hr, uint32_t removed, int submitted,
                                        enum otest_poll poll);

#endif /* GEARS_CORE_H */
