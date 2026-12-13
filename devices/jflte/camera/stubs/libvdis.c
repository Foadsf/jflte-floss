/*
 * libvdis.so - Clean-room no-op replacement for the Qualcomm VDIS (video
 * digital image stabilization) blob (jflte / msm8960, armv7-a softfp).
 *
 * Clean-room C11 reimplementation (Apache-2.0). The stock libvdis.so is a
 * 750 KB image-stabilization library that camera.vendor.msm8960.so links
 * against (DT_NEEDED) and resolves vsInit / vsSetOffset / vsSetZoomLevel /
 * vsSetLux / VDIS_1_0 from. It is stabilization-only: core camera preview does
 * not depend on it, so a graceful no-op is a correct clean-room replacement.
 *
 * Every entry below returns a success/neutral code so the camera HAL proceeds
 * without stabilization (degraded but functional). No proprietary Qualcomm
 * source was read or copied.
 *
 * DT_NEEDED: libc.so, liblog.so  (zero TEXTREL)
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* ---- freestanding integer types --------------------------------------- */
typedef __UINT32_TYPE__   uint32_t;
typedef __INT32_TYPE__    int32_t;
typedef __UINTPTR_TYPE__  uintptr_t;
#define NULL              ((void *)0)

/* ---- Bionic logging --------------------------------------------------- */
extern int __android_log_print(int prio, const char *tag, const char *fmt, ...)
    __attribute__((format (printf, 3, 4)));
#define LOG_TAG "vdis"
#define ALOGI(...)  __android_log_print(4, LOG_TAG, __VA_ARGS__)

/* A stable, non-NULL "module handle" so the camera HAL's VDIS init
 * (which rejects a NULL handle via cbz r0 after vsInit) can proceed
 * without stabilization. The handle is opaque to us; the HAL only
 * passes it back to the vsSet* no-ops below. */
static struct vdis_handle {
    uint32_t magic;
} g_vdis_handle = { 0x56444953u }; /* "VDIS" */

/*
 * vsInit - initialize the VDIS module. Stock returns a module handle.
 * We return a pointer to a stable no-op handle (never NULL): the HAL
 * proceeds without stabilization.
 */
int vsInit(void)
{
    ALOGI("vsInit: clean-room no-op (stabilization disabled)");
    return (int)(uintptr_t)&g_vdis_handle;
}

/*
 * vsSetOffset - set the stabilization offset. No-op, accepted.
 */
int vsSetOffset(int32_t x, int32_t y)
{
    (void)x; (void)y;
    return 0;
}

/*
 * vsSetZoomLevel - set the zoom level. No-op, accepted.
 */
int vsSetZoomLevel(int32_t level)
{
    (void)level;
    return 0;
}

/*
 * vsSetLux - set the ambient lux. No-op, accepted.
 */
int vsSetLux(int32_t lux)
{
    (void)lux;
    return 0;
}

/*
 * vsParamFree - release a VDIS parameter block. The camera HAL passes a
 * pointer previously allocated by stock VDIS; we never allocate, so this
 * is a no-op. Return value is ignored by the caller.
 */
void vsParamFree(void *ptr)
{
    (void)ptr;
}

/*
 * VDIS_1_0 - legacy VDIS entry point. No-op, accepted.
 */
int VDIS_1_0(void)
{
    return 0;
}
