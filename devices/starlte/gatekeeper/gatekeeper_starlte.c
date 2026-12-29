// SPDX-License-Identifier: Apache-2.0
/*
 * Gatekeeper HAL module for the Galaxy S9 (Exynos 9810).
 *
 * Passwords are checked by the gatekeeper trusted application (TA) in the
 * phone's secure world. This module carries the requests to it: one 80-byte
 * control block (struct tci) and one shared buffer cut into 1 KiB slots.
 * The TA counts failures per user in its own memory and hands out a 108-byte
 * record, which this side has to store in two copies in EFS and pass back.
 */
#define LOG_TAG "gatekeeper-floss"
#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <hardware/gatekeeper.h>
#include <hardware/hardware.h>

#include "MobiCoreDriverApi.h"

#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#define TA_PATH "/vendor/app/mcRegistry/08130000000000000000000000000000.tlbin"
#define TA_SPID 0xfffffffdu

#define SLOT 0x400u
#define HANDLE_LEN 58u /* password handle made by the TA */
#define TOKEN_LEN 69u  /* hw_auth_token_t */
#define PASSWORD_MAX 100u
#define RECORD_LEN 108u /* sealed failure record */

enum { CMD_ENROLL = 1, CMD_VERIFY = 2 };

/* Control block shared with the TA. Buffers are secure-world addresses. */
struct tci {
    uint32_t command;
    uint32_t result;
    uint32_t reserved[2];
    uint32_t uid;
    union {
        struct {
            uint32_t old_handle, old_handle_len;
            uint32_t old_password, old_password_len;
            uint32_t password, password_len;
            uint32_t pad;
            uint64_t now_ms;
            uint32_t handle, handle_len;
            uint32_t retry_ms;
            uint32_t record;
        } __attribute__((packed)) enroll;
        struct {
            uint32_t pad;
            uint64_t challenge;
            uint32_t handle, handle_len;
            uint32_t password, password_len;
            uint64_t now_ms;
            uint32_t token, token_len;
            uint32_t retry_ms;
            uint8_t reenroll, pad2[3];
            uint32_t record;
        } __attribute__((packed)) verify;
    };
} __attribute__((packed));
_Static_assert(offsetof(struct tci, enroll.now_ms) == 48, "tci");
_Static_assert(offsetof(struct tci, enroll.record) == 68, "tci");
_Static_assert(offsetof(struct tci, verify.challenge) == 24, "tci");
_Static_assert(offsetof(struct tci, verify.now_ms) == 48, "tci");
_Static_assert(offsetof(struct tci, verify.record) == 72, "tci");
#define TCI_LEN 80u

struct session {
    mcSessionHandle_t handle;
    union { struct tci t; uint8_t raw[TCI_LEN]; } *tci;
    uint8_t *shared;
    uint32_t shared_len;
    mcBulkMap_t map;
    bool device, open, mapped;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0 || ts.tv_sec < 0) return 0;
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void wipe(void *p, size_t n) {
    memset(p, 0, n);
    __asm__ __volatile__("" : : "r"(p) : "memory");
}

static uint8_t *load_ta(uint32_t *len) {
    uint8_t *buf = NULL;
    struct stat st;
    int fd = open(TA_PATH, O_RDONLY | O_CLOEXEC);
    if (fd >= 0 && fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size < (16 << 20) &&
        (buf = malloc((size_t)st.st_size)) != NULL) {
        size_t have = 0;
        while (have < (size_t)st.st_size) {
            ssize_t n = TEMP_FAILURE_RETRY(read(fd, buf + have, (size_t)st.st_size - have));
            if (n <= 0) break;
            have += (size_t)n;
        }
        if (have != (size_t)st.st_size) {
            free(buf);
            buf = NULL;
        }
        *len = (uint32_t)have;
    }
    if (fd >= 0) close(fd);
    if (!buf) ALOGE("cannot read %s: %s", TA_PATH, strerror(errno));
    return buf;
}

static void session_close(struct session *s) {
    if (s->shared) wipe(s->shared, s->shared_len);
    if (s->mapped && mcUnmap(&s->handle, s->shared, &s->map) != MC_DRV_OK) ALOGE("mcUnmap failed");
    if (s->open && mcCloseSession(&s->handle) != MC_DRV_OK) ALOGE("mcCloseSession failed");
    if (s->device && mcCloseDevice(MC_DEVICE_ID_DEFAULT) != MC_DRV_OK) ALOGE("mcCloseDevice failed");
    free(s->tci);
    free(s->shared);
}

static bool session_open(struct session *s, uint32_t shared_len) {
    memset(s, 0, sizeof(*s));
    s->shared_len = shared_len;
    s->tci = calloc(1, sizeof(*s->tci));
    s->shared = calloc(1, shared_len);
    if (!s->tci || !s->shared) return false;

    mcResult_t r = mcOpenDevice(MC_DEVICE_ID_DEFAULT);
    if (r != MC_DRV_OK) {
        ALOGE("mcOpenDevice: 0x%x", r);
        return false;
    }
    s->device = true;

    uint32_t len = 0;
    uint8_t *ta = load_ta(&len);
    if (!ta) return false;
    r = mcOpenTrustlet(&s->handle, TA_SPID, ta, len, s->tci->raw, TCI_LEN);
    free(ta);
    if (r != MC_DRV_OK) {
        ALOGE("mcOpenTrustlet: 0x%x", r);
        return false;
    }
    s->open = true;

    r = mcMap(&s->handle, s->shared, shared_len, &s->map);
    if (r != MC_DRV_OK) {
        ALOGE("mcMap: 0x%x", r);
        return false;
    }
    s->mapped = true;
    return true;
}

static uint32_t slot_addr(const struct session *s, unsigned slot) {
    return (uint32_t)(uintptr_t)s->map.sVirtualAddr + slot * SLOT;
}

static bool session_call(struct session *s) {
    mcResult_t r = mcNotify(&s->handle);
    if (r == MC_DRV_OK) r = mcWaitNotification(&s->handle, MC_INFINITE_TIMEOUT);
    if (r != MC_DRV_OK) ALOGE("TA call: 0x%x", r);
    return r == MC_DRV_OK;
}

/* The two copies of a user's failure record. */
static void record_path(char *path, size_t n, const char *kind, uint32_t uid) {
    /* /efs is a link to /mnt/vendor/efs on some systems, absent on others. */
    static const char *dir;
    if (!dir) {
        dir = "/efs/TEE";
        if (mkdir(dir, 0700) != 0 && errno != EEXIST) dir = "/mnt/vendor/efs/TEE";
    }
    snprintf(path, n, "%s/gk_context_%s%x", dir, kind, uid);
}

static const char *const record_kinds[2] = {"", "sub_"};

static bool record_write(uint32_t uid, const uint8_t *record) {
    for (int i = 0; i < 2; i++) {
        char path[100];
        record_path(path, sizeof(path), record_kinds[i], uid);
        /* In place, not through a temporary file: EFS is nearly full on some
         * phones, and the second copy covers an interrupted write. */
        int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
        bool ok = fd >= 0 && TEMP_FAILURE_RETRY(write(fd, record, RECORD_LEN)) == (ssize_t)RECORD_LEN &&
                  fsync(fd) == 0;
        if (!ok) ALOGE("cannot write %s: %s", path, strerror(errno));
        if (fd >= 0) close(fd);
        if (!ok) return false;
    }
    return true;
}

/* A missing copy stays zero; the TA decides what that means. */
static bool record_read(uint32_t uid, uint8_t *both) {
    for (int i = 0; i < 2; i++) {
        char path[100];
        record_path(path, sizeof(path), record_kinds[i], uid);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            ALOGE("cannot open %s: %s", path, strerror(errno));
            continue;
        }
        ssize_t n = TEMP_FAILURE_RETRY(read(fd, both + (size_t)i * RECORD_LEN, RECORD_LEN));
        close(fd);
        if (n < 0) return false;
    }
    return true;
}

static int failure(uint32_t retry_ms) {
    return retry_ms ? (int)retry_ms : -1;
}

static int gk_enroll(const struct gatekeeper_device *dev, uint32_t uid,
                     const uint8_t *old_handle, uint32_t old_handle_len,
                     const uint8_t *old_password, uint32_t old_password_len,
                     const uint8_t *password, uint32_t password_len,
                     uint8_t **out_handle, uint32_t *out_handle_len) {
    if (!dev || !password || !password_len || !out_handle || !out_handle_len) return -1;
    /* A trusted enrolment needs all four of these; otherwise it is a new one. */
    if (!old_handle || !old_handle_len || !old_password || !old_password_len) {
        old_handle_len = 0;
        old_password_len = 0;
    }
    if (password_len > PASSWORD_MAX || old_handle_len > HANDLE_LEN || old_password_len > PASSWORD_MAX)
        return -1;
    *out_handle = NULL;
    *out_handle_len = 0;

    /* slots: old handle, record, old password, new password, new handle */
    enum { OLD_HANDLE, RECORD, OLD_PASSWORD, PASSWORD, HANDLE, SLOTS };
    int ret = -1;
    struct session s;
    pthread_mutex_lock(&lock);
    if (session_open(&s, SLOTS * SLOT)) {
        if (old_handle_len) {
            memcpy(s.shared + OLD_HANDLE * SLOT, old_handle, old_handle_len);
            memcpy(s.shared + OLD_PASSWORD * SLOT, old_password, old_password_len);
        }
        memcpy(s.shared + PASSWORD * SLOT, password, password_len);
        struct tci *t = &s.tci->t;
        t->command = CMD_ENROLL;
        t->uid = uid;
        t->enroll.old_handle = slot_addr(&s, OLD_HANDLE);
        t->enroll.old_handle_len = old_handle_len;
        t->enroll.old_password = slot_addr(&s, OLD_PASSWORD);
        t->enroll.old_password_len = old_password_len;
        t->enroll.password = slot_addr(&s, PASSWORD);
        t->enroll.password_len = password_len;
        t->enroll.handle = slot_addr(&s, HANDLE);
        t->enroll.record = slot_addr(&s, RECORD);
        t->enroll.now_ms = now_ms();
        if (session_call(&s)) {
            uint32_t len = t->enroll.handle_len;
            if (t->result != 0) {
                ALOGE("enroll: TA returned 0x%x", t->result);
                ret = failure(t->enroll.retry_ms);
            } else if (len == 0 || len > SLOT) {
                ALOGE("enroll: bad handle length %u", len);
            } else if (record_write(uid, s.shared + RECORD * SLOT) && (*out_handle = malloc(len))) {
                memcpy(*out_handle, s.shared + HANDLE * SLOT, len);
                *out_handle_len = len;
                ret = 0;
            }
        }
    }
    session_close(&s);
    pthread_mutex_unlock(&lock);
    return ret;
}

static int gk_verify(const struct gatekeeper_device *dev, uint32_t uid, uint64_t challenge,
                     const uint8_t *handle, uint32_t handle_len,
                     const uint8_t *password, uint32_t password_len,
                     uint8_t **out_token, uint32_t *out_token_len, bool *reenroll) {
    if (!dev || !handle || !password || !out_token || !out_token_len || !reenroll) return -1;
    if (handle_len > HANDLE_LEN || password_len > PASSWORD_MAX) return -1;
    *out_token = NULL;
    *out_token_len = 0;

    /* slots: handle, both record copies, password, token */
    enum { HANDLE, RECORD, PASSWORD, TOKEN, SLOTS };
    int ret = -1;
    struct session s;
    pthread_mutex_lock(&lock);
    if (session_open(&s, SLOTS * SLOT) && record_read(uid, s.shared + RECORD * SLOT)) {
        memcpy(s.shared + HANDLE * SLOT, handle, handle_len);
        memcpy(s.shared + PASSWORD * SLOT, password, password_len);
        struct tci *t = &s.tci->t;
        t->command = CMD_VERIFY;
        t->uid = uid;
        t->verify.challenge = challenge;
        t->verify.handle = slot_addr(&s, HANDLE);
        t->verify.handle_len = handle_len;
        t->verify.password = slot_addr(&s, PASSWORD);
        t->verify.password_len = password_len;
        t->verify.token = slot_addr(&s, TOKEN);
        t->verify.token_len = TOKEN_LEN;
        t->verify.reenroll = *reenroll;
        t->verify.record = slot_addr(&s, RECORD);
        t->verify.now_ms = now_ms();
        if (session_call(&s)) {
            /* The record holds the failure count: store it before the
             * answer, whatever the answer is. */
            bool stored = record_write(uid, s.shared + RECORD * SLOT);
            uint32_t len = t->verify.token_len;
            if (t->result != 0) {
                ALOGE("verify: TA returned 0x%x", t->result);
                ret = failure(t->verify.retry_ms);
            } else if (!stored) {
                /* already logged; no token without a stored record */
            } else if (len == 0 || len > SLOT) {
                ALOGE("verify: bad token length %u", len);
            } else if ((*out_token = malloc(len))) {
                memcpy(*out_token, s.shared + TOKEN * SLOT, len);
                *out_token_len = len;
                *reenroll = t->verify.reenroll != 0;
                ret = 0;
            }
        }
    }
    session_close(&s);
    pthread_mutex_unlock(&lock);
    return ret;
}

static int gk_close(hw_device_t *dev) {
    free(dev);
    return 0;
}

static int gk_open(const hw_module_t *module, const char *name, hw_device_t **out) {
    if (!module || !name || !out) return -EINVAL;
    if (strcmp(name, HARDWARE_GATEKEEPER) != 0) return -EINVAL;
    gatekeeper_device_t *dev = calloc(1, sizeof(*dev));
    if (!dev) return -ENOMEM;
    dev->common.tag = HARDWARE_DEVICE_TAG;
    dev->common.version = 1;
    dev->common.module = (hw_module_t *)module;
    dev->common.close = gk_close;
    dev->enroll = gk_enroll;
    dev->verify = gk_verify;
    /* delete_user and delete_all_users are optional; the TA has no command
     * for them. */
    *out = &dev->common;
    return 0;
}

static struct hw_module_methods_t methods = {.open = gk_open};

__attribute__((visibility("default"))) struct gatekeeper_module HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = GATEKEEPER_MODULE_API_VERSION_0_1,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = GATEKEEPER_HARDWARE_MODULE_ID,
        .name = "Galaxy S9 Gatekeeper HAL (free)",
        .author = "jflte-floss contributors",
        .methods = &methods,
    },
};
