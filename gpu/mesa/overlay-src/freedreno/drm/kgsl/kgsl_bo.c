/*
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include "util/os_file.h"
#include "util/os_mman.h"
#include "util/u_math.h"

#include "kgsl_priv.h"

static int
kgsl_bo_offset(struct fd_bo *bo, uint64_t *offset)
{
   *offset = (uint64_t)bo->handle << 12;
   return 0;
}

static void *
kgsl_bo_map(struct fd_bo *bo)
{
   struct kgsl_bo *kgsl_bo = to_kgsl_bo(bo);

   if (kgsl_bo->import_fd >= 0)
      return os_mmap(0, bo->size, PROT_READ | PROT_WRITE, MAP_SHARED,
                     kgsl_bo->import_fd, 0);

   return os_mmap(0, bo->size, PROT_READ | PROT_WRITE, MAP_SHARED,
                  bo->dev->fd, (uint64_t)bo->handle << 12);
}

static int
kgsl_bo_cpu_prep(struct fd_bo *bo, struct fd_pipe *pipe, uint32_t op)
{
   return 0;
}

static int
kgsl_bo_madvise(struct fd_bo *bo, int willneed)
{
   return willneed;
}

static uint64_t
kgsl_bo_iova(struct fd_bo *bo)
{
   return to_kgsl_bo(bo)->iova;
}

static void
kgsl_bo_set_name(struct fd_bo *bo, const char *fmt, va_list ap)
{
}

static int
kgsl_bo_dmabuf(struct fd_bo *bo)
{
   struct kgsl_bo *kgsl_bo = to_kgsl_bo(bo);

   if (kgsl_bo->import_fd >= 0)
      return os_dupfd_cloexec(kgsl_bo->import_fd);

   errno = ENOTSUP;
   return -1;
}

static void
kgsl_bo_destroy(struct fd_bo *bo)
{
   struct kgsl_bo *kgsl_bo = to_kgsl_bo(bo);
   struct fd_fence *last = NULL;
   bool many = false;

   for (unsigned i = 0; i < bo->nr_fences; i++) {
      struct fd_fence *f = bo->fences[i];

      if (!fd_fence_after(f->ufence, f->pipe->control->fence))
         continue;

      fd_fence_flush(f);

      if (last && last->pipe != f->pipe)
         many = true;
      if (!last || fd_fence_after(f->ufence, last->ufence))
         last = f;
   }

   if (many) {
      for (unsigned i = 0; i < bo->nr_fences; i++) {
         struct fd_fence *f = bo->fences[i];
         f->pipe->funcs->wait(f->pipe, f, ~0ull);
      }
   } else if (last && last->kfence) {
      kgsl_bo->free_ctx = to_kgsl_pipe(last->pipe)->ctx_id;
      kgsl_bo->free_ts = last->kfence;
   } else if (last) {
      last->pipe->funcs->wait(last->pipe, last, ~0ull);
   }

   fd_bo_fini_common(bo);
}

static const struct fd_bo_funcs bo_funcs = {
   .offset = kgsl_bo_offset,
   .map = kgsl_bo_map,
   .cpu_prep = kgsl_bo_cpu_prep,
   .madvise = kgsl_bo_madvise,
   .iova = kgsl_bo_iova,
   .set_name = kgsl_bo_set_name,
   .dmabuf = kgsl_bo_dmabuf,
   .destroy = kgsl_bo_destroy,
};

static struct fd_bo *
kgsl_bo_wrap(struct fd_device *dev, const struct kgsl_gpumem_get_info *info,
             int import_fd)
{
   struct kgsl_bo *kgsl_bo = calloc(1, sizeof(*kgsl_bo));
   struct fd_bo *bo;

   if (!kgsl_bo)
      return NULL;

   kgsl_bo->import_fd = import_fd;
   kgsl_bo->iova = info->gpuaddr;
   kgsl_bo->mmapsize = info->mmapsize;

   bo = &kgsl_bo->base;
   bo->size = info->mmapsize ? info->mmapsize : info->size;
   bo->handle = info->id;
   bo->funcs = &bo_funcs;

   fd_bo_init_common(bo, dev);

   return bo;
}

static int
kgsl_bo_info(struct fd_device *dev, unsigned id, unsigned long gpuaddr,
             struct kgsl_gpumem_get_info *info)
{
   memset(info, 0, sizeof(*info));
   info->id = id;
   info->gpuaddr = gpuaddr;

   return kgsl_ioctl(dev->fd, IOCTL_KGSL_GPUMEM_GET_INFO, info);
}

struct fd_bo *
kgsl_bo_from_handle(struct fd_device *dev, uint32_t size, uint32_t handle)
{
   struct kgsl_gpumem_get_info info;

   if (kgsl_bo_info(dev, handle, 0, &info)) {
      ERROR_MSG("GPUMEM_GET_INFO(%u) failed: %s", handle, strerror(errno));
      return NULL;
   }

   return kgsl_bo_wrap(dev, &info, -1);
}

struct fd_bo *
kgsl_bo_new(struct fd_device *dev, uint32_t size, uint32_t flags)
{
   struct kgsl_gpumem_alloc_id req = {
      .size = align(size, 4096),
      .flags = KGSL_CACHEMODE_WRITECOMBINE << KGSL_CACHEMODE_SHIFT,
   };
   struct kgsl_gpumem_get_info info;
   struct fd_bo *bo;

   if (flags & FD_BO_GPUREADONLY)
      req.flags |= KGSL_MEMFLAGS_GPUREADONLY;

   if (kgsl_ioctl(dev->fd, IOCTL_KGSL_GPUMEM_ALLOC_ID, &req)) {
      ERROR_MSG("GPUMEM_ALLOC_ID(%u) failed: %s", req.size, strerror(errno));
      return NULL;
   }

   memset(&info, 0, sizeof(info));
   info.id = req.id;
   info.gpuaddr = req.gpuaddr;
   info.size = req.size;
   info.mmapsize = req.mmapsize;

   bo = kgsl_bo_wrap(dev, &info, -1);
   if (!bo) {
      struct kgsl_gpumem_free_id fr = { .id = req.id };
      kgsl_ioctl(dev->fd, IOCTL_KGSL_GPUMEM_FREE_ID, &fr);
   }

   return bo;
}

struct fd_bo *
kgsl_bo_from_dmabuf(struct fd_device *dev, int fd)
{
   struct kgsl_map_user_mem req = {
      .fd = fd,
      .len = 4096,
      .memtype = KGSL_USER_MEM_TYPE_ION,
   };
   struct kgsl_gpumem_get_info info;
   struct fd_bo *bo;
   int dup_fd;

   if (kgsl_ioctl(dev->fd, IOCTL_KGSL_MAP_USER_MEM, &req)) {
      ERROR_MSG("MAP_USER_MEM(dma-buf %d) failed: %s", fd, strerror(errno));
      return NULL;
   }

   if (kgsl_bo_info(dev, 0, req.gpuaddr, &info)) {
      ERROR_MSG("GPUMEM_GET_INFO(0x%x) failed: %s", req.gpuaddr, strerror(errno));
      return NULL;
   }

   dup_fd = os_dupfd_cloexec(fd);
   if (dup_fd < 0) {
      struct kgsl_gpumem_free_id fr = { .id = info.id };
      kgsl_ioctl(dev->fd, IOCTL_KGSL_GPUMEM_FREE_ID, &fr);
      return NULL;
   }

   info.mmapsize = info.size;
   bo = kgsl_bo_wrap(dev, &info, dup_fd);
   if (!bo) {
      struct kgsl_gpumem_free_id fr = { .id = info.id };
      kgsl_ioctl(dev->fd, IOCTL_KGSL_GPUMEM_FREE_ID, &fr);
      close(dup_fd);
      return NULL;
   }

   bo->alloc_flags |= FD_BO_SHARED;

   return bo;
}

void
kgsl_bo_close_handle(struct fd_bo *bo)
{
   struct kgsl_bo *kgsl_bo = to_kgsl_bo(bo);
   struct kgsl_gpumem_free_id req = { .id = bo->handle };
   bool freed = false;

   if (kgsl_bo->free_ts) {
      struct kgsl_cmdstream_freememontimestamp_ctxtid ts = {
         .context_id = kgsl_bo->free_ctx,
         .gpuaddr = kgsl_bo->iova,
         .type = KGSL_TIMESTAMP_RETIRED,
         .timestamp = kgsl_bo->free_ts,
      };
      freed = !kgsl_ioctl(bo->dev->fd, IOCTL_KGSL_CMDSTREAM_FREEMEMONTIMESTAMP_CTXTID, &ts);
   }

   if (!freed)
      kgsl_ioctl(bo->dev->fd, IOCTL_KGSL_GPUMEM_FREE_ID, &req);

   if (kgsl_bo->import_fd >= 0) {
      close(kgsl_bo->import_fd);
      kgsl_bo->import_fd = -1;
   }
}
