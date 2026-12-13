/*
 * irsc_util.c - Clean-room replacement for /vendor/bin/irsc_util (jflte).
 *
 * Feeds /vendor/etc/sec_config CID security rules into the Qualcomm IPC router
 * via an AF_MSM_IPC (PF_IPC_ROUTER) socket + ioctl(fd, 0x8010c305, &buf).
 *
 * Usage: irsc_util /vendor/etc/sec_config
 *
 * Exit codes: 5 = success; 3 = absent/invalid config; other = socket error.
 *
 * Built: clang -target armv7a-linux-androideabi30 ... -fPIE -pie -Wall -Werror -std=c11
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "wp2_min.h"

#define SECONFIG_PATH_DEFAULT "/vendor/etc/sec_config"
#define IOCTL_FEED_CONFIG   0x8010c305ul
#define IRSC_RET_SUCCESS    5
#define IRSC_RET_INVALID    3

/* Per-entry ioctl buffer layout (matches stock decompilation):
 *   buf[0] = count            (number of trailing value entries)
 *   buf[1] = val1             (sec_config field 2 = mask)
 *   buf[2] = val2             (sec_config field 3 = first value)
 *   buf[3 .. 3+count-1] = values[count]  (fields beyond field 3)
 * Buffer size = (count + 4) * 4 bytes.
 */
struct irsc_config_entry {
    uint32_t count;
    uint32_t val1;
    uint32_t val2;
    /* uint32_t values[count]; */
};
_Static_assert(sizeof(struct irsc_config_entry) == 12,
               "irsc_config_entry header must be 12 bytes (count+val1+val2)");

static uint32_t parse_u32(const char *s, int *ok)
{
    unsigned long v;
    char *end;
    *ok = 1;
    if (s == NULL || *s == '\0') { *ok = 0; return 0; }
    v = strtoul(s, &end, 10);
    if (end == s || *end != '\0') { *ok = 0; return 0; }
    return (uint32_t)v;
}

/* Parse one "id:mask:val1[:val2]" line (line is NUL-terminated per field).
 * Returns ioctl buffer bytes, or -1 if invalid. */
static int build_entry_buf(char *line, uint32_t *buf)
{
    char *f[4];
    int nf = 0;
    char *p = line;
    int ok;

    /* Split on ':', NUL-terminating each field. */
    while (nf < 4) {
        f[nf++] = p;
        p = strchr(p, ':');
        if (p == NULL) break;
        *p = '\0';
        p++;
    }
    if (nf < 3) return -1; /* need at least id:mask:val1 */

    (void)parse_u32(f[0], &ok); /* cid_id (unused in buffer) */
    if (!ok) return -1;
    {
        uint32_t mask = parse_u32(f[1], &ok);
        if (!ok) return -1;
        uint32_t val1 = parse_u32(f[2], &ok);
        if (!ok) return -1;

        int count = 0;
        uint32_t val2 = 0;
        if (nf == 4) {
            val2 = parse_u32(f[3], &ok);
            if (!ok) return -1;
            count = 1; /* one trailing value beyond field 3 */
        }

        buf[0] = (uint32_t)count;
        buf[1] = mask;
        buf[2] = val1;      /* val2 in struct naming = field 3 */
        if (count) buf[3] = val2;
        return (count + 4) * 4;
    }
}

int main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : SECONFIG_PATH_DEFAULT;
    void *fp;
    char line[256];
    int fd;
    int entries = 0;
    int rc;

    (void)argc;

    fd = socket(AF_MSM_IPC, SOCK_STREAM, 0);
    if (fd < 0) {
        fprintf(stderr, "socket(AF_MSM_IPC, SOCK_STREAM) failed: %s\n", strerror(errno));
        return 1;
    }

    fp = fopen(path, "r");
    if (fp == NULL) {
        fprintf(stderr, "Absent/Invalid config,Default rules apply\n");
        close(fd);
        return IRSC_RET_INVALID;
    }

    fprintf(stderr, "Feed the sec config info to the router\n");

    while (fgets(line, sizeof(line), fp) != NULL) {
        /* strip trailing newline */
        size_t len = strlen(line);
        while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r'))
            line[--len] = '\0';
        if (len == 0 || line[0] == '#') continue;

        uint32_t buf[16];
        int nbytes = build_entry_buf(line, (uint32_t *)buf);
        if (nbytes < 0) {
            fprintf(stderr, "irsc_feed_config: invalid entry: %s\n", line);
            continue;
        }
        entries++;

        rc = ioctl(fd, IOCTL_FEED_CONFIG, buf);
        if (rc < 0) {
            fprintf(stderr, "irsc_feed_config: Security config ioctl failed: %s\n",
                    strerror(errno));
        }
    }
    fclose(fp);

    fprintf(stderr, "Num of entries:%d\n", entries);

    if (entries == 0) {
        close(fd);
        return IRSC_RET_INVALID;
    }

    close(fd);
    return IRSC_RET_SUCCESS;
}
