// SPDX-License-Identifier: Apache-2.0
// test_damaged PARAMS SCRATCH: 400 rounds, 399 of them with a damaged parameter file, wild samples and block sizes. Build for the PC with -fsanitize=address,undefined.
#include "soundbooster.cpp"
#include <vector>
static uint32_t s = 1; static uint32_t rnd() { return s = s * 1664525u + 1013904223u, s >> 8; }
int main(int, char** v) {
    FILE* f = fopen(v[1], "r"); std::vector<char> good; int ch; while ((ch = fgetc(f)) != EOF) good.push_back(char(ch)); fclose(f);
    auto* o = static_cast<SoundBooster_Interface*>(SoundBooster_Interface_Factory::Create(2)); std::vector<float> b(2 * 4096); int refused = 0, taken = 0;
    if (o->Exe(b.data(), b.data(), 10, 0) != -1 || o->Init(SB_BitDepth_T(3)) || !o->Init(SB_BitDepth_T(7)) || !o->SamplingRateConfig(44100) || !o->LoadParameter("/nonexistent", false, nullptr) || !o->LoadParameter(nullptr, false, nullptr)) { puts("FAIL refusal"); return 1; }
    for (int n = 0; n < 400; n++) {
        std::vector<char> bad = good; if (n) { for (unsigned k = 0, m = 1 + rnd() % 40; k < m; k++) { size_t at = rnd() % bad.size(); switch (rnd() % 4) { case 0: bad[at] = "0123456789-,\nAB"[rnd() % 15]; break; case 1: bad.erase(bad.begin() + at, bad.begin() + std::min(bad.size(), at + rnd() % 200)); break; case 2: bad.insert(bad.begin() + at, rnd() % 50, '9'); break; default: bad[at] = char(rnd()); } if (bad.empty()) bad.push_back(0); } }
        f = fopen(v[2], "w"); fwrite(bad.data(), 1, bad.size(), f); fclose(f);
        if (o->LoadParameter(v[2], false, nullptr)) { refused++; if (!n) { puts("FAIL good file refused"); return 1; } } else taken++;
        o->SetOrientation(SB_Device_Orientation_T(rnd() % 6)); o->SetMotion(rnd() % 3);
        for (int k = 0; k < 6; k++) { int m = rnd() % 4097; for (float& x : b) x = (rnd() % 2001 / 1000.f - 1) * (k == 3 ? 1e30f : 1.f); if (k == 2) b[rnd() % 8192] = NAN; if (k == 4) b[5] = INFINITY; if (o->Exe(b.data(), b.data(), m, 0) != m) { puts("FAIL count"); return 1; } if (!n) for (int i = 0; i < 2 * m; i++) if (!(fabsf(b[i]) <= 1.001f)) { printf("FAIL output %g\n", b[i]); return 1; } }
    }
    SoundBooster_Interface_Factory::Destroy(o); printf("PASS: %d damaged files taken, %d refused, no memory errors, output within full scale\n", taken - 1, refused);
}
