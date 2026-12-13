/*
 * acdbtest - read calibration back from the ADSP through /dev/msm_rtac
 * (GPL kernel arch/arm/mach-msm/qdsp6v2/rtac.c, ADM_CMD_GET_PARAMS).
 *   acdbtest info                         active COPPs: topology, AFE port, copp id
 *   acdbtest get COPP MODULE PARAM [MAX]  get-params from a COPP, hex to stdout
 * Run as root while audio plays through the HAL.
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define AIOR(nr)  ((2u << 30) | (4u << 16) | ('a' << 8) | (nr))
#define AIOWR(nr) ((3u << 30) | (4u << 16) | ('a' << 8) | (nr))
#define AUDIO_GET_RTAC_ADM_INFO AIOR(131)
#define AUDIO_GET_RTAC_ADM_CAL  AIOWR(133)

struct adm_dev { uint32_t topology, afe_port, copp, num_popp, popp[8]; };
struct adm_info { uint32_t num; struct adm_dev dev[4]; };

int main(int argc, char **argv)
{
    int fd = open("/dev/msm_rtac", O_RDWR);
    if (fd < 0) { perror("/dev/msm_rtac"); return 1; }
    if (argc > 1 && !strcmp(argv[1], "info")) {
        struct adm_info a;
        memset(&a, 0, sizeof a);
        int r = ioctl(fd, AUDIO_GET_RTAC_ADM_INFO, &a);
        printf("rtac adm info: rc %d, %u device(s)\n", r, a.num);
        for (unsigned i = 0; i < a.num && i < 4; i++)
            printf("  topology 0x%x afe_port 0x%x copp %u popps %u\n", a.dev[i].topology,
                   a.dev[i].afe_port, a.dev[i].copp, a.dev[i].num_popp);
        return 0;
    }
    if (argc > 4 && !strcmp(argv[1], "get")) {
        uint32_t copp = strtoul(argv[2], 0, 0), mod = strtoul(argv[3], 0, 0), par = strtoul(argv[4], 0, 0);
        uint32_t max = argc > 5 ? strtoul(argv[5], 0, 0) : 4000;
        static uint32_t buf[1024];
        memset(buf, 0, sizeof buf);
        buf[0] = sizeof buf;                 /* user buffer size */
        buf[1] = 16;                         /* payload size */
        buf[2] = copp;
        buf[3] = 0;                          /* in-band */
        buf[4] = mod; buf[5] = par; buf[6] = max;
        int r = ioctl(fd, AUDIO_GET_RTAC_ADM_CAL, buf);
        printf("rc %d errno %d resp_size %u\n", r, r < 0 ? errno : 0, buf[0]);
        if (r <= 0) return 1;
        uint32_t n = buf[0] > sizeof buf - 4 ? sizeof buf - 4 : buf[0];
        const uint8_t *p = (const uint8_t *)(buf + 1);
        for (uint32_t i = 0; i < n; i++) printf("%02x%s", p[i], (i % 32 == 31) ? "\n" : "");
        printf("\n");
        return 0;
    }
    fprintf(stderr, "usage: acdbtest info | get COPP MODULE PARAM [MAX]\n");
    return 2;
}
