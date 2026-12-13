/*
 * msmcam_hw.c - see msmcam_hw.h. Kernel contract: GPL android_kernel_samsung_jf
 * (msm-jf/msm_mctl.c, server/msm_cam_server.c, vfe/msm_vfe32.c,
 * sensors/jc_v4l2.c); register-level values: M1_RDI_RECIPE.md.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include "msmcam_hw.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <linux/media.h>
#include <media/msm_camera.h>
#include <media/msm_isp.h>

int msmcam_srv = -1, msmcam_cfg = -1, msmcam_cfg_errs;
volatile uint32_t msmcam_handle, msmcam_handle_rdi2;
static uint32_t rev_vfe = 9, rev_axi = 8, rev_ispif = 6;

static void nolog(const char *fmt, ...) { (void)fmt; }
void (*msmcam_log)(const char *fmt, ...) = nolog;

/* Stock AXI table for the 1440x1080 preview mode (M1_RDI_RECIPE.md). Words
 * 56/59/62 are instance handles and are replaced at run time. */
static const uint32_t axi_stock[66] = {
    0x00000000, 0x00000000, 0x02aaa771, 0xc1a10000, 0x000000e1, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0x0168013f, 0x00590437, 0x00b44373,
    0, 0, 0, 0x02a80077, 0x0059021b, 0x00b421b3, 0, 0,
    0, 0x0320009f, 0x00af0004, 0x01600043, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0x00000002, 0,
    0x80810081, 0x00000003, 0, 0x80810081, 0x00000004, 0, 0x808a0082, 0x00070007,
    0x30000014, 0x60000044,
};

int msmcam_w = MSMCAM_W, msmcam_h = MSMCAM_H;

/* 4:3 photo preview and the 16:9 video sizes; jc_set_preview_size() codes
 * 0x37 (1440x1080), 0x28 (1920x1080), 0x21 (1280x720) */
int msmcam_size_ok(int w, int h)
{
    return (w == 1440 && h == 1080) || (w == 1920 && h == 1080) || (w == 1280 && h == 720);
}

/* VFE 3.2 write-master geometry for an RDI plane of w bytes x lines:
 * IMAGE_SIZE = (w/16 - 1) << 16 | (lines - 1); BUFFER_CFG = (w/8) << 16 |
 * (lines - 1) << 4 | 3. Matches both stock traces (1440x1080, 1280x720). */
static void wm_geometry(uint32_t *axi, int base, int w, int lines)
{
    axi[base + 1] = (uint32_t)(w / 16 - 1) << 16 | (uint32_t)(lines - 1);
    axi[base + 2] = (uint32_t)(w / 8) << 16 | (uint32_t)(lines - 1) << 4 | 3;
}

int msmcam_read_line(const char *path, char *buf, int n)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    if (!fgets(buf, n, f)) { fclose(f); return -1; }
    fclose(f);
    buf[strcspn(buf, "\n")] = 0;
    return 0;
}

/*
 * The kernel reflashes the ISP only on the first power-up after boot, and
 * only if an SD-card image RS_M10MO.bin exists and differs, or the
 * /system/cameradata image is newer than the ISP. SD images are never
 * allowed. require_checked: the per-boot comparison must already have run
 * and found ISP == phone (test tools); the daemon at boot cannot require it.
 */
static const char *forbidden[] = {
    "/mnt/shell/emulated/0/RS_M10MO.bin", "/mnt/shell/emulated/0/RS_M9MO.bin",
    "/storage/emulated/0/RS_M10MO.bin", "/storage/emulated/0/RS_M9MO.bin",
    "/data/media/0/RS_M10MO.bin", "/data/media/0/RS_M9MO.bin", NULL,
};

int msmcam_firmware_safe(int require_checked, char *fw, int fwn)
{
    struct stat st;
    int ok = 1;
    char name[64] = "";
    if (msmcam_read_line("/sys/class/video4linux/video0/name", name, sizeof name)) {
        /* the daemon's SELinux domain may not read sysfs; the switch script
         * checked as root. Refuse only on positive evidence. */
        msmcam_log("%s: video0 name unreadable (%s)", require_checked ? "ABORT" : "warning", strerror(errno));
        if (require_checked) ok = 0;
    } else if (strncmp(name, "jc ", 3)) {
        msmcam_log("ABORT: video0 is '%s', not the jc ISP", name);
        ok = 0;
    }
    for (int i = 0; forbidden[i]; i++)
        if (stat(forbidden[i], &st) == 0) { msmcam_log("ABORT: %s exists (forces an ISP reflash)", forbidden[i]); ok = 0; }
    fw[0] = 0;
    int checked = !msmcam_read_line("/sys/class/camera/rear/rear_camfw", fw, fwn) &&
                  (!strncmp(fw, "O13F0", 5) || !strncmp(fw, "S13F0", 5));
    char chk[96] = "", isp[16] = "", phone[16] = "", sensor[16] = "";
    if (checked) {
        if (msmcam_read_line("/sys/class/camera/rear/rear_checkfw", chk, sizeof chk) ||
            sscanf(chk, "%15s %15s %15s", isp, phone, sensor) != 3 || strcmp(isp, phone)) {
            msmcam_log("ABORT: rear_checkfw '%s': ISP and phone firmware differ", chk);
            ok = 0;
        } else {
            msmcam_log("firmware: ISP %s == phone %s, sensor %s", isp, phone, sensor);
        }
    } else if (require_checked) {
        msmcam_log("ABORT: rear_camfw '%s': per-boot firmware check has not run", fw);
        ok = 0;
    }
    return ok;
}

int msmcam_node_held_by_other(const char *node)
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
            if (n > 0) { link[n] = 0; if (!strcmp(link, node)) { found = pid; break; } }
        }
        closedir(fd);
        if (found) break;
    }
    closedir(d);
    return found;
}

void msmcam_find_subdev_revisions(void)
{
    for (int m = 0; m < 4; m++) {
        char node[32];
        snprintf(node, sizeof node, "/dev/media%d", m);
        int fd = open(node, O_RDWR);
        if (fd < 0) continue;
        struct media_entity_desc d;
        memset(&d, 0, sizeof d);
        d.id = MEDIA_ENT_ID_FLAG_NEXT;
        while (ioctl(fd, MEDIA_IOC_ENUM_ENTITIES, &d) == 0) {
            if (strstr(d.name, "ispif")) rev_ispif = d.revision;
            else if (strstr(d.name, "axi")) rev_axi = d.revision;
            else if (strstr(d.name, "vfe")) rev_vfe = d.revision;
            d.id |= MEDIA_ENT_ID_FLAG_NEXT;
        }
        close(fd);
    }
    msmcam_log("subdev revisions: vfe %u axi %u ispif %u (stock trace: 9 8 6)", rev_vfe, rev_axi, rev_ispif);
}

static int handle_ok_mode(uint32_t h, unsigned mode)
{
    /* bit31 devid valid, bit23 image mode valid (= mode), bit7 video
     * instance idx valid and <= MSM_DEV_INST_MAX (24), no mctl-pp index:
     * anything else reaches BUG_ON() in msm_mctl_buf.c */
    return (h & 0x80000000u) && (h & 0x800000u) && ((h >> 16) & 0x7F) == mode &&
           (h & 0x80u) && (h & 0x7Fu) <= 24 && !(h & 0x8000u);
}

int msmcam_handle_ok(uint32_t h) { return handle_ok_mode(h, MSM_V4L2_EXT_CAPTURE_MODE_PREVIEW); }
int msmcam_handle_rdi2_ok(uint32_t h) { return handle_ok_mode(h, MSM_V4L2_EXT_CAPTURE_MODE_RDI2); }

/* jc native commands a camera client may ask for: 3A, image controls and
 * sizes. Excluded on purpose: LED/flash (12), firmware update (42), ISP debug
 * dump (43), raw (44), factory binary (46) and anything unknown. */
int msmcam_native_allowed(uint16_t mode)
{
    switch (mode) {
    case EXT_CAM_AF: case EXT_CAM_METERING: case EXT_CAM_WB: case EXT_CAM_EFFECT:
    case EXT_CAM_ISO: case EXT_CAM_EV: case EXT_CAM_SCENEMODE: case EXT_CAM_SET_PREVIEW_SIZE:
    case EXT_CAM_SET_CAPTURE_SIZE: case EXT_CAM_FOCUS_MODE: case EXT_CAM_SET_ZOOM:
    case EXT_CAM_SET_TOUCHAF_POS: case EXT_CAM_MOVIE_MODE: case EXT_CAM_SET_FPS:
    case EXT_CAM_START_AE_AWB_LOCK: case EXT_CAM_SET_ANTIBANDING: case EXT_CAM_SET_AF_WINDOW:
    case EXT_CAM_QUALITY: case EXT_CAM_SNAPSHOT_MODE:
    case EXT_CAM_LED:   /* jc_set_flash: TEST-category LED registers 0x29 / 0xB6 only */
        return 1;
    default:
        return 0;
    }
}

int msmcam_native(uint16_t mode, uint16_t address, uint16_t v1, uint16_t v2)
{
    if (!msmcam_native_allowed(mode)) { msmcam_log("native mode %u refused", mode); return -EPERM; }
    struct ioctl_native_cmd nc = { .mode = mode, .address = address, .value_1 = v1, .value_2 = v2 };
    struct msm_camera_v4l2_ioctl_t io = { .len = sizeof nc, .ioctl_ptr = &nc };
    int rc = ioctl(msmcam_srv, MSM_CAM_IOCTL_V4L2_EVT_NATIVE_CMD, &io);
    msmcam_log("native mode %u addr %u v1 %u v2 %u -> %d", mode, address, v1, v2, rc);
    return rc;
}

/* ---- config-node helpers --------------------------------------------- */

int msmcam_cfg_ioctl(const char *what, unsigned long req, void *arg)
{
    int rc = ioctl(msmcam_cfg, req, arg);
    if (rc < 0) { msmcam_cfg_errs++; msmcam_log("cfg %s: rc %d (%s)", what, rc, strerror(errno)); }
    return rc;
}

int msmcam_sensor_cfg(const char *what, int type, int mode, int rs)
{
    struct sensor_cfg_data s;
    memset(&s, 0, sizeof s);
    s.cfgtype = type; s.mode = mode; s.rs = rs;
    return msmcam_cfg_ioctl(what, MSM_CAM_IOCTL_SENSOR_IO_CFG, &s);
}

int msmcam_axi_cmd(const char *what, int cmd_type, void *val, uint16_t len, int id)
{
    struct msm_isp_cmd ic = { .id = id, .length = len, .value = val };
    struct msm_vfe_cfg_cmd vc = { .cmd_type = cmd_type, .length = sizeof ic, .value = &ic };
    return msmcam_cfg_ioctl(what, MSM_CAM_IOCTL_AXI_CONFIG, &vc);
}

int msmcam_ispif(const char *what, int type, uint32_t cmd_or_ver)
{
    struct ispif_cfg_data d;
    memset(&d, 0, sizeof d);
    d.cfgtype = type;
    d.cfg.cmd = (int)cmd_or_ver;
    return msmcam_cfg_ioctl(what, MSM_CAM_IOCTL_ISPIF_IO_CFG, &d);
}

static int set_sdev(unsigned long req, uint32_t rev, int type)
{
    struct msm_mctl_set_sdev_data s = { .revision = rev, .sdev_type = type };
    return msmcam_cfg_ioctl(req == MSM_CAM_IOCTL_SET_MCTL_SDEV ? "SET_MCTL_SDEV" : "UNSET_MCTL_SDEV", req, &s);
}

#define RDI01 (VFE_OUTPUTS_RDI0 | VFE_OUTPUTS_RDI1)
#define ISPIF_RDI01 ((RDI_0 | RDI_1) << ISPIF_S_STREAM_SHIFT)
#define ISPIF_RDI012 ((RDI_0 | RDI_1 | RDI_2) << ISPIF_S_STREAM_SHIFT)

/* RDI2 (jc capture data, CSI DT 0x32 / CID 4) joins the session only when a
 * validated RDI2 instance has asked for it (VID_CAP_TYPE ext_mode RDI2). */
static int rdi2_on;     /* latched at stream on, so stream off matches it */
static int with_rdi2(void) { return rdi2_on; }
static uint32_t out_modes(void) { return with_rdi2() ? (RDI01 | VFE_OUTPUTS_RDI2) : RDI01; }
static uint32_t ispif_mask(void) { return with_rdi2() ? ISPIF_RDI012 : ISPIF_RDI01; }

/* recipe 1-9: after the session opens */
int msmcam_hw_init(void)
{
    int e0 = msmcam_cfg_errs;
    struct msm_camsensor_info info;
    memset(&info, 0, sizeof info);
    if (msmcam_cfg_ioctl("GET_SENSOR_INFO", MSM_CAM_IOCTL_GET_SENSOR_INFO, &info) == 0)
        msmcam_log("sensor '%s' type %d pxlcode %#x", info.name, info.sensor_type, info.pxlcode);
    msmcam_sensor_cfg("CFG_SENSOR_INIT", CFG_SENSOR_INIT, 0, 0);
    set_sdev(MSM_CAM_IOCTL_SET_MCTL_SDEV, rev_axi, AXI_DEV);
    set_sdev(MSM_CAM_IOCTL_SET_MCTL_SDEV, rev_vfe, VFE_DEV);
    set_sdev(MSM_CAM_IOCTL_SET_MCTL_SDEV, rev_ispif, ISPIF_DEV);
    uint8_t dual = 1;
    msmcam_cfg_ioctl("AXI_INIT", MSM_CAM_IOCTL_AXI_INIT, &dual);
    struct sensor_cfg_data s;
    memset(&s, 0, sizeof s);
    s.cfgtype = CFG_GET_CSI_PARAMS;
    msmcam_cfg_ioctl("CFG_GET_CSI_PARAMS", MSM_CAM_IOCTL_SENSOR_IO_CFG, &s);
    struct msm_camera_csiphy_params pp;
    memset(&pp, 0, sizeof pp);
    struct csiphy_cfg_data phy = { .cfgtype = CSIPHY_INIT, .csiphy_params = &pp };
    msmcam_cfg_ioctl("CSIPHY_INIT", MSM_CAM_IOCTL_CSIPHY_IO_CFG, &phy);
    struct csid_cfg_data cs;
    memset(&cs, 0, sizeof cs);
    cs.cfgtype = CSID_INIT;
    msmcam_cfg_ioctl("CSID_INIT", MSM_CAM_IOCTL_CSID_IO_CFG, &cs);
    msmcam_ispif("ISPIF_INIT", ISPIF_INIT, cs.cfg.csid_version);
    uint8_t lp = 0;
    msmcam_cfg_ioctl("AXI_LOW_POWER_MODE", MSM_CAM_IOCTL_AXI_LOW_POWER_MODE, &lp);
    msmcam_log("hw init: csid %#x, %d errors", cs.cfg.csid_version, msmcam_cfg_errs - e0);
    return msmcam_cfg_errs > e0 ? -1 : 0;
}

/* recipe 10-22, on MSM_V4L2_STREAM_ON of the preview instance */
int msmcam_hw_stream_on(void)
{
    int e0 = msmcam_cfg_errs;
    uint32_t h = msmcam_handle;
    if (!msmcam_handle_ok(h)) { msmcam_log("REFUSE: instance handle %#x invalid", h); return -1; }
    rdi2_on = msmcam_handle_rdi2_ok(msmcam_handle_rdi2);
    msmcam_log("stream on: RDI0+RDI1%s", rdi2_on ? "+RDI2" : "");

    struct intf_mctl_mapping_cfg map;
    memset(&map, 0, sizeof map);
    map.num_entries = 2;    /* stock maps RDI/RDI1 only, also with RDI2 on */
    map.image_modes[0] = MSM_V4L2_EXT_CAPTURE_MODE_RDI;
    map.image_modes[1] = MSM_V4L2_EXT_CAPTURE_MODE_RDI1;
    msmcam_cfg_ioctl("INTF_MCTL_MAPPING_CFG", MSM_CAM_IOCTL_INTF_MCTL_MAPPING_CFG, &map);

    struct ispif_cfg_data ic;
    memset(&ic, 0, sizeof ic);
    ic.cfgtype = ISPIF_SET_CFG;
    ic.cfg.ispif_params.len = with_rdi2() ? 3 : 2;
    ic.cfg.ispif_params.params[0] = (struct msm_ispif_params){ .intftype = RDI0, .cid_mask = 1 << 0, .csid = 0, .vfe_intf = 0 };
    ic.cfg.ispif_params.params[1] = (struct msm_ispif_params){ .intftype = RDI1, .cid_mask = 1 << 1, .csid = 0, .vfe_intf = 0 };
    ic.cfg.ispif_params.params[2] = (struct msm_ispif_params){ .intftype = RDI2, .cid_mask = 1 << 4, .csid = 0, .vfe_intf = 0 };
    msmcam_cfg_ioctl("ISPIF_SET_CFG", MSM_CAM_IOCTL_ISPIF_IO_CFG, &ic);

    struct msm_camera_vfe_params_t vp;
    memset(&vp, 0, sizeof vp);
    vp.operation_mode = out_modes();
    msmcam_axi_cmd("AXI_RESET", CMD_AXI_RESET, &vp, sizeof vp, 0);
    uint32_t outmode = out_modes();
    msmcam_cfg_ioctl("SET_VFE_OUTPUT_TYPE", MSM_CAM_IOCTL_SET_VFE_OUTPUT_TYPE, &outmode);
    msmcam_ispif("ISPIF_OFF_IMMEDIATELY", ISPIF_SET_OFF_IMMEDIATELY, ispif_mask() | ISPIF_OFF_IMMEDIATELY);
    msmcam_sensor_cfg("CFG_STOP_STREAM", CFG_STOP_STREAM, 0, 0);
    msmcam_sensor_cfg("CFG_SET_MODE", CFG_SET_MODE, 2, 1);

    uint32_t axi[66];
    memcpy(axi, axi_stock, sizeof axi);
    wm_geometry(axi, 21, msmcam_w, msmcam_h);       /* WM2 = RDI0: Y */
    wm_geometry(axi, 27, msmcam_w, msmcam_h / 2);   /* WM3 = RDI1: CrCb */
    axi[56] = axi[59] = h;
    if (with_rdi2()) {
        axi[62] = msmcam_handle_rdi2;   /* out4 = WM4: 2816-byte lines, frame based */
        msmcam_axi_cmd("AXI_CFG_TERT1|TERT2|TERT3", CMD_AXI_CFG_TERT1 | CMD_AXI_CFG_TERT2 | CMD_AXI_CFG_TERT3,
                axi, sizeof axi, 6 /* VFE_CMD_AXI_OUT_CFG */);
    } else {
        axi[62] = h;                    /* out4 stays disabled */
        msmcam_axi_cmd("AXI_CFG_TERT1|TERT2", CMD_AXI_CFG_TERT1 | CMD_AXI_CFG_TERT2, axi, sizeof axi, 6 /* VFE_CMD_AXI_OUT_CFG */);
    }

    memset(&vp, 0, sizeof vp);
    vp.operation_mode = out_modes();
    vp.capture_count = 0xFFFFFFFF;
    vp.cmd_type = AXI_CMD_PREVIEW;
    msmcam_axi_cmd("AXI_START", CMD_AXI_START, &vp, sizeof vp, 0);

    struct msm_camera_csid_vc_cfg vc[3] = {
        { .cid = 0, .dt = 0x30, .decode_format = CSI_DECODE_8BIT },
        { .cid = 1, .dt = 0x31, .decode_format = CSI_DECODE_8BIT },
        { .cid = 4, .dt = 0x32, .decode_format = CSI_DECODE_8BIT },
    };
    struct msm_camera_csid_params cp = { .lane_cnt = 4, .lane_assign = 0xE4, .phy_sel = 0,
                                         .lut_params = { .num_cid = 3, .vc_cfg = vc } };
    struct csid_cfg_data cs = { .cfgtype = CSID_CFG };
    cs.cfg.csid_params = &cp;
    msmcam_cfg_ioctl("CSID_CFG", MSM_CAM_IOCTL_CSID_IO_CFG, &cs);
    struct msm_camera_csiphy_params pp = { .lane_cnt = 4, .settle_cnt = 27, .lane_mask = 0xF, .combo_mode = 0 };
    struct csiphy_cfg_data phy = { .cfgtype = CSIPHY_CFG, .csiphy_params = &pp };
    msmcam_cfg_ioctl("CSIPHY_CFG", MSM_CAM_IOCTL_CSIPHY_IO_CFG, &phy);
    msmcam_ispif("ISPIF_ON_FRAME_BOUNDARY", ISPIF_SET_ON_FRAME_BOUNDARY, ispif_mask() | ISPIF_ON_FRAME_BOUNDARY);
    msmcam_sensor_cfg("CFG_START_STREAM", CFG_START_STREAM, 0, 0);
    return msmcam_cfg_errs > e0 ? -1 : 0;
}

void msmcam_hw_stream_off(void)
{
    struct msm_camera_vfe_params_t vp;
    memset(&vp, 0, sizeof vp);
    vp.operation_mode = out_modes();
    vp.cmd_type = AXI_CMD_PREVIEW;
    msmcam_axi_cmd("AXI_STOP", CMD_AXI_STOP, &vp, sizeof vp, 0);
    msmcam_ispif("ISPIF_OFF_FRAME_BOUNDARY", ISPIF_SET_OFF_FRAME_BOUNDARY, ispif_mask() | ISPIF_OFF_FRAME_BOUNDARY);
    uint8_t sync_abort = 1;
    msmcam_axi_cmd("AXI_ABORT", CMD_AXI_ABORT, &sync_abort, 1, 0);
}

void msmcam_hw_release(void)
{
    msmcam_sensor_cfg("CFG_STOP_STREAM", CFG_STOP_STREAM, 0, 0);
    msmcam_ispif("ISPIF_RELEASE", ISPIF_RELEASE, 0);
    set_sdev(MSM_CAM_IOCTL_UNSET_MCTL_SDEV, rev_ispif, ISPIF_DEV);
    msmcam_cfg_ioctl("AXI_RELEASE", MSM_CAM_IOCTL_AXI_RELEASE, NULL);
    set_sdev(MSM_CAM_IOCTL_UNSET_MCTL_SDEV, rev_vfe, VFE_DEV);
    set_sdev(MSM_CAM_IOCTL_UNSET_MCTL_SDEV, rev_axi, AXI_DEV);
}
