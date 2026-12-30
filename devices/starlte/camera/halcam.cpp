// SPDX-License-Identifier: Apache-2.0
// halcam LIB info [DIR]                     cameras and their static properties (DIR: one text file per camera)
// halcam LIB cap CAM WxH yuv|raw|priv N [FPS] [OUT]   stream N frames and report rate, delay, brightness; OUT: last frame
// Drives a camera HAL3 module directly, so that two modules can be compared without installing one.
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <hardware/camera3.h>
#include <hardware/camera_common.h>
#include <math.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sync/sync.h>
#include <system/camera_metadata.h>
#include <time.h>
#include <unistd.h>
#include <vector>
extern "C" const native_handle_t *AHardwareBuffer_getNativeHandle(const AHardwareBuffer *);
static int64_t now() { timespec t; clock_gettime(CLOCK_BOOTTIME, &t); return t.tv_sec * 1000000000LL + t.tv_nsec; }
static int torch_dummy;
struct ModCb : camera_module_callbacks { } modcb;
static void dev_status(const camera_module_callbacks_t *, int, int) {}
static void torch_status(const camera_module_callbacks_t *, const char *, int) { torch_dummy++; }

struct Buf { AHardwareBuffer *ahb; buffer_handle_t h; bool busy; };
static std::vector<Buf> bufs; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static sem_t sem;
static camera3_stream_t st; static AHardwareBuffer_Desc desc;
static int nres, nbuf, nshutter, nerr, nbufbad; static int64_t last, first, worstgap, latsum, latworst, ts[4096]; static double luma0 = -1, luma1 = -1, lumasum; static int nluma;
static int fmt_raw; static const char *outname; static int target;
static float fnum = -1; static int32_t aestate = -1, iso = -1; static int64_t expo = -1, framedur = -1;

static double mean(AHardwareBuffer *b, bool dump) {
    double m = -1;
    if (fmt_raw == 1) {
        void *p; if (AHardwareBuffer_lock(b, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, nullptr, &p)) return -2;
        AHardwareBuffer_Desc d; AHardwareBuffer_describe(b, &d); double s = 0; long n = 0;
        for (unsigned y = 0; y < d.height; y += 32) for (unsigned x = 0; x < d.width; x += 32) { s += ((uint16_t *)p)[y * d.stride + x]; n++; }
        m = s / n;
        if (dump) { FILE *f = fopen(outname, "wb"); if (f) { for (unsigned y = 0; y < d.height; y++) fwrite((uint16_t *)p + y * d.stride, 2, d.width, f); fclose(f); } }
        AHardwareBuffer_unlock(b, nullptr);
    } else if (fmt_raw == 0) {
        AHardwareBuffer_Planes P; int r = AHardwareBuffer_lockPlanes(b, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, nullptr, &P); if (r) return -2;
        double s = 0; long n = 0; const uint8_t *y0 = (const uint8_t *)P.planes[0].data;
        for (unsigned y = 0; y < st.height; y += 16) for (unsigned x = 0; x < st.width; x += 16) { s += y0[y * P.planes[0].rowStride + x]; n++; }
        m = s / n;
        if (dump) { FILE *f = fopen(outname, "wb"); if (f) { // NV12
            for (unsigned y = 0; y < st.height; y++) fwrite(y0 + y * P.planes[0].rowStride, 1, st.width, f);
            for (unsigned y = 0; y < st.height / 2; y++) for (unsigned x = 0; x < st.width / 2; x++) for (int c = 1; c < 3; c++)
                fputc(((uint8_t *)P.planes[c].data)[y * P.planes[c].rowStride + x * P.planes[c].pixelStride], f);
            fclose(f); } }
        AHardwareBuffer_unlock(b, nullptr);
    }
    return m;
}
static void result(const camera3_callback_ops *, const camera3_capture_result *r) {
    if (r->result && r->partial_result) {
        camera_metadata_ro_entry e;
#define GET(tag, f, v) if (!find_camera_metadata_ro_entry(r->result, tag, &e) && e.count) v = e.data.f[0]
        GET(ANDROID_CONTROL_AE_STATE, u8, aestate); GET(ANDROID_SENSOR_SENSITIVITY, i32, iso); GET(ANDROID_SENSOR_EXPOSURE_TIME, i64, expo); GET(ANDROID_SENSOR_FRAME_DURATION, i64, framedur); GET(ANDROID_LENS_APERTURE, f, fnum);
        __sync_fetch_and_add(&nres, 1);
    }
    for (unsigned i = 0; i < r->num_output_buffers; i++) {
        const camera3_stream_buffer &b = r->output_buffers[i];
        if (b.release_fence >= 0) { sync_wait(b.release_fence, 2000); close(b.release_fence); }
        int64_t t = now(); Buf *u = nullptr; for (auto &x : bufs) if (&x.h == b.buffer) u = &x;
        int n = __sync_add_and_fetch(&nbuf, 1);
        if (b.status) nbufbad++;
        else if (u && (n % 10 == 0 || n == target)) { double m = mean(u->ahb, outname && n == target); if (luma0 < 0) luma0 = m; luma1 = m; if (m >= 0) { lumasum += m; nluma++; } }
        if (!first) first = t; if (last && t - last > worstgap) worstgap = t - last; last = t;
        int64_t s = ts[r->frame_number & 4095]; if (s) { int64_t l = t - s; latsum += l; if (l > latworst) latworst = l; }
        pthread_mutex_lock(&mu); if (u) u->busy = false; pthread_mutex_unlock(&mu); sem_post(&sem);
    }
}
static int64_t sfirst, slast;
static void notify(const camera3_callback_ops *, const camera3_notify_msg *m) {
    if (m->type == CAMERA3_MSG_SHUTTER) { nshutter++; ts[m->message.shutter.frame_number & 4095] = m->message.shutter.timestamp; if (!sfirst) sfirst = m->message.shutter.timestamp; slast = m->message.shutter.timestamp; }
    else { if (!nerr++) printf("  error message: code %d frame %u\n", m->message.error.error_code, m->message.error.frame_number); }
}
struct Cb : camera3_callback_ops { } cb;

static void dump(const camera_metadata_t *m, const char *path) {
    FILE *f = fopen(path, "w"); if (!f) { perror(path); return; }
    for (size_t i = 0; i < get_camera_metadata_entry_count(m); i++) {
        camera_metadata_ro_entry e; if (get_camera_metadata_ro_entry(m, i, &e)) continue;
        const char *s = get_local_camera_metadata_section_name(e.tag, m), *n = get_local_camera_metadata_tag_name(e.tag, m);
        fprintf(f, "%s.%s(%08x)[%zu]", s ? s : "?", n ? n : "?", e.tag, e.count);
        for (size_t k = 0; k < e.count; k++) switch (e.type) {
            case TYPE_BYTE: fprintf(f, " %u", e.data.u8[k]); break; case TYPE_INT32: fprintf(f, " %d", e.data.i32[k]); break;
            case TYPE_FLOAT: fprintf(f, " %g", e.data.f[k]); break; case TYPE_INT64: fprintf(f, " %lld", (long long)e.data.i64[k]); break;
            case TYPE_DOUBLE: fprintf(f, " %g", e.data.d[k]); break; case TYPE_RATIONAL: fprintf(f, " %d/%d", e.data.r[k].numerator, e.data.r[k].denominator); break; }
        fputc('\n', f);
    }
    fclose(f);
}
int main(int c, char **v) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (c < 3) return 2;
    void *so = dlopen(v[1], RTLD_NOW); if (!so) { printf("dlopen: %s\n", dlerror()); return 1; }
    camera_module_t *m = (camera_module_t *)dlsym(so, "HMI"); if (!m) { puts("no HMI"); return 1; }
    printf("module %s, api %x\n", m->common.name, m->common.module_api_version);
    if (m->init) printf("init %d\n", m->init());
    int n = m->get_number_of_cameras(); printf("cameras %d\n", n);
    modcb.camera_device_status_change = dev_status; modcb.torch_mode_status_change = torch_status; if (m->set_callbacks) m->set_callbacks(&modcb);
    if (!strcmp(v[2], "info")) {
        for (int i = 0; i < n; i++) { camera_info inf{}; int r = m->get_camera_info(i, &inf);
            printf("cam %d: ret %d facing %d orient %d api %x cost %d conflicts %zu entries %zu\n", i, r, inf.facing, inf.orientation, inf.device_version, inf.resource_cost, inf.conflicting_devices_length, inf.static_camera_characteristics ? get_camera_metadata_entry_count(inf.static_camera_characteristics) : 0);
            if (c > 3 && inf.static_camera_characteristics) { char p[256]; snprintf(p, sizeof p, "%s/cam%d.txt", v[3], i); dump(inf.static_camera_characteristics, p); } }
        fflush(stdout); _exit(0);
    }
    if (c < 7) return 2;
    int w, h; sscanf(v[4], "%dx%d", &w, &h); target = atoi(v[6]); int fps = c > 7 ? atoi(v[7]) : 30; outname = c > 8 ? v[8] : nullptr;
    fmt_raw = !strcmp(v[5], "raw") ? 1 : !strcmp(v[5], "priv") ? 2 : 0;
    camera_info inf{}; m->get_camera_info(atoi(v[3]), &inf);
    hw_device_t *hd = nullptr; int64_t t0 = now(); int r = m->common.methods->open(&m->common, v[3], &hd); printf("open %d (%.0f ms)\n", r, (now() - t0) / 1e6); if (r || !hd) _exit(1);
    camera3_device_t *d = (camera3_device_t *)hd;
    cb.process_capture_result = result; cb.notify = notify; printf("initialize %d\n", d->ops->initialize(d, &cb));
    st.stream_type = CAMERA3_STREAM_OUTPUT; st.width = w; st.height = h; st.rotation = 0; st.data_space = fmt_raw == 1 ? HAL_DATASPACE_ARBITRARY : HAL_DATASPACE_V0_JFIF;
    st.format = fmt_raw == 1 ? HAL_PIXEL_FORMAT_RAW16 : fmt_raw == 2 ? HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED : HAL_PIXEL_FORMAT_YCbCr_420_888;
    st.usage = fmt_raw == 2 ? GRALLOC_USAGE_HW_TEXTURE : GRALLOC_USAGE_SW_READ_OFTEN; if (inf.device_version >= CAMERA_DEVICE_API_VERSION_3_5) st.physical_camera_id = "";
    camera3_stream_t *ss[1] = {&st}; camera3_stream_configuration_t sc{}; sc.num_streams = 1; sc.streams = ss; sc.operation_mode = CAMERA3_STREAM_CONFIGURATION_NORMAL_MODE;
    t0 = now(); r = d->ops->configure_streams(d, &sc); printf("configure %d (%.0f ms): format %x usage %llx buffers %u\n", r, (now() - t0) / 1e6, st.format, (long long)st.usage, st.max_buffers); if (r) { d->common.close(hd); _exit(1); }
    desc.width = w; desc.height = h; desc.layers = 1; desc.format = st.format; desc.usage = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | (uint64_t)st.usage | GRALLOC_USAGE_HW_CAMERA_WRITE;
    if (fmt_raw == 2) desc.usage = (uint64_t)st.usage | GRALLOC_USAGE_HW_CAMERA_WRITE | GRALLOC_USAGE_HW_TEXTURE;
    unsigned nb = st.max_buffers ? st.max_buffers : 4; bufs.resize(nb);
    for (auto &b : bufs) { r = AHardwareBuffer_allocate(&desc, &b.ahb); if (r) { printf("allocate %d (format %x usage %llx)\n", r, desc.format, (unsigned long long)desc.usage); d->common.close(hd); _exit(1); } b.h = AHardwareBuffer_getNativeHandle(b.ahb); b.busy = false; }
    camera_metadata_t *set = clone_camera_metadata(d->ops->construct_default_request_settings(d, CAMERA3_TEMPLATE_PREVIEW));
    if (!set) { puts("no default settings"); d->common.close(hd); _exit(1); }
    camera_metadata_entry e; int32_t fr[2] = {fps, fps}; if (!find_camera_metadata_entry(set, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, &e)) update_camera_metadata_entry(set, e.index, fr, 2, nullptr);
    if (getenv("MANUAL")) {  // MANUAL="ms iso aperture": fixed exposure
        float ms, ap; int is; sscanf(getenv("MANUAL"), "%f %d %f", &ms, &is, &ap); uint8_t off = 0; int64_t ex = ms * 1e6; int32_t i32 = is;
        camera_metadata_t *big = allocate_camera_metadata(get_camera_metadata_entry_count(set) + 8, get_camera_metadata_data_count(set) + 256); append_camera_metadata(big, set); set = big;
        auto put = [&](uint32_t tag, const void *v) { camera_metadata_entry e; if (!find_camera_metadata_entry(set, tag, &e)) update_camera_metadata_entry(set, e.index, v, 1, nullptr); else add_camera_metadata_entry(set, tag, v, 1); };
        put(ANDROID_CONTROL_AE_MODE, &off); put(ANDROID_SENSOR_EXPOSURE_TIME, &ex); put(ANDROID_SENSOR_SENSITIVITY, &i32); put(ANDROID_LENS_APERTURE, &ap);
    }
    sem_init(&sem, 0, nb); int sent = 0; int64_t start = now();
    for (int i = 0; i < target; i++) {
        timespec to; clock_gettime(CLOCK_REALTIME, &to); to.tv_sec += 5; if (sem_timedwait(&sem, &to)) { printf("no buffer back for 5 s (sent %d, back %d, results %d, shutters %d)\n", sent, nbuf, nres, nshutter); break; }
        pthread_mutex_lock(&mu); Buf *u = nullptr; for (auto &x : bufs) if (!x.busy) { u = &x; break; } u->busy = true; pthread_mutex_unlock(&mu);
        camera3_stream_buffer_t ob{}; ob.stream = &st; ob.buffer = &u->h; ob.status = CAMERA3_BUFFER_STATUS_OK; ob.acquire_fence = -1; ob.release_fence = -1;
        camera3_capture_request_t rq{}; rq.frame_number = i; rq.settings = i ? nullptr : set; rq.num_output_buffers = 1; rq.output_buffers = &ob;
        r = d->ops->process_capture_request(d, &rq); if (r) { printf("request %d: %d\n", i, r); break; } sent++;
    }
    for (int k = 0; k < 300 && nbuf < sent; k++) usleep(10000);
    printf("frames: sent %d, back %d (bad %d), results %d, shutters %d, errors %d; first after %.0f ms\n", sent, nbuf, nbufbad, nres, nshutter, nerr, first ? (first - start) / 1e6 : -1);
    printf("rate %.2f fps (sensor clock %.2f), worst gap %.1f ms, delay %.1f ms (worst %.1f)\n", nbuf > 1 ? (nbuf - 1) * 1e9 / (last - first) : 0, nshutter > 1 ? (nshutter - 1) * 1e9 / (double)(slast - sfirst) : 0, worstgap / 1e6, nbuf ? latsum / 1e6 / nbuf : 0, latworst / 1e6);
    printf("brightness first %.1f last %.1f mean %.1f; ae state %d, iso %d, exposure %.3f ms, frame %.3f ms, f/%.1f\n", luma0, luma1, nluma ? lumasum / nluma : -1, aestate, iso, expo / 1e6, framedur / 1e6, fnum);
    t0 = now(); r = d->common.close(hd); printf("close %d (%.0f ms)\n", r, (now() - t0) / 1e6); fflush(stdout); _exit(0);
}
