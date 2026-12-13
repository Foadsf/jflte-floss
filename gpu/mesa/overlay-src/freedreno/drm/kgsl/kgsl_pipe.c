/*
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <unistd.h>

#include "util/libsync.h"

#include "kgsl_priv.h"

static int
kgsl_pipe_get_param(struct fd_pipe *pipe, enum fd_param_id param, uint64_t *value)
{
   struct kgsl_device *kgsl_dev = to_kgsl_device(pipe->dev);

   switch (param) {
   case FD_DEVICE_ID:
   case FD_GPU_ID:
      *value = kgsl_dev->info.gpu_id;
      return 0;
   case FD_GMEM_SIZE:
      *value = kgsl_dev->info.gmem_sizebytes;
      return 0;
   case FD_GMEM_BASE:
      *value = kgsl_dev->info.gmem_gpubaseaddr;
      return 0;
   case FD_CHIP_ID:
      *value = kgsl_dev->info.chip_id;
      return 0;
   case FD_MAX_FREQ:
      *value = 400000000;
      return 0;
   case FD_NR_PRIORITIES:
      *value = 1;
      return 0;
   case FD_CTX_FAULTS:
   case FD_GLOBAL_FAULTS: {
      struct kgsl_pipe *kgsl_pipe = to_kgsl_pipe(pipe);
      uint32_t stat = kgsl_pipe->ctx_id;
      if (!kgsl_get_prop(pipe->dev->fd, KGSL_PROP_GPU_RESET_STAT, &stat, sizeof(stat)) &&
          stat != KGSL_CTX_STAT_NO_ERROR) {
         if (stat == KGSL_CTX_STAT_GUILTY_CONTEXT_RESET_EXT)
            kgsl_pipe->ctx_faults++;
         kgsl_pipe->global_faults++;
      }
      *value = param == FD_CTX_FAULTS ? kgsl_pipe->ctx_faults : kgsl_pipe->global_faults;
      return 0;
   }
   case FD_SUSPEND_COUNT:
      *value = 0;
      return 0;
   case FD_VA_SIZE:
      *value = 0x100000000ull;
      return 0;
   default:
      errno = EINVAL;
      return -1;
   }
}

static int
kgsl_pipe_set_param(struct fd_pipe *pipe, enum fd_param_id param, uint64_t value)
{
   errno = EINVAL;
   return -1;
}

static int
kgsl_pipe_wait(struct fd_pipe *pipe, const struct fd_fence *fence, uint64_t timeout)
{
   struct kgsl_pipe *kgsl_pipe = to_kgsl_pipe(pipe);
   struct kgsl_device_waittimestamp_ctxtid req = {
      .context_id = kgsl_pipe->ctx_id,
      .timestamp = fence->kfence,
   };
   bool forever = timeout == ~0ull;
   uint64_t ms = forever ? 10000 : (timeout + 999999) / 1000000;
   int ret;

   do {
      req.timeout = ms > 10000 ? 10000 : (unsigned)ms;
      ret = kgsl_ioctl(pipe->dev->fd, IOCTL_KGSL_DEVICE_WAITTIMESTAMP_CTXTID, &req);
      if (!ret)
         return 0;
      if (errno != ETIMEDOUT) {
         ERROR_MSG("wait for timestamp %u failed: %s", fence->kfence, strerror(errno));
         return -errno;
      }
      if (!forever) {
         if (ms <= 10000)
            return -ETIMEDOUT;
         ms -= 10000;
      }
   } while (true);
}

static void
kgsl_pipe_destroy(struct fd_pipe *pipe)
{
   struct kgsl_pipe *kgsl_pipe = to_kgsl_pipe(pipe);
   struct kgsl_drawctxt_destroy req = { .drawctxt_id = kgsl_pipe->ctx_id };

   fd_pipe_sp_ringpool_fini(pipe);

   if (kgsl_pipe->preamble)
      fd_bo_del(kgsl_pipe->preamble);

   if (kgsl_pipe->ctx_id)
      kgsl_ioctl(pipe->dev->fd, IOCTL_KGSL_DRAWCTXT_DESTROY, &req);

   free(kgsl_pipe);
}

static int
flush_submit_list(struct list_head *submit_list)
{
   struct fd_submit_sp *fd_submit = to_fd_submit_sp(last_submit(submit_list));
   struct fd_pipe *pipe = fd_submit->base.pipe;
   struct kgsl_pipe *kgsl_pipe = to_kgsl_pipe(pipe);
   unsigned nr_cmds = 1;
   int ret;

   foreach_submit (submit, submit_list)
      nr_cmds += to_fd_ringbuffer_sp(submit->primary)->u.nr_cmds;

   struct kgsl_ibdesc *cmds = calloc(nr_cmds, sizeof(*cmds));
   unsigned idx = 0;

   cmds[idx].gpuaddr = kgsl_pipe->preamble->iova;
   cmds[idx].hostptr = kgsl_pipe->preamble->map;
   cmds[idx].sizedwords = 2;
   idx++;

   foreach_submit_safe (submit, submit_list) {
      struct fd_ringbuffer_sp *primary = to_fd_ringbuffer_sp(submit->primary);

      for (unsigned i = 0; i < primary->u.nr_cmds; i++) {
         struct fd_bo *ring_bo = primary->u.cmds[i].ring_bo;
         cmds[idx].gpuaddr = ring_bo->iova + primary->offset;
         cmds[idx].hostptr = NULL;
         cmds[idx].sizedwords = primary->u.cmds[i].size / 4;
         idx++;
      }

      if (submit == last_submit(submit_list))
         break;

      list_del(&submit->node);
      fd_submit_del(submit);
   }

   struct kgsl_cmd_syncpoint_fence sync_fence = { .fd = fd_submit->in_fence_fd };
   struct kgsl_cmd_syncpoint sync = {
      .type = KGSL_CMD_SYNCPOINT_TYPE_FENCE,
      .priv = &sync_fence,
      .size = sizeof(sync_fence),
   };
   struct kgsl_submit_commands req = {
      .context_id = kgsl_pipe->ctx_id,
      .flags = KGSL_CONTEXT_SUBMIT_IB_LIST,
      .cmdlist = cmds,
      .numcmds = idx,
   };

   if (fd_submit->in_fence_fd != -1) {
      req.synclist = &sync;
      req.numsyncs = 1;
   }

   ret = kgsl_ioctl(pipe->dev->fd, IOCTL_KGSL_SUBMIT_COMMANDS, &req);
   if (ret && errno == EPROTO)
      ret = 0;

   if (ret) {
      ERROR_MSG("submit of %u IBs failed: %s", idx, strerror(errno));
   } else {
      fd_submit->out_fence->kfence = req.timestamp;
      fd_submit->out_fence->fence_fd = -1;

      if (fd_submit->out_fence->use_fence_fd) {
         struct kgsl_timestamp_event_fence ev_fence = { .fence_fd = -1 };
         struct kgsl_timestamp_event ev = {
            .type = KGSL_TIMESTAMP_EVENT_FENCE,
            .timestamp = req.timestamp,
            .context_id = kgsl_pipe->ctx_id,
            .priv = &ev_fence,
            .len = sizeof(ev_fence),
         };

         if (kgsl_ioctl(pipe->dev->fd, IOCTL_KGSL_TIMESTAMP_EVENT, &ev))
            ERROR_MSG("fence for timestamp %u failed: %s", req.timestamp, strerror(errno));
         else
            fd_submit->out_fence->fence_fd = ev_fence.fence_fd;
      }
   }

   free(cmds);

   if (fd_submit->in_fence_fd != -1)
      close(fd_submit->in_fence_fd);

   return ret;
}

struct fd_submit *
kgsl_submit_sp_new(struct fd_pipe *pipe)
{
   return fd_submit_sp_new(pipe, flush_submit_list);
}

static const struct fd_pipe_funcs funcs = {
   .ringbuffer_new_object = fd_ringbuffer_sp_new_object,
   .submit_new = kgsl_submit_sp_new,
   .flush = fd_pipe_sp_flush,
   .get_param = kgsl_pipe_get_param,
   .set_param = kgsl_pipe_set_param,
   .wait = kgsl_pipe_wait,
   .destroy = kgsl_pipe_destroy,
};

struct fd_pipe *
kgsl_pipe_new(struct fd_device *dev, enum fd_pipe_id id, uint32_t prio)
{
   struct kgsl_drawctxt_create req = {
      .flags = KGSL_CONTEXT_PREAMBLE | KGSL_CONTEXT_NO_GMEM_ALLOC |
               KGSL_CONTEXT_PER_CONTEXT_TS |
               (KGSL_CONTEXT_TYPE_GL << KGSL_CONTEXT_TYPE_SHIFT),
   };
   struct kgsl_pipe *kgsl_pipe;
   struct fd_pipe *pipe;

   if (id != FD_PIPE_3D)
      return NULL;

   if (kgsl_ioctl(dev->fd, IOCTL_KGSL_DRAWCTXT_CREATE, &req)) {
      ERROR_MSG("DRAWCTXT_CREATE failed: %s", strerror(errno));
      return NULL;
   }

   kgsl_pipe = calloc(1, sizeof(*kgsl_pipe));
   if (!kgsl_pipe) {
      struct kgsl_drawctxt_destroy d = { .drawctxt_id = req.drawctxt_id };
      kgsl_ioctl(dev->fd, IOCTL_KGSL_DRAWCTXT_DESTROY, &d);
      return NULL;
   }

   pipe = &kgsl_pipe->base;
   pipe->dev = dev;
   pipe->funcs = &funcs;
   kgsl_pipe->ctx_id = req.drawctxt_id;

   fd_pipe_sp_ringpool_init(pipe);

   kgsl_pipe->preamble = kgsl_bo_new(dev, 4096, FD_BO_GPUREADONLY);
   if (!kgsl_pipe->preamble)
      goto fail;

   uint32_t *nop = fd_bo_map(kgsl_pipe->preamble);
   if (!nop)
      goto fail;
   nop[0] = 0xc0001000;
   nop[1] = 0x00000000;

   return pipe;

fail:
   kgsl_pipe_destroy(pipe);
   return NULL;
}
