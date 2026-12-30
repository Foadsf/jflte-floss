// SPDX-License-Identifier: Apache-2.0
/*
 * libbauthtzcommon.so for the Galaxy S9 (Exynos 9810): carries the fingerprint commands of libbauthserver.so to the
 * fingerprint trusted application (TA) through Trustonic's client library.
 *
 * Two sessions are open while the sensor is in use: one to a secure driver and one to the TA. Each has a small control
 * block shared with the secure world. Commands and answers are larger, so they travel in two buffers of 0xff000 bytes
 * mapped into the TA's session; the control block only names the command and says where the TA sees the two buffers.
 * The layouts are described in NOTES.md.
 */
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <android/log.h>
#include <MobiCoreDriverApi.h>

#define API __attribute__((visibility("default")))
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "TLC_BAUTH", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "TLC_BAUTH", __VA_ARGS__)

/* Results besides those of the client library and the TA */
enum {
    BAUTH_OK = 0,
    BAUTH_BAD_RESPONSE = 0x14, /* the answer belongs to another command */
    BAUTH_NO_SESSION = 0x1d,   /* also: any failure while opening or closing */
    BAUTH_SESSION_KEPT = 0x35, /* the session stays open on request */
    BAUTH_TA_CRASHED = 0x43,
};

enum {
    CMD_PREPARE = 0x01,
    CMD_ENROLL_INIT = 0x02,
    CMD_ENROLL_DO = 0x03,
    CMD_ENROLL_FINAL = 0x04,
    CMD_IDENTIFY_INIT = 0x05,
    CMD_IDENTIFY_DO = 0x06,
    CMD_IDENTIFY_FINAL = 0x07,
    CMD_SET_PASSWORD = 0x08,
    CMD_VERIFY_PASSWORD = 0x09,
    CMD_CANCEL = 0x0a,
    CMD_CONTROL = 0x0c,
    CMD_HAT = 0x0d,
    CMD_MIGRATE = 0x0e,
    CMD_TYPE_CHECK = 0x10,
    CMD_GET_MODE = 0x11,
    CMD_SET_PA = 0x12,
};

/* Operations of CMD_CONTROL that need special care on this side */
enum {
    OP_IMAGE = 0x0c,
    OP_KEEP_SESSION = 0x16,
    OP_CLEANUP = 0x1e,
    OP_SHORT_DATA = 0x25,
    OP_SKIPPED = 0x31,
    OP_VALUE_TO_NAME = 0x3d,
    OP_SEND_BYTE = 0x43,
    OP_RETURNS_VALUE = 0x46, /* seen in the answer, not in the request */
    OP_AUX_FROM_OUT_LEN = 0x51,
    OP_AUX_FROM_IN_LEN = 0x52,
    OP_IGNORED_FIRST = 0x5b,
    OP_IGNORED_LAST = 0x5c,
};

#define BUFFER_SIZE 0xff000u
#define NAME_MAX_LEN 0x100u
#define PATH_MAX_LEN 100u
#define TEMPLATE_MAX 0xa000u
#define IMAGE_MAX 0x3d400u
#define SECRET_MAX 0x400u
#define CONTROL_MAX 0xfa000u
#define TOKEN_SIZE 0x45u /* a hardware authentication token (hw_auth_token_t) */

/* ---- Shared with the trusted application ---- */

#define PACKED __attribute__((packed))
#define SIZE_IS(type, size) _Static_assert(sizeof(type) == (size), #type)

struct PACKED control_block {
    uint32_t cmd;
    uint64_t req_addr;
    uint64_t unused;
    uint32_t rsp_cmd;
    uint64_t rsp_addr;
    int32_t result;
};
SIZE_IS(struct control_block, 0x24);

struct PACKED req_short { uint32_t cmd, aux, state; };
struct PACKED req_state { uint32_t cmd, state; };
struct PACKED rsp_state { uint32_t state, value; };
struct PACKED rsp_value { uint32_t state, aux, value; };

struct PACKED req_prepare { uint32_t cmd, aux, state; uint8_t data[TEMPLATE_MAX]; uint32_t len; };
struct PACKED rsp_prepare { uint32_t state, aux, value; uint8_t data[TEMPLATE_MAX]; uint32_t len; };
SIZE_IS(struct req_prepare, 0xa010);
SIZE_IS(struct rsp_prepare, 0xa010);

struct PACKED req_enroll_init {
    uint32_t cmd, aux, state;
    uint8_t user[NAME_MAX_LEN];
    uint32_t value1, value2;
    char path[PATH_MAX_LEN];
};
SIZE_IS(struct req_enroll_init, 0x178);

struct PACKED rsp_enroll_do {
    uint32_t state, aux, quality, progress, info[3];
    uint8_t image[IMAGE_MAX];
    uint32_t image_len;
    uint8_t unused[0xa004];
};
SIZE_IS(struct rsp_enroll_do, 0x47424);

struct PACKED rsp_final {
    uint32_t state, aux, second, first, value;
    uint8_t data[TEMPLATE_MAX];
    uint32_t len;
};
SIZE_IS(struct rsp_final, 0xa018);

struct PACKED req_identify_init {
    uint32_t cmd, value, state;
    uint8_t user[NAME_MAX_LEN];
    uint8_t data[IMAGE_MAX];
    uint32_t len;
    uint8_t extra[SECRET_MAX];
    uint32_t extra_len;
    uint8_t token[TOKEN_SIZE];
    char path[PATH_MAX_LEN];
};
SIZE_IS(struct req_identify_init, 0x3d9bd);

struct PACKED rsp_identify_init { uint32_t state, aux, value; uint8_t data[400]; uint32_t len; };
SIZE_IS(struct rsp_identify_init, 0x1a0);

struct PACKED rsp_identify_do {
    uint32_t state, aux, second, first, pair[2];
    uint8_t unused1[0x20];
    uint8_t image[IMAGE_MAX];
    uint32_t image_len;
    uint8_t unused2[0xa004];
    uint8_t token[TOKEN_SIZE];
    uint32_t has_token;
};
SIZE_IS(struct rsp_identify_do, 0x47489);

struct PACKED req_set_password {
    uint32_t cmd, aux, state;
    char user[NAME_MAX_LEN];
    uint8_t secret[SECRET_MAX];
    uint32_t len;
};
SIZE_IS(struct req_set_password, 0x510);

struct PACKED req_verify_password {
    uint32_t cmd, aux, state;
    char user[NAME_MAX_LEN];
    uint8_t stored[SECRET_MAX];
    uint32_t stored_len;
    uint8_t secret[SECRET_MAX];
    uint32_t len;
};
SIZE_IS(struct req_verify_password, 0x914);

struct PACKED rsp_secret { uint32_t state, aux; uint8_t data[SECRET_MAX]; uint32_t len; };
SIZE_IS(struct rsp_secret, 0x40c);

struct PACKED req_control {
    uint32_t cmd, aux, op;
    char user[NAME_MAX_LEN];
    uint8_t data[CONTROL_MAX];
    uint32_t len;
};
struct PACKED rsp_control { uint32_t op, aux, value; uint8_t data[CONTROL_MAX]; uint32_t len; };
SIZE_IS(struct req_control, 0xfa110);
SIZE_IS(struct rsp_control, 0xfa010);

struct PACKED req_hat {
    uint32_t cmd;
    uint8_t token[TOKEN_SIZE];
    uint32_t state;
    uint8_t data[SECRET_MAX];
    uint32_t len;
};
SIZE_IS(struct req_hat, 0x451);

struct PACKED req_migrate {
    uint32_t cmd;
    char path[PATH_MAX_LEN];
    uint32_t state;
    uint8_t data[IMAGE_MAX];
    uint32_t len, value;
    uint8_t user[NAME_MAX_LEN];
};
struct PACKED rsp_migrate { uint32_t state, aux; uint8_t data[IMAGE_MAX]; uint32_t len; };
SIZE_IS(struct req_migrate, 0x3d574);
SIZE_IS(struct rsp_migrate, 0x3d40c);

_Static_assert(sizeof(struct req_control) <= BUFFER_SIZE && sizeof(struct rsp_control) <= BUFFER_SIZE, "buffers");

/* ---- Shared with the callers ---- */

/* Result of BAuth_Enroll_Final and BAuth_Identify_Final */
struct bauth_result {
    uint32_t first, second;
    uint8_t data[TEMPLATE_MAX];
    uint32_t len;
};
SIZE_IS(struct bauth_result, 0xa00c);

struct bauth_context {
    uint32_t device;
    mcUuid_t driver, ta;
    mcSessionHandle_t session;
};
SIZE_IS(struct bauth_context, 0x2c);

API bool device_open(const struct bauth_context *c);
API bool device_close(const struct bauth_context *c);
API bool tlc_open(struct bauth_context *c, struct control_block **tci);
API bool tlc_close(struct bauth_context *c, struct control_block **tci);
API int tlc_communicate(mcSessionHandle_t *session);
API bool isDtaVerHigher(const struct bauth_context *c, void *version, uint32_t *len);
API int BAuth_Open(void);
API int BAuth_Close(void);
API int BAuth_SessionOpen(int sensor);
API int BAuth_SessionClose(void);
API int BAuth_Mutex_Ctl(int lock);
API int BAuth_Try_Mutex_Ctl(void);
API int BAuth_Get_Ta_Version(void *version, uint32_t *len);
API int BAuth_GetK_From_KM(void);
API int BAuth_Decap_Key(void);
API int bAuthGetMode(uint8_t *mode);
API int bAuthSetPA(void);
API int BAuth_Prepare(uint32_t *state, const void *data, uint32_t len, void *out, uint32_t *out_len, uint32_t *value);
API int BAuth_Enroll_Init(uint32_t *state, const void *user, uint32_t user_len, uint32_t value1, uint32_t *value,
                          uint32_t value2, const char *path);
API int BAuth_Enroll_Do(uint32_t *state, void *image, uint32_t *image_len, uint32_t info[3], uint32_t *progress,
                        uint32_t *quality);
API int BAuth_Enroll_Final(uint32_t *state, struct bauth_result *result, uint32_t *value);
API int BAuth_Identify_Init(uint32_t *state, const void *user, uint32_t user_len, const void *data, uint32_t len,
                            const void *extra, uint32_t extra_len, uint32_t *value, void *out, uint32_t *out_len,
                            const void *token, const char *path);
API int BAuth_Identify_Do(uint32_t *state, uint32_t pair[2], uint32_t *first, void *image, uint32_t *image_len,
                          uint32_t *second, void *token);
API int BAuth_Identify_Final(uint32_t *state, struct bauth_result *result, uint32_t *value);
API int BAuth_Set_Password(uint32_t *state, const char *user, const void *secret, uint32_t len, void *out,
                           uint32_t *out_len);
API int BAuth_Verify_Password(uint32_t *state, const char *user, const void *secret, uint32_t len, const void *stored,
                              uint32_t stored_len);
API int BAuth_Cancel(uint32_t *state);
API int BAuth_Type_Check(uint32_t *type);
API int BAuth_Control_OP(uint32_t *op, void *user, const void *data, uint32_t len, void *out, uint32_t *out_len);
API int BAuth_Hat_OP(uint32_t *state, const void *token, const void *data, uint32_t len, void *out, uint32_t *out_len);
API int BAuth_Template_Migration(uint32_t *state, const void *user, uint32_t user_len, const char *path,
                                 const void *data, uint32_t len, void *out, uint32_t *out_len, uint32_t value);

/* ---- State ---- */

struct shared_buffer {
    void *mem;
    uint64_t ta_addr; /* where the TA sees it; 0 while it is not mapped */
    mcBulkMap_t map;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct bauth_context ctx;
static mcSessionHandle_t driver_session;
static struct control_block *driver_tci, *ta_tci;
static struct shared_buffer req_buf, rsp_buf;
static bool session_open, keep_session;
static int sensor_type;

static uint32_t get(const uint32_t *p) { return p ? *p : 0; }
static void put(uint32_t *p, uint32_t v) { if (p) *p = v; }

/* ---- Version of the trusted application ----
 * A TA file contains //SEC_TA_VERSION:a.b.c.d// somewhere. Besides the one in the vendor partition there can be a
 * downloaded one. It is used only if it is an update of the same a.b, that is if its c.d is higher. */

#define DOWNLOADED_TA "/data/vendor/biometrics/ta/dta"
#define VERSION_MAX 20u

struct version { char text[VERSION_MAX + 1]; uint32_t len; };

/* Finds the first version in a file. The marker is matched without going back, so "///SEC_TA_VERSION:" is not one. */
static bool read_version(int fd, struct version *v) {
    static const char marker[] = "//SEC_TA_VERSION:";
    char *chunk = malloc(0x2800);
    char text[VERSION_MAX + 2]; /* and the two slashes behind it */
    size_t matched = 0, slashes = 0, len = 0;
    bool found = false;
    ssize_t n;

    while (chunk && !found && (n = read(fd, chunk, 0x2800)) > 0) {
        for (ssize_t i = 0; i < n && !found; i++) {
            char ch = chunk[i];
            if (matched < sizeof marker - 1) {
                matched = ch == marker[matched] ? matched + 1 : 0;
                continue;
            }
            if (len == sizeof text) goto out; /* too long for a version */
            text[len++] = ch;
            slashes = ch == '/' ? slashes + 1 : 0;
            found = slashes == 2;
        }
    }
out:
    free(chunk);
    if (!found || len == 2) return false;
    v->len = (uint32_t)len - 2;
    memcpy(v->text, text, v->len);
    v->text[v->len] = 0;
    return true;
}

static bool file_version(const char *path, struct version *v) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = read_version(fd, v);
    close(fd);
    if (!ok) LOGI("no version in %s", path);
    return ok;
}

static bool vendor_version(const struct bauth_context *c, struct version *v) {
    char path[sizeof "/vendor/app/mcRegistry/.tlbin" + 2 * sizeof c->ta.value];
    int n = snprintf(path, sizeof path, "/vendor/app/mcRegistry/");
    for (size_t i = 0; i < sizeof c->ta.value; i++) n += snprintf(path + n, sizeof path - n, "%02x", c->ta.value[i]);
    snprintf(path + n, sizeof path - n, ".tlbin");
    return file_version(path, v);
}

static void parse_version(const struct version *v, int part[4]) {
    struct version copy = *v;
    char *rest = NULL, *s = strtok_r(copy.text, ".", &rest);
    for (int i = 0; i < 4; i++) {
        part[i] = s ? atoi(s) : 0;
        if (s) s = strtok_r(NULL, ".", &rest);
    }
}

static void give_version(const struct version *v, void *text, uint32_t *len) {
    if (!text || !len) return;
    memcpy(text, v->text, v->len);
    *len = v->len;
}

/* True if the downloaded TA is to be used. Also returns the version of the TA that will be used, without a final 0. */
bool isDtaVerHigher(const struct bauth_context *c, void *version, uint32_t *len) {
    struct version vendor, loaded;
    int a[4], b[4];
    if (!vendor_version(c, &vendor)) return false;
    give_version(&vendor, version, len);
    if (!file_version(DOWNLOADED_TA, &loaded)) return false;
    parse_version(&vendor, a);
    parse_version(&loaded, b);
    LOGI("trusted application: vendor %s, downloaded %s", vendor.text, loaded.text);
    if (a[0] != b[0] || a[1] != b[1]) return false;
    if (a[2] != b[2] ? a[2] > b[2] : a[3] >= b[3]) return false;
    give_version(&loaded, version, len);
    return true;
}

/* ---- Sessions ---- */

static bool ok(const char *what, mcResult_t r) {
    if (r != MC_DRV_OK) LOGE("%s: error 0x%x", what, r);
    return r == MC_DRV_OK;
}

bool device_open(const struct bauth_context *c) { return ok("open device", mcOpenDevice(c->device)); }
bool device_close(const struct bauth_context *c) { return ok("close device", mcCloseDevice(c->device)); }

static bool open_downloaded_ta(struct bauth_context *c, struct control_block *tci) {
    struct stat st;
    void *ta = NULL;
    bool done = false;
    int fd = open(DOWNLOADED_TA, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    if (!fstat(fd, &st) && st.st_size > 0 && st.st_size <= INT32_MAX) ta = malloc((size_t)st.st_size);
    if (ta && read(fd, ta, (size_t)st.st_size) == (ssize_t)st.st_size)
        done = ok("open downloaded TA", mcOpenTrustlet(&c->session, MC_SPID_SYSTEM, ta, (uint32_t)st.st_size,
                                                       (uint8_t *)tci, sizeof *tci));
    else
        LOGE("cannot read %s", DOWNLOADED_TA);
    close(fd);
    free(ta);
    return done;
}

static bool new_control_block(uint32_t device, struct control_block **tci) {
    uint8_t *mem = NULL;
    if (!ok("control block", mcMallocWsm(device, 0, sizeof **tci, &mem, 0))) return false;
    *tci = (struct control_block *)mem;
    return true;
}

/* After a failure the caller has to use tlc_close for the parts that are open. */
bool tlc_open(struct bauth_context *c, struct control_block **tci) {
    if (!device_open(c)) return false;
    if (!new_control_block(c->device, &driver_tci) || !new_control_block(c->device, tci)) return false;
    driver_session = (mcSessionHandle_t){0};
    c->session = (mcSessionHandle_t){.deviceId = c->device};
    if (!ok("open driver session", mcOpenSession(&driver_session, &c->driver, (uint8_t *)driver_tci, sizeof **tci)))
        return false;
    if (isDtaVerHigher(c, NULL, NULL)) return open_downloaded_ta(c, *tci);
    return ok("open TA session", mcOpenSession(&c->session, &c->ta, (uint8_t *)*tci, sizeof **tci));
}

bool tlc_close(struct bauth_context *c, struct control_block **tci) {
    bool good = ok("close driver session", mcCloseSession(&driver_session));
    good &= ok("close TA session", mcCloseSession(&c->session));
    good &= ok("free TA control block", mcFreeWsm(c->device, (uint8_t *)*tci));
    good &= ok("free driver control block", mcFreeWsm(c->device, (uint8_t *)driver_tci));
    good &= device_close(c);
    *tci = driver_tci = NULL;
    driver_session = c->session = (mcSessionHandle_t){0};
    return good;
}

/* Hands the control block to the TA and waits, without a time limit, until it has answered. */
int tlc_communicate(mcSessionHandle_t *session) {
    mcResult_t r = mcNotify(session);
    if (!ok("notify", r)) return (int)r;
    r = mcWaitNotification(session, MC_INFINITE_TIMEOUT);
    if (ok("wait", r)) return BAUTH_OK;
    int32_t exit_code = 0;
    mcGetSessionErrorCode(session, &exit_code);
    LOGE("exit code of the session: %d", exit_code);
    if (r == MC_DRV_INFO_NOTIFICATION && sensor_type == 8 && exit_code == -5) return BAUTH_TA_CRASHED;
    return (int)r;
}

static bool buffer_open(struct shared_buffer *b) {
    if (b->mem) return true;
    b->mem = calloc(1, BUFFER_SIZE);
    if (!b->mem) return false;
    if (!ok("map buffer", mcMap(&ctx.session, b->mem, BUFFER_SIZE, &b->map))) {
        free(b->mem);
        b->mem = NULL;
        return false;
    }
    b->ta_addr = b->map.sVirtualAddr;
    return true;
}

static bool buffer_close(struct shared_buffer *b) {
    if (b->ta_addr && !ok("unmap buffer", mcUnmap(&ctx.session, b->mem, &b->map))) return false;
    b->ta_addr = 0;
    free(b->mem);
    b->mem = NULL;
    return true;
}

static int session_close_locked(void) {
    if (keep_session) {
        LOGI("session is kept open");
        return BAUTH_SESSION_KEPT;
    }
    /* A buffer that is still mapped must not be freed: then everything stays open and the caller can try again. */
    if (!buffer_close(&req_buf) || !buffer_close(&rsp_buf)) return BAUTH_NO_SESSION;
    if (!session_open) return BAUTH_OK;
    session_open = false;
    return tlc_close(&ctx, &ta_tci) ? BAUTH_OK : BAUTH_NO_SESSION;
}

/* Sensor types and the last byte of the matching TA's identifier */
static uint8_t ta_of_sensor(int sensor) {
    switch (sensor) {
    case 1: case 5: case 6: case 7: return 0x0e;
    case 3: case 8: return 0x2e;
    default: return 0;
    }
}

static bool connect_ta(int sensor) {
    uint8_t ta = ta_of_sensor(sensor);
    ctx.driver = (mcUuid_t){{0xff, 0xff, 0xff, 0xff, 0xd0, [15] = 0x0e}};
    if (!ta) {
        LOGE("unknown sensor type %d", sensor);
        return false;
    }
    ctx.ta = (mcUuid_t){{0xff, 0xff, 0xff, 0xff, [15] = ta}};
    sensor_type = sensor;
    if (tlc_open(&ctx, &ta_tci) && ta_tci) return true;
    tlc_close(&ctx, &ta_tci);
    return false;
}

/* Success leaves the mutex locked; BAuth_SessionClose or BAuth_Mutex_Ctl(0) unlocks it. */
int BAuth_SessionOpen(int sensor) {
    LOGI("open session, sensor type %d", sensor);
    pthread_mutex_lock(&lock);
    if (keep_session && session_open) return BAUTH_OK;
    if (session_open || connect_ta(sensor)) {
        session_open = true;
        if (buffer_open(&req_buf) && buffer_open(&rsp_buf)) return BAUTH_OK;
        session_close_locked();
    }
    pthread_mutex_unlock(&lock);
    return BAUTH_NO_SESSION;
}

/* Expects the mutex to be locked by whoever opened the session, and unlocks it in every case. */
int BAuth_SessionClose(void) {
    LOGI("close session");
    int r = session_close_locked();
    pthread_mutex_unlock(&lock);
    return r;
}

int BAuth_Mutex_Ctl(int do_lock) { return do_lock ? pthread_mutex_lock(&lock) : pthread_mutex_unlock(&lock); }
int BAuth_Try_Mutex_Ctl(void) { return pthread_mutex_trylock(&lock); }

/* ---- Commands ---- */

/* Clears the parts of the two buffers that a command uses. False if there is no session. */
static bool begin(uint32_t cmd, size_t req_size, size_t rsp_size) {
    if (!session_open || !req_buf.mem || !rsp_buf.mem) {
        LOGE("command 0x%x without a session", cmd);
        return false;
    }
    memset(req_buf.mem, 0, req_size);
    memset(rsp_buf.mem, 0, rsp_size);
    ta_tci->cmd = cmd;
    if (req_size >= sizeof cmd) memcpy(req_buf.mem, &cmd, sizeof cmd);
    return true;
}

static int transact(void) {
    ta_tci->req_addr = req_buf.ta_addr;
    ta_tci->rsp_addr = rsp_buf.ta_addr;
    return tlc_communicate(&ctx.session);
}

/* The callers get the answer's fields first and the verdict on it last. */
static int verdict(uint32_t cmd) {
    uint32_t answered = ta_tci->rsp_cmd;
    int result = ta_tci->result;
    if (answered != cmd) {
        LOGE("command 0x%x: answer is for 0x%x", cmd, answered);
        return BAUTH_BAD_RESPONSE;
    }
    if (result) LOGE("command 0x%x: result 0x%x", cmd, result);
    return result;
}

/* Copies a caller's data if there is any and it fits. */
static bool copy_in(void *to, size_t room, const void *from, size_t len) {
    if (!from || len > room) return false;
    memcpy(to, from, len);
    return true;
}

static void copy_path(char to[PATH_MAX_LEN], const char *path) {
    if (!path || !copy_in(to, PATH_MAX_LEN, path, strnlen(path, PATH_MAX_LEN + 1))) LOGI("no usable store path");
}

/* Copies an answer's data if the caller wants it and the length can be right. */
static bool copy_out(void *to, const void *from, size_t room, uint32_t len) {
    if (!to || len > room) return false;
    memcpy(to, from, len);
    return true;
}

int BAuth_Open(void) { return BAUTH_OK; }
int BAuth_Close(void) { return BAUTH_OK; }
int BAuth_GetK_From_KM(void) { return BAUTH_OK; }
int BAuth_Decap_Key(void) { return BAUTH_OK; }

/* *len is in and out: "no version" is noticed by its not having changed. */
int BAuth_Get_Ta_Version(void *version, uint32_t *len) {
    uint32_t before = get(len);
    isDtaVerHigher(&ctx, version, len);
    return get(len) == before ? BAUTH_NO_SESSION : BAUTH_OK;
}

int bAuthGetMode(uint8_t *mode) {
    if (!begin(CMD_GET_MODE, 1, 1)) return BAUTH_NO_SESSION;
    int r = transact();
    if (r) return r;
    if (mode) *mode = *(uint8_t *)rsp_buf.mem;
    return verdict(CMD_GET_MODE);
}

int bAuthSetPA(void) {
    if (!begin(CMD_SET_PA, 0, 0)) return BAUTH_NO_SESSION;
    int r = tlc_communicate(&ctx.session); /* uses no buffers */
    return r ? r : verdict(CMD_SET_PA);
}

int BAuth_Prepare(uint32_t *state, const void *data, uint32_t len, void *out, uint32_t *out_len, uint32_t *value) {
    struct req_prepare *q = req_buf.mem;
    const struct rsp_prepare *a = rsp_buf.mem;
    if (!begin(CMD_PREPARE, sizeof *q, sizeof *a)) return BAUTH_NO_SESSION;
    q->state = get(state);
    copy_in(q->data, sizeof q->data, data, len);
    q->len = len;
    int r = transact();
    if (r) return r;
    uint32_t n = a->len;
    put(out_len, n);
    copy_out(out, a->data, sizeof a->data, n);
    put(state, a->state);
    put(value, a->value);
    return verdict(CMD_PREPARE);
}

int BAuth_Enroll_Init(uint32_t *state, const void *user, uint32_t user_len, uint32_t value1, uint32_t *value,
                      uint32_t value2, const char *path) {
    struct req_enroll_init *q = req_buf.mem;
    const struct rsp_value *a = rsp_buf.mem;
    if (!begin(CMD_ENROLL_INIT, sizeof *q, sizeof *a)) return BAUTH_NO_SESSION;
    q->state = get(state);
    copy_in(q->user, sizeof q->user, user, user_len);
    q->value1 = value1;
    q->value2 = value2;
    copy_path(q->path, path);
    int r = transact();
    if (r) return r;
    put(state, a->state);
    put(value, a->value);
    return verdict(CMD_ENROLL_INIT);
}

int BAuth_Enroll_Do(uint32_t *state, void *image, uint32_t *image_len, uint32_t info[3], uint32_t *progress,
                    uint32_t *quality) {
    struct req_short *q = req_buf.mem;
    const struct rsp_enroll_do *a = rsp_buf.mem;
    if (!begin(CMD_ENROLL_DO, sizeof *q, sizeof *a)) return BAUTH_NO_SESSION;
    q->state = get(state);
    int r = transact();
    if (r) return r;
    uint32_t n = a->image_len;
    put(image_len, n);
    copy_out(image, a->image, sizeof a->image, n);
    put(state, a->state);
    put(progress, a->progress);
    put(quality, a->quality);
    if (info) { /* the last two are swapped */
        info[0] = a->info[0];
        info[1] = a->info[2];
        info[2] = a->info[1];
    }
    return verdict(CMD_ENROLL_DO);
}

static int final(uint32_t cmd, uint32_t *state, struct bauth_result *result, uint32_t *value) {
    struct req_short *q = req_buf.mem;
    const struct rsp_final *a = rsp_buf.mem;
    if (!begin(cmd, sizeof *q, sizeof *a)) return BAUTH_NO_SESSION;
    q->state = get(state);
    int r = transact();
    if (r) return r;
    if (result) {
        uint32_t n = a->len;
        result->len = n;
        copy_out(result->data, a->data, sizeof a->data, n);
        result->first = a->first;
        result->second = a->second;
    }
    put(state, a->state);
    put(value, a->value);
    return verdict(cmd);
}

int BAuth_Enroll_Final(uint32_t *state, struct bauth_result *result, uint32_t *value) {
    return final(CMD_ENROLL_FINAL, state, result, value);
}
int BAuth_Identify_Final(uint32_t *state, struct bauth_result *result, uint32_t *value) {
    return final(CMD_IDENTIFY_FINAL, state, result, value);
}

int BAuth_Identify_Init(uint32_t *state, const void *user, uint32_t user_len, const void *data, uint32_t len,
                        const void *extra, uint32_t extra_len, uint32_t *value, void *out, uint32_t *out_len,
                        const void *token, const char *path) {
    struct req_identify_init *q = req_buf.mem;
    const struct rsp_identify_init *a = rsp_buf.mem;
    if (!begin(CMD_IDENTIFY_INIT, sizeof *q, sizeof *a)) return BAUTH_NO_SESSION;
    q->state = get(state);
    q->value = get(value);
    copy_in(q->user, sizeof q->user, user, user_len);
    /* Here a length that does not fit is sent as 0, but one without data is sent as it is. */
    q->len = len <= sizeof q->data ? len : 0;
    copy_in(q->data, sizeof q->data, data, len);
    q->extra_len = extra_len <= sizeof q->extra ? extra_len : 0;
    copy_in(q->extra, sizeof q->extra, extra, extra_len);
    copy_in(q->token, sizeof q->token, token, TOKEN_SIZE);
    copy_path(q->path, path);
    int r = transact();
    if (r) return r;
    put(state, a->state);
    put(value, a->value);
    uint32_t n = a->len;
    if (n >= sizeof a->data) n = 0;
    put(out_len, n);
    copy_out(out, a->data, sizeof a->data, n);
    return verdict(CMD_IDENTIFY_INIT);
}

int BAuth_Identify_Do(uint32_t *state, uint32_t pair[2], uint32_t *first, void *image, uint32_t *image_len,
                      uint32_t *second, void *token) {
    struct req_short *q = req_buf.mem;
    const struct rsp_identify_do *a = rsp_buf.mem;
    if (!begin(CMD_IDENTIFY_DO, sizeof *q, sizeof *a)) return BAUTH_NO_SESSION;
    q->state = get(state);
    int r = transact();
    if (r) return r;
    if (image && image_len) {
        uint32_t n = a->image_len;
        *image_len = n;
        copy_out(image, a->image, sizeof a->image, n);
    }
    put(state, a->state);
    put(first, a->first);
    put(second, a->second);
    if (a->has_token == 1) copy_out(token, a->token, sizeof a->token, TOKEN_SIZE);
    if (pair) memcpy(pair, a->pair, sizeof a->pair);
    return verdict(CMD_IDENTIFY_DO);
}

int BAuth_Set_Password(uint32_t *state, const char *user, const void *secret, uint32_t len, void *out,
                       uint32_t *out_len) {
    struct req_set_password *q = req_buf.mem;
    struct rsp_secret *a = rsp_buf.mem;
    if (!begin(CMD_SET_PASSWORD, sizeof *q, sizeof *a)) return BAUTH_NO_SESSION;
    q->state = get(state);
    if (user) copy_in(q->user, sizeof q->user, user, strnlen(user, sizeof q->user));
    if (copy_in(q->secret, sizeof q->secret, secret, len)) q->len = len;
    int r = transact();
    if (r) return r;
    put(state, a->state);
    uint32_t n = a->len;
    if (n && copy_out(out, a->data, sizeof a->data, n)) put(out_len, n);
    r = verdict(CMD_SET_PASSWORD);
    if (r) return r;
    memset(q, 0, sizeof *q);
    memset(a, 0, sizeof *a);
    return BAUTH_OK;
}

int BAuth_Verify_Password(uint32_t *state, const char *user, const void *secret, uint32_t len, const void *stored,
                          uint32_t stored_len) {
    struct req_verify_password *q = req_buf.mem;
    struct rsp_state *a = rsp_buf.mem;
    if (!begin(CMD_VERIFY_PASSWORD, sizeof *q, sizeof *a)) return BAUTH_NO_SESSION;
    q->state = get(state);
    if (user) copy_in(q->user, sizeof q->user, user, strnlen(user, sizeof q->user));
    if (copy_in(q->secret, sizeof q->secret, secret, len)) q->len = len;
    if (copy_in(q->stored, sizeof q->stored, stored, stored_len)) q->stored_len = stored_len;
    int r = transact();
    if (r) return r;
    put(state, a->state);
    r = verdict(CMD_VERIFY_PASSWORD);
    if (r) return r;
    memset(q, 0, sizeof *q);
    memset(a, 0, sizeof *a);
    return BAUTH_OK;
}

int BAuth_Cancel(uint32_t *state) {
    struct req_state *q = req_buf.mem;
    const struct rsp_state *a = rsp_buf.mem;
    if (!begin(CMD_CANCEL, sizeof *q, sizeof *a)) return BAUTH_NO_SESSION;
    q->state = get(state);
    int r = transact();
    if (r) return r;
    put(state, a->state);
    return verdict(CMD_CANCEL);
}

int BAuth_Type_Check(uint32_t *type) {
    struct req_state *q = req_buf.mem;
    const struct rsp_state *a = rsp_buf.mem;
    if (!begin(CMD_TYPE_CHECK, sizeof *q, sizeof *a)) return BAUTH_NO_SESSION;
    q->state = get(type);
    int r = transact();
    if (r) return r;
    put(type, a->value);
    return verdict(CMD_TYPE_CHECK);
}

/* Everything else the TA can do. *op is in and out, and so is *out_len for some operations. */
int BAuth_Control_OP(uint32_t *op, void *user, const void *data, uint32_t len, void *out, uint32_t *out_len) {
    struct req_control *q = req_buf.mem;
    struct rsp_control *a = rsp_buf.mem;
    const uint32_t asked = get(op);

    /* Operations that end here */
    if (keep_session && asked == OP_CLEANUP) {
        put(op, 0);
        put(out_len, 0);
        return BAUTH_SESSION_KEPT;
    }
    if (asked == OP_IGNORED_FIRST || asked == OP_IGNORED_LAST) return BAUTH_OK;
    if (asked == OP_KEEP_SESSION) {
        keep_session = len == 1;
        LOGI("keep session: %d", keep_session);
    }
    if (asked == OP_KEEP_SESSION || asked == OP_SKIPPED) {
        put(op, 0);
        return BAUTH_OK;
    }

    if (!begin(CMD_CONTROL, sizeof *q, sizeof *a)) return BAUTH_NO_SESSION;
    q->op = asked;
    if (user) copy_in(q->user, sizeof q->user, user, strnlen(user, sizeof q->user));
    q->len = len;
    copy_in(q->data, sizeof q->data, data, len);
    a->len = get(out_len); /* the TA finds the room for its answer in the answer */
    switch (asked) {
    case OP_SEND_BYTE:
        if (out) a->data[0] = *(const uint8_t *)out;
        break;
    case OP_AUX_FROM_OUT_LEN:
        q->aux = get(out_len);
        break;
    case OP_AUX_FROM_IN_LEN:
        q->aux = len;
        break;
    case OP_IMAGE:
        q->aux = get(out_len);
        a->len = IMAGE_MAX;
        break;
    case OP_SHORT_DATA:
        q->aux = get(out_len);
        a->len = 400;
        break;
    }

    int r = transact();
    if (r) return r;
    uint32_t n = a->len;
    /* A length that cannot be right does not reach the caller, except for -1. */
    if (!out || (out_len && copy_out(out, a->data, sizeof a->data, n)) || n == UINT32_MAX) put(out_len, n);
    put(op, a->op);
    if (asked == OP_VALUE_TO_NAME && user) memcpy(user, &a->value, sizeof a->value);
    if (get(op) == OP_RETURNS_VALUE) put(out_len, a->value);
    return verdict(CMD_CONTROL);
}

int BAuth_Hat_OP(uint32_t *state, const void *token, const void *data, uint32_t len, void *out, uint32_t *out_len) {
    struct req_hat *q = req_buf.mem;
    struct rsp_secret *a = rsp_buf.mem;
    if (!begin(CMD_HAT, sizeof *q, sizeof *a)) return BAUTH_NO_SESSION;
    q->state = get(state);
    copy_in(q->token, sizeof q->token, token, TOKEN_SIZE);
    copy_in(q->data, sizeof q->data, data, len);
    q->len = len;
    int r = transact();
    if (r) return r;
    uint32_t n = a->len;
    if (copy_out(out, a->data, sizeof a->data, n)) put(out_len, n);
    put(state, a->state);
    r = verdict(CMD_HAT);
    if (r) return r;
    memset(q, 0, sizeof *q);
    memset(a, 0, sizeof *a);
    return BAUTH_OK;
}

int BAuth_Template_Migration(uint32_t *state, const void *user, uint32_t user_len, const char *path, const void *data,
                             uint32_t len, void *out, uint32_t *out_len, uint32_t value) {
    struct req_migrate *q = req_buf.mem;
    struct rsp_migrate *a = rsp_buf.mem;
    if (!begin(CMD_MIGRATE, sizeof *q, sizeof *a)) return BAUTH_NO_SESSION;
    q->state = get(state);
    copy_path(q->path, path);
    copy_in(q->data, sizeof q->data, data, len);
    q->len = len;
    q->value = value;
    copy_in(q->user, sizeof q->user, user, user_len);
    int r = transact();
    if (r) return r;
    uint32_t n = a->len;
    if (copy_out(out, a->data, sizeof a->data, n)) put(out_len, n);
    put(state, a->state);
    r = verdict(CMD_MIGRATE);
    if (r) return r;
    memset(q, 0, sizeof *q);
    memset(a, 0, sizeof *a);
    return BAUTH_OK;
}
