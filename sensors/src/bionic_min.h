#ifndef BIOMIN_H
#define BIOMIN_H

/*
 * bionic_min.h - Freestanding declarations for the Bionic/POSIX/pthread/log/math
 * surface used by the clean-room jflte sensors HAL.
 *
 * No /usr/include (glibc) headers are included. Integer types come from clang's
 * freestanding builtins (__UINT32_TYPE__, etc.), which exist under -ffreestanding
 * -nostdinc -isystem <clang-resource-dir>/include.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* ---- freestanding integer types ---- */
typedef __UINT8_TYPE__   uint8_t;
typedef __UINT16_TYPE__  uint16_t;
typedef __UINT32_TYPE__  uint32_t;
typedef __UINT64_TYPE__  uint64_t;
typedef __INT32_TYPE__   int32_t;
typedef __INT64_TYPE__   int64_t;
typedef __INTPTR_TYPE__  intptr_t;
typedef __UINTPTR_TYPE__ uintptr_t;
typedef __SIZE_TYPE__    size_t;

#ifndef offsetof
#define offsetof(T, m) __builtin_offsetof(T, m)
#endif

/* errno: Bionic exports __errno() (function returning int *). */
extern int *__errno(void);
#define errno (*__errno())

/* ---- misc typedefs used by the declarations below ---- */
typedef uint32_t nfds_t;
typedef int32_t  clockid_t;
typedef __INT8_TYPE__   int8_t;
typedef __INT16_TYPE__ int16_t;
typedef int32_t         ssize_t;
#define NULL            ((void *)0)
typedef struct __dirstream DIR;

/* ---- lseek ---- */
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
extern int lseek(int fd, int offset, int whence);

/* ---- Linux kernel UAPI input event ---- */
#define EV_SYN  0x00
#define EV_KEY  0x01
#define EV_REL  0x02
#define EV_ABS  0x03

struct input_event {
    int32_t tv_sec;
    int32_t tv_usec;
    uint16_t type;
    uint16_t code;
    int32_t value;
};

/* ---- poll ---- */
struct pollfd {
    int32_t fd;
    int16_t events;
    int16_t revents;
};
#define POLLIN   0x0001
#define POLLOUT  0x0004
#define POLLERR  0x0008
#define POLLHUP  0x0010

/* ---- open flags (ARM Linux uapi) ---- */
#define O_RDONLY  0x00000000
#define O_WRONLY  0x00000001
#define O_RDWR    0x00000002
#define O_NONBLOCK 0x00000800
#define O_CLOEXEC 0x00080000

/* ---- fcntl ---- */
#define F_GETFL 3
#define F_SETFL 4

/* ---- android log (liblog) ---- */
extern int __android_log_print(int prio, const char *tag, const char *fmt, ...);

/* ---- libc ---- */
extern int   open(const char *pathname, int flags, ...);
extern int   close(int fd);
extern ssize_t read(int fd, void *buf, size_t count);
extern ssize_t write(int fd, const void *buf, size_t count);
extern int   poll(struct pollfd *fds, nfds_t nfds, int timeout);
extern int   ioctl(int fd, unsigned long request, ...);
extern int   fcntl(int fd, int cmd, ...);
extern int   pipe(int pipefd[2]);

extern int   snprintf(char *str, size_t size, const char *fmt, ...);
extern int   sscanf(const char *str, const char *fmt, ...);
extern int   strcmp(const char *s1, const char *s2);
extern int   strncmp(const char *s1, const char *s2, size_t n);
extern char *strstr(const char *haystack, const char *needle);
extern char *strcpy(char *dest, const char *src);
extern size_t strlen(const char *s);
extern int   atoi(const char *nptr);

extern void *calloc(size_t nmemb, size_t size);
extern void  free(void *ptr);
extern void *memcpy(void *dest, const void *src, size_t n);
extern void *memset(void *s, int c, size_t n);

extern DIR   *opendir(const char *name);
struct dirent {
    uint64_t d_ino;
    int64_t  d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char     d_name[256];
};
extern struct dirent *readdir(DIR *dirp);
extern int   closedir(DIR *dirp);

struct timespec;
extern int clock_gettime(clockid_t clk_id, struct timespec *tp);
struct timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};
extern int nanosleep(const struct timespec *req, struct timespec *rem);

/* ---- pthread ---- */
typedef struct { int32_t __opaque[4]; } pthread_mutex_t;
extern int pthread_mutex_init(pthread_mutex_t *mutex, const void *attr);
extern int pthread_mutex_lock(pthread_mutex_t *mutex);
extern int pthread_mutex_unlock(pthread_mutex_t *mutex);
extern int pthread_mutex_destroy(pthread_mutex_t *mutex);

/* ---- math (libm) ---- */
extern float powf(float x, float y);
extern float sqrtf(float x);

#endif /* BIOMIN_H */
