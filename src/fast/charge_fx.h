// charge_fx.h — "Dot-dome shockwave" charge animation (reference implementation).
// Uses ONLY the jet_* API of src/gfx/jet.h (+ one new primitive: jet_glow, see jet_glow_ref.cpp).
#pragma once
#include <stdint.h>

struct CfxLayout {          // what draw_face() must obey while the animation runs
  float face_a;             // 0..1  alpha of time/date/seconds-frame layers
  float pct_scale;          // 1.0 == jet_font_60 digits
  float pct_cy;             // y of the percent's vertical centre (before dy)
  float pct_a;              // alpha of the percent group
  float ring_a;             // 0..1  charge ring visibility (1 = full charge ring, 0 = normal frame)
  float ring_th;            // ring thickness in px (2 normal .. 4 charge)
  int   pct_shown;          // counting number shown in the percent (0..pct)
  uint32_t pct_rgb;         // percent colour (white -> light green)
  float total;              // animation length in seconds for this pct
  bool  done;               // t >= total
};

void charge_fx_init();                                   // call once in setup(): builds the dot table
CfxLayout charge_fx_layout(float t, int pct);
float charge_fx_shrink_start(int pct);           // pure function of (t, pct): use it in update()/draw_face()
void charge_fx_draw(float t, int pct, float ma_disp, float dy);   // dots + ring + percent + current pill
// shared with draw_face(): the permanent top-of-face percent uses the very same routine
void cfx_draw_pct(float cx, float cy, float scale, uint32_t rgb, float alpha, int number);
