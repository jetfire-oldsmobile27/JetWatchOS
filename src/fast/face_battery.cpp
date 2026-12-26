// face_battery.cpp — see face_battery.h
#include "face_battery.h"
#include "charge_fx.h"
#include "fx_common.h"
#include <stdio.h>

namespace facebat {
namespace {
constexpr uint32_t C_NUM = 0x8E8E92, C_FILL = 0x9A9A9F, C_OUT = 0x4A4A52, C_UNK = 0x5A5A5E;   // quiet greys (date is 0x9E9E9E, so the badge sits below it)
constexpr uint32_t C_LOW = 0xFFD60A, C_CRIT = 0xFF453A, C_ECO = 0x5AB8FF, C_CHG = 0x34C759;
constexpr float POSE_S = 0.45f, BOLT_S = 0.30f;

uint32_t level_rgb(Level l) { return l == Level::Critical ? C_CRIT : l == Level::Low ? C_LOW : C_FILL; }

void leaf(float x, float y, uint32_t rgb, float a) {            // 11 px eco leaf: two triangles (a tilted rhombus), a darker vein and a stem
  const float ax = x - 3.5f, ay = y + 4.f, bx = x + 3.8f, by = y - 4.2f, px = x + 2.4f, py = y + 1.9f, qx = x - 2.1f, qy = y - 2.1f;
  const uint32_t c = fx::dimc(rgb, a);
  jet_triangle(ax, ay, px, py, bx, by, c, 1.f); jet_triangle(ax, ay, qx, qy, bx, by, c, 1.f);
  jet_line(ax, ay, bx - 0.6f, by + 0.7f, 1.0f, fx::dimc(0x0A2036, a), 1.f);
  jet_line(ax, ay, x - 5.5f, y + 6.f, 1.2f, c, 1.f);
}
void bolt_icon(float x, float y, float s, uint32_t rgb, float a) {   // same two-triangle bolt as the charge pill
  const uint32_t c = fx::dimc(rgb, a);
  jet_triangle(x + 1.5f * s, y - 6 * s, x - 3 * s, y + 1 * s, x + .5f * s, y + 1 * s, c, 1.f);
  jet_triangle(x - .5f * s, y - 1 * s, x + 3 * s, y - 1 * s, x - 1.5f * s, y + 6 * s, c, 1.f);
}
}  // namespace

void Badge::update_level() {
  if (!in_.known) { level_ = Level::Normal; return; }
  const uint8_t p = in_.pct;
  if (p <= CRIT_PCT) level_ = Level::Critical;
  else if (level_ == Level::Critical) level_ = (p >= CRIT_PCT + HYST) ? ((p <= LOW_PCT) ? Level::Low : Level::Normal) : Level::Critical;
  else if (p <= LOW_PCT) level_ = Level::Low;
  else if (level_ == Level::Low && p < LOW_PCT + HYST) level_ = Level::Low;
  else level_ = Level::Normal;
}

void Badge::snap() { pose_ = target_pose(); bolt_ = target_bolt(); }

int Badge::update(const Input &n, bool anim_active, bool face_visible, Rect out[2]) {
  const Input o = in_; const Level ol = level_;
  in_ = n; update_level();
  if (!face_visible) { snap(); return 0; }             // off-screen: no transitions to replay at wake
  if (anim_active || anim_) return 0;                  // the animation owns the screen (and calls jet_damage_all itself)
  const bool moving = pose_ != target_pose();
  int k = 0;
  auto add = [&](const Rect &r) { for (int i = 0; i < k; i++) if (out[i].x0 == r.x0 && out[i].y0 == r.y0) return; out[k++] = r; };
  if (o.usb != n.usb || moving) add(DMG_CHARGE);                                              // transition runs: tick() keeps damaging the same rect
  if (o.pct != n.pct || o.known != n.known || ol != level_) add(target_pose() > 0.5f ? DMG_CHARGE : DMG_REST);
  if (o.charging != n.charging) add(DMG_CHARGE);                                              // bolt brightness
  if (o.power_save != n.power_save && pose_ < 1.f) add(DMG_REST);                             // the eco leaf is a Rest-pose element
  return k;
}

int Badge::tick(float dt, Rect out[2]) {
  bool moved = false;
  const float tp = target_pose(), tb = target_bolt();
  if (pose_ != tp) { const float s = dt / POSE_S; pose_ = pose_ < tp ? fminf(tp, pose_ + s) : fmaxf(tp, pose_ - s); moved = true; }
  if (bolt_ != tb) { const float s = dt / BOLT_S; bolt_ = bolt_ < tb ? fminf(tb, bolt_ + s) : fmaxf(tb, bolt_ - s); moved = true; }
  if (!moved) return 0;
  out[0] = DMG_CHARGE; return 1;
}

void Badge::draw(float a, float dy) const {
  if (anim_ || a <= 0.002f) return;
  const float p = pose_ * pose_ * (3 - 2 * pose_), u = 1.f - p;
  const float ca = 1.f - fx::sstep(0.f, 0.60f, u), ra = fx::sstep(0.40f, 1.f, u);          // charge layer leaves first, rest layer arrives second: a short near-blank beat is cleaner than two ghost numbers
  if (ca > 0.01f) draw_charge(a * ca, fx::lerpf(0.60f, CFX_END_SCALE, ca), dy);
  if (ra > 0.01f) draw_rest(a * ra, dy);
}

void Badge::draw_charge(float alpha, float scale, float dy) const {
  const float cy = CFX_END_CY + dy;
  float left;
  if (in_.known) { cfx_draw_pct(CFX_END_CX, cy, scale, CFX_END_RGB, alpha, in_.pct); left = cfx_pct_left(CFX_END_CX, scale, in_.pct); }
  else {                                                                               // unknown level while on USB: "--" in the same slot, same size
    const int w = jet_text_width(jet_font_60, "--", scale); left = CFX_END_CX - w * .5f;
    jet_text(jet_font_60, "--", left, cy - jet_text_mid(jet_font_60, "--") * scale, 0x5A5A5E, alpha, 0, 0, scale);
  }
  if (bolt_ > 0.01f) bolt_icon(left - 15.f * (scale / CFX_END_SCALE), cy, 1.6f * (scale / CFX_END_SCALE), C_CHG, alpha * bolt_);   // hangs outside: the number never shifts
}

void Badge::draw_rest(float alpha, float dy) const {
  const float cy = rest_cy_ + dy;
  char d[8]; if (in_.known) snprintf(d, sizeof d, "%d", in_.pct); else snprintf(d, sizeof d, "--");
  const float cap_w = 26.f, cap_h = 12.f, nub = 2.5f, gap = 7.f;
  const int wn = jet_text_width(jet_font_16, d), wp = jet_text_width(jet_font_12, "%");
  const float total = cap_w + nub + gap + wn + 1.f + wp, x0 = CFX_END_CX - total * .5f;
  const uint32_t lc = in_.known ? level_rgb(level_) : C_UNK, num = !in_.known ? C_UNK : level_ == Level::Normal ? C_NUM : lc;
  const uint32_t outline = fx::mixc(C_OUT, lc, level_ == Level::Normal ? 0.f : 0.55f);
  // capsule: opaque rrects with scaled colours (alpha would double-blend the inner black)
  jet_rrect(x0, cy - cap_h * .5f, x0 + cap_w, cy + cap_h * .5f, 3.6f, fx::dimc(outline, alpha), 1.f);
  jet_rrect(x0 + 1.6f, cy - cap_h * .5f + 1.6f, x0 + cap_w - 1.6f, cy + cap_h * .5f - 1.6f, 2.2f, 0x000000, 1.f);
  jet_rrect(x0 + cap_w, cy - 2.6f, x0 + cap_w + nub, cy + 2.6f, 1.f, fx::dimc(outline, alpha), 1.f);
  if (in_.known && in_.pct > 0) {
    const float iw = cap_w - 6.4f, fw = fmaxf(2.4f, iw * in_.pct / 100.f);
    jet_rrect(x0 + 3.2f, cy - cap_h * .5f + 3.2f, x0 + 3.2f + fw, cy + cap_h * .5f - 3.2f, 1.4f, fx::dimc(lc, alpha), 1.f);
  }
  const float nx = x0 + cap_w + nub + gap;
  jet_text(jet_font_16, d, nx, cy - jet_text_mid(jet_font_16, d), num, alpha, 0, 0, 1.f);
  jet_text(jet_font_12, "%", nx + wn + 1.f, cy - jet_text_mid(jet_font_12, "%") + 1.f, num, alpha * 0.85f, 0, 0, 1.f);
  if (in_.power_save) leaf(x0 + total + 11.f, cy, C_ECO, alpha);                    // hangs outside the group: centring does not depend on it
}

}  // namespace facebat
