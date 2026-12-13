/*
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <unistd.h>

#include "util/log.h"
#include "util/os_time.h"
#include "util/simple_mtx.h"
#include "util/u_debug.h"

#include "kgsl_priv.h"

static struct {
   int enabled;
   simple_mtx_t lock;
   int64_t last;
   uint32_t count[64];
   int64_t ns[64];
} stats = { -1, SIMPLE_MTX_INITIALIZER };

static void
stats_account(unsigned long request, int64_t t0)
{
   int64_t t1 = os_time_get_nano();
   unsigned nr = _IOC_NR(request) & 63;

   simple_mtx_lock(&stats.lock);
   stats.count[nr]++;
   stats.ns[nr] += t1 - t0;
   if (!stats.last)
      stats.last = t1;
   if (t1 - stats.last > 5000000000ll) {
      char buf[512];
      int n = 0;
      for (unsigned i = 0; i < 64; i++) {
         if (stats.count[i])
            n += snprintf(buf + n, sizeof(buf) - n, " %02x:%u/%lldus", i,
                          stats.count[i], (long long)(stats.ns[i] / 1000));
         stats.count[i] = 0;
         stats.ns[i] = 0;
      }
      mesa_logi("kgsl 5s:%s", buf);
      stats.last = t1;
   }
   simple_mtx_unlock(&stats.lock);
}

int
kgsl_ioctl(int fd, unsigned long request, void *arg)
{
   int ret;
   int64_t t0 = 0;

   if (stats.enabled < 0)
      stats.enabled = debug_get_bool_option("FD_KGSL_STATS", false);
   if (stats.enabled)
      t0 = os_time_get_nano();

   do {
      ret = ioctl(fd, request, arg);
   } while (ret == -1 && (errno == EINTR || errno == EAGAIN));

   if (stats.enabled)
      stats_account(request, t0);

   return ret;
}

int
kgsl_get_prop(int fd, unsigned type, void *value, unsigned size)
{
   struct kgsl_device_getproperty req = {
      .type = type,
      .value = value,
      .sizebytes = size,
   };

   return kgsl_ioctl(fd, IOCTL_KGSL_DEVICE_GETPROPERTY, &req);
}

bool
kgsl_fd_is_kgsl(int fd)
{
   struct kgsl_devinfo info;

   return fd >= 0 && !kgsl_get_prop(fd, KGSL_PROP_DEVICE_INFO, &info, sizeof(info));
}

static void
kgsl_device_destroy(struct fd_device *dev)
{
}

static const struct fd_device_funcs funcs = {
   .bo_new = kgsl_bo_new,
   .bo_from_handle = kgsl_bo_from_handle,
   .bo_from_dmabuf = kgsl_bo_from_dmabuf,
   .bo_close_handle = kgsl_bo_close_handle,
   .pipe_new = kgsl_pipe_new,
   .destroy = kgsl_device_destroy,
};

struct fd_device *
kgsl_device_new(int fd)
{
   struct kgsl_device *kgsl_dev;
   struct fd_device *dev;
   struct kgsl_devinfo info;

   if (kgsl_get_prop(fd, KGSL_PROP_DEVICE_INFO, &info, sizeof(info)))
      return NULL;

   if (info.gpu_id >= 500) {
      ERROR_MSG("unsupported kgsl gpu id %u", info.gpu_id);
      return NULL;
   }

   kgsl_dev = calloc(1, sizeof(*kgsl_dev));
   if (!kgsl_dev)
      return NULL;

   kgsl_dev->info = info;

   dev = &kgsl_dev->base;
   dev->funcs = &funcs;
   dev->version = FD_VERSION_ROBUSTNESS;
   dev->is_kgsl = true;
   dev->bo_size = sizeof(struct kgsl_bo);

   return dev;
}
