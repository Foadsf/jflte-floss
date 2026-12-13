/*
 * libmmcamera_faceproc.so - Clean-room no-op replacement for the Qualcomm
 * face-processing blob (jflte / msm8960, armv7-a softfp).
 *
 * Clean-room C11 reimplementation (Apache-2.0). The stock library is ~1.1 MB,
 * carries TEXTREL relocations, and is loaded via dlopen by liboemcamera.so /
 * libmmcamera_frameproc.so. liboemcamera.so already tolerates its absence
 * ("libmmcamera_faceproc.so lib doesn't exist"), so face detection is an
 * optional, non-essential feature. A graceful no-op is therefore a correct
 * clean-room replacement that removes the TEXTREL hazard.
 *
 * Each entry below returns a failure / neutral code so callers degrade
 * gracefully (face detection disabled). No proprietary Qualcomm source was
 * read or copied.
 *
 * DT_NEEDED: libc.so, liblog.so  (zero TEXTREL)
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* ---- freestanding integer types --------------------------------------- */
typedef __UINT32_TYPE__   uint32_t;
typedef __INT32_TYPE__    int32_t;
#define NULL              ((void *)0)

/* ---- Bionic logging --------------------------------------------------- */
extern int __android_log_print(int prio, const char *tag, const char *fmt, ...)
    __attribute__((format (printf, 3, 4)));
#define LOG_TAG "faceproc"
#define ALOGI(...)  __android_log_print(4, LOG_TAG, __VA_ARGS__)

/* ---- Face-detection engine entry points (dlopen'd by camera stack) ----- */

/*
 * faceproc_engine_create - create a face-detection handle.
 * Returns NULL so the caller disables face detection.
 */
void *faceproc_engine_create(void)
{
    ALOGI("faceproc_engine_create: clean-room no-op (face detection disabled)");
    return NULL;
}

/*
 * faceproc_engine_destroy - destroy a face-detection handle.
 */
int faceproc_engine_destroy(void *handle)
{
    (void)handle;
    return -1;
}

/*
 * faceproc_engine_config - configure the engine.
 */
int faceproc_engine_config(void *handle, void *params)
{
    (void)handle; (void)params;
    return -1;
}

/*
 * faceproc_engine_run - run face detection on a frame.
 */
int faceproc_engine_run(void *handle, void *frame)
{
    (void)handle; (void)frame;
    return -1;
}

/*
 * faceproc_engine_get_output - retrieve detection results.
 */
int faceproc_engine_get_output(void *handle, void *result)
{
    (void)handle; (void)result;
    return -1;
}

/*
 * faceproc_register_frame - register a frame buffer.
 */
int faceproc_register_frame(void *handle, void *frame)
{
    (void)handle; (void)frame;
    return -1;
}

/*
 * FACEPROC_GetVersion - report the library version.
 */
int32_t FACEPROC_GetVersion(void)
{
    return 0;
}
