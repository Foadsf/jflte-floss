/*
 * FLOSS libacdbloader for the GT-I9505 (APQ8064, msm8960 audio HAL, kernel 3.4 qdsp6).
 *
 * Sends the device audio calibration (ADM/ASM topologies, COPP audproc and volume
 * tables, AFE tables, hardware delay, voice vocproc/vocvol/vocstrm tables and
 * sidetone) to /dev/msm_acdb the way the stock loader does: an ION buffer is
 * registered with the driver, tables are written at fixed offsets in it, and the
 * driver is told {size, offset} per table. The tables come from floss_acdb.bin,
 * which tools/acdb_extract.py builds statically from the phone's calibration data.
 * Protocol and sequence: ../ACDB_FORMAT.md. The kernel side is the GPL
 * arch/arm/mach-msm/qdsp6v2/audio_acdb.c.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <android/log.h>

#define TAG "acdb-floss"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGD(...) __android_log_print(ANDROID_LOG_DEBUG, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)
#define EXPORT __attribute__((visibility("default")))

#define DATA_FILE "/vendor/etc/floss_acdb.bin"

/* /dev/msm_acdb ioctls (include/linux/msm_audio_acdb.h, AUDIO_IOCTL_MAGIC 'a') */
#define AIOW(nr, sz) ((1u << 30) | ((sz) << 16) | ('a' << 8) | (nr))
#define AUDIO_REGISTER_PMEM          AIOW(15, 4)
#define AUDIO_SET_VOCPROC_CAL        AIOW(100, 4)
#define AUDIO_SET_VOCPROC_STREAM_CAL AIOW(101, 4)
#define AUDIO_SET_VOCPROC_VOL_CAL    AIOW(102, 4)
#define AUDIO_SET_AUDPROC_RX_CAL     AIOW(103, 4)
#define AUDIO_SET_AUDPROC_RX_VOL_CAL AIOW(105, 4)
#define AUDIO_SET_AUDPROC_TX_CAL     AIOW(106, 4)
#define AUDIO_SET_AUDPROC_TX_VOL_CAL AIOW(108, 4)
#define AUDIO_SET_SIDETONE_CAL       AIOW(109, 4)
#define AUDIO_SET_VOICE_RX_TOPOLOGY  AIOW(111, 4)
#define AUDIO_SET_VOICE_TX_TOPOLOGY  AIOW(112, 4)
#define AUDIO_SET_ADM_RX_TOPOLOGY    AIOW(113, 4)
#define AUDIO_SET_ADM_TX_TOPOLOGY    AIOW(114, 4)
#define AUDIO_SET_ASM_TOPOLOGY       AIOW(115, 4)
#define AUDIO_SET_AFE_TX_CAL         AIOW(116, 4)
#define AUDIO_SET_AFE_RX_CAL         AIOW(117, 4)
#define AUDIO_SET_HW_DELAY_RX        AIOW(118, 8)
#define AUDIO_SET_HW_DELAY_TX        AIOW(119, 8)

/* legacy ION (drivers/gpu/ion, kernel 3.4) */
struct ion_alloc { uint32_t len, align, heap_mask, flags; int32_t handle; };
struct ion_fd { int32_t handle; int32_t fd; };
#define ION_IOC_ALLOC 0xc0144900u
#define ION_IOC_FREE  0xc0044901u
#define ION_IOC_SHARE 0xc0084904u
#define ION_AUDIO_HEAP_MASK (1u << 28)          /* ION_AUDIO_HEAP_ID 28 */

/* ION buffer layout used by the stock loader */
#define ION_SIZE        0x66000
#define OFF_VOCSTRM     0x1e000
#define OFF_AUDPROC(p)  (0x5a000 + (p) * 0x1000)
#define OFF_AUDVOL(p)   (0x61000 + (p) * 0x1000)
#define OFF_AFE(p)      (0x63000 + (p) * 0x1000)

#define APP_GENERAL     0x11130
#define RX 0
#define TX 1

enum { T_ADM_TOPO = 1, T_ASM_TOPO, T_AUDPROC, T_AUDVOL, T_AFE, T_AVSYNC, T_VOC_TOPO,
       T_DEVPAIR, T_SIDETONE, T_VOCPROC, T_VOCVOL, T_VOCSTRM, T_MAX };

struct table { uint32_t klen, n; const uint8_t *rows; };   /* row: key, u32 value index */
struct cal_block { uint32_t size, offset; };

static const uint8_t *data;
static size_t data_len;
static const uint8_t **pool;
static uint32_t npool, *pool_len;
static struct table tab[T_MAX];
static int acdb_fd = -1, ion_fd = -1, ion_handle, share_fd = -1;
static uint8_t *ion;

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* ---- data file ---------------------------------------------------------- */
static int load_data(void)
{
    int fd = open(DATA_FILE, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || st.st_size < 16) {
        LOGE("cannot open %s (errno %d)", DATA_FILE, errno);
        if (fd >= 0) close(fd);
        return -1;
    }
    data_len = st.st_size;
    void *m = mmap(NULL, data_len, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return -1;
    data = m;
    const uint8_t *p = data, *end = data + data_len;
    if (memcmp(p, "FACDB1\0\0", 8)) goto bad;
    npool = rd32(p + 8); p += 12;
    pool = calloc(npool, sizeof *pool);
    pool_len = calloc(npool, sizeof *pool_len);
    if (!pool || !pool_len) goto bad;
    for (uint32_t i = 0; i < npool; i++) {
        if (end - p < 4) goto bad;
        uint32_t l = rd32(p); p += 4;
        if ((size_t)(end - p) < l) goto bad;
        pool[i] = p; pool_len[i] = l;
        p += (l + 3) & ~3u;
    }
    if (end - p < 4) goto bad;
    uint32_t nt = rd32(p); p += 4;
    for (uint32_t t = 0; t < nt; t++) {
        if (end - p < 12) goto bad;
        uint32_t id = rd32(p), kl = rd32(p + 4), n = rd32(p + 8);
        p += 12;
        if (!kl || kl > 64 || (size_t)(end - p) / (kl + 4) < n) goto bad;
        if (id < T_MAX) tab[id] = (struct table){ kl, n, p };
        for (uint32_t i = 0; i < n; i++) if (rd32(p + i * (kl + 4) + kl) >= npool) goto bad;
        p += (size_t)n * (kl + 4);
    }
    LOGI("%s: %u values, %u tables", DATA_FILE, npool, nt);
    return 0;
bad:
    LOGE("%s is malformed", DATA_FILE);
    munmap((void *)data, data_len); data = NULL;
    free(pool); free(pool_len); pool = NULL; pool_len = NULL;
    return -1;
}

/* value for a key (words in host order), or NULL */
static const uint8_t *lookup(int id, const uint32_t *key, uint32_t *len)
{
    struct table *t = &tab[id];
    if (!t->rows || t->klen > 64) return NULL;
    uint8_t k[64];
    memcpy(k, key, t->klen);
    size_t lo = 0, hi = t->n, rl = t->klen + 4;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = memcmp(t->rows + mid * rl, k, t->klen);
        if (!c) {
            uint32_t v = rd32(t->rows + mid * rl + t->klen);
            if (len) *len = pool_len[v];
            return pool[v];
        }
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

static int lookup_u32(int id, const uint32_t *key, uint32_t *out)
{
    uint32_t l;
    const uint8_t *v = lookup(id, key, &l);
    if (!v || l != 4) return -1;
    *out = rd32(v);
    return 0;
}

/* Parameter list value: u32 n, then n x {u32 module, u32 param, u32 size, data}.
 * Writes the DSP set-param payload {module, param, u16 size (4-aligned), u16 0,
 * data, pad} into buf. Entries that do not fit are skipped and the result is the
 * outcome of the last entry, as in the stock table assembly. */
static int assemble(const uint8_t *v, uint32_t vlen, uint8_t *buf, uint32_t cap, uint32_t *out)
{
    uint32_t n = vlen >= 4 ? rd32(v) : 0, pos = 0;
    const uint8_t *p = v + 4;
    int rc = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t mod = rd32(p), par = rd32(p + 4), sz = rd32(p + 8);
        uint32_t pad = (4 - (sz & 3)) & 3, rec = 12 + sz + pad;
        if (pos + rec > cap) {
            rc = -ENOMEM;
        } else {
            uint16_t s16 = sz + pad, z = 0;
            memcpy(buf + pos, &mod, 4);
            memcpy(buf + pos + 4, &par, 4);
            memcpy(buf + pos + 8, &s16, 2);
            memcpy(buf + pos + 10, &z, 2);
            memcpy(buf + pos + 12, p + 12, sz);
            memset(buf + pos + 12 + sz, 0, pad);
            pos += rec;
            rc = 0;
        }
        p += 12 + sz;
    }
    *out = pos;
    return rc;
}

/* stock size estimate for the gain-dependent tables: size + (size & 3) + 12 */
static uint32_t stock_need(const uint8_t *v, uint32_t vlen)
{
    uint32_t n = vlen >= 4 ? rd32(v) : 0, need = 0;
    const uint8_t *p = v + 4;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t sz = rd32(p + 8);
        need += sz + (sz & 3) + 12;
        p += 12 + sz;
    }
    return need;
}

static int get_table(int id, const uint32_t *key, uint8_t *buf, uint32_t cap, uint32_t *out)
{
    uint32_t l;
    const uint8_t *v = lookup(id, key, &l);
    *out = 0;
    if (!v) return -ENOENT;
    return assemble(v, l, buf, cap, out);
}

/* stock sample-rate class of a device: 8 kHz, 16 kHz or 48 kHz */
static uint32_t dev_rate(int dev)
{
    if ((unsigned)(dev - 0x15) < 2) return 8000;
    if ((unsigned)(dev - 0x26) < 2) return 16000;
    return 48000;
}

static void send_cal(unsigned long cmd, uint32_t size, uint32_t off, const char *what)
{
    struct { int32_t len; struct cal_block b; } a = { sizeof(struct cal_block), { size, off } };
    if (ioctl(acdb_fd, cmd, &a)) LOGE("%s: ioctl errno %d", what, errno);
}

static void send_topology(unsigned long cmd, uint32_t topo, const char *what)
{
    if (topo && ioctl(acdb_fd, cmd, &topo)) LOGE("%s 0x%x: ioctl errno %d", what, topo, errno);
}

/* ---- per-path audio calibration ----------------------------------------- */
static void send_afe_cal(int dev, int path)
{
    uint32_t size = 0, off = OFF_AFE(path);
    if (dev == 8 || dev == 0xf || dev == 0xe) {
        uint32_t key[2] = { dev, 48000 };
        if (get_table(T_AFE, key, ion + off, 0x1000, &size)) {
            LOGE("afe table for device %d not found", dev);
            size = 0;
        }
    }
    send_cal(path == RX ? AUDIO_SET_AFE_RX_CAL : AUDIO_SET_AFE_TX_CAL, size, size ? off : 0, "afe cal");
}

static void send_hw_delay(int dev, int path)
{
    struct { uint32_t n; const void *info; } d = { 0, NULL };
    uint32_t key[1] = { dev }, l;
    const uint8_t *v = lookup(T_AVSYNC, key, &l);
    if (v && l >= 4 && l <= 0xcc && rd32(v) * 8 + 4 == l) { d.n = rd32(v); d.info = v + 4; }
    else LOGD("no hw delay for device %d", dev);
    if (ioctl(acdb_fd, path == RX ? AUDIO_SET_HW_DELAY_RX : AUDIO_SET_HW_DELAY_TX, &d))
        LOGD("hw delay device %d path %d: errno %d (n %u)", dev, path, errno, d.n);
}

EXPORT void acdb_loader_send_audio_cal(int dev, int capability)
{
    if (!ion) { LOGE("send_audio_cal: not initialised"); return; }
    int path;
    if (capability & 1) path = RX;
    else if (capability & 2) path = TX;
    else { LOGE("device %d is neither rx nor tx", dev); return; }
    LOGD("send_audio_cal: device %d path %d", dev, path);

    uint32_t topo = 0, k2[2] = { dev, APP_GENERAL }, k1[1] = { APP_GENERAL };
    if (!lookup_u32(T_ADM_TOPO, k2, &topo))
        send_topology(path == RX ? AUDIO_SET_ADM_RX_TOPOLOGY : AUDIO_SET_ADM_TX_TOPOLOGY, topo, "adm topology");
    if (!lookup_u32(T_ASM_TOPO, k1, &topo))
        send_topology(AUDIO_SET_ASM_TOPOLOGY, topo, "asm topology");

    uint32_t size = 0, k3[3] = { dev, dev_rate(dev), APP_GENERAL };
    if (get_table(T_AUDPROC, k3, ion + OFF_AUDPROC(path), path == RX ? 0x1000 : 0x4000, &size)) size = 0;
    send_cal(path == RX ? AUDIO_SET_AUDPROC_RX_CAL : AUDIO_SET_AUDPROC_TX_CAL, size,
             size ? OFF_AUDPROC(path) : 0, "audproc cal");

    uint32_t kv[3] = { dev, APP_GENERAL, 0 }, l;
    const uint8_t *v = lookup(T_AUDVOL, kv, &l);
    size = 0;
    if (v && stock_need(v, l) <= 0x1000 && assemble(v, l, ion + OFF_AUDVOL(path), 0x1000, &size)) size = 0;
    send_cal(path == RX ? AUDIO_SET_AUDPROC_RX_VOL_CAL : AUDIO_SET_AUDPROC_TX_VOL_CAL, size,
             size ? OFF_AUDVOL(path) : 0, "audvol cal");

    send_afe_cal(dev, path);
    send_hw_delay(dev, path);
}

/* ---- voice calibration -------------------------------------------------- */
/* networks x voice rates, with the stock block ids (in the order of the stock loader) */
static const uint32_t voice_sets[15][3] = {
    { 0x1132e, 0x11137, 0x11324 }, { 0x1132e, 0x11139, 0x11325 }, { 0x1132e, 0x11138, 0x11326 },
    { 0x1128f, 0x11137, 0x11240 }, { 0x1128f, 0x11139, 0x11241 }, { 0x1128f, 0x11138, 0x11242 },
    { 0x11134, 0x11137, 0x10021 }, { 0x11134, 0x11139, 0x10022 }, { 0x11134, 0x11138, 0x11100 },
    { 0x11135, 0x11137, 0x10023 }, { 0x11135, 0x11139, 0x10024 }, { 0x11135, 0x11138, 0x11101 },
    { 0x11136, 0x11137, 0x10025 }, { 0x11136, 0x11139, 0x10026 }, { 0x11136, 0x11138, 0x11102 },
};
#define VOCVOL_STEPS 6

/* gain-dependent vocproc volume table: u32 steps, then per step u32 size + payload */
static int get_vocvol(uint32_t tx, uint32_t rx, uint32_t net, uint32_t rate, uint8_t *buf,
                      uint32_t cap, uint32_t *out)
{
    *out = 0;
    if (cap < 4) return -ENOMEM;
    uint32_t steps = VOCVOL_STEPS, pos = 4;
    memcpy(buf, &steps, 4);
    for (uint32_t s = 0; s < steps; s++) {
        uint32_t key[5] = { tx, rx, net, rate, s }, l, w = 0;
        const uint8_t *v = lookup(T_VOCVOL, key, &l);
        if (!v) { *out = pos; return -ENOENT; }
        uint32_t hdr = pos + 4;
        if (cap < hdr || stock_need(v, l) + hdr > cap) { *out = hdr; return -ENOMEM; }
        int rc = assemble(v, l, buf + hdr, cap - hdr, &w);
        memcpy(buf + pos, &w, 4);
        pos = hdr + w;
        if (rc) { *out = pos; return rc; }
    }
    *out = pos;
    return 0;
}

EXPORT void acdb_loader_send_voice_cal(int rx, int tx)
{
    LOGD("send_voice_cal: rx %d tx %d", rx, tx);
    uint32_t pair[2] = { tx, rx };
    if (!lookup(T_DEVPAIR, pair, NULL)) { LOGE("invalid voice device pair rx %d tx %d", rx, tx); return; }
    if (!ion) { LOGE("send_voice_cal: not initialised"); return; }

    uint32_t topo, k[1] = { rx };
    if (!lookup_u32(T_VOC_TOPO, k, &topo)) send_topology(AUDIO_SET_VOICE_RX_TOPOLOGY, topo, "voice rx topology");
    k[0] = tx;
    if (!lookup_u32(T_VOC_TOPO, k, &topo)) send_topology(AUDIO_SET_VOICE_TX_TOPOLOGY, topo, "voice tx topology");

    /* sidetone: AFE data module 0x1270e param 0x1270f of the pair */
    struct { int32_t len; uint16_t enable, gain; } st = { 4, 0, 0 };
    uint32_t l;
    const uint8_t *v = lookup(T_SIDETONE, pair, &l);
    int found = 0;
    if (v && l >= 4) {
        const uint8_t *p = v + 4;
        for (uint32_t i = 0, n = rd32(v); i < n; i++) {
            uint32_t sz = rd32(p + 8);
            if (rd32(p) == 0x1270e && rd32(p + 4) == 0x1270f && sz <= 4) {
                memcpy(&st.enable, p + 12, sz > 2 ? 2 : sz);
                if (sz >= 4) memcpy(&st.gain, p + 14, 2);
                found = 1;
                break;
            }
            p += 12 + sz;
        }
    }
    if (!found) LOGE("no sidetone data for rx %d tx %d: sidetone off", rx, tx);
    if (ioctl(acdb_fd, AUDIO_SET_SIDETONE_CAL, &st)) LOGE("sidetone: ioctl errno %d", errno);

    /* vocproc tables, then the gain-dependent volume tables, packed from offset 0 */
    struct { int32_t len; struct cal_block b[15]; } cal = { sizeof cal.b, {{ 0, 0 }} };
    uint32_t off = 0;
    for (int i = 0; i < 15; i++) {
        uint32_t key[6] = { tx, rx, dev_rate(tx), dev_rate(rx), voice_sets[i][0], voice_sets[i][1] }, w;
        if (get_table(T_VOCPROC, key, ion + off + 8, 0x4000, &w)) {
            LOGE("vocproc 0x%x/0x%x: no table for rx %d tx %d", voice_sets[i][0], voice_sets[i][1], rx, tx);
            cal.b[i] = (struct cal_block){ 0, 0 };
            continue;
        }
        memcpy(ion + off, &voice_sets[i][2], 4);
        memcpy(ion + off + 4, &w, 4);
        cal.b[i] = (struct cal_block){ w + 8, off };
        off += w + 8;
    }
    if (ioctl(acdb_fd, AUDIO_SET_VOCPROC_CAL, &cal)) LOGE("vocproc cal: ioctl errno %d", errno);

    /* The stock layout: the first block is {steps, id, size0, ...}, each later block
     * {id, size0, ...} (its step count is overwritten by the id). */
    int first = 1;
    for (int i = 0; i < 15; i++) {
        uint32_t w;
        uint8_t *b = ion + off;
        if (get_vocvol(tx, rx, voice_sets[i][0], voice_sets[i][1], first ? b + 4 : b, 0x1000, &w)) {
            LOGE("vocvol 0x%x/0x%x: no table for rx %d tx %d", voice_sets[i][0], voice_sets[i][1], rx, tx);
            cal.b[i] = (struct cal_block){ 0, 0 };
            continue;
        }
        if (first) {
            memcpy(b, b + 4, 4);
            memcpy(b + 4, &voice_sets[i][2], 4);
            w += 4;
            first = 0;
        } else {
            memcpy(b, &voice_sets[i][2], 4);
        }
        cal.b[i] = (struct cal_block){ w, off };
        off += w;
    }
    if (ioctl(acdb_fd, AUDIO_SET_VOCPROC_VOL_CAL, &cal)) LOGE("vocvol cal: ioctl errno %d", errno);
    if (off > OFF_VOCSTRM) LOGE("voice cal overran its block by %u bytes", off - OFF_VOCSTRM);

    /* vocproc stream tables from 0x1e000 */
    off = OFF_VOCSTRM;
    for (int i = 0; i < 15; i++) {
        uint32_t key[2] = { voice_sets[i][0], voice_sets[i][1] }, w;
        if (get_table(T_VOCSTRM, key, ion + off + 8, 0x1000, &w)) {
            cal.b[i] = (struct cal_block){ 0, 0 };
            continue;
        }
        memcpy(ion + off, &voice_sets[i][2], 4);
        memcpy(ion + off + 4, &w, 4);
        cal.b[i] = (struct cal_block){ w + 8, off };
        off += w + 8;
    }
    if (ioctl(acdb_fd, AUDIO_SET_VOCPROC_STREAM_CAL, &cal) < 0) LOGE("vocstrm cal: ioctl errno %d", errno);

    send_afe_cal(tx, TX);
    send_afe_cal(rx, RX);
    send_hw_delay(tx, TX);
    send_hw_delay(rx, RX);
}

/* ---- init / teardown ---------------------------------------------------- */
EXPORT void acdb_loader_deallocate_ACDB(void);

EXPORT int acdb_loader_init_ACDB(void)
{
    if (ion) return 0;
    if (!data && load_data()) return -1;
    acdb_fd = open("/dev/msm_acdb", O_RDWR | O_CLOEXEC);
    if (acdb_fd < 0) { LOGE("cannot open /dev/msm_acdb (errno %d)", errno); return -1; }
    ion_fd = open("/dev/ion", O_RDONLY | O_CLOEXEC);
    if (ion_fd < 0) { LOGE("cannot open /dev/ion (errno %d)", errno); goto fail; }
    struct ion_alloc a = { ION_SIZE, 0x1000, ION_AUDIO_HEAP_MASK, 0, 0 };
    if (ioctl(ion_fd, ION_IOC_ALLOC, &a)) { LOGE("ION alloc errno %d", errno); goto fail; }
    ion_handle = a.handle;
    struct ion_fd s = { ion_handle, -1 };
    if (ioctl(ion_fd, ION_IOC_SHARE, &s)) { LOGE("ION share errno %d", errno); goto fail; }
    share_fd = s.fd;
    void *m = mmap(NULL, ION_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, share_fd, 0);
    if (m == MAP_FAILED) { LOGE("ION mmap errno %d", errno); goto fail; }
    ion = m;
    memset(ion, 0, ION_SIZE);
    if (ioctl(acdb_fd, AUDIO_REGISTER_PMEM, &share_fd) < 0) { LOGE("register buffer errno %d", errno); goto fail; }
    uint32_t topo, k[1] = { APP_GENERAL };
    if (!lookup_u32(T_ASM_TOPO, k, &topo)) send_topology(AUDIO_SET_ASM_TOPOLOGY, topo, "asm topology");
    LOGI("ACDB ready (FLOSS loader)");
    return 0;
fail:
    acdb_loader_deallocate_ACDB();
    return -1;
}

EXPORT void acdb_loader_deallocate_ACDB(void)
{
    if (ion) munmap(ion, ION_SIZE);
    ion = NULL;
    if (share_fd >= 0) close(share_fd);
    share_fd = -1;
    if (ion_fd >= 0) {
        if (ion_handle) ioctl(ion_fd, ION_IOC_FREE, &ion_handle);
        close(ion_fd);
    }
    ion_fd = -1; ion_handle = 0;
    if (acdb_fd >= 0) close(acdb_fd);
    acdb_fd = -1;
}

/* Stock exports the msm8960 HAL does not call. ANC and MBHC calibration are not
 * used on jf: the machine driver has MBHC disabled and no mixer path enables ANC. */
EXPORT int acdb_loader_get_ecrx_device(int dev) { (void)dev; return -ENOSYS; }
EXPORT int acdb_loader_get_remote_acdb_id(int dev) { return dev; }
EXPORT void acdb_loader_send_anc_cal(int dev) { (void)dev; }
EXPORT void acdb_loader_send_tabla_anc_cal(int dev) { (void)dev; }
EXPORT void send_mbhc_data(void) {}
EXPORT void send_tabla_anc_data(void) {}
