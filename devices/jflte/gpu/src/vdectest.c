/*
 * vdectest: decode the first frames of an MP4 with the hardware decoder into
 * ByteBuffers in YUV420SemiPlanar (color-format 21), which makes the OMX
 * decoder convert its 64x32-tiled output with libC2D2. Writes frame N as
 * tightly packed NV12 to <out>.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: vdectest in.mp4 out.nv12 [frame] [color-format]\n"); return 2; }
    int want = argc > 3 ? atoi(argv[3]) : 0, cf = argc > 4 ? atoi(argv[4]) : 21;
    int fd = open(argv[1], O_RDONLY); struct stat st; fstat(fd, &st);
    AMediaExtractor *ex = AMediaExtractor_new();
    if (AMediaExtractor_setDataSourceFd(ex, fd, 0, st.st_size)) { puts("extractor failed"); return 1; }
    AMediaFormat *f = AMediaExtractor_getTrackFormat(ex, 0);
    const char *mime; AMediaFormat_getString(f, AMEDIAFORMAT_KEY_MIME, &mime);
    AMediaExtractor_selectTrack(ex, 0);
    AMediaCodec *c = AMediaCodec_createDecoderByType(mime);
    char *name = NULL; AMediaCodec_getName(c, &name);
    printf("decoder %s for %s\n", name ? name : "?", mime);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_COLOR_FORMAT, cf);
    if (AMediaCodec_configure(c, f, NULL, NULL, 0) || AMediaCodec_start(c)) { puts("configure/start failed"); return 1; }
    int got = 0, eos = 0, w = 0, h = 0, stride = 0, slice = 0, fmt = 0;
    for (int it = 0; it < 2000 && got <= want; it++) {
        if (!eos) {
            ssize_t i = AMediaCodec_dequeueInputBuffer(c, 10000);
            if (i >= 0) {
                size_t cap; uint8_t *b = AMediaCodec_getInputBuffer(c, i, &cap);
                ssize_t n = AMediaExtractor_readSampleData(ex, b, cap);
                if (n < 0) { AMediaCodec_queueInputBuffer(c, i, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM); eos = 1; }
                else { AMediaCodec_queueInputBuffer(c, i, 0, n, AMediaExtractor_getSampleTime(ex), 0); AMediaExtractor_advance(ex); }
            }
        }
        AMediaCodecBufferInfo info;
        ssize_t o = AMediaCodec_dequeueOutputBuffer(c, &info, 10000);
        if (o == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat *of = AMediaCodec_getOutputFormat(c);
            AMediaFormat_getInt32(of, AMEDIAFORMAT_KEY_WIDTH, &w); AMediaFormat_getInt32(of, AMEDIAFORMAT_KEY_HEIGHT, &h);
            AMediaFormat_getInt32(of, AMEDIAFORMAT_KEY_STRIDE, &stride); AMediaFormat_getInt32(of, "slice-height", &slice);
            AMediaFormat_getInt32(of, AMEDIAFORMAT_KEY_COLOR_FORMAT, &fmt);
            printf("output %dx%d stride %d slice %d color-format 0x%x\n", w, h, stride, slice, fmt);
            AMediaFormat_delete(of);
        } else if (o >= 0) {
            size_t sz; uint8_t *b = AMediaCodec_getOutputBuffer(c, o, &sz);
            if (info.size > 0 && got++ == want) {
                if (!stride) stride = w;
                if (!slice) slice = h;
                const uint8_t *p = b + info.offset;
                FILE *out = fopen(argv[2], "wb");
                for (int y = 0; y < h; y++) fwrite(p + (size_t)y * stride, 1, w, out);
                for (int y = 0; y < h / 2; y++) fwrite(p + (size_t)slice * stride + (size_t)y * stride, 1, w, out);
                fclose(out);
                printf("frame %d: %d bytes, wrote %dx%d NV12\n", want, info.size, w, h);
            }
            AMediaCodec_releaseOutputBuffer(c, o, false);
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) break;
        }
    }
    AMediaCodec_stop(c); AMediaCodec_delete(c); AMediaExtractor_delete(ex);
    if (got <= want) { puts("RESULT FAIL (no frame)"); return 1; }
    return 0;
}
