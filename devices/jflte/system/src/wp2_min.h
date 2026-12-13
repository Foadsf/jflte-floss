#ifndef WP2_MIN_H
#define WP2_MIN_H

/*
 * wp2_min.h - Freestanding declarations for the Bionic/POSIX surface used by
 * the clean-room jflte WP2 replacements (macloader, irsc_util, thermal-engine).
 *
 * No /usr/include (glibc) headers are included. Integer types come from clang's
 * freestanding builtins (__UINT32_TYPE__, etc.), which exist under
 * -ffreestanding -nostdinc -isystem <clang-resource-dir>/include.
 *
 * Only symbols actually exported by the device sysroot libc.so are declared
 * (verified with readelf --dyn-syms): open/read/write/close/ioctl/socket,
 * fopen/fgets/fclose, fprintf/printf/puts/vsnprintf, malloc/calloc/free,
 * strcasecmp/strcmp/strlen/strerror, stat, getpwnam, chmod/chown, remove.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* ---- freestanding integer types ---- */
typedef __UINT8_TYPE__    uint8_t;
typedef __UINT16_TYPE__   uint16_t;
typedef __UINT32_TYPE__   uint32_t;
typedef __UINT64_TYPE__   uint64_t;
typedef __INT32_TYPE__    int32_t;
typedef __INT64_TYPE__    int64_t;
typedef __INTPTR_TYPE__   intptr_t;
typedef __UINTPTR_TYPE__  uintptr_t;
typedef __SIZE_TYPE__     size_t;
typedef __INT8_TYPE__     int8_t;
typedef __INT16_TYPE__    int16_t;
typedef int32_t           ssize_t;
typedef uint32_t          uid_t;
typedef uint32_t          gid_t;
typedef uint32_t          mode_t;
#ifndef offsetof
#define offsetof(T, m) __builtin_offsetof(T, m)
#endif
#define NULL            ((void *)0)

/* errno: Bionic exports __errno() (function returning int *). */
extern int *__errno(void);
#define errno (*__errno())

/* ---- open flags (ARM Linux uapi) ---- */
#define O_RDONLY  0x00000000
#define O_WRONLY  0x00000001
#define O_RDWR    0x00000002
#define O_CREAT   0x00000040
#define O_TRUNC   0x00000200
#define O_APPEND  0x00000400
#define O_NONBLOCK 0x00000800

/* ---- socket domain / type (Linux uapi) ---- */
#define AF_MSM_IPC 27   /* 0x1b Qualcomm IPC router */
#define SOCK_STREAM 2

/* ---- stat (ARM Linux uapi, 32-bit) ---- */
struct stat {
    uint32_t  st_dev;
    uint32_t  st_pad0[3];
    uint64_t  st_ino;
    uint32_t  st_mode;
    uint32_t  st_nlink;
    uint32_t  st_uid;
    uint32_t  st_gid;
    uint32_t  st_rdev;
    uint32_t  st_pad1[2];
    int64_t   st_size;
    int64_t   st_atime;
    int64_t   st_mtime;
    int64_t   st_ctime;
    int64_t   st_blksize;
    int64_t   st_blocks;
};
#define S_ISREG(m) (((m) & 0170000) == 0100000)
extern int stat(const char *pathname, struct stat *statbuf);

/* ---- passwd / getpwnam ---- */
struct passwd {
    char    *pw_name;
    char    *pw_passwd;
    uid_t    pw_uid;
    gid_t    pw_gid;
    char    *pw_gecos;
    char    *pw_dir;
    char    *pw_shell;
};
extern struct passwd *getpwnam(const char *name);

/* ---- libc ---- */
extern int   open(const char *pathname, int flags, ...);
extern int   close(int fd);
extern ssize_t read(int fd, void *buf, size_t count);
extern ssize_t write(int fd, const void *buf, size_t count);
extern int   ioctl(int fd, unsigned long request, ...);
extern int   socket(int domain, int type, int protocol);
extern int   remove(const char *pathname);
extern int   chmod(const char *pathname, mode_t mode);
extern int   chown(const char *pathname, uid_t owner, gid_t group);
extern int   fchmod(int fd, mode_t mode);
extern int   fchown(int fd, uid_t owner, gid_t group);
extern long  lseek(int fd, long offset, int whence);
extern int   unlink(const char *pathname);

extern int   fclose(void *fp);
extern void *stderr;
extern void *fopen(const char *pathname, const char *mode);
extern char *fgets(char *s, int size, void *fp);
extern int   fprintf(void *fp, const char *fmt, ...);
extern int   printf(const char *fmt, ...);
extern int   puts(const char *s);
extern int   vsnprintf(char *str, size_t size, const char *fmt, ...);
extern int   snprintf(char *str, size_t size, const char *fmt, ...);
extern unsigned long strtoul(const char *nptr, char **endptr, int base);
extern char *strchr(const char *s, int c);
extern int   strcasecmp(const char *s1, const char *s2);
extern int   strcmp(const char *s1, const char *s2);
extern char *strncpy(char *dest, const char *src, size_t n);
extern size_t strlen(const char *s);
extern char *strerror(int errnum);
extern int   strncmp(const char *s1, const char *s2, size_t n);
extern void *memset(void *s, int c, size_t n);
typedef uint32_t socklen_t;
extern int   bind(int fd, const void *addr, socklen_t addrlen);
extern int   listen(int fd, int backlog);

extern void *malloc(size_t size);
extern void *calloc(size_t nmemb, size_t size);
extern void  free(void *ptr);

/* ---- misc ---- */
extern void _exit(int status) __attribute__((noreturn));

#endif /* WP2_MIN_H */
