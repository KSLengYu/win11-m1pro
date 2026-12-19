/* SPDX-License-Identifier: MIT
 *
 * otest_core.c -- the portable core of aurora-offscreen-test.exe. See
 * otest_core.h; every logic row of FAILURE-MODES.md is a host test in
 * otest_core_tests.c. No Win32 call, no heap, no printf family: the crash
 * handler formats its result here too.
 */
#include "otest_core.h"

#include <string.h>

/* ------------------------------------------------------------ outcomes */

const char *
otest_outcome_word(enum otest_outcome o)
{
    switch (o) {
    case OTEST_PASS: return "pass";
    case OTEST_NO_DEVICE: return "no-device";
    case OTEST_SUBMIT_REFUSED: return "submit-refused";
    case OTEST_MAP_ERROR: return "map-error";
    case OTEST_DEVICE_LOST_BEFORE_SUBMIT: return "device-lost-before-submit";
    case OTEST_NO_COMPLETION: return "no-completion";
    case OTEST_DEVICE_LOST_OTHER: return "device-lost-other";
    case OTEST_READBACK_DIFFERS: return "readback-differs";
    case OTEST_TIMEOUT: return "timeout";
    case OTEST_SETUP_ERROR: return "setup-error";
    case OTEST_CRASH: return "crash";
    }
    return NULL;
}

int
otest_outcome_code(enum otest_outcome o)
{
    return otest_outcome_word(o) != NULL ? (int)o : (int)OTEST_CRASH;
}

static const char *const k_phase[OTEST_PHASE_COUNT] = {
    [OTEST_PHASE_ARGS] = "args",
    [OTEST_PHASE_OUTPUT] = "output",
    [OTEST_PHASE_IMAGE] = "image-name",
    [OTEST_PHASE_ENV] = "environment",
    [OTEST_PHASE_LOAD] = "load",
    [OTEST_PHASE_COMPILE] = "compile",
    [OTEST_PHASE_ADAPTER] = "adapter",
    [OTEST_PHASE_DEVICE] = "create-device",
    [OTEST_PHASE_IDENTITY] = "identity",
    [OTEST_PHASE_RESOURCES] = "resources",
    [OTEST_PHASE_DRAW] = "draw",
    [OTEST_PHASE_FLUSH] = "flush",
    [OTEST_PHASE_WAIT] = "wait",
    [OTEST_PHASE_COMPARE] = "compare",
    [OTEST_PHASE_RESULT] = "result",
};

const char *
otest_phase_name(int phase)
{
    if (phase < 0 || phase >= OTEST_PHASE_COUNT || k_phase[phase] == NULL)
        return "unknown";
    return k_phase[phase];
}

/* ------------------------------------------------------------ ASCII helpers */

static unsigned char
fold(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c;
}

/* a[0..n) equals b[0..n), ASCII letters without case. */
static int
ieq_n(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (fold((unsigned char)a[i]) != fold((unsigned char)b[i]))
            return 0;
    return 1;
}

/* ------------------------------------------------------------ arguments */

/* Decimal digits, no sign, no leading zero, at most 6 digits, in range. */
static int
parse_ms(const char *s, uint32_t *out)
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
    if (v < OTEST_TIMEOUT_MIN_MS || v > OTEST_TIMEOUT_MAX_MS)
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
otest_parse_args(int argc, char *const argv[], struct otest_args *a, const char **why)
{
    const char *first = NULL;
    int out_seen = 0, timeout_seen = 0, out_dup = 0;

    a->out_index = 0;
    a->out = NULL;
    a->timeout_ms = OTEST_TIMEOUT_DEFAULT_MS;
    *why = NULL;
    if (argc < 1 || argv == NULL) {
        *why = "no arguments";
        return 1;
    }
    if (argc > OTEST_ARGC_MAX) {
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
            } else if (strlen(v) > OTEST_OUT_MAX) {
                if (!first) first = "--out is longer than 1024 bytes";
            } else {
                a->out_index = i;
                a->out = v;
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
            if (!parse_ms(v, &a->timeout_ms)) {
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
        first = "--out <file> is mandatory";
    *why = first;
    return first != NULL;
}

/* ------------------------------------------------------------ environment */

const char *const otest_env_exact[] = {
    "HONEYKRISP_RT_DEVICE",
    "VK_ICD_FILENAMES",
    "VK_DRIVER_FILES",
    "VK_ADD_DRIVER_FILES",
    "VK_LAYER_PATH",
    "VK_ADD_LAYER_PATH",
    "VK_INSTANCE_LAYERS",
};
const size_t otest_env_exact_count = sizeof otest_env_exact / sizeof otest_env_exact[0];

/* Coordinator, part B (d): every name with one of these beginnings. */
static const char *const k_env_prefix[] = {
    "VK_",
    "MESA_",
    "AGX_",
    "ASAHI_",
    "DXVK_",
    "HONEYKRISP_",
};

size_t
otest_env_name_len(const char *entry)
{
    size_t i = 0;

    if (entry == NULL)
        return 0;
    if (entry[0] == '=')
        i = 1;
    while (entry[i] != '\0' && entry[i] != '=')
        i++;
    return i;
}

int
otest_env_name_refused(const char *name, size_t len)
{
    if (name == NULL || len == 0)
        return 0;
    /* The exact names all begin with VK_ or HONEYKRISP_: the prefixes cover them. */
    for (size_t i = 0; i < sizeof k_env_prefix / sizeof k_env_prefix[0]; i++) {
        size_t n = strlen(k_env_prefix[i]);
        if (len >= n && ieq_n(name, k_env_prefix[i], n))
            return 1;
    }
    return 0;
}

int
otest_env_entry_refused(const char *entry)
{
    return otest_env_name_refused(entry, otest_env_name_len(entry));
}

/* ------------------------------------------------------------ names and paths */

int
otest_base_name_is(const char *path, const char *name)
{
    size_t start = 0, len, n;

    if (path == NULL || name == NULL)
        return 0;
    len = strlen(path);
    for (size_t i = 0; i < len; i++)
        if (path[i] == '\\' || path[i] == '/')
            start = i + 1;
    n = strlen(name);
    return n != 0 && len - start == n && ieq_n(path + start, name, n);
}

int
otest_path_equal(const char *a, const char *b)
{
    size_t n;

    if (a == NULL || b == NULL)
        return 0;
    n = strlen(a);
    return n == strlen(b) && ieq_n(a, b, n);
}

int
otest_umd_path_ours(const char *path, const char *system_dir)
{
    static const char store[] = "\\DriverStore\\FileRepository\\";
    static const char dll_native[] = "AuroraD3D11.dll";
    static const char dll_triton[] = "AuroraD3D11Triton.dll";
    size_t sys_len, n, folder;
    const char *p;

    if (path == NULL || system_dir == NULL || path[0] == '\0' || system_dir[0] == '\0')
        return 0;
    if (strchr(path, '/') != NULL || strchr(system_dir, '/') != NULL)
        return 0;
    sys_len = strlen(system_dir);
    if (system_dir[sys_len - 1] == '\\')
        sys_len--;
    if (sys_len == 0)
        return 0;
    n = strlen(path);
    if (n < sys_len || !ieq_n(path, system_dir, sys_len))
        return 0;
    p = path + sys_len;
    n -= sys_len;
    if (n < sizeof store - 1u || !ieq_n(p, store, sizeof store - 1u))
        return 0;
    p += sizeof store - 1u;
    n -= sizeof store - 1u;
    /* one folder: non-empty, no separator, no ':', not "." or ".." */
    for (folder = 0; folder < n && p[folder] != '\\'; folder++)
        if (p[folder] == ':')
            return 0;
    if (folder == 0 || folder == n)
        return 0;
    if ((folder == 1 && p[0] == '.') || (folder == 2 && p[0] == '.' && p[1] == '.'))
        return 0;
    p += folder + 1u;
    n -= folder + 1u;
    return (n == sizeof dll_native - 1u && ieq_n(p, dll_native, n)) ||
           (n == sizeof dll_triton - 1u && ieq_n(p, dll_triton, n));
}

const char *
otest_adapter_verdict(unsigned ours)
{
    if (ours == 1u)
        return NULL;
    return ours == 0u ? "no-adapter" : "ambiguous";
}

/* ------------------------------------------------------------ pattern */

void
otest_expected(uint32_t x, uint32_t y, uint8_t px[4])
{
    if (x < OTEST_HALF) {
        px[0] = (uint8_t)(x * 4u);
        px[1] = (uint8_t)(y * 4u);
        px[2] = 64u;
    } else {
        px[0] = OTEST_CLEAR_R;
        px[1] = OTEST_CLEAR_G;
        px[2] = OTEST_CLEAR_B;
    }
    px[3] = 255u;
}

enum otest_cmp_status
otest_compare(const uint8_t *data, uint32_t row_pitch, struct otest_cmp *c)
{
    memset(c, 0, sizeof *c);
    if (data == NULL)
        return OTEST_CMP_NO_DATA;
    if (row_pitch < OTEST_ROW_BYTES || row_pitch > OTEST_PITCH_MAX)
        return OTEST_CMP_BAD_PITCH;
    for (uint32_t y = 0; y < OTEST_DIM; y++) {
        const uint8_t *row = data + (size_t)y * row_pitch;
        for (uint32_t x = 0; x < OTEST_DIM; x++) {
            const uint8_t *got = row + (size_t)x * 4u;
            uint8_t want[4];

            otest_expected(x, y, want);
            if (memcmp(got, want, 4) == 0)
                continue;
            if (c->differ++ == 0) {
                c->x = x;
                c->y = y;
                memcpy(c->got, got, 4);
                memcpy(c->want, want, 4);
            }
        }
    }
    return OTEST_CMP_DONE;
}

/* ------------------------------------------------------------ completion */

static int
hr_failed(uint32_t hr)
{
    return (hr & 0x80000000u) != 0;
}

int
otest_hr_lost(uint32_t hr)
{
    return hr == OTEST_HR_DEVICE_REMOVED || hr == OTEST_HR_DEVICE_HUNG ||
           hr == OTEST_HR_DEVICE_RESET || hr == OTEST_HR_DRIVER_INTERNAL_ERROR;
}

enum otest_poll
otest_classify_poll(uint32_t map_hr, uint32_t removed_hr, uint64_t elapsed_ms, uint64_t wait_deadline_ms)
{
    /* Removed beats everything, a successful Map included. */
    if (hr_failed(removed_hr) || otest_hr_lost(map_hr))
        return OTEST_POLL_LOST;
    if (map_hr == OTEST_HR_S_OK)
        return OTEST_POLL_DONE;
    if (map_hr == OTEST_HR_WAS_STILL_DRAWING)
        return elapsed_ms < wait_deadline_ms ? OTEST_POLL_AGAIN : OTEST_POLL_NO_COMPLETION;
    return OTEST_POLL_MAP_ERROR;
}

static const char *
lost_name(uint32_t hr)
{
    switch (hr) {
    case OTEST_HR_DEVICE_REMOVED: return "device-removed";
    case OTEST_HR_DEVICE_HUNG: return "device-hung";
    case OTEST_HR_DEVICE_RESET: return "device-reset";
    case OTEST_HR_DRIVER_INTERNAL_ERROR: return "driver-internal-error";
    default: return "device-lost";
    }
}

const char *
otest_lost_cause(uint32_t call_hr, uint32_t removed_hr)
{
    if (hr_failed(removed_hr))
        return lost_name(removed_hr);
    if (otest_hr_lost(call_hr))
        return lost_name(call_hr);
    return NULL;
}

int
otest_lost_listed(uint32_t call_hr, uint32_t removed_hr)
{
    const char *cause = otest_lost_cause(call_hr, removed_hr);

    /* lost_name() gives "device-lost" for every reason outside the four. */
    return cause != NULL && strcmp(cause, "device-lost") != 0;
}

static enum otest_outcome
lost_outcome(uint32_t call_hr, uint32_t removed_hr)
{
    return otest_lost_listed(call_hr, removed_hr) ? OTEST_SUBMIT_REFUSED : OTEST_DEVICE_LOST_OTHER;
}

enum otest_outcome
otest_classify_failure(uint32_t call_hr, uint32_t removed_hr, int flushed)
{
    if (otest_lost_cause(call_hr, removed_hr) == NULL)
        return OTEST_SETUP_ERROR;
    if (!flushed)
        return OTEST_DEVICE_LOST_BEFORE_SUBMIT;
    return lost_outcome(call_hr, removed_hr);
}

enum otest_outcome
otest_wait_outcome(enum otest_poll p, uint32_t map_hr, uint32_t removed_hr)
{
    switch (p) {
    case OTEST_POLL_LOST: return lost_outcome(map_hr, removed_hr);
    case OTEST_POLL_NO_COMPLETION: return OTEST_NO_COMPLETION;
    case OTEST_POLL_MAP_ERROR: return OTEST_MAP_ERROR;
    case OTEST_POLL_DONE:
    case OTEST_POLL_AGAIN: break;
    }
    return OTEST_PASS;
}

uint64_t
otest_wait_deadline_ms(uint32_t timeout_ms)
{
    uint32_t margin = timeout_ms / 10u;

    if (margin < OTEST_MARGIN_MIN_MS)
        margin = OTEST_MARGIN_MIN_MS;
    if (margin > OTEST_MARGIN_MAX_MS)
        margin = OTEST_MARGIN_MAX_MS;
    return timeout_ms > margin ? (uint64_t)(timeout_ms - margin) : 0u;
}

/* ------------------------------------------------------------ claim */

void
otest_claim_init(struct otest_claim *c)
{
    atomic_init(&c->owner, OTEST_OWNER_NONE);
    atomic_init(&c->written, 0);
    atomic_init(&c->code, 0);
}

int
otest_claim_take(struct otest_claim *c, int who)
{
    int expected = OTEST_OWNER_NONE;

    if (who != OTEST_OWNER_MAIN && who != OTEST_OWNER_WATCHDOG && who != OTEST_OWNER_CRASH)
        return 0;
    return atomic_compare_exchange_strong(&c->owner, &expected, who) ? 1 : 0;
}

int
otest_claim_owner(struct otest_claim *c)
{
    return atomic_load(&c->owner);
}

void
otest_claim_written(struct otest_claim *c, int code)
{
    atomic_store(&c->code, code);
    atomic_store(&c->written, 1);
}

int
otest_claim_is_written(struct otest_claim *c)
{
    return atomic_load(&c->written);
}

int
otest_claim_code(struct otest_claim *c)
{
    return atomic_load(&c->code);
}

const char *
otest_owner_name(int who)
{
    switch (who) {
    case OTEST_OWNER_MAIN: return "main";
    case OTEST_OWNER_WATCHDOG: return "watchdog";
    case OTEST_OWNER_CRASH: return "crash";
    default: return "none";
    }
}

enum otest_wd_action
otest_watchdog_step(int won, int owner_written, uint64_t ms_past_deadline)
{
    if (won)
        return OTEST_WD_WRITE_TIMEOUT;
    if (owner_written)
        return OTEST_WD_EXIT_OWNER_CODE;
    if (ms_past_deadline < OTEST_WRITE_GRACE_MS)
        return OTEST_WD_WAIT;
    return OTEST_WD_OVERRIDE;
}

/* ------------------------------------------------------------ refused names */

void
otest_namelist_init(struct otest_namelist *l)
{
    memset(l, 0, sizeof *l);
}

static unsigned char
name_unit(char c)
{
    return fold((unsigned char)(c == ' ' ? '?' : c));
}

int
otest_namelist_has(const struct otest_namelist *l, const char *name, size_t len)
{
    size_t i = 0;

    if (name == NULL || len == 0)
        return 0;
    while (i < l->len) {
        size_t j = i;

        while (j < l->len && l->text[j] != ' ')
            j++;
        if (j - i == len) {
            size_t k = 0;
            while (k < len && name_unit(l->text[i + k]) == name_unit(name[k]))
                k++;
            if (k == len)
                return 1;
        }
        i = j + 1u;
    }
    return 0;
}

void
otest_namelist_add(struct otest_namelist *l, const char *name, size_t len)
{
    size_t need;

    if (name == NULL || len == 0 || otest_namelist_has(l, name, len))
        return;
    l->count++;
    if (l->cut)
        return;
    need = (l->len ? 1u : 0u) + len;
    if (l->len + need > OTEST_ENVLIST_MAX) {
        memcpy(l->text + l->len, l->len ? " ..." : "...", l->len ? 4u : 3u);
        l->len += l->len ? 4u : 3u;
        l->text[l->len] = '\0';
        l->cut = 1;
        return;
    }
    if (l->len)
        l->text[l->len++] = ' ';
    for (size_t k = 0; k < len; k++)
        l->text[l->len++] = name[k] == ' ' ? '?' : name[k];
    l->text[l->len] = '\0';
}

/* ------------------------------------------------------------ result text */

struct sink {
    char *p;
    size_t n, cap;
    int over;
};

static void
put_c(struct sink *s, char c)
{
    if (s->over || s->n + 1u >= s->cap) { /* always keep room for the NUL */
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
 * UTF-8 character start, then "...". */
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
put_hex(struct sink *s, uint64_t v, int digits)
{
    static const char hex[] = "0123456789abcdef";

    put_raw(s, "0x");
    for (int i = digits - 1; i >= 0; i--)
        put_c(s, hex[(v >> (4 * i)) & 0xFu]);
}

static void
put_hex32_bare(struct sink *s, uint32_t v)
{
    static const char hex[] = "0123456789abcdef";

    for (int i = 7; i >= 0; i--)
        put_c(s, hex[(v >> (4 * i)) & 0xFu]);
}

static void
put_px(struct sink *s, const uint8_t px[4])
{
    for (int i = 0; i < 4; i++) {
        if (i)
            put_c(s, ',');
        put_u64(s, px[i]);
    }
}

void
otest_result_init(struct otest_result *r, enum otest_outcome o, int phase)
{
    memset(r, 0, sizeof *r);
    r->outcome = o;
    r->phase = phase;
}

size_t
otest_format(const struct otest_result *r, char *buf, size_t cap)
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
    put_raw(&s, otest_phase_name(r->phase));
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
        put_hex32_bare(&s, r->luid_high);
        put_c(&s, ':');
        put_hex32_bare(&s, r->luid_low);
        put_c(&s, '\n');
    }
    if (r->dll) {
        put_raw(&s, "dll=");
        put_val(&s, r->dll, OTEST_DLL_MAX);
        put_c(&s, '\n');
    }
    if (r->have_cmp) {
        put_raw(&s, "differ=");
        put_u64(&s, r->cmp.differ);
        if (r->cmp.differ == 0) {
            put_raw(&s, " pixels=");
            put_u64(&s, OTEST_PIXELS);
        } else {
            put_raw(&s, " first=");
            put_u64(&s, r->cmp.x);
            put_c(&s, ',');
            put_u64(&s, r->cmp.y);
            put_raw(&s, " got=");
            put_px(&s, r->cmp.got);
            put_raw(&s, " want=");
            put_px(&s, r->cmp.want);
        }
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
        put_val(&s, r->message, OTEST_MESSAGE_MAX);
        put_c(&s, '\n');
    }
    if (s.over) {
        buf[0] = '\0';
        return 0;
    }
    buf[s.n] = '\0';
    return s.n;
}
