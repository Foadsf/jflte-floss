/*
 * cam_probe.c - FLOSS camera milestone M0 for GT-I9505 (jflte).
 *
 * Acts as the msm_camera v4l2 "server" in place of the proprietary
 * mm-qcamera-daemon, power-cycles the rear camera (Fujitsu M10MO ISP, "jc")
 * through the kernel's own open/close path, and reads the ISP's version
 * registers while it is powered.
 *
 * Kernel contract (GPL, android_kernel_samsung_jf lineage-18.1):
 *  - msm-jf/msm.c msm_open(): needs a process holding /dev/video100; powers
 *    the sensor in mctl_open(), then msm_send_open_server() queues an
 *    MSM_V4L2_OPEN command to the server and waits up to 10 s for
 *    MSM_CAM_V4L2_IOCTL_CTRL_CMD_DONE with a non-zero status.
 *  - msm_close() sends MSM_V4L2_CLOSE the same way, then powers down.
 *  - server/msm_cam_server.c: event type V4L2_EVENT_PRIVATE_START +
 *    MSM_CAM_RESP_V4L2, u.data[0] = queue index; payload fetched with
 *    MSM_CAM_V4L2_IOCTL_GET_EVENT_PAYLOAD.
 *  - sensors/jc_v4l2.c jc_read(): ISP register read is a 5-byte write
 *    {5, 0x01, category, byte, len} then a (len+1)-byte read; 7-bit address
 *    is the registered 0x3e >> 1 = 0x1f on i2c-4.
 *
 * Safety: the only ISP command this program issues is "read category
 * parameter". It refuses to run unless the kernel's one-per-boot firmware
 * check has already happened (sysfs version string present) and none of the
 * files that make the kernel reflash the ISP exist.
 *
 * Build: NDK armv7a API 30 with -DCONFIG_MACH_JF -DMSM_CAMERA_BIONIC
 *        -D__user= -I<kernel>/include  (see ../build.sh)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <media/msm_camera.h>

/* i2c-dev ABI (include/linux/i2c.h, i2c-dev.h) */
struct p_i2c_msg { uint16_t addr, flags, len; uint8_t *buf; };
struct p_i2c_rdwr { struct p_i2c_msg *msgs; uint32_t nmsgs; };
#define P_I2C_RDWR 0x0707
#define P_I2C_M_RD 0x0001

#define SERVER_NODE "/dev/video100"
#define JC_I2C_BUS "/dev/i2c-4"
#define JC_I2C_ADDR 0x1f
#define PAYLOAD_MAX 8192

static int g_srv = -1;
static volatile int g_stop;
static int g_cfg_fd = -1;
static int g_events, g_open_cmds, g_close_cmds, g_reply_errs;

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void logf_(const char *fmt, ...)
{
    va_list ap;
    printf("[%9.3f] ", now_s());
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

/* ---- safety preconditions ------------------------------------------- */

/*
 * jc_sensor_power_up() only considers a reflash on the first power-up after
 * boot (fw_update is set at probe, cleared after the check). Then:
 *  - an SD-card image is force-written whenever it differs from the ISP;
 *  - otherwise the stock /system/cameradata/RS_M10MO_{SS,OS,SL,OL}.bin image
 *    is written only if it is newer than the ISP.
 * So: no SD-card image may exist, the check must already have run this boot
 * (version strings populated), and phone image == ISP firmware.
 */
static const char *forbidden[] = {
    "/mnt/shell/emulated/0/RS_M10MO.bin", "/mnt/shell/emulated/0/RS_M9MO.bin",
    "/storage/emulated/0/RS_M10MO.bin", "/storage/emulated/0/RS_M9MO.bin",
    "/data/media/0/RS_M10MO.bin", "/data/media/0/RS_M9MO.bin", NULL,
};

static int read_line(const char *path, char *buf, size_t n)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    if (!fgets(buf, (int)n, f)) { fclose(f); return -1; }
    fclose(f);
    buf[strcspn(buf, "\n")] = 0;
    return 0;
}

static int node_held_by_other(const char *node)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    char path[64], link[128];
    int found = 0;
    pid_t me = getpid();
    if (!d) return -1;
    while ((e = readdir(d))) {
        int pid = atoi(e->d_name);
        if (pid <= 0 || pid == me) continue;
        snprintf(path, sizeof path, "/proc/%d/fd", pid);
        DIR *fd = opendir(path);
        if (!fd) continue;
        struct dirent *f;
        while ((f = readdir(fd))) {
            char p2[96];
            snprintf(p2, sizeof p2, "%s/%s", path, f->d_name);
            ssize_t n = readlink(p2, link, sizeof link - 1);
            if (n > 0) {
                link[n] = 0;
                if (!strcmp(link, node)) { found = pid; break; }
            }
        }
        closedir(fd);
        if (found) break;
    }
    closedir(d);
    return found;
}

static int preconditions(char *fw, size_t fwn)
{
    struct stat st;
    int ok = 1;
    if (read_line("/sys/class/camera/rear/rear_camfw", fw, fwn) ||
        (strncmp(fw, "O13F0", 5) && strncmp(fw, "S13F0", 5))) {
        logf_("ABORT: rear_camfw '%s' not populated: the kernel's first-power-up "
              "firmware check has not run this boot", fw);
        ok = 0;
    }
    char chk[96] = "", isp[16] = "", phone[16] = "", sensor[16] = "";
    if (read_line("/sys/class/camera/rear/rear_checkfw", chk, sizeof chk) ||
        sscanf(chk, "%15s %15s %15s", isp, phone, sensor) != 3 || strcmp(isp, phone)) {
        logf_("ABORT: rear_checkfw '%s': ISP and phone firmware not identical", chk);
        ok = 0;
    } else {
        logf_("firmware: ISP %s == phone %s, sensor %s", isp, phone, sensor);
    }
    for (int i = 0; forbidden[i]; i++)
        if (stat(forbidden[i], &st) == 0) {
            logf_("ABORT: %s exists (would trigger an ISP reflash)", forbidden[i]);
            ok = 0;
        }
    int pid = node_held_by_other(SERVER_NODE);
    if (pid) {
        logf_("ABORT: %s is held by pid %d (stop vendor.qcamerasvr first)", SERVER_NODE, pid);
        ok = 0;
    }
    return ok;
}

/* ---- server: answer kernel commands --------------------------------- */

static void *server_thread(void *arg)
{
    (void)arg;
    static char payload[PAYLOAD_MAX];
    while (!g_stop) {
        struct pollfd p = { .fd = g_srv, .events = POLLIN | POLLPRI };
        int r = poll(&p, 1, 200);
        if (r <= 0) continue;
        struct v4l2_event ev;
        memset(&ev, 0, sizeof ev);
        if (ioctl(g_srv, VIDIOC_DQEVENT, &ev) < 0) continue;
        g_events++;
        if (ev.type != V4L2_EVENT_PRIVATE_START + MSM_CAM_RESP_V4L2) {
            logf_("server: event type %#x ignored", ev.type);
            continue;
        }
        struct msm_isp_event_ctrl ie;
        memset(&ie, 0, sizeof ie);
        memset(payload, 0, sizeof payload);
        ie.isp_data.ctrl.queue_idx = ev.u.data[0];
        ie.isp_data.ctrl.value = payload;
        struct msm_camera_v4l2_ioctl_t io = { .id = 0, .len = sizeof ie, .ioctl_ptr = &ie };
        if (ioctl(g_srv, MSM_CAM_V4L2_IOCTL_GET_EVENT_PAYLOAD, &io) < 0) {
            logf_("server: GET_EVENT_PAYLOAD failed: %s", strerror(errno));
            continue;
        }
        struct msm_ctrl_cmd c = ie.isp_data.ctrl;
        logf_("server: cmd type %u qidx %d evt %u len %u vnode %d payload '%.*s'",
              c.type, c.queue_idx, c.evt_id, c.length, c.vnode_id,
              c.length < 64 ? c.length : 64, payload);
        if (c.type == MSM_V4L2_OPEN) {
            g_open_cmds++;
            char node[96];
            snprintf(node, sizeof node, "/dev/msm_camera/%s", payload);
            g_cfg_fd = open(node, O_RDWR);
            logf_("server: config node %s open: %s", node,
                  g_cfg_fd >= 0 ? "ok" : strerror(errno));
        } else if (c.type == MSM_V4L2_CLOSE) {
            g_close_cmds++;
            if (g_cfg_fd >= 0) { close(g_cfg_fd); g_cfg_fd = -1; }
        }
        c.status = 1;      /* kernel treats 0 as failure */
        c.length = 0;
        c.value = NULL;
        io.len = sizeof c;
        io.ioctl_ptr = &c;
        if (ioctl(g_srv, MSM_CAM_V4L2_IOCTL_CTRL_CMD_DONE, &io) < 0) {
            g_reply_errs++;
            logf_("server: CTRL_CMD_DONE failed: %s", strerror(errno));
        }
    }
    return NULL;
}

/* ---- ISP register reads (read-category command only) --------------- */

static int jc_read(int bus, uint8_t cat, uint8_t byte, uint8_t len, uint32_t *val)
{
    uint8_t w[5] = { 5, 0x01, cat, byte, len };
    uint8_t r[5] = { 0 };
    struct p_i2c_msg m = { JC_I2C_ADDR, 0, 5, w };
    struct p_i2c_rdwr x = { &m, 1 };
    if (len != 1 && len != 2 && len != 4) return -EINVAL;
    if (ioctl(bus, P_I2C_RDWR, &x) < 0) return -errno;
    m.flags = P_I2C_M_RD;
    m.len = (uint16_t)(len + 1);
    m.buf = r;
    if (ioctl(bus, P_I2C_RDWR, &x) < 0) return -errno;
    if (r[0] != len + 1) return -EPROTO;
    *val = 0;
    for (int i = 1; i <= len; i++) *val = (*val << 8) | r[i];
    return 0;
}

struct isp_ver { uint32_t pjt, fw, hw, param, awb, user, mode; int err; };

static void read_versions(struct isp_ver *v)
{
    int bus = open(JC_I2C_BUS, O_RDWR);
    memset(v, 0, sizeof *v);
    if (bus < 0) { v->err = -errno; return; }
    struct { uint8_t byte, len; uint32_t *dst; } t[] = {
        { 0x01, 1, &v->pjt }, { 0x02, 2, &v->fw }, { 0x04, 2, &v->hw },
        { 0x06, 2, &v->param }, { 0x08, 2, &v->awb }, { 0x0A, 1, &v->user },
        { 0x0B, 1, &v->mode },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        int rc = jc_read(bus, 0x00, t[i].byte, t[i].len, t[i].dst);
        if (rc) { v->err = rc; break; }
    }
    close(bus);
}

/* ---- main ------------------------------------------------------------ */

int main(int argc, char **argv)
{
    int cycles = argc > 1 ? atoi(argv[1]) : 2;
    const char *cam = argc > 2 ? argv[2] : "/dev/video0";
    char fw[64] = "", name[64] = "";
    int fails = 0;
    struct isp_ver first = { 0 };

    snprintf(name, sizeof name, "/sys/class/video4linux/%s/name", strrchr(cam, '/') + 1);
    read_line(name, name, sizeof name);
    logf_("cam_probe M0: %d cycle(s) on %s ('%s')", cycles, cam, name);
    if (strncmp(name, "jc ", 3)) { logf_("ABORT: %s is not the jc ISP node", cam); return 2; }
    if (!preconditions(fw, sizeof fw)) return 2;
    logf_("precondition ok: rear_camfw '%s'", fw);

    g_srv = open(SERVER_NODE, O_RDWR | O_NONBLOCK);
    if (g_srv < 0) { logf_("open %s: %s", SERVER_NODE, strerror(errno)); return 1; }
    struct v4l2_event_subscription sub = { .type = V4L2_EVENT_ALL };
    if (ioctl(g_srv, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0) {
        logf_("subscribe: %s", strerror(errno));
        return 1;
    }
    pthread_t th;
    pthread_create(&th, NULL, server_thread, NULL);

    for (int c = 1; c <= cycles; c++) {
        struct isp_ver v, off;
        double t0 = now_s();
        int fd = open(cam, O_RDWR);
        if (fd < 0) { logf_("cycle %d: open %s failed: %s", c, cam, strerror(errno)); fails++; break; }
        logf_("cycle %d: %s open (powered) after %.2f s", c, cam, now_s() - t0);
        read_versions(&v);
        if (v.err) {
            logf_("cycle %d: ISP read failed: %d", c, v.err);
            fails++;
        } else {
            logf_("cycle %d: ISP pjt=%#04x fw=%#06x hw=%#06x param=%#06x awb=%#06x user=%#04x mode=%#04x",
                  c, v.pjt, v.fw, v.hw, v.param, v.awb, v.user, v.mode);
            if (c == 1) first = v;
            else if (memcmp(&first, &v, offsetof(struct isp_ver, mode))) {
                logf_("cycle %d: versions differ from cycle 1", c);
                fails++;
            }
        }
        t0 = now_s();
        close(fd);
        logf_("cycle %d: closed after %.2f s", c, now_s() - t0);
        usleep(300 * 1000);
        read_versions(&off);
        logf_("cycle %d: ISP read after power-down: %s (%d)", c,
              off.err ? "no answer (expected)" : "ANSWERED (not powered down?)", off.err);
        if (!off.err) fails++;
    }

    g_stop = 1;
    pthread_join(th, NULL);
    close(g_srv);
    read_line("/sys/class/camera/rear/rear_camfw", name, sizeof name);
    logf_("summary: events=%d open_cmds=%d close_cmds=%d reply_errors=%d fails=%d rear_camfw now '%s' (%s)",
          g_events, g_open_cmds, g_close_cmds, g_reply_errs, fails, name,
          strcmp(name, fw) ? "CHANGED" : "unchanged");
    return (fails || g_reply_errs || strcmp(name, fw)) ? 1 : 0;
}
