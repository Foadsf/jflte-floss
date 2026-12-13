// SPDX-License-Identifier: GPL-2.0-only
// egltest: offscreen GLES2 render through whatever libEGL is loaded; prints
// the renderer and checks pixels read back from a pbuffer.
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *vs =
    "attribute vec2 p; varying vec2 uv;\n"
    "void main() { uv = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }\n";
static const char *fs =
    "precision mediump float; varying vec2 uv;\n"
    "void main() { gl_FragColor = vec4(uv.x, uv.y, 0.25, 1.0); }\n";

static GLuint sh(GLenum t, const char *src)
{
    GLuint s = glCreateShader(t);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[512]; glGetShaderInfoLog(s, sizeof log, NULL, log); printf("shader: %s\n", log); exit(3); }
    return s;
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

int main(int argc, char **argv)
{
    int W = 256, H = 256, frames = argc > 1 ? atoi(argv[1]) : 1;
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint maj, min;
    if (!eglInitialize(d, &maj, &min)) { printf("eglInitialize failed 0x%x\n", eglGetError()); return 1; }
    printf("EGL %d.%d vendor %s\n", maj, min, eglQueryString(d, EGL_VENDOR));
    const EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                          EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    EGLConfig c; EGLint n = 0;
    if (!eglChooseConfig(d, ca, &c, 1, &n) || n < 1) { printf("no config 0x%x\n", eglGetError()); return 1; }
    const EGLint sa[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    EGLSurface s = eglCreatePbufferSurface(d, c, sa);
    if (s == EGL_NO_SURFACE) { printf("pbuffer failed 0x%x\n", eglGetError()); return 1; }
    const EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, xa);
    if (x == EGL_NO_CONTEXT || !eglMakeCurrent(d, s, s, x)) { printf("context failed 0x%x\n", eglGetError()); return 1; }
    printf("GL_RENDERER %s\nGL_VERSION %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));

    GLuint p = glCreateProgram();
    glAttachShader(p, sh(GL_VERTEX_SHADER, vs));
    glAttachShader(p, sh(GL_FRAGMENT_SHADER, fs));
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    glUseProgram(p);
    static const float tri[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
    glEnableVertexAttribArray(0);

    double t0 = now();
    for (int f = 0; f < frames; f++) {
        glClearColor(1, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glViewport(0, 0, W, H / 2);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glViewport(0, 0, W, H);
        glFlush();
    }
    unsigned char *px = malloc(W * H * 4);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
    double t1 = now();
    printf("%d frames in %.3f s; gl error 0x%x\n", frames, t1 - t0, glGetError());

    int bad = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            unsigned char *q = px + 4 * (y * W + x);
            int er, eg, eb;
            if (y >= H / 2) { er = 255; eg = 0; eb = 0; }
            else { er = (int)((x + 0.5) / W * 255 + 0.5); eg = (int)((y + 0.5) / (H / 2) * 255 + 0.5); eb = 64; }
            if (abs(q[0] - er) > 3 || abs(q[1] - eg) > 3 || abs(q[2] - eb) > 3 || q[3] != 255) bad++;
        }
    unsigned char *a = px + 4 * (10 * W + 20), *b = px + 4 * ((H - 10) * W + 20);
    printf("pixel(20,10) %d %d %d %d  pixel(20,%d) %d %d %d %d\n", a[0], a[1], a[2], a[3], H - 10, b[0], b[1], b[2], b[3]);
    printf("RESULT %s (%d of %d pixels off)\n", bad ? "FAIL" : "PASS", bad, W * H);
    eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglTerminate(d);
    return bad ? 2 : 0;
}
