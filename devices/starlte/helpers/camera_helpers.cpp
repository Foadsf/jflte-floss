// SPDX-License-Identifier: Apache-2.0
/*
 * Two small libraries libexynoscamera3.so links against, one per build:
 *   PLUGIN  libuniplugin.so  loader for Samsung's picture-processing plug-ins. None of the 40 plug-ins it knows is on
 *                            this phone, so loading one fails, which the camera code handles: it skips the step.
 *   MARKER  libuniapi.so     collects named data blocks and writes them one after the other for a JPEG's APP segment.
 */
#include <android/log.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#define API __attribute__((visibility("default")))

#ifdef PLUGIN
extern "C" {
API void *uni_plugin_load(const char *name) { __android_log_print(ANDROID_LOG_INFO, "uniplugin", "no plug-in %s", name ? name : "(null)"); return nullptr; }
API int uni_plugin_unload(void **) { return -EINVAL; }
API int uni_plugin_init(void *) { return -EINVAL; }
API int uni_plugin_deinit(void *) { return -EINVAL; }
API int uni_plugin_process(void *) { return -EINVAL; }
API int uni_plugin_set(void *, const char *, int, void *) { return -EINVAL; }
API int uni_plugin_get(void *, const char *, int, void *) { return -EINVAL; }
}
#endif

#ifdef MARKER
#include <pthread.h>
// A block is written as its name, the data length (16 bit, big endian) and the data. Each camera has its own list.
struct Block { Block *next; char *name; char *data; int size; };
static Block *lists[10];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
struct Lock { Lock() { pthread_mutex_lock(&lock); } ~Lock() { pthread_mutex_unlock(&lock); } };

static int total(int list) {
    int n = 0;
    for (Block *b = lists[list]; b; b = b->next) n += static_cast<int>(strlen(b->name)) + 2 + b->size;
    return n;
}
static void clear(int list) {
    while (Block *b = lists[list]) { lists[list] = b->next; free(b->name); free(b->data); free(b); }
}

API void uni_api_init() {}
API void uni_api_deinit() { Lock l; for (int i = 0; i < 10; i++) clear(i); }

// Add a block, or replace the one with the same name. Returns the size of the whole list.
API int uni_appMarker_add(const char *name, const char *data, int size, int list) {
    if (!name || !data || size < 1 || size > 0xffff || list < 0 || list > 9) return -EINVAL;
    Lock l; Block **p = &lists[list];
    while (*p && strcmp((*p)->name, name)) p = &(*p)->next;
    char *copy = static_cast<char *>(malloc(static_cast<size_t>(size)));
    if (!copy) return -ENOMEM;
    memcpy(copy, data, static_cast<size_t>(size));
    if (!*p) {
        Block *b = static_cast<Block *>(calloc(1, sizeof *b));
        if (!b || !(b->name = strdup(name))) { free(b); free(copy); return -ENOMEM; }
        *p = b;
    }
    free((*p)->data); (*p)->data = copy; (*p)->size = size;
    return total(list);
}
API int uni_appMarker_getSize(int list) { Lock l; return list < 0 || list > 9 ? 0 : total(list); }

// Write the list to `out`, which has room for uni_appMarker_getSize() bytes, and empty it.
API void uni_appMarker_flatten(char *out, int list) {
    if (!out || list < 0 || list > 9) return;
    Lock l;
    for (Block *b = lists[list]; b; b = b->next) {
        size_t n = strlen(b->name), size = static_cast<size_t>(b->size);
        memcpy(out, b->name, n); out += n;
        *out++ = static_cast<char>(b->size >> 8); *out++ = static_cast<char>(b->size);
        memcpy(out, b->data, size); out += size;
    }
    clear(list);
}
#endif
