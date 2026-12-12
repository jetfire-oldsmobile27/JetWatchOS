// noise_fx.h — "Шумомер" screen (yellow accent): hero dB value, stereo stripe columns, level-lit dot orb.
#pragma once
#include "noise_dsp.h"

struct NoiseView {
  float t = 0;                       // seconds since the app opened (animation clock)
  bool  valid = false;               // false -> "—"
  bool  below_floor = false;         // true -> "<30"
  float head_db = 0;                 // hero number
  float bar_db[2] = {0, 0};          // column levels after ballistics
  float peak_db[2] = {0, 0};         // peak-hold markers
  float min_db = 0, leq_db = 0, max_db = 0;
  bool  clip = false, dead[2] = {false, false};
};

// Bar ballistics + peak hold. Call update() every UI frame with the latest meter output.
struct NoiseUi {
  float bar[2] = {30, 30}, peak[2] = {30, 30}, peak_age[2] = {0, 0}, head = 30; bool has = false;
  void update(float dt, const noise::Out &o) {
    for (int c = 0; c < 2; c++) {
      const float in = o.dead[c] ? 30.f : o.block_db[c];
      if (in > bar[c]) bar[c] = in;                       // attack: immediate
      else { bar[c] -= 40.f * dt; if (bar[c] < in) bar[c] = in; }   // release: 40 dB/s
      if (bar[c] >= peak[c]) { peak[c] = bar[c]; peak_age[c] = 0; }
      else { peak_age[c] += dt; if (peak_age[c] > 1.2f) { peak[c] -= 25.f * dt; if (peak[c] < bar[c]) peak[c] = bar[c]; } }
    }
    head = has ? head + (o.head_db - head) * (dt * 10.f > 1 ? 1 : dt * 10.f) : o.head_db; has = true;   // number: light low-pass
    view_ = NoiseView(); view_.valid = o.valid; view_.below_floor = o.below_floor; view_.head_db = head;
    for (int c = 0; c < 2; c++) { view_.bar_db[c] = bar[c]; view_.peak_db[c] = peak[c]; view_.dead[c] = o.dead[c]; }
    view_.min_db = o.min_db; view_.max_db = o.max_db; view_.leq_db = o.leq_db; view_.clip = o.clip;
  }
  NoiseView view(float t) const { NoiseView v = view_; v.t = t; return v; }
 private:
  NoiseView view_;
};

void noise_fx_init();                                  // once (builds the shared dot dome)
void noise_fx_draw(const NoiseView &v, float dy = 0);  // clears nothing: caller clears the screen to black first
