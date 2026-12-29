/* SPDX-License-Identifier: Apache-2.0 */
/* Host stand-in for the NDK header: logs go to stderr if LOG is set. */
#pragma once
#include <stdio.h>
#include <stdlib.h>
enum { ANDROID_LOG_INFO = 4, ANDROID_LOG_WARN = 5, ANDROID_LOG_ERROR = 6 };
#define __android_log_print(prio, tag, ...) \
    ((void)(prio), getenv("LOG") ? (fprintf(stderr, "%s: ", tag), fprintf(stderr, __VA_ARGS__), fputc('\n', stderr)) : 0)
