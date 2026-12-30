// SPDX-License-Identifier: Apache-2.0
//
// Free speaker tuning for the Galaxy S9 (lib_SoundBooster_ver900.so).
//
// Small speakers need an equaliser and a compressor that keeps them within what they can stand. This library reads the tuning that belongs to the phone's
// speakers from /vendor/etc/SoundBoosterParam.txt and applies it. It has the few functions that LineageOS's effect libexynos9810_soundbooster.so looks up.
//
// Signal path for each of the two speakers (left output = earpiece speaker, right output = bottom speaker):
//   routing by orientation -> up to 6 biquads -> high-pass -> slow levelling -> 11-band compressor (512-point FFT, half overlapping) -> high-pass
//   -> limiter on the RMS -> peak limiter that looks 256 samples ahead -> fixed attenuation
// Samples stay in floating point all the way. The delay is 768 samples plus that of the filters.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <complex>
#include <new>

#define API __attribute__((visibility("default")))

namespace {

constexpr int kRate = 48000, kFft = 512, kHop = kFft / 2, kBands = 11, kFilters = 6;
constexpr double kPi = 3.14159265358979323846;
using Complex = std::complex<float>;

float fromDb(float db) { return powf(10.f, db / 20.f); }
float toDb(float v) { return v > 1.6e-5f ? 20.f * log10f(v) : -96.f; }
float decay(float seconds, int samples) { return seconds > 0 ? expf(-2.2f * samples / kRate / seconds) : 0.f; }  // 2.2: time from 10 % to 90 %

struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, s1 = 0, s2 = 0;
    void clear() { s1 = s2 = 0; }
    void run(float* x, int n) {
        for (int i = 0; i < n; i++) {
            const double in = x[i], out = b0 * in + s1;
            s1 = b1 * in - a1 * out + s2;
            s2 = b2 * in - a2 * out;
            x[i] = float(out);
        }
        if (fabs(s1) < 1e-20) s1 = 0;  // no denormal numbers in silence
        if (fabs(s2) < 1e-20) s2 = 0;
    }
    void highPass(double hz, double q) {
        const double w = 2 * kPi * hz / kRate, alpha = sin(w) / (2 * q), c = cos(w), a0 = 1 + alpha;
        b0 = b2 = (1 + c) / 2 / a0; b1 = -(1 + c) / a0; a1 = -2 * c / a0; a2 = (1 - alpha) / a0;
    }
};

// Output level against input level in dB: straight lines between the points, 1:1 below the first, constant above the last.
struct Curve {
    int n = 0;
    float in[5] = {}, out[5] = {};
    float at(float level) const {
        if (n == 0) return level;
        if (level <= in[0]) return level - in[0] + out[0];
        for (int i = 1; i < n; i++)
            if (level <= in[i]) return out[i - 1] + (out[i] - out[i - 1]) * (level - in[i - 1]) / (in[i] - in[i - 1]);
        return out[n - 1];
    }
};

// Gain control over the whole band, one gain for every 256 samples and a straight line in between.
struct Leveller {
    Curve curve;
    bool rms = false, on = false;
    float attack = 0, release = 0;  // seconds
    int ahead = 0;                  // samples of delay for the signal, 0 or kHop
    float gain = 1, applied = 1, delay[kHop] = {};
    void clear() { gain = applied = 1; memset(delay, 0, sizeof delay); }
    void run(float* x) {
        if (!on) return;
        float level = 0;
        for (int i = 0; i < kHop; i++) level = rms ? level + x[i] * x[i] : std::max(level, fabsf(x[i]));
        level = toDb(rms ? sqrtf(level / kHop) : level);
        const float want = fromDb(curve.at(level) - level), k = decay(want <= gain ? attack : release, kHop), before = gain;
        gain = want + (gain - want) * k;
        const float to = ahead ? std::min(before, gain) : gain, step = (to - applied) / kHop;
        for (int i = 0; i < kHop; i++) {
            float in = x[i];
            if (ahead) std::swap(in, delay[i]);
            x[i] = in * (applied + step * i);
        }
        applied = to;
    }
};

struct Tables {
    float window[kFft], sense[kBands][kHop + 1], apply[kBands][kHop + 1];
    Complex twiddle[kHop];
    uint16_t reverse[kFft];
    Tables() {
        // Where one band hands over to the next, in FFT bins (93.75 Hz), and how steeply. The squares of the sensing weights add up to 1, and so do the applying weights.
        static const float edge[kBands - 1] = {4, 7, 9.6f, 13.33f, 18.66f, 32, 53.3f, 74.6f, 95.9f, 117.1f};
        for (int k = 0; k <= kHop; k++) {
            float above = 1;
            for (int b = 0; b < kBands; b++) {
                const float next = b < kBands - 1 ? 1 / (1 + powf(edge[b] / std::max(k, 1), 29.f)) : 0;
                apply[b][k] = above - next;
                sense[b][k] = above - next;  // weight of the power
                above = next;
            }
        }
        for (int i = 0; i < kFft; i++) {
            window[i] = float(sin(kPi * (i + 0.5) / kFft));
            int r = 0;
            for (int b = 1, v = i; b < kFft; b <<= 1, v >>= 1) r = r << 1 | (v & 1);
            reverse[i] = uint16_t(r);
        }
        for (int i = 0; i < kHop; i++) twiddle[i] = Complex(float(cos(2 * kPi * i / kFft)), float(-sin(2 * kPi * i / kFft)));
    }
    void fft(Complex* x) const {
        for (int i = 0; i < kFft; i++) if (i < reverse[i]) std::swap(x[i], x[reverse[i]]);
        for (int half = 1; half < kFft; half *= 2)
            for (int s = 0; s < kFft; s += 2 * half)
                for (int i = 0; i < half; i++) {
                    const Complex w = twiddle[i * (kHop / half)], a = x[s + i], c = x[s + i + half];
                    const Complex t(c.real() * w.real() - c.imag() * w.imag(), c.real() * w.imag() + c.imag() * w.real());
                    x[s + i] = a + t;
                    x[s + i + half] = a - t;
                }
    }
};

const Tables& tables() { static const Tables t; return t; }

struct SpeakerTuning {
    int highPass[3] = {};                                    // on, Hz, delay in samples
    int drc[53] = {};                                        // on, boost[11], ceiling[11], attack ms[11], release ms[11], limiter on, boost, ceiling, attack us, release us, -, level flat, level upright
    int filter[kFilters][42] = {}, use[8] = {}, filters = 0; // b0 b1 b2 -a1 -a2 (2^30 = 1) and a remark, for 7 sampling rates; 48 kHz comes first
};

struct Tuning {
    int common[17] = {};
    SpeakerTuning speaker[2];
};

bool readRow(char* text, int* to, int count) {
    for (int i = 0; i < count; i++) {
        char* end;
        const long long v = strtoll(text, &end, 10);
        if (end == text || v < INT32_MIN || v > INT32_MAX) return false;
        to[i] = int(v);
        text = *end == ',' ? end + 1 : end;
    }
    return true;
}

bool readTuning(const char* path, Tuning* t) {
    FILE* f = fopen(path, "re");
    if (!f) return false;
    char line[1024];
    unsigned have = 0;
    bool ok = true;
    while (ok && fgets(line, sizeof line, f)) {
        char* values = strchr(line, ',');
        if (!values) continue;
        *values++ = 0;
        if (!strcmp(line, "S")) { ok = readRow(values, t->common, 17); have |= 1; continue; }
        if (line[0] != 'A' && line[0] != 'B') continue;  // C and D belong to operating modes that this phone's sound system does not use
        const int s = line[0] - 'A';
        SpeakerTuning& p = t->speaker[s];
        const char* name = line + 1;
        if (!strcmp(name, "H")) { ok = readRow(values, p.highPass, 3); have |= 2u << s; }
        else if (!strcmp(name, "L")) { ok = readRow(values, p.drc, 53); have |= 8u << s; }
        else if (!strcmp(name, "CM")) ok = readRow(values, p.use, 8);
        else if (!strcmp(name, "CU")) ok = readRow(values, &p.filters, 1);
        else if (name[0] == 'C' && name[1] >= 'A' && name[1] < 'A' + kFilters && !name[2]) ok = readRow(values, p.filter[name[1] - 'A'], 42);
    }
    fclose(f);
    return ok && have == 31;
}

struct Speaker {
    Biquad equaliser[kFilters], before[2], after[2];
    int filters = 0, late = 0;
    bool highPass = false;
    Leveller slow, limiter, peak;
    Curve curve[kBands];
    float ceiling[kBands] = {}, attack[kBands] = {}, release[kBands] = {}, gain[kBands], held[16] = {};
    float level[2] = {0, 0};  // dB: lying flat, upright

    Speaker() { for (float& g : gain) g = 1; }

    bool set(const SpeakerTuning& t) {
        filters = 0;
        for (int i = 0; t.filters == 1 && i < kFilters; i++) {
            if (!t.use[i]) continue;
            Biquad& q = equaliser[filters++];
            const double one = 1 << 30;
            const int* c = t.filter[i];
            q.b0 = c[0] / one; q.b1 = c[1] / one; q.b2 = c[2] / one; q.a1 = -c[3] / one; q.a2 = -c[4] / one;
            if (fabs(q.a2) >= 1 || fabs(q.a1) >= 1 + q.a2) return false;  // would not be stable
        }
        highPass = t.highPass[0] == 1;
        if (highPass) {
            if (t.highPass[1] < 20 || t.highPass[1] > 1000) return false;
            for (Biquad* pair : {before, after}) { pair[0].highPass(t.highPass[1], 0.541196); pair[1].highPass(t.highPass[1], 1.306563); }  // Butterworth, 4th order
        }
        late = std::clamp(t.highPass[2], 0, 16);
        for (int b = 0; b < kBands; b++) {
            const float boost = std::clamp(t.drc[1 + b], -40, 40), top = std::clamp(t.drc[12 + b], -96, 0);
            // Quiet sounds get the boost, loud ones stay below the ceiling, with a soft bend in between.
            const float low = std::min(boost - 50, top - 10), step = (top - low) / 4;
            curve[b] = {5, {-96, -50, -35, -20, 0}, {boost < 5 ? boost - 96 : -91, low, std::min(low + 2 * step, boost - 35), std::min(low + 3 * step, boost - 20), top}};
            ceiling[b] = top;
            attack[b] = decay(t.drc[23 + b] * 1e-3f, kHop);
            release[b] = decay(t.drc[34 + b] * 1e-3f, kHop);
        }
        slow.curve = {4, {-96, -43, -18, 0}, {-96, -40, -15, 0}};
        slow.on = true; slow.attack = 0.1f; slow.release = 1;
        const float boost = t.drc[46], top = t.drc[47];
        limiter.curve = {3, {-96, top - boost, 0}, {boost - 96, top, top}};
        limiter.on = t.drc[45] != 0 && top - boost > -96 && top - boost < 0; limiter.rms = true; limiter.attack = t.drc[48] * 1e-6f; limiter.release = t.drc[49] * 1e-6f;
        peak.curve = {3, {-96, 0, 6}, {-96, 0, 0}};
        peak.on = true; peak.ahead = kHop; peak.release = 0.05f;
        for (int i = 0; i < 2; i++) level[i] = std::clamp(t.drc[51 + i], -100, 0);
        return true;
    }

    void clear() {
        for (Biquad& q : equaliser) q.clear();
        for (int i = 0; i < 2; i++) { before[i].clear(); after[i].clear(); }
        slow.clear(); limiter.clear(); peak.clear();
        for (float& g : gain) g = 1;
        memset(held, 0, sizeof held);
    }

    void first(float* x) {
        for (int i = 0; i < filters; i++) equaliser[i].run(x, kHop);
        if (late) {
            float tail[16];
            memcpy(tail, x + kHop - late, late * sizeof(float));
            memmove(x + late, x, (kHop - late) * sizeof(float));
            memcpy(x, held, late * sizeof(float));
            memcpy(held, tail, late * sizeof(float));
        }
        if (highPass) for (Biquad& q : before) q.run(x, kHop);
        slow.run(x);
    }

    // From the power in each band (0.5 = sine at full scale) to the gain for each FFT bin.
    void bands(const float* power, float* bins) {
        for (int b = 0; b < kBands; b++) {
            // A tone between two bands shows up in both, each with part of its power. So the ceiling goes down by the share that the louder neighbour has.
            float share = 1;
            for (int n : {b - 1, b + 1}) if (n >= 0 && n < kBands && power[n] + power[b] > 1e-8f) share = std::min(share, power[b] / (power[n] + power[b]));
            const float in = power[b] > 2.5e-10f ? 10 * log10f(power[b]) : -96.f, top = ceiling[b] + 14 * log10f(std::max(share, 0.1f));
            const float want = fromDb(std::min(curve[b].at(in), top) - in);
            gain[b] = want + (gain[b] - want) * (gain[b] > want ? attack[b] : release[b]);
            const float now = std::min(gain[b], fromDb(ceiling[b]) / sqrtf(std::max(power[b], 1e-12f)));
            for (int k = 0; k <= kHop; k++) bins[k] += now * tables().apply[b][k];
        }
    }

    void last(float* x) {
        if (highPass) for (Biquad& q : after) q.run(x, kHop);
        limiter.run(x);
        peak.run(x);
    }
};

// Moves in equal steps to where it should be, so that nothing clicks.
struct Glide {
    float now = 0, to = 0, step = 0;
    void set(float value, int samples) { if (value != to) { to = value; step = fabsf(to - now) / samples; } }
    float next() { return now < to ? now = std::min(now + step, to) : now > to ? now = std::max(now - step, to) : now; }
};

enum class Format { kPcm16 = 0, kFloat = 3 };

}  // namespace

enum SB_BitDepth_T : int;
enum SB_Device_Orientation_T : int;
class SoundBooster_Interface_IF {};

class SoundBooster_Interface : public SoundBooster_Interface_IF {
  public:
    API int Init(SB_BitDepth_T depth);
    API int SamplingRateConfig(int rate);
    API int LoadParameter(const char* path, bool engineering, float* volumes);
    API int SetMotion(int flat);
    API int SetOrientation(SB_Device_Orientation_T orientation);
    API int BuffClear();
    API int Exe(void* out, const void* in, int frames, float volumeDb);

  private:
    void route(bool atOnce);
    void block();
    Speaker mSpeaker[2];
    Format mFormat = Format::kFloat;
    bool mReady = false, mMotionCounts = false, mTurnCounts = false;
    int mFlat = 1, mOrientation = 0, mFill = 0;
    Glide mStraight, mSwapped, mLevel[2];
    float mIn[2][kHop] = {}, mOut[2][kHop] = {}, mPast[2][kHop] = {}, mAdd[2][kHop] = {};
    uint32_t mNoise = 1;
};

class SoundBooster_Interface_Factory {
  public:
    API static SoundBooster_Interface_IF* Create(int mode);
    API static void Destroy(SoundBooster_Interface_IF* o);
};

SoundBooster_Interface_IF* SoundBooster_Interface_Factory::Create(int mode) {
    if (mode != 2) return nullptr;  // 2 = two speakers, sound for media; the only one in use
    tables();
    return new (std::nothrow) SoundBooster_Interface;
}

void SoundBooster_Interface_Factory::Destroy(SoundBooster_Interface_IF* o) { delete static_cast<SoundBooster_Interface*>(o); }

int SoundBooster_Interface::Init(SB_BitDepth_T depth) {
    if (int(depth) != int(Format::kPcm16) && int(depth) != int(Format::kFloat)) return -1;
    mFormat = Format(int(depth));
    return 0;
}

int SoundBooster_Interface::SamplingRateConfig(int rate) { return rate == kRate ? 0 : -1; }

int SoundBooster_Interface::LoadParameter(const char* path, bool, float*) {  // the volume steps matter only in modes that are not in use
    Tuning* t = new (std::nothrow) Tuning;
    if (!t) return -1;
    Speaker* s = new (std::nothrow) Speaker[2];
    const bool ok = s && path && readTuning(path, t) && s[0].set(t->speaker[0]) && s[1].set(t->speaker[1]);
    if (ok) {
        for (int i = 0; i < 2; i++) mSpeaker[i] = s[i];
        mTurnCounts = t->common[2] == 1;
        mMotionCounts = t->common[13] == 1;
        mReady = true;
        BuffClear();
    }
    delete[] s;
    delete t;
    return ok ? 0 : -1;
}

void SoundBooster_Interface::route(bool atOnce) {
    const bool upright = mMotionCounts && mFlat == 0, stereo = !upright && mTurnCounts && mOrientation;
    mStraight.set(stereo && mOrientation == 3, 2048);
    mSwapped.set(stereo && mOrientation == 1, 2048);
    for (int i = 0; i < 2; i++) mLevel[i].set(mSpeaker[i].level[upright], 16384);
    if (atOnce) for (Glide* g : {&mStraight, &mSwapped, &mLevel[0], &mLevel[1]}) g->now = g->to;
}

int SoundBooster_Interface::SetMotion(int flat) {
    mFlat = flat == 0 ? 0 : 1;
    route(false);
    return 0;
}

// 1 and 3 are the two ways to hold the phone sideways. Upright (0, 2) changes nothing: SetMotion() tells about that.
int SoundBooster_Interface::SetOrientation(SB_Device_Orientation_T orientation) {
    if (int(orientation) == 1 || int(orientation) == 3) mOrientation = int(orientation);
    route(false);
    return 0;
}

int SoundBooster_Interface::BuffClear() {
    for (Speaker& s : mSpeaker) s.clear();
    for (auto* b : {mIn, mOut, mPast, mAdd}) memset(b, 0, sizeof mIn);
    mFill = 0;
    route(true);
    return 0;
}

// Both speakers share one FFT: the first is its real part, the second its imaginary part.
void SoundBooster_Interface::block() {
    const Tables& t = tables();
    Complex x[kFft];
    for (int i = 0; i < 2; i++) mSpeaker[i].first(mIn[i]);
    for (int i = 0; i < kHop; i++) {
        x[i] = Complex(mPast[0][i], mPast[1][i]) * t.window[i];
        x[kHop + i] = Complex(mIn[0][i], mIn[1][i]) * t.window[kHop + i];
    }
    memcpy(mPast, mIn, sizeof mPast);
    t.fft(x);
    float power[2][kBands] = {}, bins[2][kHop + 1] = {};
    for (int k = 0; k <= kHop; k++) {
        const Complex a = x[k], b = std::conj(x[(kFft - k) % kFft]), one = (a + b) * 0.5f, two = (a - b) * 0.5f;  // two has a factor i, which does not matter here
        const float scale = 4.f / kFft / kFft;
        for (int n = 0; n < kBands; n++) {
            power[0][n] += std::norm(one) * scale * t.sense[n][k];
            power[1][n] += std::norm(two) * scale * t.sense[n][k];
        }
    }
    for (int i = 0; i < 2; i++) mSpeaker[i].bands(power[i], bins[i]);
    Complex y[kFft];
    for (int k = 0; k <= kHop; k++) {
        const int m = (kFft - k) % kFft;
        const Complex a = x[k], b = std::conj(x[m]), one = (a + b) * (0.5f * bins[0][k]), two = (a - b) * (0.5f * bins[1][k]);
        y[k] = std::conj(one + two);  // conjugate in and out: turns the FFT around
        y[m] = one - two;
    }
    t.fft(y);
    for (int i = 0; i < kHop; i++) {
        const float w = t.window[i] / kFft, v = t.window[kHop + i] / kFft;
        mOut[0][i] = mAdd[0][i] + y[i].real() * w;
        mOut[1][i] = mAdd[1][i] - y[i].imag() * w;
        mAdd[0][i] = y[kHop + i].real() * v;
        mAdd[1][i] = -y[kHop + i].imag() * v;
    }
    for (int i = 0; i < 2; i++) mSpeaker[i].last(mOut[i]);
}

int SoundBooster_Interface::Exe(void* out, const void* in, int frames, float) {  // the volume does not matter in this mode
    if (!mReady || !out || !in || frames < 0) return -1;
    const auto* from16 = static_cast<const int16_t*>(in);
    const auto* from = static_cast<const float*>(in);
    auto* to16 = static_cast<int16_t*>(out);
    auto* to = static_cast<float*>(out);
    for (int i = 0; i < frames; i++) {
        float l = mFormat == Format::kPcm16 ? from16[2 * i] / 32768.f : from[2 * i], r = mFormat == Format::kPcm16 ? from16[2 * i + 1] / 32768.f : from[2 * i + 1];
        if (!(fabsf(l) < 16)) l = 0;  // also not a number, which would never leave the filters again
        if (!(fabsf(r) < 16)) r = 0;
        const float a = mStraight.next(), b = mSwapped.next(), both = (l + r) * 0.5f * (1 - a - b);
        mIn[0][mFill] = both + a * l + b * r;
        mIn[1][mFill] = both + a * r + b * l;
        for (int c = 0; c < 2; c++) {
            Glide& g = mLevel[c];
            const float v = mOut[c][mFill] * expf(g.next() * 0.115129255f);
            if (mFormat == Format::kPcm16) {
                mNoise = mNoise * 1664525u + 1013904223u;  // noise of one step hides the rounding
                const float noise = (float(mNoise >> 16 & 255) + float(mNoise >> 24)) / 256.f - 0.998f;
                to16[2 * i + c] = int16_t(std::clamp(lrintf(v * 32768.f + noise), -32768l, 32767l));
            } else {
                to[2 * i + c] = v;
            }
        }
        if (++mFill == kHop) { mFill = 0; block(); }
    }
    return frames;
}
