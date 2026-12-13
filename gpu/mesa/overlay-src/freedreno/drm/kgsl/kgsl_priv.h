/*
 * SPDX-License-Identifier: MIT
 */

#ifndef KGSL_PRIV_H_
#define KGSL_PRIV_H_

#include <stdint.h>
#include <sys/ioctl.h>

#include "freedreno_priv.h"
#include "freedreno_ringbuffer_sp.h"

#define KGSL_IOC_TYPE 0x09

#define KGSL_CONTEXT_NO_GMEM_ALLOC   0x00000002
#define KGSL_CONTEXT_SUBMIT_IB_LIST  0x00000004
#define KGSL_CONTEXT_PREAMBLE        0x00000010
#define KGSL_CONTEXT_PER_CONTEXT_TS  0x00000040
#define KGSL_CONTEXT_TYPE_SHIFT      20
#define KGSL_CONTEXT_TYPE_GL         1

#define KGSL_MEMFLAGS_GPUREADONLY    0x01000000
#define KGSL_CACHEMODE_SHIFT         26
#define KGSL_CACHEMODE_WRITECOMBINE  0
#define KGSL_CACHEMODE_WRITEBACK     3
#define KGSL_MEMTYPE_SHIFT           8
#define KGSL_MEMTYPE_COMMAND         16

#define KGSL_USER_MEM_TYPE_ION       3

#define KGSL_PROP_DEVICE_INFO        0x1
#define KGSL_PROP_VERSION            0x8
#define KGSL_PROP_GPU_RESET_STAT     0x9

#define KGSL_CTX_STAT_NO_ERROR                 0
#define KGSL_CTX_STAT_GUILTY_CONTEXT_RESET_EXT 1

#define KGSL_TIMESTAMP_RETIRED       2
#define KGSL_TIMESTAMP_EVENT_FENCE   2
#define KGSL_CMD_SYNCPOINT_TYPE_FENCE 1

#define KGSL_GPUMEM_CACHE_CLEAN      (1 << 0)
#define KGSL_GPUMEM_CACHE_INV        (1 << 1)

struct kgsl_devinfo {
   unsigned int device_id;
   unsigned int chip_id;
   unsigned int mmu_enabled;
   unsigned int gmem_gpubaseaddr;
   unsigned int gpu_id;
   unsigned int gmem_sizebytes;
};

struct kgsl_version {
   unsigned int drv_major;
   unsigned int drv_minor;
   unsigned int dev_major;
   unsigned int dev_minor;
};

struct kgsl_ibdesc {
   unsigned int gpuaddr;
   void *hostptr;
   unsigned int sizedwords;
   unsigned int ctrl;
};

struct kgsl_device_getproperty {
   unsigned int type;
   void *value;
   unsigned int sizebytes;
};
#define IOCTL_KGSL_DEVICE_GETPROPERTY \
   _IOWR(KGSL_IOC_TYPE, 0x2, struct kgsl_device_getproperty)

struct kgsl_device_waittimestamp_ctxtid {
   unsigned int context_id;
   unsigned int timestamp;
   unsigned int timeout;
};
#define IOCTL_KGSL_DEVICE_WAITTIMESTAMP_CTXTID \
   _IOW(KGSL_IOC_TYPE, 0x7, struct kgsl_device_waittimestamp_ctxtid)

struct kgsl_cmdstream_readtimestamp_ctxtid {
   unsigned int context_id;
   unsigned int type;
   unsigned int timestamp;
};
#define IOCTL_KGSL_CMDSTREAM_READTIMESTAMP_CTXTID \
   _IOWR(KGSL_IOC_TYPE, 0x16, struct kgsl_cmdstream_readtimestamp_ctxtid)

struct kgsl_cmdstream_freememontimestamp_ctxtid {
   unsigned int context_id;
   unsigned int gpuaddr;
   unsigned int type;
   unsigned int timestamp;
};
#define IOCTL_KGSL_CMDSTREAM_FREEMEMONTIMESTAMP_CTXTID \
   _IOW(KGSL_IOC_TYPE, 0x17, struct kgsl_cmdstream_freememontimestamp_ctxtid)

struct kgsl_drawctxt_create {
   unsigned int flags;
   unsigned int drawctxt_id;
};
#define IOCTL_KGSL_DRAWCTXT_CREATE \
   _IOWR(KGSL_IOC_TYPE, 0x13, struct kgsl_drawctxt_create)

struct kgsl_drawctxt_destroy {
   unsigned int drawctxt_id;
};
#define IOCTL_KGSL_DRAWCTXT_DESTROY \
   _IOW(KGSL_IOC_TYPE, 0x14, struct kgsl_drawctxt_destroy)

struct kgsl_map_user_mem {
   int fd;
   unsigned int gpuaddr;
   unsigned int len;
   unsigned int offset;
   unsigned int hostptr;
   unsigned int memtype;
   unsigned int flags;
};
#define IOCTL_KGSL_MAP_USER_MEM \
   _IOWR(KGSL_IOC_TYPE, 0x15, struct kgsl_map_user_mem)

struct kgsl_timestamp_event {
   int type;
   unsigned int timestamp;
   unsigned int context_id;
   void *priv;
   size_t len;
};
struct kgsl_timestamp_event_fence {
   int fence_fd;
};
#define IOCTL_KGSL_TIMESTAMP_EVENT \
   _IOWR(KGSL_IOC_TYPE, 0x33, struct kgsl_timestamp_event)

struct kgsl_gpumem_alloc_id {
   unsigned int id;
   unsigned int flags;
   unsigned int size;
   unsigned int mmapsize;
   unsigned long gpuaddr;
   unsigned int __pad[2];
};
#define IOCTL_KGSL_GPUMEM_ALLOC_ID \
   _IOWR(KGSL_IOC_TYPE, 0x34, struct kgsl_gpumem_alloc_id)

struct kgsl_gpumem_free_id {
   unsigned int id;
   unsigned int __pad;
};
#define IOCTL_KGSL_GPUMEM_FREE_ID \
   _IOWR(KGSL_IOC_TYPE, 0x35, struct kgsl_gpumem_free_id)

struct kgsl_gpumem_get_info {
   unsigned long gpuaddr;
   unsigned int id;
   unsigned int flags;
   unsigned int size;
   unsigned int mmapsize;
   unsigned long useraddr;
   unsigned int __pad[4];
};
#define IOCTL_KGSL_GPUMEM_GET_INFO \
   _IOWR(KGSL_IOC_TYPE, 0x36, struct kgsl_gpumem_get_info)

struct kgsl_gpumem_sync_cache {
   unsigned int gpuaddr;
   unsigned int id;
   unsigned int op;
   unsigned int __pad[2];
};
#define IOCTL_KGSL_GPUMEM_SYNC_CACHE \
   _IOW(KGSL_IOC_TYPE, 0x37, struct kgsl_gpumem_sync_cache)

struct kgsl_cmd_syncpoint_fence {
   int fd;
};
struct kgsl_cmd_syncpoint {
   int type;
   void *priv;
   unsigned int size;
};
struct kgsl_submit_commands {
   unsigned int context_id;
   unsigned int flags;
   struct kgsl_ibdesc *cmdlist;
   unsigned int numcmds;
   struct kgsl_cmd_syncpoint *synclist;
   unsigned int numsyncs;
   unsigned int timestamp;
   unsigned int __pad[4];
};
#define IOCTL_KGSL_SUBMIT_COMMANDS \
   _IOWR(KGSL_IOC_TYPE, 0x3D, struct kgsl_submit_commands)

struct kgsl_device {
   struct fd_device base;
   struct kgsl_devinfo info;
};
FD_DEFINE_CAST(fd_device, kgsl_device);

struct kgsl_pipe {
   struct fd_pipe base;
   uint32_t ctx_id;
   uint64_t ctx_faults;
   uint64_t global_faults;

   struct fd_bo *preamble;
};
FD_DEFINE_CAST(fd_pipe, kgsl_pipe);

struct kgsl_bo {
   struct fd_bo base;
   int import_fd;
   uint64_t iova;
   uint32_t free_ctx;
   uint32_t free_ts;
   uint32_t mmapsize;
};
FD_DEFINE_CAST(fd_bo, kgsl_bo);

int kgsl_ioctl(int fd, unsigned long request, void *arg);
int kgsl_get_prop(int fd, unsigned type, void *value, unsigned size);
bool kgsl_fd_is_kgsl(int fd);

struct fd_device *kgsl_device_new(int fd);
struct fd_bo *kgsl_bo_new(struct fd_device *dev, uint32_t size, uint32_t flags);
struct fd_bo *kgsl_bo_from_handle(struct fd_device *dev, uint32_t size,
                                  uint32_t handle);
struct fd_bo *kgsl_bo_from_dmabuf(struct fd_device *dev, int fd);
void kgsl_bo_close_handle(struct fd_bo *bo);
struct fd_pipe *kgsl_pipe_new(struct fd_device *dev, enum fd_pipe_id id,
                              uint32_t prio);
struct fd_submit *kgsl_submit_sp_new(struct fd_pipe *pipe);

#endif
