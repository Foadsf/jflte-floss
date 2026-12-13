/* ionbench.c - time CPU copy of a 1440x1080 NV21 frame out of legacy msm ION
 * IOMMU-heap buffers, uncached vs cached (+ ION_IOC_INV_CACHES).
 * SPDX-License-Identifier: GPL-2.0-only */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
struct ion3_alloc { size_t len, align; unsigned int heap_mask, flags; void *handle; };
struct ion3_fd { void *handle; int fd; };
struct ion3_flush { void *handle; int fd; void *vaddr; unsigned int offset, length; };
#define ION3_IOC_ALLOC _IOWR('I', 0, struct ion3_alloc)
#define ION3_IOC_SHARE _IOWR('I', 4, struct ion3_fd)
#define ION3_IOC_INV _IOWR('M', 1, struct ion3_flush)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
int main(void)
{
    size_t len = (1440 * 1080 * 3 / 2 + 4095) & ~4095u;
    int ion = open("/dev/ion", O_RDONLY);
    uint8_t *dst = malloc(len);
    for (int cached = 0; cached < 2; cached++) {
        struct ion3_alloc a = { .len = len, .align = 4096, .heap_mask = 1u << 25, .flags = cached };
        if (ioctl(ion, ION3_IOC_ALLOC, &a) < 0) { perror("alloc"); return 1; }
        struct ion3_fd s = { .handle = a.handle };
        if (ioctl(ion, ION3_IOC_SHARE, &s) < 0) { perror("share"); return 1; }
        uint8_t *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, s.fd, 0);
        memset(p, 1, len);
        double best = 1e9, inv = 0;
        for (int i = 0; i < 20; i++) {
            double t0 = now();
            if (cached) {
                struct ion3_flush f = { .handle = a.handle, .fd = s.fd, .vaddr = p, .offset = 0, .length = len };
                if (ioctl(ion, ION3_IOC_INV, &f) < 0) perror("inv");
            }
            double t1 = now();
            memcpy(dst, p, len);
            __asm__ volatile("" : : "r"(dst) : "memory");
            double t2 = now();
            if (t2 - t0 < best) { best = t2 - t0; inv = t1 - t0; }
        }
        printf("%s: best copy+inv %.2f ms (inv %.2f ms) for %zu bytes\n", cached ? "cached" : "uncached", best * 1e3, inv * 1e3, len);
    }
    return 0;
}
