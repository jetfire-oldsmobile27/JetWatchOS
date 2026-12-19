// noise_dsp.h — approximate sound-level meter for the watch microphones (platform independent, no dependencies).
//
// Pipeline per channel (L and R are measured independently):
//   int16 PCM, 16 kHz  ->  DC blocker (fc ~ 13 Hz)  ->  A-weighting (3 biquads, designed with bilinear transform,
//   top pole re-fitted so the error stays within 1 dB up to 7 kHz)  ->  mean-square per block
//   ->  "Fast" time weighting (tau = 125 ms, done in the POWER domain)  ->  10*log10  ->  + calibration  = dB(A) SPL
//
// Calibration comes from the microphone datasheet (MSM261S4030H0-class MEMS mic: -26 dBFS @ 94 dB SPL, 1 kHz):
//   SPL = 94 + (dBFS_rms + 26),  dBFS_rms = 20*log10(rms / (32768/sqrt 2))   =>   SPL = 20*log10(rms) + 32.7
// The absolute accuracy of a watch mic is about +-3..5 dB (housing, AGC-less but unlinearised response, no sound
// calibrator). Expose `user_offset_db` in Settings and let the user match it to a reference meter once.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stddef.h>

namespace noise {

struct Config {
  float fs = 16000.f;
  float mic_sens_dbfs = -26.f;     // datasheet sensitivity
  float ref_spl_db = 94.f;         // level the sensitivity is specified at
  float user_offset_db = 0.f;      // field calibration
  float tau_fast_s = 0.125f;       // IEC 61672 "Fast"
  float floor_db = 30.f;           // below this the mic self-noise (~32 dBA) dominates: show "<30"
  float ceil_db = 120.f;           // acoustic overload point of the mic
  float warmup_s = 1.0f;           // min/max are ignored until the filters have settled
};

struct Out {
  float block_db[2] = {0, 0};      // A-weighted level of the last block (~16..32 ms): use it for bar ballistics
  float fast_db[2]  = {0, 0};      // A-weighted, Fast (125 ms) per channel
  float head_db     = 0;           // headline value: power mean of the live channels (Fast)
  float min_db = 0, max_db = 0;    // Fast min / max since reset
  float leq_db = 0;                // equivalent continuous level since reset (energy average)
  bool  clip = false;              // some sample hit full scale in the last block: level is under-estimated
  bool  dead[2] = {false, false};  // channel delivers digital silence while the other one does not (single mic / wiring)
  bool  valid = false;             // at least one live channel and the first block has been processed
  bool  below_floor = false;       // head_db < floor_db (UI prints "<30")
};

class Meter {
 public:
  explicit Meter(const Config &c = Config()) : cfg_(c) { reset(); }

  void reset() {
    for (int c = 0; c < 2; c++) { ch_[c] = Chan(); }
    out_ = Out(); sum_ms_ = 0; sum_n_ = 0; t_ = 0; first_ = true;
    cal_ = cfg_.ref_spl_db - cfg_.mic_sens_dbfs - 87.2989f + cfg_.user_offset_db;   // 20*log10(32768/sqrt2) = 87.2989
  }

  // `lr` = interleaved stereo int16 (L,R,L,R,...). Mono source: pass the same sample twice or use process_mono().
  void process(const int16_t *lr, size_t frames) {
    if (!frames) return;
    double ss[2] = {0, 0}, raw[2] = {0, 0}; bool clip = false;
    for (size_t i = 0; i < frames; i++)
      for (int c = 0; c < 2; c++) {
        const float x = (float)lr[2 * i + c];
        if (x >= 32000.f || x <= -32000.f) clip = true;
        raw[c] += (double)x * x;
        const float y = ch_[c].filter(x);
        ss[c] += (double)y * y;
      }
    const float dt = (float)frames / cfg_.fs, a = 1.f - expf(-dt / cfg_.tau_fast_s);
    for (int c = 0; c < 2; c++) {
      const float ms = (float)(ss[c] / frames);
      ch_[c].ms_fast = first_ ? ms : ch_[c].ms_fast + (ms - ch_[c].ms_fast) * a;
      out_.block_db[c] = to_db(ms);
      out_.fast_db[c] = to_db(ch_[c].ms_fast);
      // dead channel: digital silence for >0.5 s while the other channel carries signal
      const float rms_raw = sqrtf((float)(raw[c] / frames)), rms_other = sqrtf((float)(raw[1 - c] / frames));
      if (rms_raw < 0.7f && rms_other > 3.f) ch_[c].dead_t += dt; else ch_[c].dead_t = 0.f;
      out_.dead[c] = ch_[c].dead_t > 0.5f;
    }
    first_ = false; t_ += dt; out_.clip = clip;
    // headline = power mean over live channels
    float ms_head = 0; int live = 0;
    for (int c = 0; c < 2; c++) if (!out_.dead[c]) { ms_head += ch_[c].ms_fast; live++; }
    out_.valid = live > 0;
    if (live) {
      ms_head /= live; out_.head_db = to_db(ms_head);
      out_.below_floor = out_.head_db <= cfg_.floor_db + 0.01f;
      // Leq: energy-weighted mean of the (un-smoothed) block power of live channels
      float blk = 0; for (int c = 0; c < 2; c++) if (!out_.dead[c]) blk += (float)(ss[c] / frames);
      sum_ms_ += (double)(blk / live) * frames; sum_n_ += frames;
      out_.leq_db = to_db((float)(sum_ms_ / sum_n_));
      if (t_ >= cfg_.warmup_s) {
        if (!have_mm_) { out_.min_db = out_.max_db = out_.head_db; have_mm_ = true; }
        if (out_.head_db < out_.min_db) out_.min_db = out_.head_db;
        if (out_.head_db > out_.max_db) out_.max_db = out_.head_db;
      }
    }
  }
  void process_mono(const int16_t *m, size_t frames) {          // convenience for a single mic
    int16_t tmp[256];
    while (frames) { size_t n = frames > 256 / 2 ? 256 / 2 : frames; for (size_t i = 0; i < n; i++) tmp[2 * i] = tmp[2 * i + 1] = m[i]; process(tmp, n); m += n; frames -= n; }
  }
  const Out &out() const { return out_; }
  const Config &config() const { return cfg_; }

 private:
  float to_db(float ms) const {
    float d = 10.f * log10f(ms + 1e-9f) + cal_;
    return d < 0 ? 0 : d > cfg_.ceil_db ? cfg_.ceil_db : d;
  }
  struct Chan {
    // DC blocker y[n] = x[n] - x[n-1] + 0.995*y[n-1]
    float x1 = 0, y1 = 0;
    // A-weighting, 16 kHz, transposed direct form II: {b0,b1,b2,a1,a2}
    float z[3][2] = {{0, 0}, {0, 0}, {0, 0}};
    float ms_fast = 0, dead_t = 0;
    float filter(float x) {
      static const float K[3][5] = {
          {0.815696947f, 1.631393894f, 0.815696947f, 0.010155016f, -0.565458884f},
          {1.000000000f, -2.000000000f, 1.000000000f, -0.201535346f, -0.725722174f},
          {1.000000000f, -2.000000000f, 1.000000000f, -1.983886757f, 0.983951666f}};
      float v = x - x1 + 0.995f * y1; x1 = x; y1 = v;
      for (int s = 0; s < 3; s++) {
        const float o = K[s][0] * v + z[s][0];
        z[s][0] = K[s][1] * v - K[s][3] * o + z[s][1];
        z[s][1] = K[s][2] * v - K[s][4] * o;
        v = o;
      }
      return v;
    }
  };
  Config cfg_; Chan ch_[2]; Out out_; double sum_ms_ = 0; uint64_t sum_n_ = 0; float t_ = 0, cal_ = 0; bool first_ = true, have_mm_ = false;
};

}  // namespace noise
