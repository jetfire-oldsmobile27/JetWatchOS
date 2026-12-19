#include "../noise_dsp.h"
#include <stdio.h>
#include <vector>
#include <stdlib.h>
static float ideal_a(float f) { double f2 = f * f; double ra = (12194.0 * 12194.0 * f2 * f2) / ((f2 + 20.6 * 20.6) * sqrt((f2 + 107.7 * 107.7) * (f2 + 737.9 * 737.9)) * (f2 + 12194.0 * 12194.0)); return (float)(20 * log10(ra) + 2.0); }
int main() {
  const float fs = 16000; int bad = 0;
  printf("== 1) tone, RMS=1000 LSB on both channels, expect SPL = 20log10(1000)+32.7+A(f) = 92.7 + A(f)\n   f[Hz]   measured  expected   err\n");
  for (float f : {31.5f, 63.f, 125.f, 250.f, 500.f, 1000.f, 2000.f, 4000.f, 6300.f}) {
    noise::Meter m; std::vector<int16_t> b(2 * 512); double ph = 0; float amp = 1000 * sqrtf(2.f);
    for (int blk = 0; blk < 120; blk++) { for (int i = 0; i < 512; i++) { int16_t s = (int16_t)lrintf(amp * sinf((float)ph)); ph += 2 * M_PI * f / fs; b[2 * i] = b[2 * i + 1] = s; } m.process(b.data(), 512); }
    float exp_ = 92.7f + ideal_a(f), got = m.out().head_db; printf("  %7.1f  %7.2f   %7.2f  %+5.2f\n", f, got, exp_, got - exp_); if (fabsf(got - exp_) > 1.2f) bad++;
  }
  printf("== 2) Fast time constant: step 0 -> 80 dB(A) @1k. expect 63%% of the power after 125 ms\n");
  { noise::Meter m; std::vector<int16_t> b(2 * 256); double ph = 0; float amp = powf(10.f, (80 - 32.7f) / 20.f) * sqrtf(2.f);
    for (int blk = 0; blk < 8; blk++) { for (int i = 0; i < 256; i++) { b[2 * i] = b[2 * i + 1] = 0; } m.process(b.data(), 256); }
    float t = 0; float pw_prev = 0; float t63 = -1;
    for (int blk = 0; blk < 40; blk++) { for (int i = 0; i < 256; i++) { int16_t s = (int16_t)lrintf(amp * sinf((float)ph)); ph += 2 * M_PI * 1000 / fs; b[2 * i] = b[2 * i + 1] = s; } m.process(b.data(), 256); t += 256 / fs;
      float pw = powf(10.f, (m.out().head_db - 80.f) / 10.f); if (t63 < 0 && pw >= 0.632f) t63 = t; pw_prev = pw; }
    printf("  63%% reached after %.0f ms (expect ~125), steady-state %.2f dB\n", t63 * 1000, m.out().head_db); if (fabsf(t63 * 1000 - 125) > 40) bad++; }
  printf("== 3) clipping flag + dead channel\n");
  { noise::Meter m; std::vector<int16_t> b(2 * 512);
    for (int blk = 0; blk < 80; blk++) { for (int i = 0; i < 512; i++) { b[2 * i] = (int16_t)((rand() % 400) - 200); b[2 * i + 1] = 0; } m.process(b.data(), 512); }
    printf("  L=noise, R=zeros: dead L=%d R=%d  head=%.1f dB  fastL=%.1f\n", m.out().dead[0], m.out().dead[1], m.out().head_db, m.out().fast_db[0]); if (m.out().dead[0] || !m.out().dead[1]) bad++;
    for (int i = 0; i < 512; i++) { b[2 * i] = (i & 1) ? 32767 : -32768; b[2 * i + 1] = b[2 * i]; } m.process(b.data(), 512); printf("  full-scale square: clip=%d\n", m.out().clip); if (!m.out().clip) bad++; }
  printf("== 4) white noise of RMS 300 LSB (flat over 0..8 kHz, so A-weighting changes it by only ~ +-1 dB)\n");
  { noise::Meter m; std::vector<int16_t> b(2 * 512); srand(1);
    for (int blk = 0; blk < 200; blk++) { for (int i = 0; i < 512; i++) { float g = 0; for (int k = 0; k < 12; k++) g += (rand() / (float)RAND_MAX) - .5f; b[2 * i] = b[2 * i + 1] = (int16_t)(g * 300); } m.process(b.data(), 512); }
    printf("  flat level = %.1f dB(Z), measured A = %.1f dB(A), Leq = %.1f, min..max = %.1f..%.1f\n", 20 * log10f(300.f) + 32.7f, m.out().head_db, m.out().leq_db, m.out().min_db, m.out().max_db); }
  printf(bad ? "FAILED (%d)\n" : "ALL OK\n", bad); return bad != 0;
}
