/* ionbw: CPU read bandwidth from an uncached ION IOMMU buffer (like the
 * video decoder's output), plain memcpy vs 64x32 detile pattern.
 * SPDX-License-Identifier: GPL-2.0-only */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
struct ion_allocation_data { size_t len, align; unsigned heap_mask, flags; void *handle; };
struct ion_fd_data { void *handle; int fd; };
#define ION_IOC_ALLOC _IOWR('I', 0, struct ion_allocation_data)
#define ION_IOC_MAP   _IOWR('I', 2, struct ion_fd_data)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv)
{
    int cached = argc > 1 && atoi(argv[1]);
    size_t n = 3133440;  /* 1080p tiled NV12 */
    int ion = open("/dev/ion", O_RDONLY);
    struct ion_allocation_data a = { n, 4096, 1u << 25, cached ? 1 : 0, 0 };
    if (ioctl(ion, ION_IOC_ALLOC, &a)) { perror("alloc"); return 1; }
    struct ion_fd_data f = { a.handle, -1 };
    if (ioctl(ion, ION_IOC_MAP, &f)) { perror("map"); return 1; }
    uint8_t *src = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, f.fd, 0), *dst = malloc(n);
    memset(src, 1, n); __asm__ volatile("" ::: "memory");
    double t0 = now(); for (int i = 0; i < 10; i++) { memcpy(dst, src, n); __asm__ volatile("" ::: "memory"); } double t1 = now();
    double t2 = now();
    for (int r = 0; r < 10; r++) for (size_t t = 0; t < n / 2048; t++) for (int y = 0; y < 32; y++)
        { memcpy(dst + ((t * 37 + y) % (n / 64)) * 64, src + t * 2048 + y * 64, 64); __asm__ volatile("" ::: "memory"); }
    double t3 = now();
    volatile unsigned sum = 0; for (size_t i = 0; i < n; i += 4096) sum += dst[i];
    printf("%s: memcpy %.2f ms/frame (%.0f MB/s), tile-row copy %.2f ms/frame\n", cached ? "cached" : "uncached",
           (t1 - t0) * 100, n * 10 / (t1 - t0) / 1e6, (t3 - t2) * 100);
    return 0;
}
