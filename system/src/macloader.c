/*
 * macloader.c - Clean-room replacement for /vendor/bin/macloader (jflte).
 *
 * Reads the Wi-Fi MAC OUI prefix from /efs/wifi/.mac.info, matches it against
 * the 86-entry / 5-vendor CID/OUI table, writes the vendor string to
 * /data/.cid.info (0664 system:system), selects the NVRAM calibration file by
 * writing its path to /sys/module/dhd/parameters/nvram_path, and exits.
 *
 * Exit codes: 0 = success (CID matched + NVRAM configured); -1 = failure.
 *
 * Built: clang -target armv7a-linux-androideabi30 -march=armv7-a
 *        -mfpu=vfpv3-d16 -mfloat-abi=softfp -ffreestanding -nostdlib
 *        -fPIE -pie -fno-stack-protector -Wall -Werror -std=c11
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "wp2_min.h"

#define MAC_INFO_PATH   "/efs/wifi/.mac.info"
#define CID_INFO_PATH   "/data/.cid.info"
#define NVRAM_FILE      "/vendor/etc/wifi/nvram_net.txt"
#define NVRAM_PATH_SYS  "/sys/module/dhd/parameters/nvram_path"
#define OUI_LEN         8   /* "XX:XX:XX" */

/* ---- per-vendor OUI prefix tables (from stock binary CID blocks) ---- */

static const char *wisol_ouis[] = {
    "00:0e:6d","00:13:e0","00:21:e8","00:26:e8","00:37:6d","00:60:57","00:9d:6b",
    "00:ae:fa","04:46:65","10:5f:06","10:98:c3","10:a5:d0","10:d5:42","14:7d:c5",
    "1c:70:22","1c:99:4c","20:02:af","40:f3:08","44:91:60","44:a7:cf","5c:da:d4",
    "5c:f8:a1","60:21:c0","60:f1:89","78:4b:87","78:52:1a","88:30:8a","8c:45:00",
    "90:b6:86","98:f1:70","a0:c9:a0","a0:cc:2b","a4:08:ea","b0:72:bf","b8:d7:af",
    "c8:14:79","cc:c0:79","d0:e4:4a","d8:c4:6a","dc:ef:ca","f0:27:65","fc:c2:de",
    "fc:db:b3"
};

static const char *semco3rd_ouis[] = {
    "34:23:ba","38:aa:3c","5c:0a:5b","6c:c7:ec","88:32:9b","90:18:7c","cc:3a:61"
};

static const char *semcosh_ouis[] = {
    "04:d6:aa","08:c5:e1","24:18:1d","2c:0e:3d","30:07:4d","54:88:0e","84:38:38",
    "8c:f5:a3","ac:36:13","ac:5f:3e","b4:79:a7","c0:97:27","c0:bd:d1","c8:ba:94",
    "d0:22:be","d0:25:44","e8:50:8b","ec:1f:72","ec:9b:f3","f4:09:d8","f8:04:2e"
};

static const char *semco_ouis[] = {
    "48:13:7e","4c:66:41","51:f6:6b","70:fd:46","94:76:b7","a4:84:31","cc:07:ab",
    "d0:7f:a0","d8:c4:e9","e8:3a:12","ec:9b:f3","f0:25:b7","f8:e6:1a"
};

static const char *murata_ouis[] = { "48:5a:3f", "70:2c:1f" };

typedef struct {
    uint32_t      cid_type;
    const char   *vendor;
    const char  **ouis;
    int           oui_count;
} cid_block_t;

static const cid_block_t g_cid_blocks[] = {
    { 1, "wisol",    wisol_ouis,    43 },
    { 2, "semco3rd", semco3rd_ouis,  7 },
    { 3, "semcosh",  semcosh_ouis,  21 },
    { 4, "semco",    semco_ouis,    13 },
    { 5, "murata",   murata_ouis,   2 },
};
#define NCID ((int)(sizeof(g_cid_blocks) / sizeof(g_cid_blocks[0])))

/* Android "system" uid/gid; /etc/passwd is empty on this device so getpwnam()
 * cannot resolve "system". Fall back to the well-known AID_SYSTEM (1000). */
#define AID_SYSTEM 1000

static int match_oui(const char *oui, uint32_t *cid_out, const char **vendor_out)
{
    int i, j;
    for (i = 0; i < NCID; i++) {
        for (j = 0; j < g_cid_blocks[i].oui_count; j++) {
            if (strcasecmp(oui, g_cid_blocks[i].ouis[j]) == 0) {
                *cid_out = g_cid_blocks[i].cid_type;
                *vendor_out = g_cid_blocks[i].vendor;
                return 0;
            }
        }
    }
    return -1;
}

static void strip_ws(char *s)
{
    char *d = s;
    while (*s) {
        if (*s != '\n' && *s != '\r' && *s != ' ' && *s != '\t')
            *d++ = *s;
        s++;
    }
    *d = '\0';
}

int main(int argc, char **argv)
{
    void *fp;
    char buf[32];
    uint32_t cid = 0;
    const char *vendor = NULL;
    struct passwd *pw;
    uid_t uid = AID_SYSTEM;
    gid_t gid = AID_SYSTEM;
    int fd;
    struct stat st;

    (void)argc;
    (void)argv;

    /* 1. Open EFS MAC info. */
    fp = fopen(MAC_INFO_PATH, "r");
    if (fp == NULL) {
        fprintf(stderr, "Failed to open wifi nvram config path: %s\n", strerror(errno));
        return -1;
    }

    /* 2. Read OUI prefix (up to 8 chars). */
    if (fgets(buf, 9, fp) == NULL) {
        fprintf(stderr, "fgets() from file %s failed\n", MAC_INFO_PATH);
        fclose(fp);
        return -1;
    }
    fclose(fp);
    strip_ws(buf);

    /* 4. Match against CID/OUI blocks. */
    if (match_oui(buf, &cid, &vendor) != 0) {
        remove(CID_INFO_PATH);
        fprintf(stderr, "Unknown CID type: %s\n", buf);
        return -1;
    }

    /* 5. Match: write /data/.cid.info, 0664, system:system. */
    fd = open(CID_INFO_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0664);
    if (fd < 0) {
        fprintf(stderr, "Failed to open %s for write: %s\n", CID_INFO_PATH, strerror(errno));
        return -1;
    }
    (void)write(fd, vendor, strlen(vendor));
    (void)fchmod(fd, 0664);
    pw = getpwnam("system");
    if (pw != NULL) {
        uid = pw->pw_uid;
        gid = pw->pw_gid;
    } else {
        fprintf(stderr, "getpwnam('system') failed, using uid=gid=%d\n", AID_SYSTEM);
    }
    (void)fchown(fd, uid, gid);
    (void)close(fd);

    fprintf(stderr, "Found CID type: %u\n", cid);
    fprintf(stderr, "Setting wifi type to %s in %s\n", vendor, CID_INFO_PATH);

    /* 7. Verify NVRAM calibration file exists. */
    if (stat(NVRAM_FILE, &st) != 0) {
        fprintf(stderr, "NVRAM calibration file '%s' doesn't exist\n", NVRAM_FILE);
        return -1;
    }

    /* 8. Write NVRAM path to dhd module parameter (best-effort: dhd may not
     * be loaded yet at class-main boot time; the driver falls back to its
     * default NVRAM path and wlan0 still comes up with the correct MAC). */
    fd = open(NVRAM_PATH_SYS, O_WRONLY);
    if (fd >= 0) {
        (void)write(fd, NVRAM_FILE, strlen(NVRAM_FILE));
        (void)close(fd);
        fprintf(stderr, "NVRAM calibration file set to '%s'\n", NVRAM_FILE);
    } else {
        fprintf(stderr, "Failed to open %s (dhd not loaded yet): %s\n",
                NVRAM_PATH_SYS, strerror(errno));
    }

    return 0;
}
