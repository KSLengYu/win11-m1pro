/* SPDX-License-Identifier: MIT
 *
 * gears_core.c -- the portable core of aurora-gears-test.exe. See
 * gears_core.h; every logic row of FAILURE-MODES.md is a host test in
 * gears_core_tests.c. No Win32 call, no heap, no printf family, no math.h:
 * the crash handler formats its result here too.
 */
#include "gears_core.h"

#include <string.h>

const char gears_sem_position[] = "POSITION";
const char gears_sem_normal[] = "NORMAL";
const char gears_hlsl_vs_entry[] = "vs_main";
const char gears_hlsl_ps_entry[] = "ps_main";
const char gears_hlsl_vs_profile[] = "vs_5_0";
const char gears_hlsl_ps_profile[] = "ps_5_0";
const char gears_hlsl[] =
    "cbuffer Gear : register(b0) {\n"
    "    float4 mvp[4];\n"
    "    float4 nrm[3];\n"
    "    float4 base;\n"
    "    float4 light;\n"
    "    float4 terms;\n"
    "};\n"
    "struct VSOut {\n"
    "    float4 pos : SV_Position;\n"
    "    float4 col : COLOR;\n"
    "};\n"
    "VSOut vs_main(float3 p : POSITION, float3 n : NORMAL) {\n"
    "    VSOut o;\n"
    "    float4 p1 = float4(p, 1.0);\n"
    "    o.pos = float4(dot(mvp[0], p1), dot(mvp[1], p1), dot(mvp[2], p1), dot(mvp[3], p1));\n"
    "    float3 v = float3(dot(nrm[0].xyz, n), dot(nrm[1].xyz, n), dot(nrm[2].xyz, n));\n"
    "    float k = max(dot(v, light.xyz), 0.0) * terms.y + terms.x;\n"
    "    o.col = float4(saturate(base.xyz * k), 1.0);\n"
    "    return o;\n"
    "}\n"
    "float4 ps_main(float4 pos : SV_Position, nointerpolation float4 col : COLOR) : SV_Target {\n"
    "    return col;\n"
    "}\n";
const char gears_result_name[] = "result.txt";
const char gears_last_image_name[] = "last-frame.bmp";
const char gears_bad_image_name[] = "first-bad-frame.bmp";

/* ------------------------------------------------------------ ASCII helpers */

static unsigned char
fold(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c;
}

/* Whole-string equality, ASCII letters without case. */
static int
ieq(const char *a, const char *b)
{
    size_t i = 0;

    for (; a[i] != '\0' && b[i] != '\0'; i++)
        if (fold((unsigned char)a[i]) != fold((unsigned char)b[i]))
            return 0;
    return a[i] == b[i];
}

/* ------------------------------------------------------------ arguments */

/* Decimal digits, no sign, no leading zero, at most 6 digits, lo..hi. */
static int
parse_dec(const char *s, uint32_t lo, uint32_t hi, uint32_t *out)
{
    uint32_t v = 0;
    size_t n = 0;

    if (s == NULL || s[0] < '1' || s[0] > '9')
        return 0;
    for (; s[n] != '\0'; n++) {
        if (s[n] < '0' || s[n] > '9' || n >= 6)
            return 0;
        v = v * 10u + (uint32_t)(s[n] - '0');
    }
    if (v < lo || v > hi)
        return 0;
    *out = v;
    return 1;
}

static int
is_option(const char *s)
{
    return s != NULL && s[0] == '-' && s[1] == '-';
}

int
gears_parse_args(int argc, char *const argv[], struct gears_args *a, const char **why)
{
    const char *first = NULL;
    int out_seen = 0, out_dup = 0, frames_seen = 0, timeout_seen = 0;

    a->mode = GEARS_MODE_OFFSCREEN;
    a->out_index = 0;
    a->out = NULL;
    a->timeout_ms = OTEST_TIMEOUT_DEFAULT_MS;
    a->frames = GEARS_FRAMES_DEFAULT;
    *why = NULL;
    if (argc < 1 || argv == NULL) {
        *why = "no arguments";
        return 1;
    }
    /* the two window starts (window.c refuses both in the agent's conditions) */
    if (argc == 1) {
        a->mode = GEARS_EMPTY_MODE;
        return 0;
    }
    if (argc == 2 && argv[1] != NULL && strcmp(argv[1], GEARS_WINDOW_FLAG) == 0) {
        a->mode = GEARS_FLAG_MODE;
        return 0;
    }
    if (argc > GEARS_ARGC_MAX) {
        *why = "too many arguments";
        return 1;
    }
    for (int i = 1; i < argc; i++) {
        const char *k = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;

        if (k != NULL && strcmp(k, "--out") == 0) {
            if (v == NULL || is_option(v)) {
                if (!first) first = "--out needs a value";
                continue;
            }
            i++;
            if (out_seen) {
                out_dup = 1;
                if (!first) first = "--out given twice";
                continue;
            }
            out_seen = 1;
            if (v[0] == '\0') {
                if (!first) first = "--out is empty";
            } else if (strlen(v) > GEARS_OUT_MAX) {
                if (!first) first = "--out is longer than 1024 bytes";
            } else {
                a->out_index = i;
                a->out = v;
            }
        } else if (k != NULL && strcmp(k, "--frames") == 0) {
            if (v == NULL || is_option(v)) {
                if (!first) first = "--frames needs a value";
                continue;
            }
            i++;
            if (frames_seen) {
                if (!first) first = "--frames given twice";
                continue;
            }
            frames_seen = 1;
            if (!parse_dec(v, GEARS_FRAMES_MIN, GEARS_FRAMES_MAX, &a->frames)) {
                a->frames = GEARS_FRAMES_DEFAULT;
                if (!first) first = "--frames must be 9..1000 (decimal, no leading zero)";
            }
        } else if (k != NULL && strcmp(k, "--timeout-ms") == 0) {
            if (v == NULL || is_option(v)) {
                if (!first) first = "--timeout-ms needs a value";
                continue;
            }
            i++;
            if (timeout_seen) {
                if (!first) first = "--timeout-ms given twice";
                continue;
            }
            timeout_seen = 1;
            if (!parse_dec(v, OTEST_TIMEOUT_MIN_MS, OTEST_TIMEOUT_MAX_MS, &a->timeout_ms)) {
                a->timeout_ms = OTEST_TIMEOUT_DEFAULT_MS;
                if (!first) first = "--timeout-ms must be 1000..600000 (decimal, no leading zero)";
            }
        } else {
            if (!first) first = "unknown argument";
        }
    }
    if (out_dup) {
        a->out_index = 0;
        a->out = NULL;
    }
    if (!first && a->out == NULL)
        first = "--out <folder> is mandatory";
    *why = first;
    return first != NULL;
}

/* ------------------------------------------------------------ phases */

static const char *const k_phase[GEARS_PHASE_COUNT] = {
    [GEARS_PHASE_ARGS] = "args",
    [GEARS_PHASE_OUTPUT] = "output",
    [GEARS_PHASE_IMAGE_NAME] = "image-name",
    [GEARS_PHASE_ENV] = "environment",
    [GEARS_PHASE_LOAD] = "load",
    [GEARS_PHASE_SHADERS] = "shaders",
    [GEARS_PHASE_ADAPTER] = "adapter",
    [GEARS_PHASE_DEVICE] = "create-device",
    [GEARS_PHASE_IDENTITY] = "identity",
    [GEARS_PHASE_RESOURCES] = "resources",
    [GEARS_PHASE_DRAW] = "draw",
    [GEARS_PHASE_FLUSH] = "flush",
    [GEARS_PHASE_WAIT] = "wait",
    [GEARS_PHASE_JUDGE] = "judge",
    [GEARS_PHASE_IMAGE] = "image",
    [GEARS_PHASE_RESULT] = "result",
    [GEARS_PHASE_WINDOW_CHECK] = "window-check",
    [GEARS_PHASE_WINDOW] = "window",
    [GEARS_PHASE_PRESENT] = "present",
    [GEARS_PHASE_BLIT] = "blit",
};

const char *
gears_phase_name(int phase)
{
    if (phase < 0 || phase >= GEARS_PHASE_COUNT || k_phase[phase] == NULL)
        return "unknown";
    return k_phase[phase];
}

/* ------------------------------------------------------------ mode 2's refusal */

const char *
gears_window_refusal_first(const struct gears_window_facts *f)
{
    if (f == NULL || f->extra_args != 0)
        return "arguments";
    if (!f->session_known)
        return "session-unknown";
    if (f->session == 0)
        return "session-0";
    if (!f->console_window)
        return "no-console-window";
    if (!f->stdin_console)
        return "stdin-redirected";
    if (!f->stdout_console)
        return "stdout-redirected";
    if (!f->stderr_console)
        return "stderr-redirected";
    return NULL;
}

const char *
gears_window_refusal(const struct gears_window_facts *f)
{
    const char *first = gears_window_refusal_first(f);

    if (first != NULL)
        return first;
    if (!f->station_known || memchr(f->station, '\0', sizeof f->station) == NULL)
        return "window-station-unknown";
    if (!ieq(f->station, "WinSta0"))
        return "window-station-not-winsta0";
    if (!f->station_visible)
        return "window-station-invisible";
    if (!f->desktop_known || memchr(f->desktop, '\0', sizeof f->desktop) == NULL)
        return "desktop-unknown";
    if (!ieq(f->desktop, "Default"))
        return "desktop-not-default";
    return NULL;
}

/* ------------------------------------------------------------ math (no math.h) */

static uint64_t
dbits(double x)
{
    uint64_t b;

    memcpy(&b, &x, sizeof b);
    return b;
}

static double
bitsd(uint64_t b)
{
    double x;

    memcpy(&x, &b, sizeof x);
    return x;
}

double
gm_sqrt(double x)
{
    uint64_t b;
    int e, scaled = 0;
    double y;

    if (!(x > 0))
        return 0; /* 0, negative or NaN: 0 (callers pass x >= 0) */
    if (x < 1e-300) {
        x *= 0x1p600; /* away from the subnormals */
        scaled = 1;
    }
    b = dbits(x);
    e = (int)((b >> 52) & 0x7ffu) - 1023;
    /* first guess 2^(e/2), within a factor of 2 of the root */
    y = bitsd((uint64_t)(e / 2 + 1023) << 52);
    for (int i = 0; i < 8; i++)
        y = 0.5 * (y + x / y);
    /* settle the last bit: the y (or a neighbour) with the smallest |y*y - x| */
    for (int i = 0; i < 2; i++) {
        double up = bitsd(dbits(y) + 1u), dn = bitsd(dbits(y) - 1u);
        double ey = y * y - x, eu = up * up - x, ed = dn * dn - x;
        if (ey < 0) ey = -ey;
        if (eu < 0) eu = -eu;
        if (ed < 0) ed = -ed;
        if (eu < ey)
            y = up;
        else if (ed < ey)
            y = dn;
    }
    return scaled ? y * 0x1p-300 : y;
}

/* pi/2 in two parts (the first with its low bits clear) for the reduction */
#define GM_PIO2_HI 1.57079632673412561417e+00
#define GM_PIO2_LO 6.07710050650619224932e-11
#define GM_2_PI 0.63661977236758134308

/* sin and cos of r, |r| <= pi/4, by their Taylor series to r^17 and r^18 */
static double
sin_kernel(double r)
{
    double z = r * r, p = 1.0 / 355687428096000.0; /* 1/17! */

    p = p * z - 1.0 / 1307674368000.0; /* 1/15! */
    p = p * z + 1.0 / 6227020800.0;
    p = p * z - 1.0 / 39916800.0;
    p = p * z + 1.0 / 362880.0;
    p = p * z - 1.0 / 5040.0;
    p = p * z + 1.0 / 120.0;
    p = p * z - 1.0 / 6.0;
    return r + r * z * p;
}

static double
cos_kernel(double r)
{
    double z = r * r, p = 1.0 / 6402373705728000.0; /* 1/18! */

    p = p * z - 1.0 / 20922789888000.0; /* 1/16! */
    p = p * z + 1.0 / 87178291200.0;
    p = p * z - 1.0 / 479001600.0;
    p = p * z + 1.0 / 3628800.0;
    p = p * z - 1.0 / 40320.0;
    p = p * z + 1.0 / 720.0;
    p = p * z - 1.0 / 24.0;
    p = p * z + 0.5;
    return 1.0 - z * p;
}

/* x = k * pi/2 + r, |r| <= pi/4 (|x| < 1e6) */
static long
reduce(double x, double *r)
{
    double t = x * GM_2_PI;
    long k = (long)(t + (t >= 0 ? 0.5 : -0.5));

    *r = (x - (double)k * GM_PIO2_HI) - (double)k * GM_PIO2_LO;
    return k;
}

double
gm_sin(double x)
{
    double r;
    long k = reduce(x, &r);

    switch (k & 3) {
    case 0: return sin_kernel(r);
    case 1: return cos_kernel(r);
    case 2: return -sin_kernel(r);
    default: return -cos_kernel(r);
    }
}

double
gm_cos(double x)
{
    double r;
    long k = reduce(x, &r);

    switch (k & 3) {
    case 0: return cos_kernel(r);
    case 1: return -sin_kernel(r);
    case 2: return -cos_kernel(r);
    default: return sin_kernel(r);
    }
}

#define GM_SQRT3 1.73205080756887729353
#define GM_PI_6 0.52359877559829887308
#define GM_TAN_PI_12 0.26794919243112270647

/* atan(t), 0 <= t <= 1 */
static double
atan01(double t)
{
    double base = 0, u = t, z, p;

    if (t > GM_TAN_PI_12) { /* atan t = pi/6 + atan((t sqrt3 - 1) / (t + sqrt3)) */
        base = GM_PI_6;
        u = (t * GM_SQRT3 - 1.0) / (t + GM_SQRT3);
    }
    /* |u| <= tan(pi/12): u - u^3/3 + u^5/5 - ... to u^33, by Horner in u^2 */
    z = u * u;
    p = 0;
    for (int n = 33; n >= 1; n -= 2) {
        double term = 1.0 / n;
        if (((n - 1) / 2) % 2)
            term = -term;
        p = term + z * p;
    }
    return base + u * p;
}

double
gm_atan2(double y, double x)
{
    double ay = y < 0 ? -y : y, ax = x < 0 ? -x : x, a;

    int y_negative = (int)(dbits(y) >> 63), x_negative = (int)(dbits(x) >> 63);

    if (ax == 0 && ay == 0) /* atan2(+-0, +0) = +-0; atan2(+-0, -0) = +-pi */
        return x_negative ? (y_negative ? -GEARS_PI : GEARS_PI) : y;
    if (ay <= ax)
        a = atan01(ay / ax);
    else
        a = GEARS_PI / 2 - atan01(ax / ay);
    if (x_negative)
        a = GEARS_PI - a;
    return y_negative ? -a : a;
}

/* ------------------------------------------------------------ the shader containers
 *
 * No HLSL compiler runs on this Mac, so the two shaders are hand-assembled
 * Shader Model 5.0 programs in DXBC containers, built here at run time. The
 * HLSL each one implements is written above its tokens. The token format is
 * D3D12TokenizedProgramFormat.hpp's (MIT, in the toolchain's DirectX-Headers);
 * the encoder below is checked word for word against fxc's encoding of the
 * same forms, and the hash against two containers fxc made (host test). */

/* MD5 (RFC 1321), its 64-byte block step. */
static const uint32_t k_md5[64] = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
    0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
    0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu, 0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
    0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
    0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u};
static const uint8_t k_md5_shift[16] = {7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};

static uint32_t
le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void
put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void
md5_block(uint32_t st[4], const uint8_t block[64])
{
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3];

    for (unsigned i = 0; i < 64; i++) {
        uint32_t f, g;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5u * i + 1u) % 16u;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3u * i + 5u) % 16u;
        } else {
            f = c ^ (b | ~d);
            g = (7u * i) % 16u;
        }
        f += a + k_md5[i] + le32(block + 4u * g);
        a = d;
        d = c;
        c = b;
        {
            unsigned s = k_md5_shift[(i / 16u) * 4u + i % 4u];
            b += (f << s) | (f >> (32u - s));
        }
    }
    st[0] += a;
    st[1] += b;
    st[2] += c;
    st[3] += d;
}

/* DXBC's hash: MD5's block step over bytes 20..len, ended its own way: the
 * bit count first and (bits >> 2) | 1 last in the final block. */
void
gears_dxbc_hash(const uint8_t *container, size_t len, uint8_t out[16])
{
    uint32_t st[4] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
    const uint8_t *p = container + 20;
    size_t n = len > 20 ? len - 20 : 0, whole = n / 64u * 64u, rest = n - whole;
    uint32_t bits = (uint32_t)(n * 8u);
    uint8_t block[64];

    for (size_t off = 0; off < whole; off += 64)
        md5_block(st, p + off);
    memset(block, 0, sizeof block);
    if (rest < 56) { /* the ending fxc's containers take (checked by the host test) */
        put_le32(block, bits);
        memcpy(block + 4, p + whole, rest);
        block[4 + rest] = 0x80u;
        put_le32(block + 60, (bits >> 2) | 1u);
        md5_block(st, block);
    } else { /* the other ending: never taken by our containers (gears_dxbc_tail_checked) */
        memcpy(block, p + whole, rest);
        block[rest] = 0x80u;
        md5_block(st, block);
        memset(block, 0, sizeof block);
        put_le32(block, bits);
        put_le32(block + 60, (bits >> 2) | 1u);
        md5_block(st, block);
    }
    for (int i = 0; i < 4; i++)
        put_le32(out + 4 * i, st[i]);
}

int
gears_dxbc_tail_checked(size_t n)
{
    return n >= 20 && (n - 20) % 64u < 56u;
}

/* ---- the token encoder ----
 * Macros, so the program tables below are constant; the gears_tok_*
 * functions (for the host test) are the same macros. */

#define OPERAND_4_COMPONENT 2u
/* operand type << 12, index dimension << 20; every index an immediate32 (0) */
#define OPERAND(type, dims) ((((uint32_t)(type)) & 0xffu) << 12 | (((uint32_t)(dims)) & 3u) << 20)
#define TOK_OP(opcode, length, bits) \
    ((((uint32_t)(opcode)) & 0x7ffu) | (((uint32_t)(bits)) & 0x00fff800u) | (((uint32_t)(length)) & 0x7fu) << 24)
#define TOK_MASK(type, mask, dims) (OPERAND_4_COMPONENT | 0u << 2 | (((uint32_t)(mask)) & 0xfu) << 4 | OPERAND(type, dims))
#define TOK_SWZ(type, swz, dims) (OPERAND_4_COMPONENT | 1u << 2 | (((uint32_t)(swz)) & 0xffu) << 4 | OPERAND(type, dims))
#define TOK_SEL(type, comp, dims) (OPERAND_4_COMPONENT | 2u << 2 | (((uint32_t)(comp)) & 3u) << 4 | OPERAND(type, dims))
#define TOK_IMM(ncomp) (((ncomp) == 1u ? 1u : OPERAND_4_COMPONENT) | OPERAND(4u, 0))

uint32_t gears_tok_op(uint32_t opcode, uint32_t length, uint32_t bits) { return TOK_OP(opcode, length, bits); }
uint32_t gears_tok_mask(uint32_t type, uint32_t mask, uint32_t dims) { return TOK_MASK(type, mask, dims); }
uint32_t gears_tok_swz(uint32_t type, uint32_t swz, uint32_t dims) { return TOK_SWZ(type, swz, dims); }
uint32_t gears_tok_sel(uint32_t type, uint32_t comp, uint32_t dims) { return TOK_SEL(type, comp, dims); }
uint32_t gears_tok_imm(uint32_t ncomp) { return TOK_IMM(ncomp); }

/* opcodes */
enum {
    OP_DP3 = 0x10, OP_DP4 = 0x11, OP_MAD = 0x32, OP_MAX = 0x34, OP_MOV = 0x36, OP_MUL = 0x38, OP_RET = 0x3e,
    OP_DCL_CONSTANT_BUFFER = 0x59, OP_DCL_INPUT = 0x5f, OP_DCL_INPUT_PS = 0x62, OP_DCL_OUTPUT = 0x65,
    OP_DCL_OUTPUT_SIV = 0x67, OP_DCL_TEMPS = 0x68, OP_DCL_GLOBAL_FLAGS = 0x6a
};
/* operand types */
enum { T_TEMP = 0, T_INPUT = 1, T_OUTPUT = 2, T_CB = 8 };
#define REFACTORING_ALLOWED (1u << 11)
#define INTERPOLATION_CONSTANT (1u << 11)
#define SATURATE (1u << 13)
#define NAME_POSITION 1u
#define F_ONE 0x3f800000u /* 1.0f */
#define XYZW GEARS_SWZ(0, 1, 2, 3)
#define XYZX GEARS_SWZ(0, 1, 2, 0)
#define XXXX GEARS_SWZ(0, 0, 0, 0)

/* The vertex shader, as HLSL:
 *
 *   cbuffer Gear : register(b0) {
 *       float4 mvp[4];   // rows: world -> clip
 *       float4 nrm[3];   // rows: world normal -> view normal
 *       float4 base;     // linear base colour
 *       float4 light;    // view-space light direction, unit
 *       float4 terms;    // x ambient, y diffuse
 *   };
 *   struct VSOut { float4 pos : SV_Position; float4 col : COLOR; };
 *   VSOut main(float3 p : POSITION, float3 n : NORMAL) {
 *       VSOut o;
 *       float4 p1 = float4(p, 1);
 *       o.pos = float4(dot(mvp[0], p1), dot(mvp[1], p1), dot(mvp[2], p1), dot(mvp[3], p1));
 *       float3 v = float3(dot(nrm[0].xyz, n), dot(nrm[1].xyz, n), dot(nrm[2].xyz, n));
 *       float k = max(dot(v, light.xyz), 0) * terms.y + terms.x;
 *       o.col = float4(saturate(base.xyz * k), 1);
 *       return o;
 *   }
 */
static const uint32_t k_vs_code[] = {
    0x00010050u, 0, /* vs_5_0, length (set when built) */
    TOK_OP(OP_DCL_GLOBAL_FLAGS, 1, REFACTORING_ALLOWED),
    /* dcl_constantbuffer cb0[10], immediateIndexed */
    TOK_OP(OP_DCL_CONSTANT_BUFFER, 4, 0), TOK_SWZ(T_CB, XYZW, 2), 0, 10,
    /* dcl_input v0.xyz ; dcl_input v1.xyz */
    TOK_OP(OP_DCL_INPUT, 3, 0), TOK_MASK(T_INPUT, 0x7, 1), 0,
    TOK_OP(OP_DCL_INPUT, 3, 0), TOK_MASK(T_INPUT, 0x7, 1), 1,
    /* dcl_output_siv o0.xyzw, position ; dcl_output o1.xyzw */
    TOK_OP(OP_DCL_OUTPUT_SIV, 4, 0), TOK_MASK(T_OUTPUT, 0xf, 1), 0, NAME_POSITION,
    TOK_OP(OP_DCL_OUTPUT, 3, 0), TOK_MASK(T_OUTPUT, 0xf, 1), 1,
    /* dcl_temps 2 */
    TOK_OP(OP_DCL_TEMPS, 2, 0), 2,
    /* mov r0.xyz, v0.xyzx */
    TOK_OP(OP_MOV, 5, 0), TOK_MASK(T_TEMP, 0x7, 1), 0, TOK_SWZ(T_INPUT, XYZX, 1), 0,
    /* mov r0.w, l(1.0) */
    TOK_OP(OP_MOV, 5, 0), TOK_MASK(T_TEMP, 0x8, 1), 0, TOK_IMM(1), F_ONE,
    /* dp4 o0.x, cb0[0].xyzw, r0.xyzw ; .y cb0[1] ; .z cb0[2] ; .w cb0[3] */
    TOK_OP(OP_DP4, 8, 0), TOK_MASK(T_OUTPUT, 0x1, 1), 0, TOK_SWZ(T_CB, XYZW, 2), 0, 0,
    TOK_SWZ(T_TEMP, XYZW, 1), 0,
    TOK_OP(OP_DP4, 8, 0), TOK_MASK(T_OUTPUT, 0x2, 1), 0, TOK_SWZ(T_CB, XYZW, 2), 0, 1,
    TOK_SWZ(T_TEMP, XYZW, 1), 0,
    TOK_OP(OP_DP4, 8, 0), TOK_MASK(T_OUTPUT, 0x4, 1), 0, TOK_SWZ(T_CB, XYZW, 2), 0, 2,
    TOK_SWZ(T_TEMP, XYZW, 1), 0,
    TOK_OP(OP_DP4, 8, 0), TOK_MASK(T_OUTPUT, 0x8, 1), 0, TOK_SWZ(T_CB, XYZW, 2), 0, 3,
    TOK_SWZ(T_TEMP, XYZW, 1), 0,
    /* dp3 r1.x, cb0[4].xyzx, v1.xyzx ; r1.y cb0[5] ; r1.z cb0[6] */
    TOK_OP(OP_DP3, 8, 0), TOK_MASK(T_TEMP, 0x1, 1), 1, TOK_SWZ(T_CB, XYZX, 2), 0, 4,
    TOK_SWZ(T_INPUT, XYZX, 1), 1,
    TOK_OP(OP_DP3, 8, 0), TOK_MASK(T_TEMP, 0x2, 1), 1, TOK_SWZ(T_CB, XYZX, 2), 0, 5,
    TOK_SWZ(T_INPUT, XYZX, 1), 1,
    TOK_OP(OP_DP3, 8, 0), TOK_MASK(T_TEMP, 0x4, 1), 1, TOK_SWZ(T_CB, XYZX, 2), 0, 6,
    TOK_SWZ(T_INPUT, XYZX, 1), 1,
    /* dp3 r1.x, r1.xyzx, cb0[8].xyzx */
    TOK_OP(OP_DP3, 8, 0), TOK_MASK(T_TEMP, 0x1, 1), 1, TOK_SWZ(T_TEMP, XYZX, 1), 1,
    TOK_SWZ(T_CB, XYZX, 2), 0, 8,
    /* max r1.x, r1.x, l(0.0) */
    TOK_OP(OP_MAX, 7, 0), TOK_MASK(T_TEMP, 0x1, 1), 1, TOK_SEL(T_TEMP, 0, 1), 1,
    TOK_IMM(1), 0,
    /* mad r1.x, r1.x, cb0[9].y, cb0[9].x */
    TOK_OP(OP_MAD, 11, 0), TOK_MASK(T_TEMP, 0x1, 1), 1, TOK_SEL(T_TEMP, 0, 1), 1,
    TOK_SEL(T_CB, 1, 2), 0, 9, TOK_SEL(T_CB, 0, 2), 0, 9,
    /* mul_sat o1.xyz, cb0[7].xyzx, r1.xxxx */
    TOK_OP(OP_MUL, 8, SATURATE), TOK_MASK(T_OUTPUT, 0x7, 1), 1, TOK_SWZ(T_CB, XYZX, 2), 0, 7,
    TOK_SWZ(T_TEMP, XXXX, 1), 1,
    /* mov o1.w, l(1.0) */
    TOK_OP(OP_MOV, 5, 0), TOK_MASK(T_OUTPUT, 0x8, 1), 1, TOK_IMM(1), F_ONE,
    TOK_OP(OP_RET, 1, 0),
};

/* The pixel shader, as HLSL (flat shading: the colour is not interpolated):
 *
 *   float4 main(float4 pos : SV_Position, nointerpolation float4 col : COLOR) : SV_Target {
 *       return col;
 *   }
 */
static const uint32_t k_ps_code[] = {
    0x00000050u, 0, /* ps_5_0, length (set when built) */
    TOK_OP(OP_DCL_GLOBAL_FLAGS, 1, REFACTORING_ALLOWED),
    /* dcl_input_ps constant v1.xyzw */
    TOK_OP(OP_DCL_INPUT_PS, 3, INTERPOLATION_CONSTANT), TOK_MASK(T_INPUT, 0xf, 1), 1,
    /* dcl_output o0.xyzw */
    TOK_OP(OP_DCL_OUTPUT, 3, 0), TOK_MASK(T_OUTPUT, 0xf, 1), 0,
    /* mov o0.xyzw, v1.xyzw */
    TOK_OP(OP_MOV, 5, 0), TOK_MASK(T_OUTPUT, 0xf, 1), 0, TOK_SWZ(T_INPUT, XYZW, 1), 1,
    TOK_OP(OP_RET, 1, 0),
};

/* A signature element: name, register, mask, and the read/written byte (an
 * input's "used" mask; an output's "never written" mask). */
struct sig_elem {
    const char *name;
    uint32_t sysval; /* 0 none, 1 position */
    uint32_t reg;
    uint8_t mask, rw;
};

static const struct sig_elem k_vs_in[] = {{"POSITION", 0, 0, 0x7, 0x7}, {"NORMAL", 0, 1, 0x7, 0x7}};
static const struct sig_elem k_vs_out[] = {{"SV_Position", NAME_POSITION, 0, 0xf, 0x0}, {"COLOR", 0, 1, 0xf, 0x0}};
static const struct sig_elem k_ps_in[] = {{"SV_Position", NAME_POSITION, 0, 0xf, 0x0}, {"COLOR", 0, 1, 0xf, 0xf}};
static const struct sig_elem k_ps_out[] = {{"SV_Target", 0, 0, 0xf, 0x0}};

struct out_buf {
    uint8_t *p;
    size_t n, cap;
    int over;
};

static void
emit(struct out_buf *o, const void *src, size_t n)
{
    if (o->over || o->n + n > o->cap) {
        o->over = 1;
        return;
    }
    memcpy(o->p + o->n, src, n);
    o->n += n;
}

static void
emit32(struct out_buf *o, uint32_t v)
{
    uint8_t b[4];

    put_le32(b, v);
    emit(o, b, 4);
}

/* A signature chunk: count, 8, 24-byte elements, the names, 0xab padding to 4. */
static void
emit_sig(struct out_buf *o, const char *fourcc, const struct sig_elem *e, uint32_t count)
{
    uint32_t names = 8u + 24u * count, size = names;
    static const uint8_t pad[4] = {0xab, 0xab, 0xab, 0xab};

    for (uint32_t i = 0; i < count; i++)
        size += (uint32_t)strlen(e[i].name) + 1u;
    size = (size + 3u) & ~3u;
    emit(o, fourcc, 4);
    emit32(o, size);
    emit32(o, count);
    emit32(o, 8);
    for (uint32_t i = 0, at = names; i < count; i++) {
        uint8_t tail[4] = {e[i].mask, e[i].rw, 0, 0};
        emit32(o, at);
        emit32(o, 0); /* semantic index */
        emit32(o, e[i].sysval);
        emit32(o, 3); /* float32 */
        emit32(o, e[i].reg);
        emit(o, tail, 4);
        at += (uint32_t)strlen(e[i].name) + 1u;
    }
    {
        uint32_t used = names;
        for (uint32_t i = 0; i < count; i++) {
            emit(o, e[i].name, strlen(e[i].name) + 1u);
            used += (uint32_t)strlen(e[i].name) + 1u;
        }
        emit(o, pad, size - used);
    }
}

static uint32_t
sig_size(const struct sig_elem *e, uint32_t count)
{
    uint32_t size = 8u + 24u * count;

    for (uint32_t i = 0; i < count; i++)
        size += (uint32_t)strlen(e[i].name) + 1u;
    return 8u + ((size + 3u) & ~3u);
}

/* "DXBC", hash, version 1, total, 3 chunks (ISGN, OSGN, SHEX), their offsets. */
static size_t
build(uint8_t *out, size_t cap, const struct sig_elem *in, uint32_t nin, const struct sig_elem *outs, uint32_t nout,
      const uint32_t *code, uint32_t nwords)
{
    struct out_buf o = {out, 0, cap, 0};
    uint32_t off_in = 32u + 3u * 4u, off_out = off_in + sig_size(in, nin), off_code = off_out + sig_size(outs, nout);
    uint32_t total = off_code + 8u + 4u * nwords;
    uint8_t zero[16] = {0};

    if (total > cap)
        return 0;
    emit(&o, "DXBC", 4);
    emit(&o, zero, 16); /* the hash, below */
    emit32(&o, 1);
    emit32(&o, total);
    emit32(&o, 3);
    emit32(&o, off_in);
    emit32(&o, off_out);
    emit32(&o, off_code);
    emit_sig(&o, "ISGN", in, nin);
    emit_sig(&o, "OSGN", outs, nout);
    emit(&o, "SHEX", 4);
    emit32(&o, 4u * nwords);
    emit32(&o, code[0]);
    emit32(&o, nwords); /* the program's length in words */
    for (uint32_t i = 2; i < nwords; i++)
        emit32(&o, code[i]);
    if (o.over || o.n != total)
        return 0;
    gears_dxbc_hash(out, total, out + 4);
    return total;
}

size_t
gears_dxbc_vs(uint8_t *out, size_t cap)
{
    return build(out, cap, k_vs_in, 2, k_vs_out, 2, k_vs_code, (uint32_t)(sizeof k_vs_code / sizeof k_vs_code[0]));
}

size_t
gears_dxbc_ps(uint8_t *out, size_t cap)
{
    return build(out, cap, k_ps_in, 2, k_ps_out, 1, k_ps_code, (uint32_t)(sizeof k_ps_code / sizeof k_ps_code[0]));
}

/* The rules of integration/j813-native-triton/dxbc.py, and the hash. */
const char *
gears_dxbc_check(const uint8_t *b, size_t n, uint32_t program_type)
{
    uint32_t count, starts[64], ends[64], shaders = 0;
    uint8_t h[16];

    if (b == NULL || n < 32 || n > 1048576u || memcmp(b, "DXBC", 4) != 0)
        return "header";
    if (le32(b + 20) != 1u || le32(b + 24) != n)
        return "version or size";
    count = le32(b + 28);
    if (count == 0 || count > 64u || 32u + 4u * count > n)
        return "chunk table";
    for (uint32_t i = 0; i < count; i++) {
        uint32_t off = le32(b + 32 + 4 * i), size, end;
        if (off < 32u + 4u * count || (size_t)off + 8u > n)
            return "chunk offset";
        size = le32(b + off + 4);
        end = off + 8u + size;
        if (end < off || end > n)
            return "chunk size";
        for (uint32_t k = 0; k < i; k++)
            if (!(end <= starts[k] || off >= ends[k]))
                return "overlapping chunks";
        starts[i] = off;
        ends[i] = end;
        if (memcmp(b + off, "SHEX", 4) == 0 || memcmp(b + off, "SHDR", 4) == 0) {
            uint32_t token, words;
            if (size < 8 || size % 4u)
                return "shader length";
            token = le32(b + off + 8);
            words = le32(b + off + 12);
            if (token >> 16 != program_type || (token & 0xffu) != 0x50u || words * 4u != size)
                return "shader type, version or length";
            shaders++;
        }
    }
    if (shaders != 1)
        return "not exactly one shader";
    gears_dxbc_hash(b, n, h);
    if (memcmp(h, b + 4, 16) != 0)
        return "hash";
    return NULL;
}

/* Checks that a VS DXBC container's input signature (ISG1 or ISGN) declares
 * exactly POSITION and NORMAL (index 0, sysval 0, float32, mask xyz, used)
 * matching main.c's D3D11_INPUT_ELEMENT_DESC (row 64). */
const char *
gears_dxbc_check_vs_layout(const uint8_t *b, size_t n)
{
    uint32_t count, sig_off = 0, sig_size = 0, elem_count, elem_off, stride, base;
    int have_sig = 0, isg1 = 0, seen_pos = 0, seen_nrm = 0;
    const uint8_t *d;

    if (b == NULL || n < 32u || n > 1048576u || memcmp(b, "DXBC", 4) != 0 || le32(b + 24) != n)
        return "header";
    count = le32(b + 28);
    if (count == 0 || count > 64u || 32u + 4u * (size_t)count > n)
        return "chunk table";
    for (uint32_t i = 0; i < count; i++) {
        uint32_t off = le32(b + 32u + 4u * i), sz;
        if (off < 32u + 4u * count || (size_t)off + 8u > n)
            return "chunk offset";
        sz = le32(b + off + 4u);
        if ((size_t)off + 8u + (size_t)sz > n)
            return "chunk size";
        if (memcmp(b + off, "ISG1", 4) == 0) {
            sig_off = off;
            sig_size = sz;
            have_sig = 1;
            isg1 = 1;
            break;
        }
        if (memcmp(b + off, "ISGN", 4) == 0 && !have_sig) {
            sig_off = off;
            sig_size = sz;
            have_sig = 1;
        }
    }
    if (!have_sig)
        return "missing ISGN";
    if (sig_size < 8u)
        return "truncated ISGN";
    d = b + sig_off + 8u;
    elem_count = le32(d);
    elem_off = le32(d + 4u);
    if (elem_off != 8u)
        return "ISGN element offset";
    if (elem_count < 2u)
        return "missing input element";
    if (elem_count > 2u)
        return "extra input element";
    stride = isg1 ? 32u : 24u;
    base = isg1 ? 4u : 0u;
    if (8u + (size_t)elem_count * stride > sig_size)
        return "truncated ISGN";
    for (uint32_t i = 0; i < elem_count; i++) {
        const uint8_t *e = d + 8u + (size_t)i * stride;
        uint32_t name_off, sem_idx, sysval, comp_type;
        uint8_t mask, rw;
        const char *name;

        if (isg1 && le32(e) != 0)
            return "input stream not 0";
        name_off = le32(e + base + 0u);
        sem_idx = le32(e + base + 4u);
        sysval = le32(e + base + 8u);
        comp_type = le32(e + base + 12u);
        mask = e[base + 20u];
        rw = e[base + 21u];
        if (name_off >= sig_size || memchr(d + name_off, '\0', sig_size - name_off) == NULL)
            return "unterminated semantic name";
        if (sysval != 0)
            return "unexpected system-value input";
        if (sem_idx != 0)
            return "semantic index not 0";
        if (comp_type != 3u)
            return "input component type not float32";
        if (mask != 0x7u)
            return "input component mask not xyz";
        if (rw == 0 || (rw & ~0x7u) != 0)
            return "input component read mask";
        name = (const char *)(d + name_off);
        if (ieq(name, gears_sem_position)) {
            if (seen_pos)
                return "duplicate POSITION";
            seen_pos = 1;
        } else if (ieq(name, gears_sem_normal)) {
            if (seen_nrm)
                return "duplicate NORMAL";
            seen_nrm = 1;
        } else {
            return "unexpected input semantic";
        }
    }
    if (!seen_pos || !seen_nrm)
        return "missing POSITION or NORMAL";
    return NULL;
}

const char *
gears_shader_form_name(int form)
{
    switch (form) {
    case GEARS_SHADER_COMPILED: return "compiled";
    case GEARS_SHADER_FALLBACK: return "fallback";
    default: return "none";
    }
}

const char *
gears_shaders_summary(int vs_form, int ps_form)
{
    if (vs_form == GEARS_SHADER_COMPILED && ps_form == GEARS_SHADER_COMPILED)
        return "compiled";
    if (vs_form == GEARS_SHADER_FALLBACK && ps_form == GEARS_SHADER_FALLBACK)
        return "fallback";
    if ((vs_form == GEARS_SHADER_COMPILED && ps_form == GEARS_SHADER_FALLBACK) ||
        (vs_form == GEARS_SHADER_FALLBACK && ps_form == GEARS_SHADER_COMPILED))
        return "mixed";
    if (vs_form == GEARS_SHADER_COMPILED || vs_form == GEARS_SHADER_FALLBACK ||
        ps_form == GEARS_SHADER_COMPILED || ps_form == GEARS_SHADER_FALLBACK)
        return "partial";
    return "none";
}

/* ------------------------------------------------------------ a shader refused & route (rows 27, 61-65) */

static void
msg_put(char *msg, size_t cap, size_t *at, const char *s)
{
    while (*s && *at + 1u < cap)
        msg[(*at)++] = *s++;
    if (cap)
        msg[*at < cap ? *at : cap - 1u] = '\0';
}

static void
msg_put_hex32(char *msg, size_t cap, size_t *at, uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    char t[11];

    t[0] = '0';
    t[1] = 'x';
    for (int i = 0; i < 8; i++)
        t[2 + i] = hex[(v >> (28 - 4 * i)) & 0xfu];
    t[10] = '\0';
    msg_put(msg, cap, at, t);
}

static void
msg_put_clean(char *msg, size_t cap, size_t *at, const char *s, size_t max_chars)
{
    for (size_t i = 0; s[i] != '\0' && i < max_chars && *at + 1u < cap; i++) {
        unsigned char c = (unsigned char)s[i];
        msg[(*at)++] = c < 0x20u || c == 0x7fu ? '?' : (char)c;
    }
    if (cap)
        msg[*at < cap ? *at : cap - 1u] = '\0';
}

enum gears_shader_choose_status
gears_shader_choose(const struct gears_shader_in *in, struct gears_shader_choice *out)
{
    const char *why, *first_why;

    memset(out, 0, sizeof *out);
    if (in == NULL) {
        out->status = GEARS_CHOOSE_BOTH_FAILED;
        out->form = GEARS_SHADER_NONE;
        out->cause = "shader-container";
        out->detail = "no input";
        return out->status;
    }
    /* First form: compiled HLSL from System32 d3dcompiler_47.dll */
    if (in->compiler == GEARS_COMPILER_OK && (in->compile_hr & 0x80000000u) == 0 && in->compiled != NULL &&
        in->compiled_len >= 32u) {
        why = gears_dxbc_check(in->compiled, in->compiled_len, in->program_type);
        if (why == NULL) {
            memcpy(out->hash, in->compiled + 4u, 16u);
            out->have_hash = 1;
            if (in->program_type == GEARS_DXBC_VS) {
                const char *lwhy = gears_dxbc_check_vs_layout(in->compiled, in->compiled_len);
                if (lwhy != NULL) {
                    /* Compiled VS disagrees with our input layout: 50, never fall back (row 64). */
                    out->status = GEARS_CHOOSE_LAYOUT_ERROR;
                    out->form = GEARS_SHADER_COMPILED;
                    out->bytes = in->compiled;
                    out->len = in->compiled_len;
                    out->cause = "shader-layout";
                    out->detail = lwhy;
                    return out->status;
                }
            }
            out->status = GEARS_CHOOSE_OK;
            out->form = GEARS_SHADER_COMPILED;
            out->bytes = in->compiled;
            out->len = in->compiled_len;
            return out->status;
        }
        first_why = "compiled container invalid";
    } else if (in->compiler == GEARS_COMPILER_DLL_ABSENT) {
        first_why = "d3dcompiler_47.dll absent";
    } else if (in->compiler == GEARS_COMPILER_MISSING_EXPORT) {
        first_why = "d3dcompiler_47.dll missing D3DCompile";
    } else if ((in->compile_hr & 0x80000000u) != 0) {
        first_why = "D3DCompile failed";
    } else {
        first_why = "D3DCompile returned no bytecode";
    }

    /* Fallback: hand-assembled SM5 container (only when DLL absent or compile failed) */
    if (in->fallback == NULL || in->fallback_len < 32u) {
        out->status = GEARS_CHOOSE_BOTH_FAILED;
        out->form = GEARS_SHADER_NONE;
        out->cause = "shader-container";
        out->detail = "fallback container empty";
        return out->status;
    }
    why = gears_dxbc_check(in->fallback, in->fallback_len, in->program_type);
    if (why != NULL) {
        out->status = GEARS_CHOOSE_BOTH_FAILED;
        out->form = GEARS_SHADER_NONE;
        out->cause = "shader-container";
        out->detail = why;
        return out->status;
    }
    if (in->program_type == GEARS_DXBC_VS) {
        const char *lwhy = gears_dxbc_check_vs_layout(in->fallback, in->fallback_len);
        if (lwhy != NULL) {
            out->status = GEARS_CHOOSE_BOTH_FAILED;
            out->form = GEARS_SHADER_NONE;
            out->cause = "shader-container";
            out->detail = lwhy;
            return out->status;
        }
    }
    out->status = GEARS_CHOOSE_OK;
    out->form = GEARS_SHADER_FALLBACK;
    out->bytes = in->fallback;
    out->len = in->fallback_len;
    memcpy(out->hash, in->fallback + 4u, 16u);
    out->have_hash = 1;
    out->detail = first_why;
    return out->status;
}

static void
append_stage_fallback(char *buf, size_t cap, size_t *at, const char *prefix, const struct gears_shader_choice *ch,
                      const struct gears_shader_in *in)
{
    if (prefix != NULL)
        msg_put(buf, cap, at, prefix);
    msg_put(buf, cap, at, ch->detail != NULL ? ch->detail : "compile failed");
    if (in != NULL && (in->compile_hr & 0x80000000u) != 0) {
        msg_put(buf, cap, at, " (hr=");
        msg_put_hex32(buf, cap, at, in->compile_hr);
        msg_put(buf, cap, at, ")");
    }
    if (in != NULL && in->compile_err != NULL && in->compile_err[0] != '\0') {
        msg_put(buf, cap, at, ": ");
        msg_put_clean(buf, cap, at, in->compile_err, 80u);
    }
}

size_t
gears_shader_finding_format(const struct gears_shader_choice *vs, const struct gears_shader_choice *ps,
                            const struct gears_shader_in *vs_in, const struct gears_shader_in *ps_in,
                            char *buf, size_t cap)
{
    int fb_vs = vs != NULL && vs->form == GEARS_SHADER_FALLBACK;
    int fb_ps = ps != NULL && ps->form == GEARS_SHADER_FALLBACK;
    size_t at = 0;

    if (cap == 0)
        return 0;
    buf[0] = '\0';
    if (!fb_vs && !fb_ps)
        return 0;
    msg_put(buf, cap, &at, fb_vs && fb_ps ? "fallback(vs,ps): " : fb_vs ? "fallback(vs): " : "fallback(ps): ");
    if (fb_vs && fb_ps && vs_in != NULL && vs_in->compiler != GEARS_COMPILER_OK) {
        msg_put(buf, cap, &at, vs->detail != NULL ? vs->detail : "d3dcompiler_47.dll unavailable");
        if (vs_in->compiler == GEARS_COMPILER_DLL_ABSENT && vs_in->compiler_hr != 0) {
            msg_put(buf, cap, &at, " (hr=");
            msg_put_hex32(buf, cap, &at, vs_in->compiler_hr);
            msg_put(buf, cap, &at, ")");
        }
        return at;
    }
    if (fb_vs)
        append_stage_fallback(buf, cap, &at, fb_ps ? "vs: " : NULL, vs, vs_in);
    if (fb_vs && fb_ps)
        msg_put(buf, cap, &at, "; ");
    if (fb_ps)
        append_stage_fallback(buf, cap, &at, fb_vs ? "ps: " : NULL, ps, ps_in);
    return at;
}

void
gears_shader_rejected(struct gears_result *r, int call, int form, uint32_t hr, uint32_t removed, int got_object,
                      const uint8_t hash[16], char *msg, size_t msg_cap)
{
    static const char *const calls[3] = {"CreateVertexShader", "CreatePixelShader", "CreateInputLayout"};
    static const char *const what[3] = {"the vertex shader", "the pixel shader",
                                        "the vertex shader's input signature (input layout)"};
    static const char hex[] = "0123456789abcdef";
    char h[33];
    size_t at = 0;
    int c = call >= 0 && call < 3 ? call : 0;

    for (int i = 0; i < 16; i++) {
        h[2 * i] = hex[hash[i] >> 4];
        h[2 * i + 1] = hex[hash[i] & 15u];
    }
    h[32] = '\0';
    r->outcome = otest_classify_failure(hr, removed, 0); /* before any Flush */
    r->phase = GEARS_PHASE_RESOURCES;
    r->cause = "shader-rejected";
    r->call = calls[c];
    r->have_hr = 1;
    r->hr = hr;
    r->have_removed = 1;
    r->removed = removed;
    if (msg_cap) {
        msg[0] = '\0';
        msg_put(msg, msg_cap, &at, what[c]);
        msg_put(msg, msg_cap, &at, form == GEARS_SHADER_FALLBACK ? " (fallback DXBC, hash " : " (compiled DXBC, hash ");
        msg_put(msg, msg_cap, &at, h);
        msg_put(msg, msg_cap, &at, got_object ? ") was refused" : ") returned no object");
        if (form == GEARS_SHADER_FALLBACK)
            msg_put(msg, msg_cap, &at, " after compile fallback; both forms failed");
    }
    r->message = msg;
}

const char *
gears_judge_cause(const struct gears_verdict *v)
{
    return v->count[GC_A] + v->count[GC_B] + v->count[GC_C] == 0 ? "nothing-drawn" : "checks-failed";
}

/* ------------------------------------------------------------ the scene
 *
 * Our own gears: involute teeth (pressure angle 20 degrees, module 1,
 * addendum 1, dedendum 1.25, a little backlash), each tooth period's
 * outline a polyline of 19 points in polar form, the tooth centred on angle
 * 0. Below the base circle the flank is radial. */

#define PRESSURE_ANGLE (20.0 * GEARS_PI / 180.0)
#define BACKLASH 0.08     /* taken off the tooth thickness at the pitch circle */
#define FLANK_STEPS 5     /* segments of each involute flank */
#define ZN 2.5            /* mode 1: the depth range's near and far planes (world z) */
#define ZF (-4.0)
#define VIEW_MARGIN 3.0   /* mode 1: world units around the tip circles */
#define BG_MARGIN_PX 3.0
#define DEPTH_MARGIN_PX 2.0
#define RING_MARGIN_PX 3.0
#define BORDER_PX 2.0

static double
sq(double x)
{
    return x * x;
}

static double
gm_floor(double x)
{
    double t = (double)(long long)x;

    return t > x ? t - 1.0 : t;
}

/* inv(alpha) = tan(alpha) - alpha, for the alpha with cos(alpha) = rb / r */
static double
involute(double rb, double r)
{
    double c = rb / r, s = gm_sqrt(1.0 - c * c);

    return s / c - gm_atan2(s, c);
}

/* Half the tooth's angular width at radius r (r >= rb). */
static double
half_width(const struct gears_gear *g, double r)
{
    double thickness = GEARS_PI / 2.0 - BACKLASH;

    if (r < g->rb)
        r = g->rb;
    return thickness / (2.0 * g->rp) + involute(g->rb, g->rp) - involute(g->rb, r);
}

static void
gear_shape(struct gears_gear *g, uint32_t teeth)
{
    double hr, ht, p;
    int n = 0;

    g->teeth = teeth;
    g->rp = teeth / 2.0;
    g->rb = g->rp * gm_cos(PRESSURE_ANGLE);
    g->ra = g->rp + 1.0;
    g->rf = g->rp - 1.25;
    g->pitch = p = 2.0 * GEARS_PI / teeth;
    hr = half_width(g, g->rb);
    ht = half_width(g, g->ra);
#define PT(r, a) (g->per_r[n] = (r), g->per_a[n] = (a), n++)
    PT(g->rf, -p / 2);
    PT(g->rf, -(p / 2 + hr) / 2);
    PT(g->rf, -hr);
    PT(g->rb, -hr); /* the radial part of the flank */
    for (int i = 1; i < FLANK_STEPS; i++) {
        double r = g->rb + (g->ra - g->rb) * i / FLANK_STEPS;
        PT(r, -half_width(g, r));
    }
    PT(g->ra, -ht);
    PT(g->ra, 0);
    PT(g->ra, ht);
    for (int i = FLANK_STEPS - 1; i >= 1; i--) {
        double r = g->rb + (g->ra - g->rb) * i / FLANK_STEPS;
        PT(r, half_width(g, r));
    }
    PT(g->rb, hr);
    PT(g->rf, hr);
    PT(g->rf, (p / 2 + hr) / 2);
    PT(g->rf, p / 2);
#undef PT
    /* area and perimeter of the whole outline (shoelace) */
    g->area = 0;
    g->perim = 0;
    for (uint32_t t = 0; t < teeth; t++)
        for (unsigned i = 0; i + 1 < GEARS_PERIOD_PTS; i++) {
            double a0 = g->per_a[i] + t * p, a1 = g->per_a[i + 1] + t * p;
            double x0 = g->per_r[i] * gm_cos(a0), y0 = g->per_r[i] * gm_sin(a0);
            double x1 = g->per_r[i + 1] * gm_cos(a1), y1 = g->per_r[i + 1] * gm_sin(a1);
            g->area += 0.5 * (x0 * y1 - x1 * y0);
            g->perim += gm_sqrt(sq(x1 - x0) + sq(y1 - y0));
        }
}

/* 4x4 row-major product c = a * b */
static void
mat4_mul(const double a[16], const double b[16], double c[16])
{
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double v = 0;
            for (int k = 0; k < 4; k++)
                v += a[4 * i + k] * b[4 * k + j];
            c[4 * i + j] = v;
        }
}

static void
world_to_pixel(const struct gears_scene *s, double x, double y, double *px, double *py)
{
    *px = ((x - s->view_cx) / s->half + 1.0) * 0.5 * s->w;
    *py = (1.0 - (y - s->view_cy) / s->half) * 0.5 * s->h;
}

void
gears_pixel_centre(const struct gears_scene *s, uint32_t px, uint32_t py, double *x, double *y)
{
    *x = s->view_cx + ((px + 0.5) / s->w * 2.0 - 1.0) * s->half;
    *y = s->view_cy + (1.0 - (py + 0.5) / s->h * 2.0) * s->half;
}

static double
dist_to(const struct gears_gear *g, double x, double y)
{
    return gm_sqrt(sq(x - g->cx) + sq(y - g->cy));
}

/* Mode 1's camera: orthographic, straight down -z, the tip circles' square
 * with a margin. Mode 2's: perspective, the layout tilted toward the viewer. */
static void
camera(struct gears_scene *s)
{
    double x0 = 1e9, x1 = -1e9, y0 = 1e9, y1 = -1e9;

    for (int g = 0; g < GEARS_NGEAR; g++) {
        const struct gears_gear *gr = &s->g[g];
        if (gr->cx - gr->ra < x0) x0 = gr->cx - gr->ra;
        if (gr->cx + gr->ra > x1) x1 = gr->cx + gr->ra;
        if (gr->cy - gr->ra < y0) y0 = gr->cy - gr->ra;
        if (gr->cy + gr->ra > y1) y1 = gr->cy + gr->ra;
    }
    s->view_cx = (x0 + x1) / 2;
    s->view_cy = (y0 + y1) / 2;
    s->half = ((x1 - x0 > y1 - y0) ? x1 - x0 : y1 - y0) / 2 + VIEW_MARGIN;
    s->scale = s->w / (2.0 * s->half);
    memset(s->vrot, 0, sizeof s->vrot);
    if (s->mode == GEARS_MODE_OFFSCREEN) {
        const double proj[16] = {1 / s->half, 0, 0, -s->view_cx / s->half,
                                 0, 1 / s->half, 0, -s->view_cy / s->half,
                                 0, 0, -1 / (ZN - ZF), ZN / (ZN - ZF),
                                 0, 0, 0, 1};
        memcpy(s->proj, proj, sizeof proj);
        s->vrot[0] = s->vrot[4] = s->vrot[8] = 1;
    } else {
        /* view = rotate_x(tilt) * rotate_y(yaw) * (p - centre) + (0, 0, -distance) */
        const double yaw = -24.0 * GEARS_PI / 180, tilt = 26.0 * GEARS_PI / 180, distance = 92, zmid = -0.75;
        const double cyw = gm_cos(yaw), syw = gm_sin(yaw), ct = gm_cos(tilt), st = gm_sin(tilt);
        const double ry[9] = {cyw, 0, syw, 0, 1, 0, -syw, 0, cyw};
        const double rx[9] = {1, 0, 0, 0, ct, -st, 0, st, ct};
        double r[9], view[16], persp[16];
        const double f = 2.0, aspect = (double)s->w / s->h, n = 50, fa = 140;
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) {
                double v = 0;
                for (int k = 0; k < 3; k++)
                    v += rx[3 * i + k] * ry[3 * k + j];
                r[3 * i + j] = v;
            }
        memcpy(s->vrot, r, sizeof r);
        for (int i = 0; i < 3; i++) {
            view[4 * i + 0] = r[3 * i + 0];
            view[4 * i + 1] = r[3 * i + 1];
            view[4 * i + 2] = r[3 * i + 2];
            view[4 * i + 3] = -(r[3 * i + 0] * s->view_cx + r[3 * i + 1] * s->view_cy + r[3 * i + 2] * zmid) -
                              (i == 2 ? distance : 0);
        }
        view[12] = view[13] = view[14] = 0;
        view[15] = 1;
        const double p[16] = {f / aspect, 0, 0, 0,
                              0, f, 0, 0,
                              0, 0, fa / (n - fa), n * fa / (n - fa),
                              0, 0, -1, 0};
        memcpy(persp, p, sizeof p);
        mat4_mul(persp, view, s->proj);
    }
}

/* The fixed points of mode 1's checks (row 30) and the ring samples (row 37). */
static void
fixed_points(struct gears_scene *s)
{
    static const uint16_t bg_at[] = {2, 18, 34, 50, 66, 82, 98, 114, 130, 146, 162, 178, 194, 210, 226, 242, 253};
    const size_t nbg = sizeof bg_at / sizeof bg_at[0];
    double px, py, x, y;

    for (int g = 0; g < GEARS_NGEAR; g++) {
        world_to_pixel(s, s->g[g].cx, s->g[g].cy, &px, &py);
        s->hub_px[g][0] = (uint32_t)px;
        s->hub_px[g][1] = (uint32_t)py;
    }
    s->n_bg = 0;
    for (size_t j = 0; j < nbg; j++)
        for (size_t i = 0; i < nbg; i++) {
            int clear = 1;
            gears_pixel_centre(s, bg_at[i], bg_at[j], &x, &y);
            for (int g = 0; g < GEARS_NGEAR; g++)
                if (dist_to(&s->g[g], x, y) < s->g[g].ra + BG_MARGIN_PX / s->scale)
                    clear = 0;
            if (clear && s->n_bg < GEARS_BG_MAX) {
                s->bg_pt[s->n_bg][0] = bg_at[i];
                s->bg_pt[s->n_bg][1] = bg_at[j];
                s->n_bg++;
            }
        }
    /* depth points: inside both A's and C's root circles, C in front */
    s->n_depth = 0;
    for (uint32_t j = 0; j < s->h; j += 2)
        for (uint32_t i = 0; i < s->w; i += 2) {
            gears_pixel_centre(s, i, j, &x, &y);
            if (dist_to(&s->g[GEARS_A], x, y) <= s->g[GEARS_A].rf - DEPTH_MARGIN_PX / s->scale &&
                dist_to(&s->g[GEARS_C], x, y) <= s->g[GEARS_C].rf - DEPTH_MARGIN_PX / s->scale &&
                s->n_depth < GEARS_DEPTH_MAX) {
                s->depth_pt[s->n_depth][0] = (uint16_t)i;
                s->depth_pt[s->n_depth][1] = (uint16_t)j;
                s->n_depth++;
            }
        }
    /* rings: half way up the teeth; samples near a gear that may cover or
     * mesh with this one, or near the border, are left out by whole tooth
     * periods (so the measured angle has no bias) */
    for (int g = 0; g < GEARS_NGEAR; g++) {
        const struct gears_gear *gr = &s->g[g];
        uint32_t per = GEARS_RING_SAMPLES / gr->teeth;
        s->ring_r[g] = (gr->rf + gr->ra) / 2;
        s->ring_periods[g] = 0;
        for (uint32_t b = 0; b < gr->teeth; b++) {
            int use = 1;
            for (uint32_t j = b * per; j < (b + 1) * per; j++) {
                double phi = 2.0 * GEARS_PI * j / GEARS_RING_SAMPLES;
                x = gr->cx + s->ring_r[g] * gm_cos(phi);
                y = gr->cy + s->ring_r[g] * gm_sin(phi);
                world_to_pixel(s, x, y, &px, &py);
                if (px < BORDER_PX || py < BORDER_PX || px > s->w - BORDER_PX || py > s->h - BORDER_PX)
                    use = 0;
                for (int h = 0; h < GEARS_NGEAR; h++) {
                    if (h == g || s->g[h].z_front < gr->z_back) /* h wholly behind g: shows in g's gaps */
                        continue;
                    if (dist_to(&s->g[h], x, y) < s->g[h].ra + RING_MARGIN_PX / s->scale)
                        use = 0;
                }
            }
            for (uint32_t j = b * per; j < (b + 1) * per; j++)
                s->ring_use[g][j] = (uint8_t)use;
            s->ring_periods[g] += (uint32_t)use;
        }
    }
    /* tolerances from the outlines' lengths in pixels (row 33) */
    {
        double pa = s->g[GEARS_A].perim * s->scale, pb = s->g[GEARS_B].perim * s->scale,
               pc = s->g[GEARS_C].perim * s->scale;
        s->tol_cover[GC_A] = (uint32_t)((pa + pc) / 8) + 16u;
        s->tol_cover[GC_B] = (uint32_t)(pb / 8) + 16u;
        s->tol_cover[GC_C] = (uint32_t)(pc / 8) + 16u;
        s->tol_cover[GC_BG] = (uint32_t)((pa + pb + pc) / 8) + 16u;
        s->period_limit = (uint32_t)((pa + pb + pc) / 32) + 16u;
    }
}

void
gears_scene_init(struct gears_scene *s, int mode, uint32_t w, uint32_t h)
{
    static const uint32_t teeth[GEARS_NGEAR] = {30, 18, 24};
    static const double base[GEARS_NGEAR][3] = {{0.92, 0.26, 0.18}, {0.30, 0.82, 0.36}, {0.26, 0.42, 0.96}};
    static const double z[GEARS_NGEAR][2] = {{-3.0, -1.0}, {-3.0, 1.5}, {-0.5, 1.5}};
    const double d_ab = 24.0, d_bc = 21.0, d_ac = 20.0, dir_a = 210.0 * GEARS_PI / 180.0;
    double c, gamma, dir[GEARS_NGEAR];

    memset(s, 0, sizeof *s);
    s->mode = mode;
    s->w = mode == GEARS_MODE_OFFSCREEN ? GEARS_W : w;
    s->h = mode == GEARS_MODE_OFFSCREEN ? GEARS_H : h;
    for (int g = 0; g < GEARS_NGEAR; g++) {
        gear_shape(&s->g[g], teeth[g]);
        memcpy(s->g[g].base, base[g], sizeof base[g]);
        s->g[g].z_back = z[g][0];
        s->g[g].z_front = z[g][1];
    }
    /* B at the origin; A and C on B's pitch circles; C 20 from A */
    c = (d_ab * d_ab + d_bc * d_bc - d_ac * d_ac) / (2 * d_ab * d_bc);
    gamma = gm_atan2(gm_sqrt(1 - c * c), c);
    dir[GEARS_A] = dir_a;
    dir[GEARS_C] = dir_a - gamma;
    s->g[GEARS_A].cx = d_ab * gm_cos(dir[GEARS_A]);
    s->g[GEARS_A].cy = d_ab * gm_sin(dir[GEARS_A]);
    s->g[GEARS_C].cx = d_bc * gm_cos(dir[GEARS_C]);
    s->g[GEARS_C].cy = d_bc * gm_sin(dir[GEARS_C]);
    /* B turns with the driver angle; a driven gear k turns -18/N_k as fast,
     * its phase set so that when B's tooth points at k (driver = dir), k's
     * gap points back at B (angle dir + pi - pitch_k / 2 at that moment) */
    s->g[GEARS_B].ratio = 1.0;
    s->g[GEARS_B].phase = 0.0;
    for (int g = 0; g < GEARS_NGEAR; g += 2) {
        double ratio = 18.0 / s->g[g].teeth;
        s->g[g].ratio = -ratio;
        s->g[g].phase = dir[g] + GEARS_PI - s->g[g].pitch / 2 + ratio * dir[g];
    }
    /* light and colours */
    s->light[0] = -0.3;
    s->light[1] = 0.4;
    s->light[2] = gm_sqrt(1 - 0.09 - 0.16);
    s->ambient = 0.25;
    s->diffuse = 0.75;
    s->cls[GC_BG][0] = 24;
    s->cls[GC_BG][1] = 28;
    s->cls[GC_BG][2] = 36;
    s->cls[GC_BG][3] = 255;
    camera(s);
    for (int g = 0; g < GEARS_NGEAR; g++) {
        /* a front face: normal (0, 0, 1) turned into view space */
        double n_dot_l = s->vrot[2] * s->light[0] + s->vrot[5] * s->light[1] + s->vrot[8] * s->light[2];
        double k = s->ambient + s->diffuse * (n_dot_l > 0 ? n_dot_l : 0);
        for (int ch = 0; ch < 3; ch++) {
            double v = s->g[g].base[ch] * k;
            v = v < 0 ? 0 : v > 1 ? 1 : v;
            s->cls[GC_A + g][ch] = (uint8_t)(v * 255.0 + 0.5);
        }
        s->cls[GC_A + g][3] = 255;
    }
    if (mode == GEARS_MODE_OFFSCREEN)
        fixed_points(s);
}

double
gears_driver_angle(uint32_t frame)
{
    return frame * (2.0 * GEARS_PI / 18.0) / GEARS_STEPS;
}

double
gears_gear_angle(const struct gears_scene *s, int gear, double driver)
{
    return s->g[gear].ratio * driver + s->g[gear].phase;
}

void
gears_constants(const struct gears_scene *s, int gear, double driver, float cb[GEARS_CB_FLOATS])
{
    const struct gears_gear *g = &s->g[gear];
    double a = gears_gear_angle(s, gear, driver), ca = gm_cos(a), sa = gm_sin(a);
    const double model[16] = {ca, -sa, 0, g->cx, sa, ca, 0, g->cy, 0, 0, 1, 0, 0, 0, 0, 1};
    const double rz[9] = {ca, -sa, 0, sa, ca, 0, 0, 0, 1};
    double mvp[16];

    mat4_mul(s->proj, model, mvp);
    for (int i = 0; i < 16; i++)
        cb[i] = (float)mvp[i];
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            double v = 0;
            for (int k = 0; k < 3; k++)
                v += s->vrot[3 * i + k] * rz[3 * k + j];
            cb[16 + 4 * i + j] = (float)v;
        }
        cb[16 + 4 * i + 3] = 0;
    }
    for (int i = 0; i < 3; i++) {
        cb[28 + i] = (float)g->base[i];
        cb[32 + i] = (float)s->light[i];
    }
    cb[31] = 1;
    cb[35] = 0;
    cb[36] = (float)s->ambient;
    cb[37] = (float)s->diffuse;
    cb[38] = cb[39] = 0;
}

/* Outline point i of the whole gear (i in 0..18 * teeth), gear-local. */
static void
outline_point(const struct gears_gear *g, uint32_t i, double *x, double *y)
{
    uint32_t per = GEARS_PERIOD_PTS - 1u, t = (i / per) % g->teeth, k = i % per;
    double a = g->per_a[k] + t * g->pitch;

    *x = g->per_r[k] * gm_cos(a);
    *y = g->per_r[k] * gm_sin(a);
}

uint32_t
gears_mesh_vertices(const struct gears_scene *s, int gear)
{
    uint32_t edges = (GEARS_PERIOD_PTS - 1u) * s->g[gear].teeth;

    /* front fan + two triangles a wall + back fan, one of each an outline
     * edge. The fan triangles over the radial part of a flank have no area
     * in exact numbers, but after rotation and the GPU's snapping they are
     * slivers: left out, they leave a crack along every radial line. */
    return 3u * (edges + 2u * edges + edges);
}

static float *
vertex(float *o, double x, double y, double z, double nx, double ny, double nz)
{
    o[0] = (float)x;
    o[1] = (float)y;
    o[2] = (float)z;
    o[3] = (float)nx;
    o[4] = (float)ny;
    o[5] = (float)nz;
    return o + GEARS_VERTEX_FLOATS;
}

uint32_t
gears_mesh(const struct gears_scene *s, int gear, float *out, uint32_t cap_vertices)
{
    const struct gears_gear *g = &s->g[gear];
    uint32_t edges = (GEARS_PERIOD_PTS - 1u) * g->teeth, n = gears_mesh_vertices(s, gear);
    double zf = g->z_front, zb = g->z_back;
    float *o = out;

    if (n == 0 || n > cap_vertices)
        return 0;
    /* front fan: (centre, P_i, P_i+1), counter-clockwise seen from +z */
    for (uint32_t i = 0; i < edges; i++) {
        double x0, y0, x1, y1;
        outline_point(g, i, &x0, &y0);
        outline_point(g, i + 1, &x1, &y1);
        o = vertex(o, 0, 0, zf, 0, 0, 1);
        o = vertex(o, x0, y0, zf, 0, 0, 1);
        o = vertex(o, x1, y1, zf, 0, 0, 1);
    }
    /* walls: one quad an outline edge, normal to the right of the edge (outward) */
    for (uint32_t i = 0; i < edges; i++) {
        double x0, y0, x1, y1, ex, ey, len;
        outline_point(g, i, &x0, &y0);
        outline_point(g, i + 1, &x1, &y1);
        ex = x1 - x0;
        ey = y1 - y0;
        len = gm_sqrt(ex * ex + ey * ey);
        o = vertex(o, x0, y0, zf, ey / len, -ex / len, 0);
        o = vertex(o, x0, y0, zb, ey / len, -ex / len, 0);
        o = vertex(o, x1, y1, zb, ey / len, -ex / len, 0);
        o = vertex(o, x0, y0, zf, ey / len, -ex / len, 0);
        o = vertex(o, x1, y1, zb, ey / len, -ex / len, 0);
        o = vertex(o, x1, y1, zf, ey / len, -ex / len, 0);
    }
    /* back fan: (centre, P_i+1, P_i), drawn last (row 36) */
    for (uint32_t i = 0; i < edges; i++) {
        double x0, y0, x1, y1;
        outline_point(g, i, &x0, &y0);
        outline_point(g, i + 1, &x1, &y1);
        o = vertex(o, 0, 0, zb, 0, 0, -1);
        o = vertex(o, x1, y1, zb, 0, 0, -1);
        o = vertex(o, x0, y0, zb, 0, 0, -1);
    }
    return (uint32_t)((o - out) / GEARS_VERTEX_FLOATS) == n ? n : 0;
}

int
gears_inside(const struct gears_scene *s, int gear, double driver, double x, double y)
{
    const struct gears_gear *g = &s->g[gear];
    double dx = x - g->cx, dy = y - g->cy, r = gm_sqrt(dx * dx + dy * dy), phi, ax, ay, bx, by, px, py;
    unsigned i;

    if (r > g->ra)
        return 0;
    if (r < g->rf * gm_cos(g->pitch / 2)) /* inside every root chord */
        return 1;
    /* the angle in the tooth period, -pitch/2 .. pitch/2 */
    phi = gm_atan2(dy, dx) - gears_gear_angle(s, gear, driver);
    phi -= g->pitch * gm_floor((phi + g->pitch / 2) / g->pitch);
    for (i = 0; i + 2 < GEARS_PERIOD_PTS; i++)
        if (phi < g->per_a[i + 1])
            break;
    /* the edge i..i+1 (never a radial one: its end angles are equal) */
    ax = g->per_r[i] * gm_cos(g->per_a[i]);
    ay = g->per_r[i] * gm_sin(g->per_a[i]);
    bx = g->per_r[i + 1] * gm_cos(g->per_a[i + 1]);
    by = g->per_r[i + 1] * gm_sin(g->per_a[i + 1]);
    px = r * gm_cos(phi);
    py = r * gm_sin(phi);
    /* the outline runs counter-clockwise: inside is on the left of the edge */
    return (bx - ax) * (py - ay) - (by - ay) * (px - ax) > 0;
}

int
gears_expected_class(const struct gears_scene *s, double driver, uint32_t px, uint32_t py)
{
    double x, y;

    gears_pixel_centre(s, px, py, &x, &y);
    if (gears_inside(s, GEARS_B, driver, x, y)) /* B and C in front, never overlapping */
        return GC_B;
    if (gears_inside(s, GEARS_C, driver, x, y))
        return GC_C;
    if (gears_inside(s, GEARS_A, driver, x, y))
        return GC_A;
    return GC_BG;
}

int
gears_class_of(const struct gears_scene *s, const uint8_t rgba[4])
{
    for (int c = GC_BG; c <= GC_C; c++) {
        int near = 1;
        for (int ch = 0; ch < 4; ch++) {
            int d = (int)rgba[ch] - (int)s->cls[c][ch];
            if (d > GEARS_CLASS_TOL || d < -GEARS_CLASS_TOL)
                near = 0;
        }
        if (near)
            return c;
    }
    return GC_STRAY;
}

uint32_t
gears_expected_differ(const struct gears_scene *s, uint32_t f1, uint32_t f2)
{
    double d1 = gears_driver_angle(f1), d2 = gears_driver_angle(f2);
    uint32_t n = 0;

    for (uint32_t y = 0; y < s->h; y++)
        for (uint32_t x = 0; x < s->w; x++)
            n += gears_expected_class(s, d1, x, y) != gears_expected_class(s, d2, x, y);
    return n;
}

uint32_t
gears_still_floor(const struct gears_scene *s, uint32_t f)
{
    return f == 0 ? 0 : gears_expected_differ(s, f - 1, f) / 4u;
}

/* ------------------------------------------------------------ the judge */

static const char *const k_check[GJ_COUNT] = {
    [GJ_BG] = "bg",
    [GJ_HUB_A] = "hub-a", [GJ_HUB_B] = "hub-b", [GJ_HUB_C] = "hub-c",
    [GJ_COVER_BG] = "cover-bg", [GJ_COVER_A] = "cover-a", [GJ_COVER_B] = "cover-b", [GJ_COVER_C] = "cover-c",
    [GJ_STRAY] = "stray",
    [GJ_DEPTH] = "depth",
    [GJ_RING_A] = "ring-a", [GJ_RING_B] = "ring-b", [GJ_RING_C] = "ring-c",
    [GJ_PERIOD] = "period",
    [GJ_STILL] = "still",
};

const char *
gears_check_name(int check)
{
    return check >= 0 && check < GJ_COUNT ? k_check[check] : NULL;
}

static int
class_at(const struct gears_scene *s, const uint8_t *data, uint32_t pitch, uint32_t x, uint32_t y)
{
    return gears_class_of(s, data + (size_t)y * pitch + (size_t)x * 4u);
}

/* The ring check of one gear: the measured angle of its tooth pattern, from
 * the first harmonic at its tooth count over the used samples, against the
 * same sum over the exact outline at the expected angle. */
static void
ring(const struct gears_scene *s, int g, double driver, const uint8_t *data, uint32_t pitch, struct gears_verdict *v)
{
    const struct gears_gear *gr = &s->g[g];
    double zr = 0, zi = 0, er = 0, ei = 0, mag, mag_e, err;
    uint32_t other = 0;

    for (uint32_t j = 0; j < GEARS_RING_SAMPLES; j++) {
        double phi = 2.0 * GEARS_PI * j / GEARS_RING_SAMPLES, x, y, px, py, c, sn;
        int cls, gap = 0;
        if (!s->ring_use[g][j])
            continue;
        /* the pixel under the sample point; measured and expected both at its centre */
        world_to_pixel(s, gr->cx + s->ring_r[g] * gm_cos(phi), gr->cy + s->ring_r[g] * gm_sin(phi), &px, &py);
        gears_pixel_centre(s, (uint32_t)px, (uint32_t)py, &x, &y);
        cls = class_at(s, data, pitch, (uint32_t)px, (uint32_t)py);
        c = gm_cos(gr->teeth * phi);
        sn = gm_sin(gr->teeth * phi);
        if (cls == GC_A + g) {
            zr += c;
            zi += sn;
        } else {
            gap = cls == GC_BG;
            for (int h = 0; h < GEARS_NGEAR; h++) /* a gear wholly behind shows in the gaps */
                if (h != g && cls == GC_A + h && s->g[h].z_front < gr->z_back)
                    gap = 1;
            if (!gap)
                other++;
        }
        if (gears_inside(s, g, driver, x, y)) {
            er += c;
            ei += sn;
        }
    }
    mag = gm_sqrt(zr * zr + zi * zi);
    mag_e = gm_sqrt(er * er + ei * ei);
    /* arg(Z * conj(Zexp)) / (2 pi), in thousandths of a pitch */
    err = mag_e > 0 && mag > 0 ? gm_atan2(zi * er - zr * ei, zr * er + zi * ei) / (2.0 * GEARS_PI) * 1000.0 : 500.0;
    v->ring_pm[g] = (int32_t)(err < 0 ? err - 0.5 : err + 0.5);
    v->ring_q_pm[g] = mag_e > 0 ? (uint32_t)(mag / mag_e * 1000.0 + 0.5) : 0;
    v->ring_other[g] = other;
    if (v->ring_pm[g] > GEARS_RING_ERR_MAX_PM || v->ring_pm[g] < -GEARS_RING_ERR_MAX_PM ||
        v->ring_q_pm[g] < GEARS_RING_Q_MIN_PM || v->ring_q_pm[g] > GEARS_RING_Q_MAX_PM || other > GEARS_RING_OTHER_MAX)
        v->fails |= 1u << (GJ_RING_A + g);
}

enum gears_judge_status
gears_judge_frame(const struct gears_scene *s, uint32_t frame, const uint8_t *data, uint32_t pitch,
                  struct gears_verdict *v)
{
    double d = gears_driver_angle(frame);

    memset(v, 0, sizeof *v);
    if (data == NULL)
        return GEARS_NO_DATA;
    if (pitch < GEARS_ROW_BYTES || pitch > GEARS_PITCH_MAX)
        return GEARS_BAD_PITCH;
    /* coverage: every pixel's class against the exact outlines' */
    for (uint32_t y = 0; y < s->h; y++)
        for (uint32_t x = 0; x < s->w; x++) {
            v->count[class_at(s, data, pitch, x, y)]++;
            v->want[gears_expected_class(s, d, x, y)]++;
        }
    for (int c = GC_BG; c <= GC_C; c++) {
        uint32_t dev = v->count[c] > v->want[c] ? v->count[c] - v->want[c] : v->want[c] - v->count[c];
        if (dev > s->tol_cover[c])
            v->fails |= 1u << (GJ_COVER_BG + c);
    }
    if (v->count[GC_STRAY] > GEARS_STRAY_MAX)
        v->fails |= 1u << GJ_STRAY;
    /* the background points */
    for (uint32_t i = 0; i < s->n_bg; i++)
        v->bg_bad += class_at(s, data, pitch, s->bg_pt[i][0], s->bg_pt[i][1]) != GC_BG;
    if (v->bg_bad)
        v->fails |= 1u << GJ_BG;
    /* the hubs: 5x5 blocks of the gear's lit colour */
    for (int g = 0; g < GEARS_NGEAR; g++) {
        for (int dy = -2; dy <= 2; dy++)
            for (int dx = -2; dx <= 2; dx++)
                v->hub_bad[g] += class_at(s, data, pitch, (uint32_t)((int)s->hub_px[g][0] + dx),
                                          (uint32_t)((int)s->hub_px[g][1] + dy)) != GC_A + g;
        if (v->hub_bad[g])
            v->fails |= 1u << (GJ_HUB_A + g);
    }
    /* the depth points: C in front of A */
    for (uint32_t i = 0; i < s->n_depth; i++)
        v->depth_bad += class_at(s, data, pitch, s->depth_pt[i][0], s->depth_pt[i][1]) != GC_C;
    if (v->depth_bad)
        v->fails |= 1u << GJ_DEPTH;
    /* the rings */
    for (int g = 0; g < GEARS_NGEAR; g++)
        ring(s, g, d, data, pitch, v);
    return GEARS_JUDGED;
}

uint32_t
gears_frame_differ(const struct gears_scene *s, const uint8_t *a, uint32_t pitch_a, const uint8_t *b, uint32_t pitch_b)
{
    uint32_t n = 0;

    for (uint32_t y = 0; y < s->h; y++)
        for (uint32_t x = 0; x < s->w; x++)
            n += class_at(s, a, pitch_a, x, y) != class_at(s, b, pitch_b, x, y);
    return n;
}

/* ------------------------------------------------------------ frame checksum and image */

static uint32_t
crc_update(uint32_t crc, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}

uint32_t
gears_crc32_bytes(const uint8_t *p, size_t n)
{
    return ~crc_update(0xFFFFFFFFu, p, n);
}

uint32_t
gears_crc32(const uint8_t *data, uint32_t w, uint32_t h, uint32_t pitch)
{
    uint32_t crc = 0xFFFFFFFFu;

    for (uint32_t y = 0; y < h; y++)
        crc = crc_update(crc, data + (size_t)y * pitch, (size_t)w * 4u);
    return ~crc;
}

size_t
gears_bmp_size(uint32_t w, uint32_t h)
{
    return 54u + (size_t)((3u * w + 3u) & ~3u) * h;
}

static void
put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

size_t
gears_bmp_encode(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t pitch, uint8_t *out, size_t cap)
{
    size_t row = (3u * (size_t)w + 3u) & ~(size_t)3u, size = gears_bmp_size(w, h);

    if (w == 0 || h == 0 || w > 65535u || h > 65535u || pitch < 4u * w || size > cap)
        return 0;
    memset(out, 0, 54);
    /* BITMAPFILEHEADER */
    out[0] = 'B';
    out[1] = 'M';
    put_le32(out + 2, (uint32_t)size);
    put_le32(out + 10, 54);
    /* BITMAPINFOHEADER: bottom-up, 24 bits, BI_RGB, 2835 pixels a metre (72 dpi) */
    put_le32(out + 14, 40);
    put_le32(out + 18, w);
    put_le32(out + 22, h);
    put_le16(out + 26, 1);
    put_le16(out + 28, 24);
    put_le32(out + 34, (uint32_t)(row * h));
    put_le32(out + 38, 2835);
    put_le32(out + 42, 2835);
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *src = rgba + (size_t)(h - 1u - y) * pitch;
        uint8_t *dst = out + 54 + row * y;
        for (uint32_t x = 0; x < w; x++) {
            dst[3 * x] = src[4 * x + 2];
            dst[3 * x + 1] = src[4 * x + 1];
            dst[3 * x + 2] = src[4 * x];
        }
        memset(dst + 3u * w, 0, row - 3u * w);
    }
    return size;
}

/* ------------------------------------------------------------ the result text */

void
gears_result_init(struct gears_result *r, enum otest_outcome o, int phase)
{
    memset(r, 0, sizeof *r);
    r->outcome = o;
    r->phase = phase;
}

struct sink {
    char *p;
    size_t n, cap;
    int over;
};

static void
put_c(struct sink *s, char c)
{
    if (s->over || s->n + 1u >= s->cap) { /* always room for the NUL */
        s->over = 1;
        return;
    }
    s->p[s->n++] = c;
}

static void
put_raw(struct sink *s, const char *t)
{
    while (*t)
        put_c(s, *t++);
}

/* A value: control characters become '?'; cut at max bytes (0: no cut) on a
 * UTF-8 character start, then "..." (the off-screen test's rule). */
static void
put_val(struct sink *s, const char *v, size_t max)
{
    size_t n = strlen(v), keep = n;

    if (max != 0 && n > max) {
        keep = max;
        while (keep > 0 && ((unsigned char)v[keep] & 0xC0u) == 0x80u)
            keep--;
    }
    for (size_t i = 0; i < keep; i++) {
        unsigned char c = (unsigned char)v[i];
        put_c(s, c < 0x20u || c == 0x7Fu ? '?' : (char)c);
    }
    if (keep != n)
        put_raw(s, "...");
}

static void
put_u64(struct sink *s, uint64_t v)
{
    char d[20];
    int n = 0;

    do {
        d[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    } while (v != 0 && n < 20);
    while (n > 0)
        put_c(s, d[--n]);
}

static void
put_i32(struct sink *s, int32_t v)
{
    if (v < 0) {
        put_c(s, '-');
        put_u64(s, (uint64_t)(-(int64_t)v));
    } else {
        put_u64(s, (uint64_t)v);
    }
}

static void
put_hex_bare(struct sink *s, uint64_t v, int digits)
{
    static const char hex[] = "0123456789abcdef";

    for (int i = digits - 1; i >= 0; i--)
        put_c(s, hex[(v >> (4 * i)) & 0xFu]);
}

static void
put_hex(struct sink *s, uint64_t v, int digits)
{
    put_raw(s, "0x");
    put_hex_bare(s, v, digits);
}

static void
put_bytes_hex(struct sink *s, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        put_hex_bare(s, b[i], 2);
}

static void
put_checks(struct sink *s, uint32_t fails)
{
    int first = 1;

    if (fails == 0) {
        put_c(s, '-');
        return;
    }
    for (int c = 0; c < GJ_COUNT; c++)
        if (fails & (1u << c)) {
            if (!first)
                put_c(s, ',');
            put_raw(s, k_check[c]);
            first = 0;
        }
}

static void
put_opt(struct sink *s, uint32_t v)
{
    if (v == GEARS_NONE)
        put_c(s, '-');
    else
        put_u64(s, v);
}

/* frame=K crc=0x.. us=N cover=bg,a,b,c,stray ring=a,b,c period=N|- still=N|- fails=-|names */
static void
put_frame(struct sink *s, const struct gears_rec *f)
{
    put_raw(s, "frame=");
    put_u64(s, f->frame);
    put_raw(s, " crc=");
    put_hex(s, f->crc, 8);
    put_raw(s, " us=");
    put_u64(s, f->us);
    put_raw(s, " cover=");
    for (int c = 0; c < 5; c++) {
        if (c)
            put_c(s, ',');
        put_u64(s, f->count[c]);
    }
    put_raw(s, " ring=");
    for (int g = 0; g < GEARS_NGEAR; g++) {
        if (g)
            put_c(s, ',');
        put_i32(s, f->ring_pm[g]);
    }
    put_raw(s, " period=");
    put_opt(s, f->period_differ);
    put_raw(s, " still=");
    put_opt(s, f->still_differ);
    put_raw(s, " fails=");
    put_checks(s, f->fails);
    put_c(s, '\n');
}

static size_t
format_once(const struct gears_result *r, char *buf, size_t cap, int with_frames)
{
    struct sink s = {buf, 0, cap, 0};
    const char *word = otest_outcome_word(r->outcome);

    if (cap == 0)
        return 0;
    if (word == NULL) {
        buf[0] = '\0';
        return 0;
    }
    put_raw(&s, word);
    put_raw(&s, " code=");
    put_u64(&s, (uint64_t)otest_outcome_code(r->outcome));
    put_raw(&s, " phase=");
    put_raw(&s, gears_phase_name(r->phase));
    put_c(&s, '\n');
    if (r->cause) {
        put_raw(&s, "cause=");
        put_val(&s, r->cause, 0);
        put_c(&s, '\n');
    }
    if (r->env_names) {
        put_raw(&s, "refused-env-count=");
        put_u64(&s, r->env_count);
        put_c(&s, '\n');
        put_raw(&s, "refused-env=");
        put_val(&s, r->env_names, 0);
        put_c(&s, '\n');
    }
    if (r->call || r->have_hr) {
        if (r->call) {
            put_raw(&s, "call=");
            put_val(&s, r->call, 0);
        }
        if (r->have_hr) {
            put_raw(&s, r->call ? " hr=" : "hr=");
            put_hex(&s, r->hr, 8);
        }
        put_c(&s, '\n');
    }
    if (r->have_removed) {
        put_raw(&s, "removed=");
        put_hex(&s, r->removed, 8);
        put_c(&s, '\n');
    }
    if (r->have_luid) {
        put_raw(&s, "luid=");
        put_hex_bare(&s, r->luid_high, 8);
        put_c(&s, ':');
        put_hex_bare(&s, r->luid_low, 8);
        put_c(&s, '\n');
    }
    if (r->dll) {
        put_raw(&s, "dll=");
        put_val(&s, r->dll, GEARS_DLL_MAX);
        put_c(&s, '\n');
    }
    if (r->have_session) {
        put_raw(&s, "session=");
        put_u64(&s, r->session);
        put_c(&s, '\n');
    }
    if (r->have_run) {
        put_raw(&s, "run=offscreen frames=");
        put_u64(&s, r->frames_asked);
        put_raw(&s, " done=");
        put_u64(&s, r->frames_done);
        put_raw(&s, " steps-per-pitch=");
        put_u64(&s, GEARS_STEPS);
        put_raw(&s, " size=");
        put_u64(&s, GEARS_W);
        put_c(&s, 'x');
        put_u64(&s, GEARS_H);
        put_c(&s, '\n');
    }
    if (r->have_shaders) {
        put_raw(&s, "shaders=");
        put_raw(&s, gears_shaders_summary(r->vs_form, r->ps_form));
        put_raw(&s, " vs-form=");
        put_raw(&s, gears_shader_form_name(r->vs_form));
        put_raw(&s, " vs=");
        put_bytes_hex(&s, r->vs_hash, 16);
        put_raw(&s, " ps-form=");
        put_raw(&s, gears_shader_form_name(r->ps_form));
        put_raw(&s, " ps=");
        put_bytes_hex(&s, r->ps_hash, 16);
        put_c(&s, '\n');
    }
    if (r->shader_finding && r->shader_finding[0] != '\0') {
        put_raw(&s, "shader-finding=");
        put_val(&s, r->shader_finding, GEARS_MESSAGE_MAX);
        put_c(&s, '\n');
    }
    if (r->recs != NULL && r->nrecs > 0) {
        if (with_frames) {
            for (uint32_t i = 0; i < r->nrecs; i++)
                put_frame(&s, &r->recs[i]);
        } else {
            put_raw(&s, "frames-cut=");
            put_u64(&s, r->nrecs);
            put_c(&s, '\n');
        }
    }
    if (r->have_period) {
        put_raw(&s, "period=");
        put_u64(&s, r->period_pairs);
        put_raw(&s, " worst=");
        put_u64(&s, r->period_worst);
        put_raw(&s, " limit=");
        put_u64(&s, r->period_limit);
        put_raw(&s, " still=");
        put_u64(&s, r->still_pairs);
        put_raw(&s, " still-failed=");
        put_u64(&s, r->still_failed);
        put_c(&s, '\n');
    }
    if (r->have_first_fail) {
        put_raw(&s, "first-fail=");
        put_u64(&s, r->first_fail_frame);
        put_raw(&s, " checks=");
        put_checks(&s, r->first_fail_checks);
        put_c(&s, '\n');
    }
    if (r->have_last_image) {
        put_raw(&s, "image=");
        put_raw(&s, gears_last_image_name);
        put_raw(&s, " frame=");
        put_u64(&s, r->last_image_frame);
        put_c(&s, '\n');
    }
    if (r->have_bad_image) {
        put_raw(&s, "image=");
        put_raw(&s, gears_bad_image_name);
        put_raw(&s, " frame=");
        put_u64(&s, r->bad_image_frame);
        put_c(&s, '\n');
    }
    if (r->have_exception) {
        put_raw(&s, "exception=");
        put_hex(&s, r->exception_code, 8);
        put_raw(&s, " address=");
        put_hex(&s, r->exception_address, 16);
        put_c(&s, '\n');
    }
    if (r->have_wait) {
        put_raw(&s, "wait-ms=");
        put_u64(&s, r->wait_ms);
        put_c(&s, '\n');
    }
    put_raw(&s, "timeout-ms=");
    put_u64(&s, r->timeout_ms);
    put_raw(&s, " elapsed-ms=");
    put_u64(&s, r->elapsed_ms);
    put_c(&s, '\n');
    if (r->marker) {
        put_raw(&s, "marker=");
        put_val(&s, r->marker, 0);
        put_c(&s, '\n');
    }
    if (r->message) {
        put_raw(&s, "message=");
        put_val(&s, r->message, GEARS_MESSAGE_MAX);
        put_c(&s, '\n');
    }
    if (s.over) {
        buf[0] = '\0';
        return 0;
    }
    buf[s.n] = '\0';
    return s.n;
}

size_t
gears_format(const struct gears_result *r, char *buf, size_t cap)
{
    size_t n = format_once(r, buf, cap, 1);

    if (n == 0 && cap != 0 && r->recs != NULL && r->nrecs > 0 && otest_outcome_word(r->outcome) != NULL)
        n = format_once(r, buf, cap, 0); /* without the frame lines */
    return n;
}

/* ------------------------------------------------------------ mode 3: the DIB and the pacing */

size_t
gears_dib_header(uint32_t w, uint32_t h, uint8_t *out, size_t cap)
{
    if (w == 0 || h == 0 || w > 32768u || h > 32768u || cap < 40)
        return 0;
    memset(out, 0, 40);
    put_le32(out, 40);                    /* biSize */
    put_le32(out + 4, w);                 /* biWidth */
    put_le32(out + 8, (uint32_t)-(int32_t)h); /* biHeight: negative, top-down */
    put_le16(out + 12, 1);                /* biPlanes */
    put_le16(out + 14, 32);               /* biBitCount */
    put_le32(out + 16, 0);                /* biCompression: BI_RGB */
    put_le32(out + 20, w * h * 4u);       /* biSizeImage */
    return 40;
}

size_t
gears_dib_convert(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t pitch, uint8_t *out, size_t cap)
{
    size_t n = (size_t)w * h * 4u;

    if (w == 0 || h == 0 || pitch < 4u * w || n > cap)
        return 0;
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *src = rgba + (size_t)y * pitch;
        uint8_t *dst = out + (size_t)y * w * 4u;
        for (uint32_t x = 0; x < w; x++) {
            dst[4 * x] = src[4 * x + 2];
            dst[4 * x + 1] = src[4 * x + 1];
            dst[4 * x + 2] = src[4 * x];
            dst[4 * x + 3] = 0;
        }
    }
    return n;
}

uint64_t
gears_pace(uint64_t now_us, uint64_t *next_due_us, uint32_t period_us)
{
    if (now_us + period_us < *next_due_us) { /* the clock ran backward: due now, from now on */
        *next_due_us = now_us + period_us;
        return 0;
    }
    if (now_us < *next_due_us)
        return *next_due_us - now_us;
    if (now_us - *next_due_us >= period_us)
        *next_due_us = now_us + period_us; /* late by a period or more: no catch-up burst */
    else
        *next_due_us += period_us;
    return 0;
}

double
gears_window_driver(uint64_t t_us)
{
    return (double)t_us * (2.0 * GEARS_PI / 18.0) / 400000.0;
}

enum otest_outcome
gears_window_outcome(enum gears_window_end end, uint32_t hr, uint32_t removed, int submitted, enum otest_poll poll)
{
    switch (end) {
    case GEARS_END_QUIT:
        return OTEST_PASS;
    case GEARS_END_STALL:
        return OTEST_TIMEOUT;
    case GEARS_END_BLIT:
        return OTEST_SETUP_ERROR;
    case GEARS_END_POLL:
        if (poll == OTEST_POLL_DONE || poll == OTEST_POLL_AGAIN)
            return OTEST_CRASH; /* not an end: never 0 */
        return otest_wait_outcome(poll, hr, removed);
    case GEARS_END_DEVICE_CALL:
        return otest_classify_failure(hr, removed, submitted);
    }
    return OTEST_CRASH;
}
