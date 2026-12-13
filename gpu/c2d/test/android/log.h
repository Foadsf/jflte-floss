/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include <stdio.h>
#define ANDROID_LOG_ERROR 6
#define __android_log_print(p, t, ...) (fprintf(stderr, __VA_ARGS__), fputc('\n', stderr))
