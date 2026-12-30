// SPDX-License-Identifier: Apache-2.0
/*
 * Free rild for the Galaxy S9: loads the modem code (libsec-ril) and connects it to libril, after AOSP's rild.c.
 * Usage: rild [-c 2]; "-c 2" serves the second SIM slot.
 */
#include <android/log.h>
#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define LOG(prio, ...) __android_log_buf_print(LOG_ID_RADIO, ANDROID_LOG_##prio, "RILD", __VA_ARGS__)

// Log buffer 1 is the radio log
#define LOG_ID_RADIO 1
int __android_log_buf_print(int buffer, int prio, const char *tag, const char *format, ...);
int property_get(const char *key, char *value, const char *other);   // libcutils
int property_set(const char *key, const char *value);

// libril: what the modem code may call, and how it is registered. Only addresses are passed on.
typedef struct RadioFunctions RadioFunctions;
void RIL_onRequestComplete(void), RIL_onUnsolicitedResponse(void), RIL_requestTimedCallback(void), RIL_onRequestAck(void);
void RIL_startEventLoop(void), RIL_register(const RadioFunctions *);
void RIL_register_socket(const RadioFunctions *(*sapInit)(const void *, int, char **), int type, int argc, char **argv);
void rilc_configure_thread_pool(void), rilc_thread_pool(void);
extern char ril_service_name_base[6], ril_service_name[6];           // "slot", "slot1"
static void (*const callbacks[])(void) = {RIL_onRequestComplete, RIL_onUnsolicitedResponse, RIL_requestTimedCallback, RIL_onRequestAck};

static void clear(const char *what) {
    char key[100]; snprintf(key, sizeof key, "%s%s", what, ril_service_name);
    property_set(key, "false");
}
static _Noreturn void park(void) { for (;;) pause(); }   // init would restart a daemon that exits, again and again

int main(int argc, char **argv) {
    const char *client = "0"; char path[92] = "";
    umask(S_IRWXG | S_IRWXO);
    if (argc == 3 && !strcmp(argv[1], "-c")) client = argv[2];
    else if (argc != 1) { fprintf(stderr, "usage: %s [-c CLIENT]\n", argv[0]); return 1; }
    bool second = !strcmp(client, "2");
    if (second) snprintf(ril_service_name, sizeof ril_service_name, "%s%s", ril_service_name_base, client);
    else if (strcmp(client, "0")) { LOG(ERROR, "no such client: %s", client); return 1; }

    if (property_get(second ? "vendor.sec.rild.libpath2" : "vendor.sec.rild.libpath", path, NULL) < 1) { LOG(ERROR, "no radio library is set"); park(); }
    clear("ril.phone.connected."); clear("ril.halservice.registered.");
    void *h = dlopen(path, RTLD_NOW);
    if (!h) { LOG(ERROR, "%s", dlerror()); return 1; }
    RIL_startEventLoop();
    typedef const RadioFunctions *(*Init)(const void *, int, char **);
    Init init = (Init)dlsym(h, "RIL_Init"), sap = (Init)dlsym(h, "RIL_SAP_Init");
    if (!init) { LOG(ERROR, "%s has no RIL_Init", path); return 1; }

    char *args[] = {argv[0], "-c", (char *)client, NULL};
    rilc_configure_thread_pool();
    const RadioFunctions *f = init(callbacks, 3, args);
    RIL_register(f);
    if (sap) RIL_register_socket(sap, 1, 3, args);
    LOG(DEBUG, "%s runs as %s", path, ril_service_name);
    rilc_thread_pool();
    park();
}
