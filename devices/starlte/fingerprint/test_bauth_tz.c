// SPDX-License-Identifier: Apache-2.0
/*
 * Compares two builds of libbauthtzcommon.so without a secure world:
 *   test_bauth_tz STOCK.so FREE.so [MUTANT.so...]
 *
 * Every library runs in a process of its own. This program itself provides the functions of libMcClient.so (it comes
 * first in the symbol search, and build/guard has a libMcClient.so that stops the program should a call escape). The
 * stand-ins write each call with its arguments, the control block and a hash of both mapped buffers to a log and give
 * scripted answers. The two logs must be the same. Mutants have one small mistake each and must give another log.
 * The files of the trusted applications are made up in memory as well.
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <MobiCoreDriverApi.h>

#define VENDOR_DIR "/vendor/app/mcRegistry/"
#define DTA "/data/vendor/biometrics/ta/dta"
#define BIG 0xff000u

static FILE *logfile;
static int case_no;
static const char *case_name = "start";

static void L(const char *fmt, ...) {
    va_list a;
    fprintf(logfile, "%05d %s: ", case_no, case_name);
    va_start(a, fmt);
    vfprintf(logfile, fmt, a);
    va_end(a);
    fputc('\n', logfile);
}

static uint64_t rng = 0x20261230ba07ull;
static uint64_t next(uint64_t *s) { *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17; return *s; }
static uint32_t rnd(uint32_t n) { return (uint32_t)(next(&rng) >> 20) % n; }
static uint32_t rnd32(void) { return (uint32_t)(next(&rng) >> 16); }
static bool one_in(uint32_t n) { return rnd(n) == 0; }
/* Both work on 16 separate 32-bit lanes, so that the compiler can use vectors: every command handles megabytes. */
#define LANES 16
static void fill(void *p, size_t n, uint64_t seed) {
    uint8_t *b = p;
    uint64_t s = seed * 0x9e3779b97f4a7c15ull | 1;
    uint32_t v[LANES];
    for (int i = 0; i < LANES; i++) v[i] = (uint32_t)next(&s) | 1;
    while (n) {
        for (int i = 0; i < LANES; i++) { v[i] ^= v[i] << 13; v[i] ^= v[i] >> 17; v[i] ^= v[i] << 5; }
        size_t k = n < sizeof v ? n : sizeof v;
        memcpy(b, v, k);
        b += k;
        n -= k;
    }
}
static uint64_t hash(const void *p, size_t n) {
    const uint8_t *b = p;
    uint64_t h = 0xcbf29ce484222325ull ^ n;
    uint32_t v[LANES], w[LANES];
    for (int i = 0; i < LANES; i++) v[i] = 0x811c9dc5u + (uint32_t)i;
    while (n) {
        size_t k = n < sizeof w ? n : sizeof w;
        memset(w, 0, sizeof w);
        memcpy(w, b, k);
        for (int i = 0; i < LANES; i++) { v[i] = (v[i] ^ w[i]) * 0x01000193u; v[i] ^= v[i] >> 15; }
        b += k;
        n -= k;
    }
    for (int i = 0; i < LANES; i++) { h = (h ^ v[i]) * 0x100000001b3ull; h ^= h >> 29; }
    return h;
}

/* ---- Stand-ins for the client library ---- */

enum fn { OPEN_DEV, CLOSE_DEV, OPEN_SES, OPEN_TA, CLOSE_SES, NOTIFY, WAIT, WSM, FREE_WSM, MAP, UNMAP, FNS };
static struct { enum fn fn; int nth; uint32_t code; } fault = {FNS, 0, 0};
static int seen[FNS];
static uint32_t scripted(enum fn f) { return f == fault.fn && ++seen[f] == fault.nth ? fault.code : 0; }
static void no_fault(void) { fault.fn = FNS; memset(seen, 0, sizeof seen); }
static void set_fault(enum fn f, int nth, uint32_t code) { no_fault(); fault.fn = f; fault.nth = nth; fault.code = code; }

/* What the trusted application answers */
static struct { bool other_cmd; int32_t result; int32_t exit_code; bool len_set; uint32_t len; uint32_t first; bool first_set;
                bool token; } ta;

static struct { void *mem; int id; } wsm[8];
static struct { uint8_t *mem; uint32_t sva; int id; } maps[4];
static uint32_t sessions[8];
static int ids;

static int wsm_id(const void *p) { for (int i = 0; i < 8; i++) if (p && wsm[i].mem == p) return i; return -1; }
static int session_at(uint32_t id) { for (int i = 0; i < 8; i++) if (id && sessions[i] == id) return i; return -1; }
/* A handle or pointer that is not open now is logged as 0: a library may keep old values or clear them. */
static uint32_t live(const mcSessionHandle_t *s) { return session_at(s->sessionId) < 0 ? 0 : s->sessionId; }
static int live_wsm(const void *p) { int i = wsm_id(p); return i < 0 ? 0 : wsm[i].id; }
static const char *hex(const void *p, size_t n) {
    static char out[4][200];
    static int k;
    char *o = out[k = (k + 1) & 3];
    for (size_t i = 0; i < n; i++) sprintf(o + 2 * i, "%02x", ((const uint8_t *)p)[i]);
    return o;
}
static void log_buffers(const char *when) {
    for (int i = 0; i < 4; i++)
        if (maps[i].mem) L("  %s buffer %d: %s.. %016llx", when, maps[i].id, hex(maps[i].mem, 16), (unsigned long long)hash(maps[i].mem, BIG));
}
static uint8_t *control; /* the TA's control block: the one of the last session that was opened */

mcResult_t mcOpenDevice(uint32_t d) { uint32_t r = scripted(OPEN_DEV); L("mcOpenDevice(%u) = %x", d, r); return r; }
mcResult_t mcCloseDevice(uint32_t d) { uint32_t r = scripted(CLOSE_DEV); L("mcCloseDevice(%u) = %x", d, r); return r; }
mcResult_t mcMallocWsm(uint32_t d, uint32_t align, uint32_t len, uint8_t **p, uint32_t flags) {
    uint32_t r = scripted(WSM);
    int i = 0;
    while (wsm[i].mem) i++;
    if (!r) {
        wsm[i].id = ++ids;
        *p = wsm[i].mem = malloc(len);
        fill(*p, len, (uint64_t)ids);
    }
    L("mcMallocWsm(%u, %u, %u, , %u) = %x, block %d", d, align, len, flags, r, r ? 0 : wsm[i].id);
    return r;
}
mcResult_t mcFreeWsm(uint32_t d, uint8_t *p) {
    int i = wsm_id(p);
    uint32_t r = i < 0 ? MC_DRV_ERR_INVALID_PARAMETER : scripted(FREE_WSM);
    L("mcFreeWsm(%u, block %d) = %x", d, live_wsm(p), r);
    if (i >= 0) { free(wsm[i].mem); wsm[i].mem = NULL; }
    return r;
}
static uint32_t opened(uint32_t r, mcSessionHandle_t *s, uint8_t *tci) {
    if (r) return 0;
    int i = 0;
    while (sessions[i]) i++;
    sessions[i] = s->sessionId = (uint32_t)++ids;
    control = tci;
    return s->sessionId;
}
mcResult_t mcOpenSession(mcSessionHandle_t *s, const mcUuid_t *u, uint8_t *tci, uint32_t len) {
    uint32_t r = scripted(OPEN_SES), was = live(s), dev = s->deviceId;
    uint32_t id = opened(r, s, tci);
    L("mcOpenSession({%u, %u}, %s, block %d, %u) = %x, session %u", was, dev, hex(u, 16), live_wsm(tci), len, r, id);
    return r;
}
mcResult_t mcOpenTrustlet(mcSessionHandle_t *s, mcSpid_t spid, uint8_t *t, uint32_t tl, uint8_t *tci, uint32_t len) {
    uint32_t r = scripted(OPEN_TA), was = live(s), dev = s->deviceId;
    uint32_t id = opened(r, s, tci);
    L("mcOpenTrustlet({%u, %u}, %x, %016llx %u, block %d, %u) = %x, session %u", was, dev, spid,
      (unsigned long long)hash(t, tl), tl, live_wsm(tci), len, r, id);
    return r;
}
mcResult_t mcCloseSession(mcSessionHandle_t *s) {
    int i = session_at(s->sessionId);
    uint32_t r = i < 0 ? MC_DRV_ERR_UNKNOWN_SESSION : scripted(CLOSE_SES);
    L("mcCloseSession(%u) = %x", live(s), r);
    if (i >= 0) sessions[i] = 0;
    return r;
}
mcResult_t mcMap(mcSessionHandle_t *s, void *mem, uint32_t len, mcBulkMap_t *m) {
    uint32_t r = scripted(MAP);
    int i = 0;
    while (maps[i].mem) i++;
    if (!r) {
        maps[i].id = ++ids;
        maps[i].mem = mem;
        maps[i].sva = m->sVirtualAddr = 0x100000u * (uint32_t)ids + 0x10;
        m->sVirtualLen = len;
        fill(mem, len, (uint64_t)ids); /* shows what the library writes and clears, and what it leaves alone */
    }
    L("mcMap(session %u, , %x) = %x, buffer %d", live(s), len, r, r ? 0 : maps[i].id);
    return r;
}
mcResult_t mcUnmap(mcSessionHandle_t *s, void *mem, mcBulkMap_t *m) {
    int i = 0;
    while (i < 4 && !(maps[i].mem == mem && maps[i].sva == m->sVirtualAddr)) i++;
    uint32_t r = i == 4 ? MC_DRV_ERR_BULK_UNMAPPING : scripted(UNMAP);
    L("mcUnmap(session %u, buffer %d) = %x", live(s), i == 4 ? 0 : maps[i].id, r);
    if (!r) maps[i].mem = NULL;
    return r;
}
mcResult_t mcNotify(mcSessionHandle_t *s) {
    uint32_t r = scripted(NOTIFY);
    L("mcNotify(session %u) = %x, control %s", live(s), r, hex(control, 0x24));
    log_buffers("sent");
    return r;
}

/* Where each command's answer has its length, and the largest one that is right */
static const struct { uint32_t cmd, at, max; } lengths[] = {
    {1, 0xa00c, 0xa000}, {3, 0x3d41c, 0x3d400}, {4, 0xa014, 0xa000}, {5, 0x19c, 399}, {6, 0x3d438, 0x3d400},
    {7, 0xa014, 0xa000}, {8, 0x408, 0x400}, {0xc, 0xfa00c, 0xfa000}, {0xd, 0x408, 0x400}, {0xe, 0x3d408, 0x3d400}};
static uint32_t edge(uint32_t max) {
    const uint32_t v[] = {0, 1, max - 1, max, max + 1, rnd(max), rnd(max), rnd(max), rnd32(), 0x80000000u, 0xffffffffu};
    return v[rnd(sizeof v / sizeof *v)];
}
mcResult_t mcWaitNotification(mcSessionHandle_t *s, int32_t timeout) {
    uint32_t r = scripted(WAIT), cmd;
    L("mcWaitNotification(session %u, %d) = %x", live(s), timeout, r);
    if (r) return r;
    memcpy(&cmd, control, 4);
    uint32_t to; /* the answer buffer, found the way the TA finds it */
    memcpy(&to, control + 0x18, 4);
    for (int i = 0; i < 4; i++) {
        uint8_t *m = maps[i].mem;
        if (!m || maps[i].sva != to) continue;
        fill(m, cmd == 0xc ? 0xfa010 : 0x47500, next(&rng));
        for (size_t k = 0; k < sizeof lengths / sizeof *lengths; k++) {
            if (lengths[k].cmd != cmd) continue;
            uint32_t n = ta.len_set ? ta.len : edge(lengths[k].max);
            if (!ta.len_set && cmd == 8 && n > 0x400) n = 0x400; /* stock overruns the caller's memory */
            memcpy(m + lengths[k].at, &n, 4);
        }
        if (ta.first_set) memcpy(m, &ta.first, 4);
        if (cmd == 6 && ta.token) memcpy(m + 0x47485, &(uint32_t){1}, 4);
    }
    cmd ^= ta.other_cmd;
    memcpy(control + 0x14, &cmd, 4);
    memcpy(control + 0x20, &ta.result, 4);
    return 0;
}
mcResult_t mcGetSessionErrorCode(mcSessionHandle_t *s, int32_t *e) {
    *e = ta.exit_code;
    L("mcGetSessionErrorCode(session %u) gives %d", live(s), *e);
    return 0;
}

/* ---- Stand-ins for the files ---- */

struct file { bool there; size_t len; uint8_t *data; };
static struct file vendor_ta, loaded_ta;
static bool real_files;

static void make_file(struct file *f, size_t len) {
    free(f->data);
    f->data = malloc(len + 1);
    f->len = len;
    f->there = true;
    fill(f->data, len, len + 77);
    for (size_t i = 0; i < len; i++) if (f->data[i] == '/') f->data[i] = '.';
}
/* text at a place in a file of len bytes */
static void make_ta(struct file *f, size_t len, size_t at, const char *text) {
    make_file(f, len);
    memcpy(f->data + at, text, strlen(text));
}
static void make_version(struct file *f, const char *v) {
    char t[200];
    snprintf(t, sizeof t, "//SEC_TA_VERSION:%s//", v);
    make_ta(f, 30000, 12345, t);
}
static int my_open(const char *path, int flags, int mode) {
    const struct file *f = !strncmp(path, VENDOR_DIR, strlen(VENDOR_DIR)) ? &vendor_ta : !strcmp(path, DTA) ? &loaded_ta : NULL;
    if (!f || real_files) return (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode);
    L("open %s: %s", path, f->there ? "there" : "missing");
    if (!f->there) { errno = ENOENT; return -1; }
    int fd = memfd_create("ta", 0);
    if (fd < 0 || write(fd, f->data, f->len) != (ssize_t)f->len || lseek(fd, 0, SEEK_SET)) abort();
    return fd;
}
int open(const char *path, int flags, ...) {
    va_list a;
    va_start(a, flags);
    int mode = flags & O_CREAT ? va_arg(a, int) : 0;
    va_end(a);
    return my_open(path, flags, mode);
}
int __open_2(const char *path, int flags);
int __open_2(const char *path, int flags) { return my_open(path, flags, 0); }

/* ---- The library under test ---- */

static void *lib;
static void *f(const char *name) {
    void *p = dlsym(lib, name);
    if (!p) { printf("missing function %s\n", name); exit(3); }
    return p;
}
#define CALL(ret, name, types, ...) ((ret (*) types)f(#name))(__VA_ARGS__)

static int session_close(void) { int r = CALL(int, BAuth_SessionClose, (void)); L("BAuth_SessionClose() = %x", r); return r; }
static int mutex(int on) { int r = CALL(int, BAuth_Mutex_Ctl, (int), on); L("BAuth_Mutex_Ctl(%d) = %d", on, r); return r; }
/* Shows whether the mutex is held, and leaves it as it was */
static void probe(void) {
    int r = CALL(int, BAuth_Try_Mutex_Ctl, (void));
    L("BAuth_Try_Mutex_Ctl() = %d", r);
    if (!r) mutex(0);
}
/* Success leaves the mutex locked. That is logged and undone here, or the next opening would wait for ever. */
static int session_open(int type) {
    int r = CALL(int, BAuth_SessionOpen, (int), type);
    L("BAuth_SessionOpen(%d) = %x", type, r);
    probe();
    if (!r) mutex(0);
    return r;
}
static void begin_case(const char *name) { case_no++; case_name = name; no_fault(); memset(&ta, 0, sizeof ta); }

/* Memory of the caller: filled before each call and logged completely after it, so that a stray write shows up */
static uint8_t *in1, *in2, *out1;
static char name[0x140], path[0x100];
static uint32_t word[8];
static uint8_t token[0x60], token_out[0x60];
static void text(char *t, uint32_t len) { for (uint32_t i = 0; i < len; i++) t[i] = (char)(1 + rnd(255)); t[len] = 0; }

enum { F_PREPARE, F_ENROLL_INIT, F_ENROLL_DO, F_ENROLL_FINAL, F_IDENTIFY_INIT, F_IDENTIFY_DO, F_IDENTIFY_FINAL, F_SET_PW,
       F_VERIFY_PW, F_CANCEL, F_CONTROL, F_TYPE, F_HAT, F_MIGRATE, F_MODE, F_PA, F_COUNT };
static const char *const names[] = {"BAuth_Prepare", "BAuth_Enroll_Init", "BAuth_Enroll_Do", "BAuth_Enroll_Final",
    "BAuth_Identify_Init", "BAuth_Identify_Do", "BAuth_Identify_Final", "BAuth_Set_Password", "BAuth_Verify_Password",
    "BAuth_Cancel", "BAuth_Control_OP", "BAuth_Type_Check", "BAuth_Hat_OP", "BAuth_Template_Migration", "bAuthGetMode", "bAuthSetPA"};

/* Calls one function with random arguments. Leaves out what makes stock crash: see safety(). */
static void call(int which, int op) {
    typedef uint32_t U;
    int r = -1;
    size_t out_size = which == F_CONTROL ? 0xfa400 : 0x3d800;
    if (which == F_CONTROL && !one_in(4)) out_size = 0x3d800;
    fill(out1, 0xfa400, 5);
    fill(word, sizeof word, next(&rng));
    fill(token, sizeof token, next(&rng));
    fill(token_out, sizeof token_out, 6);
    text(name, rnd(0x120));
    text(path, one_in(4) ? 99 + rnd(3) : rnd(120));
    fill(in1, one_in(8) ? 0xfa000 : 0x3d400, next(&rng));
    fill(in2, 0x800, next(&rng));
    U *w = word;
    void *a = one_in(8) ? NULL : in1, *b = one_in(8) ? NULL : in2, *o = one_in(8) ? NULL : out1;
    char *u = one_in(8) ? NULL : name;
    U ulen = edge(0x100);
    switch (which) {
    case F_PREPARE:
        r = CALL(int, BAuth_Prepare, (U *, void *, U, void *, U *, U *), w, a, edge(0xa000), o, w + 1, w + 2);
        break;
    case F_ENROLL_INIT:
        r = CALL(int, BAuth_Enroll_Init, (U *, void *, U, U, U *, U, char *), w, u, ulen, w[3], w + 1, w[4], path);
        break;
    case F_ENROLL_DO:
        r = CALL(int, BAuth_Enroll_Do, (U *, void *, U *, U *, U *, U *), w, o, w + 1, w + 2, w + 5, w + 6);
        break;
    case F_ENROLL_FINAL:
        r = CALL(int, BAuth_Enroll_Final, (U *, void *, U *), w, out1, w + 1);
        break;
    case F_IDENTIFY_FINAL:
        r = CALL(int, BAuth_Identify_Final, (U *, void *, U *), w, out1, w + 1);
        break;
    case F_IDENTIFY_INIT:
        r = CALL(int, BAuth_Identify_Init, (U *, void *, U, void *, U, void *, U, U *, void *, U *, void *, char *), w, u, ulen,
                 a, edge(0x3d400), b, edge(0x400), w + 1, o, w + 2, token, path);
        break;
    case F_IDENTIFY_DO:
        ta.token = one_in(2);
        r = CALL(int, BAuth_Identify_Do, (U *, U *, U *, void *, U *, U *, void *), w, w + 1, w + 3, o, one_in(8) ? NULL : w + 4,
                 w + 5, one_in(8) ? NULL : token_out);
        break;
    case F_SET_PW: {
        U n = edge(0x400);
        r = CALL(int, BAuth_Set_Password, (U *, char *, void *, U, void *, U *), w, u, in1, n, out1, w + 1);
        break;
    }
    case F_VERIFY_PW: {
        U n = edge(0x400), m = edge(0x400);
        r = CALL(int, BAuth_Verify_Password, (U *, char *, void *, U, void *, U), w, u, in1, n, in2, m);
        break;
    }
    case F_CANCEL:
        r = CALL(int, BAuth_Cancel, (U *), w);
        break;
    case F_TYPE:
        r = CALL(int, BAuth_Type_Check, (U *), w);
        break;
    case F_HAT:
        r = CALL(int, BAuth_Hat_OP, (U *, void *, void *, U, void *, U *), w, one_in(8) ? NULL : token, a, edge(0x400), o, w + 1);
        break;
    case F_MIGRATE:
        r = CALL(int, BAuth_Template_Migration, (U *, void *, U, char *, void *, U, void *, U *, U), w, u, ulen, path, a,
                 edge(0x3d400), o, w + 1, w[3]);
        break;
    case F_CONTROL: {
        w[0] = (U)op;
        U *n = one_in(6) ? NULL : w + 1, len = one_in(3) ? edge(0xfa000) : edge(0x100);
        if (op == 0x16) len = rnd(3);
        if (len > 0x3d400 && len <= 0xfa000 && a) fill(in1, 0xfa000, next(&rng));
        bool needs_len = op == 0x51 || op == 0x0c || op == 0x25 || op == 0x1e;
        if (needs_len) n = w + 1;
        if (op == 0x43) o = out1;
        if (op == 0x3d) u = name;
        if (n && one_in(6)) { ta.first_set = true; ta.first = 0x46; }
        if (!n && o) { ta.len_set = true; ta.len = edge(0xfa000); if (ta.len == 0xffffffffu) ta.len--; }
        out_size = 0xfa400;
        r = CALL(int, BAuth_Control_OP, (U *, void *, void *, U, void *, U *), w, u, a, len, o, n);
        break;
    }
    case F_MODE:
        r = CALL(int, bAuthGetMode, (uint8_t *), (uint8_t *)w);
        break;
    case F_PA:
        r = CALL(int, bAuthSetPA, (void));
        break;
    }
    L("%s = %x, words %s, memory %016llx %016llx %016llx", names[which], r, hex(word, sizeof word),
      (unsigned long long)hash(out1, out_size), (unsigned long long)hash(token_out, sizeof token_out),
      (unsigned long long)hash(name, 0x120));
    log_buffers("left");
}

static void answer(void) { /* mostly good answers, some bad ones */
    static const uint32_t codes[] = {1, 2, 0xb, 0x15, 0x16, 0x120013, 0xffffffffu};
    switch (rnd(10)) {
    case 0: ta.result = (int32_t)rnd32(); break;
    case 1: ta.result = (int32_t)rnd(0x60); break;
    case 2: ta.other_cmd = true; ta.result = (int32_t)rnd(2); break;
    case 3: set_fault(NOTIFY, 1, codes[rnd(7)]); break;
    case 4: set_fault(WAIT, 1, codes[rnd(7)]); ta.exit_code = one_in(2) ? -5 : (int32_t)rnd32(); break;
    }
}
static void *late_open(void *done) {
    int r = CALL(int, BAuth_SessionOpen, (int), 8);
    *(volatile int *)done = r + 1;
    return NULL;
}

static void run_all(void) {
    static const int types[] = {8, 3, 1, 5, 6, 7};
    char t[64];

    begin_case("no session");
    probe();
    for (int k = 0; k < F_COUNT; k++) { begin_case("no session"); call(k, 1); }
    begin_case("no session");
    L("BAuth_Open %d, BAuth_Close %d", CALL(int, BAuth_Open, (void)), CALL(int, BAuth_Close, (void)));
    L("BAuth_GetK_From_KM %d, BAuth_Decap_Key %d", CALL(int, BAuth_GetK_From_KM, (void)), CALL(int, BAuth_Decap_Key, (void)));
    uint32_t dev[11] = {0};
    L("device_open %d", CALL(bool, device_open, (void *), dev));
    L("device_close %d", CALL(bool, device_close, (void *), dev));
    set_fault(OPEN_DEV, 1, 5);
    L("device_open %d", CALL(bool, device_open, (void *), dev));
    set_fault(CLOSE_DEV, 1, 5);
    L("device_close %d", CALL(bool, device_close, (void *), dev));
    begin_case("close without open");
    session_close();
    probe();

    /* Sensor types, with and without a file of the vendor's TA */
    for (int there = 0; there < 2; there++) {
        if (there) make_version(&vendor_ta, "5.0.0.25");
        for (int type = -2; type < 45; type++) {
            begin_case("sensor type");
            if (!session_open(type)) session_open(type);
            probe();
            session_close();
            probe();
        }
        begin_case("sensor type");
        session_open(0x7fffffff);
        session_open((int)0x80000001);
    }

    /* Versions: the vendor's one is 5.0.0.25 */
    static const char *const versions[] = {"5.0.0.24", "5.0.0.25", "5.0.0.26", "5.0.1.0", "5.0.1.25", "5.1.0.26", "4.0.0.99", "6.0.0.0",
        "5.0.0.026", "05.0.0.26", "5.0.0.26x", "5..0.0.26", "5.0.0.-1", "5.0.0.1000000", "5.0.0.2/6", "a.b.c.d", "5.0.0.100000000"};
    for (size_t i = 0; i < 2 * sizeof versions / sizeof *versions; i++) {
        const char *v = versions[i / 2];
        begin_case("version");
        make_version(&vendor_ta, i & 1 ? v : "5.0.0.25");
        make_version(&loaded_ta, i & 1 ? "5.0.0.25" : v);
        for (int again = 0; again < 2; again++) { /* before the first session the TA's name can still be the last one */
            uint32_t len = 50;
            memset(t, '#', sizeof t);
            int r = CALL(int, BAuth_Get_Ta_Version, (void *, uint32_t *), t, &len);
            L("BAuth_Get_Ta_Version = %x, %u, %.64s", r, len, t);
            L("again %x", CALL(int, BAuth_Get_Ta_Version, (void *, uint32_t *), t, &len));
            L("isDtaVerHigher %d", CALL(bool, isDtaVerHigher, (void *, void *, uint32_t *),
                                        &(struct { uint32_t d; uint8_t u[40]; }){0, {1, 2, 3, [16] = 9, [31] = 0xab}}, NULL, NULL));
            session_open(8);
            session_close();
        }
    }
    /* Places of the marker: at the edges of the 0x2800 bytes that are read at once, cut off, twice, spoilt */
    static const char whole[] = "//SEC_TA_VERSION:5.0.0.26//";
    make_version(&vendor_ta, "5.0.0.25");
    for (int at = 0x2800 - 30; at <= 0x2800 + 2; at++) { begin_case("marker place"); make_ta(&loaded_ta, 25000, (size_t)at, whole); session_open(3); session_close(); }
    static const char *const spoilt[] = {"///SEC_TA_VERSION:5.0.0.26//", "/ /SEC_TA_VERSION:5.0.0.26//", "//SEC_TA_VERSION5.0.0.26//",
        "//SEC_TA_VERSION:////", "//SEC_TA_VERSION:5.0.0.26///", "//SEC_//SEC_TA_VERSION:5.0.0.26//",
        "//SEC_TA_VERSION:5.0.0.26//SEC_TA_VERSION:5.0.0.99//", "//SEC_TA_VERSION://SEC_TA_VERSION:5.0.0.99//"};
    for (size_t i = 0; i < sizeof spoilt / sizeof *spoilt; i++)
        for (size_t at = 100; at < 25000; at += 0x2800 - 100 - 9) { begin_case("marker text"); make_ta(&loaded_ta, 25000, at, spoilt[i]); session_open(3); session_close(); }
    static const size_t sizes[] = {0, 1, 26, 27, 0x27ff, 0x2800, 0x2801, 0x5000, 700001};
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        begin_case("file size");
        if (sizes[i] < 27) make_file(&loaded_ta, sizes[i]); else make_ta(&loaded_ta, sizes[i], sizes[i] - 27, whole);
        session_open(8);
        session_close();
    }

    /* Every call of the client library fails once while opening or closing, with each kind of TA */
    static const uint32_t codes[] = {1, 0xb, 0x15, 0x120013, 0xffffffffu};
    for (int newer = 0; newer < 2; newer++)
        for (int fn = 0; fn < FNS; fn++)
            for (int nth = 1; nth <= 2; nth++)
                for (int keep = 0; keep < 2; keep++) {
                    begin_case("fault");
                    make_version(&loaded_ta, newer ? "5.0.0.26" : "5.0.0.24");
                    uint32_t op = 0x16;
                    if (keep) CALL(int, BAuth_Control_OP, (uint32_t *, void *, void *, uint32_t, void *, void *), &op, NULL, NULL, 1, NULL, NULL);
                    set_fault((enum fn)fn, nth, codes[rnd(5)]);
                    session_open(types[rnd(6)]);
                    probe();
                    call(F_CANCEL, 0);
                    session_open(types[rnd(6)]);
                    call(F_CANCEL, 0);
                    session_close();
                    probe();
                    call(F_CANCEL, 0);
                    op = 0x16;
                    CALL(int, BAuth_Control_OP, (uint32_t *, void *, void *, uint32_t, void *, void *), &op, NULL, NULL, 0, NULL, NULL);
                    session_close();
                    probe();
                    session_open(8);
                    session_close();
                    session_close();
                }

    /* Commands */
    for (int round = 0; round < 6; round++) {
        begin_case("session");
        session_open(types[round]);
        for (int i = 0; i < 400; i++) {
            int k = i % F_COUNT;
            begin_case(names[k]);
            answer();
            call(k, (int)rnd(0x70));
        }
        begin_case("session");
        mutex(1);
        session_close();
    }
    begin_case("session");
    session_open(8);
    for (int op = -1; op < 0x100; op++)
        for (int i = 0; i < (op < 0x70 ? 3 : 1); i++) {
            begin_case("BAuth_Control_OP");
            if (i == 2) answer();
            call(F_CONTROL, op);
            uint32_t back = 0x16;
            CALL(int, BAuth_Control_OP, (uint32_t *, void *, void *, uint32_t, void *, void *), &back, NULL, NULL, (uint32_t)i & 1, NULL, NULL);
        }
    begin_case("kept session");
    for (uint32_t on = 1; on < 3; on++) {
        uint32_t op = 0x16;
        L("%d", CALL(int, BAuth_Control_OP, (uint32_t *, void *, void *, uint32_t, void *, void *), &op, NULL, NULL, on, NULL, NULL));
        session_close(); probe(); session_open(3); call(F_CONTROL, 0x1e); call(F_CANCEL, 0);
    }
    session_close();

    /* The crash code depends on the sensor type of the last session */
    for (size_t i = 0; i < 6; i++)
        for (int e = -6; e < -3; e++)
            for (uint32_t code = 0x14; code < 0x17; code++) {
                begin_case("TA crash");
                session_open(types[i]);
                set_fault(WAIT, 1, code);
                ta.exit_code = e;
                call(F_IDENTIFY_DO, 0);
                session_close();
            }

    begin_case("mutex");
    L("lock %d try %d unlock %d", CALL(int, BAuth_Mutex_Ctl, (int), 7), CALL(int, BAuth_Try_Mutex_Ctl, (void)), CALL(int, BAuth_Mutex_Ctl, (int), 0));
    mutex(1);
    pthread_t th;
    volatile int done = 0;
    pthread_create(&th, NULL, late_open, (void *)&done);
    usleep(100000);
    L("another thread's BAuth_SessionOpen while locked: %d", done);
    mutex(0);
    pthread_join(th, NULL);
    L("and afterwards: %d", done);
    probe();
    session_close();
    probe();
}

/* What makes stock crash or write outside the caller's memory: only for the free library */
static int safety(void) {
    int bad = 0;
#define CHECK(c, what) do { bool good = (c); bad += !good; printf("  %s  %s\n", good ? "ok  " : "FAIL", what); } while (0)
    typedef uint32_t U;
    make_version(&vendor_ta, "5.0.0.25");
    begin_case("safety");
    session_open(8);
    int r = 0;
    r |= CALL(int, BAuth_Prepare, (void *, void *, U, void *, void *, void *), NULL, NULL, 9, NULL, NULL, NULL);
    r |= CALL(int, BAuth_Enroll_Init, (void *, void *, U, U, void *, U, void *), NULL, NULL, 9, 1, NULL, 1, NULL);
    r |= CALL(int, BAuth_Enroll_Do, (void *, void *, void *, void *, void *, void *), NULL, NULL, NULL, NULL, NULL, NULL);
    r |= CALL(int, BAuth_Enroll_Final, (void *, void *, void *), NULL, NULL, NULL);
    r |= CALL(int, BAuth_Identify_Init, (void *, void *, U, void *, U, void *, U, void *, void *, void *, void *, void *),
              NULL, NULL, 9, NULL, 9, NULL, 9, NULL, NULL, NULL, NULL, NULL);
    r |= CALL(int, BAuth_Identify_Do, (void *, void *, void *, void *, void *, void *, void *), NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    r |= CALL(int, BAuth_Identify_Final, (void *, void *, void *), NULL, NULL, NULL);
    r |= CALL(int, BAuth_Set_Password, (void *, void *, void *, U, void *, void *), NULL, NULL, NULL, 9, NULL, NULL);
    r |= CALL(int, BAuth_Verify_Password, (void *, void *, void *, U, void *, U), NULL, NULL, NULL, 9, NULL, 9);
    r |= CALL(int, BAuth_Cancel, (void *), NULL);
    r |= CALL(int, BAuth_Type_Check, (void *), NULL);
    r |= CALL(int, BAuth_Hat_OP, (void *, void *, void *, U, void *, void *), NULL, NULL, NULL, 9, NULL, NULL);
    r |= CALL(int, BAuth_Template_Migration, (void *, void *, U, void *, void *, U, void *, void *, U), NULL, NULL, 9, NULL, NULL, 9, NULL, NULL, 1);
    r |= CALL(int, bAuthGetMode, (void *), NULL);
    CHECK(r == 0, "all commands without any pointer");
    r = 0;
    for (U op = 0; op < 0x70; op++) {
        U o = op;
        ta.first_set = op & 1; ta.first = 0x46; ta.len_set = true; ta.len = 0xffffffffu;
        if (op == 0x16) continue;
        r |= CALL(int, BAuth_Control_OP, (void *, void *, void *, U, void *, void *), &o, NULL, NULL, 9, op & 2 ? out1 : NULL, NULL);
    }
    CHECK(r == 0, "all operations without optional pointers");
    U len = 77;
    memset(out1, 0x55, 0x2000);
    ta.first_set = false; ta.len = 0x401;
    r = CALL(int, BAuth_Set_Password, (void *, void *, void *, U, void *, void *), NULL, "x", "y", 1, out1, &len);
    bool clean = true;
    for (int i = 0; i < 0x2000; i++) clean &= out1[i] == 0x55;
    CHECK(r == 0 && clean && len == 77, "BAuth_Set_Password: an answer that is too long is not copied");
    memset(&ta, 0, sizeof ta);
    session_close();

    static const struct { const char *vendor, *loaded; bool newer; const char *shown; } v[] = {
        {"5.0.0.25", "5.0", false, "5.0.0.25"}, {"5.0", "5.0.0.1", true, "5.0.0.1"}, {"5.0.0.25", "5.0.0.26.7", true, "5.0.0.26.7"},
        {"5.0.0.25", "5.0.0.24.99", false, "5.0.0.25"}, {"5.0.0.25", "5.0.0.12345678901234", true, "5.0.0.12345678901234"},
        {"5.0.0.25", "5.0.0.123456789012345", false, "5.0.0.25"}, {"5.0.0.25", "...", false, "5.0.0.25"},
        {"5.0.0.123456789012345", "5.0.0.26", false, ""}};
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
        char shown[64] = "", what[160];
        len = 0;
        make_version(&vendor_ta, v[i].vendor);
        make_version(&loaded_ta, v[i].loaded);
        bool newer = CALL(bool, isDtaVerHigher, (void *, void *, U *), &(struct { U x[11]; }){{0}}, shown, &len);
        snprintf(what, sizeof what, "vendor %s, downloaded %s: %s, shows \"%s\"", v[i].vendor, v[i].loaded, newer ? "downloaded" : "vendor", shown);
        CHECK(newer == v[i].newer && !strcmp(shown, v[i].shown) && len == strlen(shown), what);
    }
    make_version(&vendor_ta, "5.0.0.25");
    make_ta(&loaded_ta, 1000, 999, "/");
    CHECK(!CALL(bool, isDtaVerHigher, (void *, void *, U *), &(struct { U x[11]; }){{0}}, NULL, NULL), "a file that ends like the start of a marker has no version");
    make_ta(&loaded_ta, 40000, 100, "//SEC_TA_VERSION:");
    CHECK(!CALL(bool, isDtaVerHigher, (void *, void *, U *), &(struct { U x[11]; }){{0}}, NULL, NULL), "a version without an end is none");
    return bad;
}

/* ---- Comparison ---- */

static int child(const char *mode, const char *path_, const char *log) {
    logfile = fopen(log, "w");
    if (!logfile) { perror(log); return 2; }
    lib = dlopen(path_, RTLD_NOW | RTLD_LOCAL);
    if (!lib) { printf("%s\n", dlerror()); return 2; }
    in1 = malloc(0xfa400); in2 = malloc(0x800); out1 = malloc(0xfa400);
    fill(in1, 0xfa400, 1);
    int r = 0;
    alarm(60);
    if (!strcmp(mode, "--version")) { /* reads the phone's own TA file, nothing else */
        struct { uint32_t d; uint8_t driver[16], u[24]; } id = {0, {0}, {255, 255, 255, 255, [15] = 0x2e}};
        char shown[64] = "";
        uint32_t len = 0;
        real_files = true;
        bool newer = CALL(bool, isDtaVerHigher, (void *, void *, uint32_t *), &id, shown, &len);
        printf("      %s: this phone's TA has version %.*s, a downloaded one is %s\n", strrchr(path_, '/') + 1, (int)len, shown, newer ? "newer" : "not used");
        return 0;
    }
    if (!strcmp(mode, "--safety")) r = safety() ? 1 : 0; else run_all();
    fclose(logfile);
    return r;
}
static pid_t start(const char *self, const char *mode, const char *library, const char *log) {
    pid_t p = fork();
    if (!p) { execl(self, self, mode, library, log, (char *)NULL); _exit(127); }
    return p;
}
static bool finish(pid_t p, const char *library) {
    int st;
    if (waitpid(p, &st, 0) != p) return false;
    if (WIFSIGNALED(st)) printf("%s: stopped by signal %d\n", library, WTERMSIG(st));
    return WIFEXITED(st) && !WEXITSTATUS(st);
}
/* Number of different lines; prints the first few if asked to */
static long compare(const char *a, const char *b, int show, long *lines, char *first, size_t first_size) {
    FILE *x = fopen(a, "r"), *y = fopen(b, "r");
    char p[600], q[600];
    long bad = 0;
    *lines = 0;
    if (!x || !y) return -1;
    for (;;) {
        char *s = fgets(p, sizeof p, x), *t = fgets(q, sizeof q, y);
        if (!s && !t) break;
        ++*lines;
        if (s && t && !strcmp(p, q)) continue;
        if (!bad++) snprintf(first, first_size, "%.*s", (int)strcspn(s ? p : q, "\n"), s ? p : q);
        if (bad <= show) printf("  - %s  + %s", s ? p : "(end)\n", t ? q : "(end)\n");
        if (!s || !t) break;
    }
    fclose(x);
    fclose(y);
    return bad;
}

int main(int c, char **v) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (c == 4 && !strncmp(v[1], "--", 2)) return child(v[1], v[2], v[3]);
    if (c < 3) { printf("usage: %s STOCK.so FREE.so [MUTANT.so...]\n", v[0]); return 2; }
    char self[256], la[300], lb[300], first[300] = "";
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n < 0) return 2;
    self[n] = 0;
    char *slash = strrchr(self, '/');
    *slash = 0;
    snprintf(la, sizeof la, "%s/stock.log", self);
    snprintf(lb, sizeof lb, "%s/other.log", self);
    *slash = '/';
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    long lines, bad;
    int failed = 0;
    pid_t pa = start(self, "--run", v[1], la), pb = start(self, "--run", v[2], lb);
    bool ran = finish(pa, v[1]);
    if (!finish(pb, v[2]) || !ran) return 1;
    bad = compare(la, lb, 12, &lines, first, sizeof first);
    printf("%s  free against stock: %ld log lines, %ld different\n", bad ? "FAIL" : "ok  ", lines, bad);
    failed += bad != 0;
    FILE *x = fopen(la, "r");
    char line[600];
    int cases = 0;
    long calls = 0, sent = 0;
    while (x && fgets(line, sizeof line, x)) { cases = atoi(line); calls += strstr(line, ": mc") != NULL; sent += strstr(line, ": mcNotify") != NULL; }
    if (x) fclose(x);
    printf("      %d cases, %ld calls of the client library, %ld commands sent\n", cases, calls, sent);
    for (int i = 1; i < 3; i++) finish(start(self, "--version", v[i], lb), v[i]);
    printf("free library, input that breaks stock:\n");
    if (!finish(start(self, "--safety", v[2], lb), v[2])) { failed++; printf("FAIL  safety\n"); }
    int caught = 0;
    pid_t kid[4];
    for (int i = 3; i < c; i++) {
        char lm[4][320];
        int k = (i - 3) % 4; /* four at a time */
        for (int m = 0; m < 4; m++) snprintf(lm[m], sizeof lm[m], "%s.%d", lb, m);
        for (int m = 0; k == 0 && m < 4 && i + m < c; m++) kid[m] = start(self, "--run", v[i + m], lm[m]);
        const char *base = strrchr(v[i], '/') ? strrchr(v[i], '/') + 1 : v[i];
        if (!finish(kid[k], base)) { printf("FAIL  %s did not run\n", base); failed++; unlink(lm[k]); continue; }
        bad = compare(la, lm[k], 0, &lines, first, sizeof first);
        unlink(lm[k]);
        printf("%s  mutant %-22s %6ld lines different, first: %.90s\n", bad ? "ok  " : "FAIL", base, bad, first);
        caught += bad != 0;
        failed += bad == 0;
    }
    if (c > 3) printf("mutants noticed: %d of %d\n", caught, c - 3);
    unlink(la);
    unlink(lb);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    printf("%s in %.1f s\n", failed ? "FAILED" : "PASSED", (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9);
    return failed != 0;
}
