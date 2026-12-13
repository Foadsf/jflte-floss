/*
 * yuvtest: check YUV EGLImage import through the GL driver.
 *   nv21  : AHardwareBuffer YCrCb_420_SP (HAL 17) filled with gradients
 *   tiled : QCOM 64x32-tiled NV12 (HAL 0x7FA30C03) in an ION buffer
 * Each image is sampled with samplerExternalOES into a pbuffer and compared
 * with a BT.601 limited-range reference. Prints RESULT PASS/FAIL.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>

/* ---- minimal ANativeWindowBuffer / native_handle (system/window.h ABI) ---- */
typedef struct { int version, numFds, numInts, data[4]; } nh_t;
typedef struct anb_base { int magic, version; void *reserved[4];
    void (*incRef)(struct anb_base *); void (*decRef)(struct anb_base *); } anb_base;
typedef struct { anb_base common; int width, height, stride, format, usage_deprecated;
    uintptr_t layerCount; void *reserved[1]; const nh_t *handle; uint64_t usage;
    void *reserved_proc[8 - (sizeof(uint64_t) / sizeof(void *))]; } anwb_t;
static void noref(anb_base *b) { (void)b; }

/* ---- ION (msm 3.4) ---- */
struct ion_alloc { size_t len, align; unsigned heap_mask, flags; void *handle; };
struct ion_fd { void *handle; int fd; };
#define ION_ALLOC _IOWR('I', 0, struct ion_alloc)
#define ION_MAP   _IOWR('I', 2, struct ion_fd)

static int clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static void yuv2rgb(int y, int u, int v, int *rgb)
{
    double Y = 1.164 * (y - 16), U = u - 128, V = v - 128;
    rgb[0] = clamp8((int)(Y + 1.596 * V + 0.5));
    rgb[1] = clamp8((int)(Y - 0.392 * U - 0.813 * V + 0.5));
    rgb[2] = clamp8((int)(Y + 2.017 * U + 0.5));
}
static int pY(int x, int y, int w, int h) { return 16 + (x * 219) / (w - 1) / 2 + (y * 219) / (h - 1) / 2; }
static int pU(int cx, int cy, int cw, int ch) { (void)cy; (void)ch; return 64 + cx * 128 / (cw - 1); }
static int pV(int cx, int cy, int cw, int ch) { (void)cx; (void)cw; return 64 + cy * 128 / (ch - 1); }

static size_t tile_pos(size_t x, size_t y, size_t w, size_t h)
{ size_t f = x + (y & ~1u) * w; if (y & 1) f += (x & ~3u) + 2; else if ((h & 1) == 0 || y != h - 1) f += (x + 2) & ~3u; return f; }

static EGLDisplay dpy; static EGLContext ctx; static EGLSurface surf;
static PFNEGLCREATEIMAGEKHRPROC createImage; static PFNEGLDESTROYIMAGEKHRPROC destroyImage;
static PFNGLEGLIMAGETARGETTEXTURE2DOESPROC targetTex;

static GLuint prog(void)
{
    const char *vs = "attribute vec2 p; varying vec2 t; void main(){ t = p*0.5+0.5; gl_Position = vec4(p,0.0,1.0); }";
    const char *fs = "#extension GL_OES_EGL_image_external : require\nprecision mediump float; varying vec2 t; uniform samplerExternalOES s; void main(){ gl_FragColor = texture2D(s, t); }";
    GLuint p = glCreateProgram(), v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &vs, NULL); glCompileShader(v); glShaderSource(f, 1, &fs, NULL); glCompileShader(f);
    GLint ok; glGetShaderiv(f, GL_COMPILE_STATUS, &ok); if (!ok) { char l[512]; glGetShaderInfoLog(f, 512, NULL, l); printf("fs: %s\n", l); }
    glAttachShader(p, v); glAttachShader(p, f); glBindAttribLocation(p, 0, "p"); glLinkProgram(p);
    return p;
}

/* sample an image into the w x h pbuffer and compare with the reference */
static int check(const char *name, EGLImageKHR img, int w, int h)
{
    if (img == EGL_NO_IMAGE_KHR) { printf("%s: eglCreateImageKHR failed 0x%x\n", name, eglGetError()); return 1; }
    GLuint tex; glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    targetTex(GL_TEXTURE_EXTERNAL_OES, img);
    static const float q[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    GLuint p = prog(); glUseProgram(p);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, q); glEnableVertexAttribArray(0);
    glViewport(0, 0, w, h); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    uint8_t *px = malloc((size_t)w * h * 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    int bad = 0, maxd = 0, cw = w / 2, ch = h / 2;
    for (int y = 1; y < h - 1; y++) for (int x = 1; x < w - 1; x++) {
        int rgb[3], cx = x / 2, cy = y / 2;
        yuv2rgb(pY(x, y, w, h), pU(cx, cy, cw, ch), pV(cx, cy, cw, ch), rgb);
        const uint8_t *o = px + ((size_t)y * w + x) * 4;   /* row 0 of readback = image row 0 (t flipped) */
        for (int c = 0; c < 3; c++) { int d = abs(o[c] - rgb[c]); if (d > maxd) maxd = d; if (d > 6) bad++; }
    }
    printf("%s %dx%d: GL error 0x%x, channels off by >6: %d, max diff %d\n", name, w, h, glGetError(), bad, maxd);
    free(px); glDeleteTextures(1, &tex);
    return bad != 0;
}

static int test_nv21(int w, int h)
{
    AHardwareBuffer_Desc d = { .width = w, .height = h, .layers = 1, .format = 0x11,
        .usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN };
    AHardwareBuffer *b = NULL;
    if (AHardwareBuffer_allocate(&d, &b)) { printf("nv21: allocate failed\n"); return 1; }
    AHardwareBuffer_Planes pl;
    if (AHardwareBuffer_lockPlanes(b, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, NULL, &pl)) { printf("nv21: lockPlanes failed\n"); return 1; }
    uint8_t *Y = pl.planes[0].data, *U = pl.planes[1].data, *V = pl.planes[2].data;
    printf("nv21: planes %u, y stride %u, uv stride %u, uv step %u, cr-cb %d\n", pl.planeCount,
           pl.planes[0].rowStride, pl.planes[1].rowStride, pl.planes[1].pixelStride, (int)(V - U));
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) Y[(size_t)y * pl.planes[0].rowStride + x] = pY(x, y, w, h);
    for (int y = 0; y < h / 2; y++) for (int x = 0; x < w / 2; x++) {
        U[(size_t)y * pl.planes[1].rowStride + x * pl.planes[1].pixelStride] = pU(x, y, w / 2, h / 2);
        V[(size_t)y * pl.planes[2].rowStride + x * pl.planes[2].pixelStride] = pV(x, y, w / 2, h / 2);
    }
    AHardwareBuffer_unlock(b, NULL);
    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC gnc = (void *)eglGetProcAddress("eglGetNativeClientBufferANDROID");
    EGLint attr[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
    EGLImageKHR img = createImage(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, gnc(b), attr);
    int r = check("nv21", img, w, h);
    if (img != EGL_NO_IMAGE_KHR) destroyImage(dpy, img);
    AHardwareBuffer_release(b);
    return r;
}

static int test_tiled(int w, int h)
{
    size_t tw = (w - 1) / 64 + 1, twa = (tw + 1) & ~1u, thl = (h - 1) / 32 + 1, thc = (h / 2 - 1) / 32 + 1;
    size_t lsz = (twa * thl * 2048 + 8191) & ~8191u, csz = (twa * thc * 2048 + 8191) & ~8191u;
    int ion = open("/dev/ion", O_RDONLY);
    struct ion_alloc a = { lsz + csz, 4096, 1u << 25, 0, 0 };
    struct ion_fd f = { 0, -1 };
    if (ion < 0 || ioctl(ion, ION_ALLOC, &a) || (f.handle = a.handle, ioctl(ion, ION_MAP, &f))) { printf("tiled: ion failed\n"); return 1; }
    uint8_t *t = mmap(NULL, lsz + csz, PROT_READ | PROT_WRITE, MAP_SHARED, f.fd, 0);
    memset(t, 0, lsz + csz);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++)
        t[tile_pos(x / 64, y / 32, twa, thl) * 2048 + (y % 32) * 64 + x % 64] = pY(x, y, w, h);
    for (int y = 0; y < h / 2; y++) for (int x = 0; x < w / 2; x++) {
        uint8_t *c = t + lsz + tile_pos(x / 32, y / 32, twa, thc) * 2048 + (y % 32) * 64 + (x % 32) * 2;
        c[0] = pU(x, y, w / 2, h / 2); c[1] = pV(x, y, w / 2, h / 2);
    }
    munmap(t, lsz + csz);
    nh_t nh = { sizeof(int) * 3, 1, 0, { f.fd } };
    anwb_t b; memset(&b, 0, sizeof b);
    b.common.magic = ('_' << 24) | ('b' << 16) | ('f' << 8) | 'r'; b.common.version = sizeof b;
    b.common.incRef = b.common.decRef = noref;
    b.width = w; b.height = h; b.stride = w; b.format = 0x7FA30C03; b.handle = &nh;
    EGLint attr[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
    EGLImageKHR img = createImage(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, (EGLClientBuffer)&b, attr);
    char name[32]; snprintf(name, sizeof name, "tiled");
    int r = check(name, img, w, h);
    if (img != EGL_NO_IMAGE_KHR) destroyImage(dpy, img);
    close(f.fd); close(ion);
    return r;
}

int main(void)
{
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY); eglInitialize(dpy, NULL, NULL);
    EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                    EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    EGLConfig cfg; EGLint n; eglChooseConfig(dpy, ca, &cfg, 1, &n);
    EGLint sa[] = { EGL_WIDTH, 1440, EGL_HEIGHT, 1080, EGL_NONE };
    surf = eglCreatePbufferSurface(dpy, cfg, sa);
    EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, xa); eglMakeCurrent(dpy, surf, surf, ctx);
    printf("GL_RENDERER %s\n", glGetString(GL_RENDERER));
    createImage = (void *)eglGetProcAddress("eglCreateImageKHR");
    destroyImage = (void *)eglGetProcAddress("eglDestroyImageKHR");
    targetTex = (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    int fail = 0;
    fail |= test_nv21(640, 480);
    fail |= test_nv21(1440, 1080);
    fail |= test_tiled(854, 480);
    fail |= test_tiled(1280, 720);
    printf("RESULT %s\n", fail ? "FAIL" : "PASS");
    return fail;
}
