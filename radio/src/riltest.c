/* riltest.c - drive libril-floss.so directly (no framework) for tests that the
 * framework cannot trigger without registration. Prints counts and codes only.
 * usage: riltest LIB [scan] [data APN] [smsc]
 * SPDX-License-Identifier: GPL-2.0-only */
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define RIL_SHLIB 1
#include <telephony/ril.h>

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int done_req, done_err; static size_t done_len;
static int cur;

static void complete(RIL_Token t, RIL_Errno e, void *r, size_t l)
{
    pthread_mutex_lock(&mu);
    done_err = e; done_len = l;
    int req = *(int *)t;
    if (req == RIL_REQUEST_QUERY_AVAILABLE_NETWORKS && !e) {
        char **v = r; int n = l / sizeof(char *) / 4, cur_n = 0, fb = 0, av = 0;
        for (int i = 0; i < n; i++) { if (!strcmp(v[i * 4 + 3], "current")) cur_n++; else if (!strcmp(v[i * 4 + 3], "forbidden")) fb++; else av++; }
        printf("scan: %d networks (current %d, forbidden %d, available/unknown %d)\n", n, cur_n, fb, av);
    } else if (req == RIL_REQUEST_SETUP_DATA_CALL && !e) {
        RIL_Data_Call_Response_v11 *d = r;
        printf("setup data call: status %d active %d ifname %s mtu %d addr %s\n", d->status, d->active, d->ifname,
               d->mtu, d->addresses && d->addresses[0] ? "present" : "none");
    } else if (req == RIL_REQUEST_GET_SMSC_ADDRESS && !e) {
        printf("smsc: %zu chars, type suffix %s\n", strlen(r), strrchr(r, ',') ? strrchr(r, ',') : "?");
    } else if (req == RIL_REQUEST_GET_PREFERRED_NETWORK_TYPE && !e) {
        printf("preferred network type: %d\n", *(int *)r);
    }
    printf("request %d done: error %d len %zu\n", req, e, l);
    done_req = req;
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mu);
}

static void unsol(int id, const void *d, size_t l) { (void)d; printf("unsol %d len %zu\n", id, l); }
static void timed(RIL_TimedCallback cb, void *p, const struct timeval *tv) { (void)tv; cb(p); }
static void ack(RIL_Token t) { (void)t; }
static struct RIL_Env env = { complete, unsol, timed, ack };

static void run(const RIL_RadioFunctions *f, int req, void *data, size_t len, int secs)
{
    static int tok[64]; static int k;
    int *t = &tok[k++ % 64]; *t = req; cur = req;
    pthread_mutex_lock(&mu); done_req = -1; pthread_mutex_unlock(&mu);
    f->onRequest(req, data, len, t);
    for (int i = 0; i < secs * 10; i++) {
        pthread_mutex_lock(&mu); int d = done_req == req; pthread_mutex_unlock(&mu);
        if (d) return;
        usleep(100000);
    }
    printf("request %d: no answer in %d s\n", req, secs);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    void *h = dlopen(argv[1], RTLD_NOW);
    if (!h) { printf("dlopen: %s\n", dlerror()); return 1; }
    const RIL_RadioFunctions *(*init)(const struct RIL_Env *, int, char **) = dlsym(h, "RIL_Init");
    const RIL_RadioFunctions *f = init(&env, 0, NULL);
    for (int i = 0; i < 100 && f->onStateRequest() == RADIO_STATE_UNAVAILABLE; i++) usleep(100000);
    printf("radio state %d\n", f->onStateRequest());
    run(f, RIL_REQUEST_GET_PREFERRED_NETWORK_TYPE, NULL, 0, 10);
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "scan")) run(f, RIL_REQUEST_QUERY_AVAILABLE_NETWORKS, NULL, 0, 300);
        if (!strcmp(argv[i], "smsc")) run(f, RIL_REQUEST_GET_SMSC_ADDRESS, NULL, 0, 10);
        if (!strcmp(argv[i], "data") && i + 1 < argc) {
            const char *a[7] = { "16", "0", argv[i + 1], "", "", "0", "IP" };
            run(f, RIL_REQUEST_SETUP_DATA_CALL, a, sizeof a, 150);
            run(f, RIL_REQUEST_DATA_CALL_LIST, NULL, 0, 10);
        }
    }
    return 0;
}
