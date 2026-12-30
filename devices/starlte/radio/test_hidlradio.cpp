// SPDX-License-Identifier: Apache-2.0
// Call every method of the radio channel and bridge interfaces inside this process, without the service manager.
//   test_hidlradio                     print the raw parcels and what arrives; the same text must come out with every build of the libraries
//   test_hidlradio changed             the same with one byte of one argument changed (negative control)
//   test_hidlradio with CHANNEL BRIDGE  the proxies of the libraries this program was started with, the receivers (BnHw) of the two files given
// Pointers and unique numbers are masked. The libraries come from LD_LIBRARY_PATH or /vendor/lib64.
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <dlfcn.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/android/binder.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <cutils/native_handle.h>
#include <hidl/HidlSupport.h>
#include <utils/RefBase.h>
#define private public   // the object table of a parcel
#include <hwbinder/Parcel.h>
#undef private
#include <vendor/samsung/hardware/radio/bridge/2.0/BnHwSehBridge.h>
#include <vendor/samsung/hardware/radio/bridge/2.0/BnHwSehBridgeIndication.h>
#include <vendor/samsung/hardware/radio/bridge/2.0/BnHwSehBridgeResponse.h>
#include <vendor/samsung/hardware/radio/bridge/2.0/BpHwSehBridge.h>
#include <vendor/samsung/hardware/radio/bridge/2.0/BpHwSehBridgeIndication.h>
#include <vendor/samsung/hardware/radio/bridge/2.0/BpHwSehBridgeResponse.h>
#include <vendor/samsung/hardware/radio/channel/2.0/BnHwSehChannel.h>
#include <vendor/samsung/hardware/radio/channel/2.0/BnHwSehChannelCallback.h>
#include <vendor/samsung/hardware/radio/channel/2.0/BpHwSehChannel.h>
#include <vendor/samsung/hardware/radio/channel/2.0/BpHwSehChannelCallback.h>
using namespace android;
using namespace android::hardware;
using namespace vendor::samsung::hardware::radio::channel::V2_0;
using namespace vendor::samsung::hardware::radio::bridge::V2_0;
using android::hardware::radio::V1_0::RadioError;
using android::hardware::radio::V1_0::RadioIndicationType;
using android::hardware::radio::V1_0::RadioResponseInfo;
using android::hardware::radio::V1_0::RadioResponseType;
using Bytes = hidl_vec<uint8_t>;

static int failures;
static void check(bool ok, const char *what) { printf("  %s: %s\n", ok ? "ok" : "FAILED", what); failures += !ok; }
static void hex(const uint8_t *p, size_t n) { for (size_t i = 0; i < n; i++) printf("%02x", p[i]); }

static void dump(const char *what, const Parcel &p) {
    const uint8_t *d = reinterpret_cast<const uint8_t *>(p.ipcData());
    const binder_size_t *o = reinterpret_cast<const binder_size_t *>(p.ipcObjects());
    size_t n = p.ipcObjectsCount(), at = 0, size = p.ipcDataSize();
    printf("  %s %zu bytes, %zu objects, %zu buffer bytes\n", what, size, n, p.ipcBufferSize());
    for (size_t i = 0; i <= n; i++) {
        size_t next = i < n ? o[i] : size;
        if (next > at) { printf("    data "); hex(d + at, next - at); printf("\n"); }
        if (i == n) break;
        auto h = reinterpret_cast<const binder_object_header *>(d + next);
        if (h->type == BINDER_TYPE_PTR) {
            auto b = reinterpret_cast<const binder_buffer_object *>(h);
            std::vector<uint8_t> c(reinterpret_cast<const uint8_t *>(b->buffer), reinterpret_cast<const uint8_t *>(b->buffer) + b->length);
            for (size_t k = i + 1; k < n; k++) {   // mask the pointers to child buffers
                auto q = reinterpret_cast<const binder_buffer_object *>(d + o[k]);
                if (q->hdr.type == BINDER_TYPE_PTR && (q->flags & BINDER_BUFFER_FLAG_HAS_PARENT) && q->parent == i) memset(&c[q->parent_offset], 0xee, 8);
            }
            printf("    buffer flags %x length %" PRIu64 " ", b->flags, static_cast<uint64_t>(b->length));
            if (b->flags & BINDER_BUFFER_FLAG_HAS_PARENT) printf("parent %" PRIu64 "+%" PRIu64 " ", static_cast<uint64_t>(b->parent), static_cast<uint64_t>(b->parent_offset));
            hex(c.data(), c.size()); printf("\n");
            at = next + sizeof *b;
        } else if (h->type == BINDER_TYPE_FDA) {
            auto a = reinterpret_cast<const binder_fd_array_object *>(h);
            printf("    descriptors %" PRIu64 " parent %" PRIu64 "+%" PRIu64 "\n", static_cast<uint64_t>(a->num_fds), static_cast<uint64_t>(a->parent), static_cast<uint64_t>(a->parent_offset));
            at = next + sizeof *a;
        } else {
            auto f = reinterpret_cast<const flat_binder_object *>(h);
            printf("    binder type %x flags %x %s\n", h->type, f->flags, f->binder ? "object" : "null");
            at = next + sizeof *f;
        }
    }
}

// Stands in for the binder driver: shows each call and hands it to the receiver.
struct Recorder : BHwBinder {
    sp<IBinder> to; std::string name;
    Recorder(const sp<IBinder> &t, const char *n) : to(t), name(n) {}
    status_t transact(uint32_t code, const Parcel &data, Parcel *reply, uint32_t flags, TransactCallback cb) override {
        printf(" call %s code %u flags %x callback %d\n", name.c_str(), code, flags, cb != nullptr);
        dump("sent", data);
        bool answered = false;   // an answer with buffers is only valid during the callback
        status_t r = to->transact(code, data, reply, flags, [&](Parcel &p) { answered = true; dump("answer", p); if (cb) cb(p); });
        if (reply != nullptr && !answered) { dump("reply", *reply); reply->setDataPosition(0); }
        printf(" returns %d\n", r);
        return r;
    }
};

static void *other[2];
template <class I, class Bp, class Bn> static sp<I> loop(const sp<I> &impl, int lib, const char *ctor, const char *name) {
    sp<IBinder> receiver;
    if (other[lib]) {
        auto make = reinterpret_cast<void (*)(void *, const sp<I> &)>(dlsym(other[lib], ctor));
        if (!make) { printf("no %s\n", ctor); exit(2); }
        void *m = ::operator new(sizeof(Bn)); make(m, impl); receiver = static_cast<BHwBinder *>(static_cast<Bn *>(m));
    } else receiver = static_cast<BHwBinder *>(new Bn(impl));
    sp<IBinder> r = static_cast<BHwBinder *>(new Recorder(receiver, name));
    return new Bp(r);
}

static uint32_t sum(const Bytes &b) { uint32_t h = 2166136261u; for (uint8_t c : b) h = (h ^ c) * 16777619u; return h; }
static std::string got;
#define GOT(...) do { char b_[512]; snprintf(b_, sizeof b_, __VA_ARGS__); got = b_; printf("  got %s\n", b_); return Void(); } while (0)
struct Callback : ISehChannelCallback {
    Return<void> receive(const Bytes &d) override { GOT("receive %zu %08x", d.size(), sum(d)); }
};
struct Channel : ISehChannel {
    sp<ISehChannelCallback> cb;
    Return<void> setCallback(const sp<ISehChannelCallback> &c) override { cb = c; GOT("setCallback %s", c == nullptr ? "null" : c->isRemote() ? "remote" : "local"); }
    Return<void> send(const Bytes &d) override { GOT("send %zu %08x", d.size(), sum(d)); }
};
struct Response : ISehBridgeResponse {
    Return<void> sendRequestRawResponse(const RadioResponseInfo &i, const Bytes &d, int32_t s) override {
        GOT("sendRequestRawResponse %d %d %d %zu %08x %d", static_cast<int>(i.type), i.serial, static_cast<int>(i.error), d.size(), sum(d), s); }
};
struct Indication : ISehBridgeIndication {
    Return<void> hookRaw(RadioIndicationType t, const Bytes &d, int32_t s) override { GOT("hookRaw %d %zu %08x %d", static_cast<int>(t), d.size(), sum(d), s); }
    Return<void> openFd(const hidl_string &p, int32_t f, int32_t m, openFd_cb cb) override {
        if (p.empty()) { cb(hidl_handle()); GOT("openFd empty %d %d", f, m); }
        native_handle_t *h = native_handle_create(1, 2); h->data[0] = 100; h->data[1] = 7; h->data[2] = -7;
        cb(hidl_handle(h)); native_handle_delete(h); GOT("openFd %s %d %d", p.c_str(), f, m); }
    Return<void> execute(const hidl_string &c) override { GOT("execute %s", c.c_str()); }
};
struct Bridge : ISehBridge {
    sp<ISehBridgeResponse> r; sp<ISehBridgeIndication> i;
    Return<void> setResponseFunctions(const sp<ISehBridgeResponse> &a, const sp<ISehBridgeIndication> &b) override { r = a; i = b; GOT("setResponseFunctions %d %d", a != nullptr, b != nullptr); }
    Return<void> sendRequestRaw(int32_t n, const Bytes &d, int32_t s) override { GOT("sendRequestRaw %d %zu %08x %d", n, d.size(), sum(d), s); }
};

template <class T> static void expect(const Return<T> &r, const char *want) { check(r.isOk(), "call"); check(got == want, want); got.clear(); }
template <class I> static void identity(const sp<I> &p, const sp<I> &impl) {
    printf("%s\n", I::descriptor);
    for (const sp<I> &x : {impl, p}) {
        check(x->isRemote() == (x == p), "remote or local");
        x->interfaceDescriptor([](const hidl_string &s) { printf("  descriptor %s\n", s.c_str()); });
        x->interfaceChain([](const hidl_vec<hidl_string> &v) { for (auto &s : v) printf("  chain %s\n", s.c_str()); });
        x->getHashChain([](const hidl_vec<hidl_array<uint8_t, 32>> &v) { for (auto &a : v) { printf("  hash "); hex(a.data(), 32); printf("\n"); } });
        check(x->ping().isOk(), "ping");
        Return<sp<I>> c = I::castFrom(sp<android::hidl::base::V1_0::IBase>(x)); sp<I> y = c;   // a cast proxy is a new object for the same receiver
        check(c.isOk() && y != nullptr && (x == p ? y->isRemote() && IInterface::asBinder(static_cast<BpInterface<I> *>(y.get())) == IInterface::asBinder(static_cast<BpInterface<I> *>(x.get())) : y == x), "castFrom");
    }
}
static void malformed(const char *descriptor, const sp<IBinder> &b, uint32_t last) {   // calls the receiver must refuse
    for (uint32_t code = 0; code <= last + 1; code++) {
        Parcel a, r; a.writeInterfaceToken("some.other@1.0::IThing"); printf("  wrong name, code %u: %d\n", code, b->transact(code, a, &r));
        Parcel c, s; c.writeInterfaceToken(descriptor); printf("  no arguments, code %u: %d\n", code, b->transact(code, c, &s));
    }
}

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    signal(SIGSEGV, SIG_DFL); signal(SIGABRT, SIG_DFL);   // no crash report on the phone when a wrong library is tried
    bool changed = argc > 1 && !strcmp(argv[1], "changed");
    if (argc == 4 && !strcmp(argv[1], "with")) for (int i = 0; i < 2; i++) if (!(other[i] = dlopen(argv[2 + i], RTLD_NOW | RTLD_LOCAL))) { printf("%s\n", dlerror()); return 2; }
    for (const void *f : {static_cast<const void *>(&ISehChannel::descriptor), static_cast<const void *>(&ISehBridge::descriptor)}) { Dl_info i; if (dladdr(f, &i)) fprintf(stderr, "proxies from %s\n", i.dli_fname); }
    for (void *l : other) if (l) { Dl_info i; if (dladdr(dlsym(l, l == other[0] ? "_ZN6vendor7samsung8hardware5radio7channel4V2_011ISehChannel10descriptorE" : "_ZN6vendor7samsung8hardware5radio6bridge4V2_010ISehBridge10descriptorE"), &i)) fprintf(stderr, "receivers from %s\n", i.dli_fname); }
    int fd = open("/dev/null", O_RDWR); if (dup2(fd, 100) != 100) return 2;
    std::vector<uint8_t> v(300); for (size_t i = 0; i < v.size(); i++) v[i] = i * 7 + 3;
    if (changed) v[150] ^= 1;
    const Bytes big(v), three(std::vector<uint8_t>{1, 2, 3}), none;
    char w[128]; auto text = [&w](const char *f, size_t n, uint32_t h) { snprintf(w, sizeof w, f, n, h); return w; };

    sp<ISehChannel> channel = new Channel; sp<ISehChannelCallback> callback = new Callback;
    sp<ISehBridge> bridge = new Bridge; sp<ISehBridgeResponse> response = new Response; sp<ISehBridgeIndication> indication = new Indication;
    auto pc = loop<ISehChannel, BpHwSehChannel, BnHwSehChannel>(channel, 0, "_ZN6vendor7samsung8hardware5radio7channel4V2_014BnHwSehChannelC1ERKN7android2spINS4_11ISehChannelEEE", "ISehChannel");
    auto pk = loop<ISehChannelCallback, BpHwSehChannelCallback, BnHwSehChannelCallback>(callback, 0, "_ZN6vendor7samsung8hardware5radio7channel4V2_022BnHwSehChannelCallbackC1ERKN7android2spINS4_19ISehChannelCallbackEEE", "ISehChannelCallback");
    auto pb = loop<ISehBridge, BpHwSehBridge, BnHwSehBridge>(bridge, 1, "_ZN6vendor7samsung8hardware5radio6bridge4V2_013BnHwSehBridgeC1ERKN7android2spINS4_10ISehBridgeEEE", "ISehBridge");
    auto pr = loop<ISehBridgeResponse, BpHwSehBridgeResponse, BnHwSehBridgeResponse>(response, 1, "_ZN6vendor7samsung8hardware5radio6bridge4V2_021BnHwSehBridgeResponseC1ERKN7android2spINS4_18ISehBridgeResponseEEE", "ISehBridgeResponse");
    auto pi = loop<ISehBridgeIndication, BpHwSehBridgeIndication, BnHwSehBridgeIndication>(indication, 1, "_ZN6vendor7samsung8hardware5radio6bridge4V2_023BnHwSehBridgeIndicationC1ERKN7android2spINS4_20ISehBridgeIndicationEEE", "ISehBridgeIndication");

    identity<ISehChannel>(pc, channel); identity<ISehChannelCallback>(pk, callback); identity<ISehBridge>(pb, bridge);
    identity<ISehBridgeResponse>(pr, response); identity<ISehBridgeIndication>(pi, indication);

    check(sp<ISehBridge>(ISehBridge::castFrom(sp<android::hidl::base::V1_0::IBase>(pc))) == nullptr, "a channel is not a bridge");
    expect(pc->setCallback(callback), "setCallback local"); check(static_cast<Channel *>(channel.get())->cb == callback, "same callback object");
    expect(pc->setCallback(nullptr), "setCallback null");
    for (const Bytes &b : {none, three, big}) {
        uint32_t h = sum(b); size_t n = b.size();
        expect(pc->send(b), text("send %zu %08x", n, h)); expect(pk->receive(b), text("receive %zu %08x", n, h));
        expect(pb->sendRequestRaw(INT32_MIN, b, 1), text("sendRequestRaw -2147483648 %zu %08x 1", n, h));
        expect(pr->sendRequestRawResponse(RadioResponseInfo{RadioResponseType::SOLICITED_ACK_EXP, 0x12345678, RadioError::GENERIC_FAILURE}, b, -2), text("sendRequestRawResponse 2 305419896 2 %zu %08x -2", n, h));
        expect(pi->hookRaw(RadioIndicationType::UNSOLICITED_ACK_EXP, b, 3), text("hookRaw 1 %zu %08x 3", n, h));
    }
    expect(pb->setResponseFunctions(response, indication), "setResponseFunctions 1 1");
    check(static_cast<Bridge *>(bridge.get())->r == response && static_cast<Bridge *>(bridge.get())->i == indication, "same objects, in this order");
    expect(pb->setResponseFunctions(nullptr, indication), "setResponseFunctions 0 1");
    expect(pi->execute(""), "execute "); expect(pi->execute("a command"), "execute a command");
    int calls = 0;
    expect(pi->openFd("/a/path", 0x42, 0600, [&](const hidl_handle &h) { const native_handle_t *n = h; calls++; check(n && n->numFds == 1 && n->numInts == 2 && n->data[1] == 7 && n->data[2] == -7, "handle"); }), "openFd /a/path 66 384");
    expect(pi->openFd("", -1, 0, [&](const hidl_handle &h) { calls++; check(h.getNativeHandle() == nullptr, "null handle"); }), "openFd empty -1 0");
    check(calls == 2, "openFd answers");

    malformed(ISehChannel::descriptor, getOrCreateCachedBinder(channel.get()), 2); malformed(ISehChannelCallback::descriptor, getOrCreateCachedBinder(callback.get()), 1);
    malformed(ISehBridge::descriptor, getOrCreateCachedBinder(bridge.get()), 2); malformed(ISehBridgeResponse::descriptor, getOrCreateCachedBinder(response.get()), 1);
    malformed(ISehBridgeIndication::descriptor, getOrCreateCachedBinder(indication.get()), 3);
    printf("RESULT %s, %d failures\n", failures ? "FAILED" : "passed", failures);
    fflush(stdout); _exit(failures != 0);
}
