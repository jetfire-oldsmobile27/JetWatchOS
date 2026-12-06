// ir_app.cpp — «Пульт»: ТВ и климат, свои цвета состояний и плавные переходы.
#include "ir_app.h"

#include <IRremoteESP8266.h>
#include <math.h>

#include "gfx/jet.h"
#include "gfx/jet_fonts.h"
#include "haptics_service.h"
#include "ir_service.h"

namespace {

enum IrState : uint8_t {
  IRS_OFF, IRS_ON,
  IRS_COOL, IRS_HEAT, IRS_DRY, IRS_FAN, IRS_AUTO,
  IRS_LOW, IRS_MED, IRS_HIGH, IRS_FAUTO,
  IRS_N
};

static const uint32_t IR_COLORS[IRS_N] = {
    0x5A5A62, 0x6DD58C,
    0x3D8BF2, 0xF04A2A, 0x2EC4B6, 0x6DD58C, 0xD0BCFF,
    0x6DD58C, 0xF0A030, 0xF04A2A, 0xD0BCFF};

struct ColAnim {
  uint32_t from, to;
  float t;
};
static ColAnim pwr_col{IR_COLORS[IRS_OFF], IR_COLORS[IRS_OFF], 1};
static ColAnim mode_col{IR_COLORS[IRS_COOL], IR_COLORS[IRS_COOL], 1};
static ColAnim fan_col{IR_COLORS[IRS_MED], IR_COLORS[IRS_MED], 1};

static uint32_t mixc(uint32_t a, uint32_t b, float t) {
  const int r = (int)(((a >> 16 & 255) * (1 - t) + (b >> 16 & 255) * t) + 0.5f);
  const int g = (int)(((a >> 8 & 255) * (1 - t) + (b >> 8 & 255) * t) + 0.5f);
  const int bl = (int)(((a & 255) * (1 - t) + (b & 255) * t) + 0.5f);
  return (uint32_t)(r << 16 | g << 8 | bl);
}
static uint32_t col_now(const ColAnim &c) { return mixc(c.from, c.to, jet_ease_out(jet_clamp01(c.t))); }
static void set_col(ColAnim &c, IrState s) {
  c.from = col_now(c);
  c.to = IR_COLORS[s];
  c.t = 0;
}

struct IrKey { const char *label; uint64_t code; uint16_t bits; uint8_t proto; };
struct TvBrand { const char *name; const IrKey *keys; int count; };
struct AcBrand { const char *name; uint8_t proto; };

static const IrKey TV_SAMSUNG[] = {
    {"POWER", 0xE0E040BF, 32, (uint8_t)decode_type_t::SAMSUNG},
    {"VOL+", 0xE0E0E01F, 32, (uint8_t)decode_type_t::SAMSUNG},
    {"VOL-", 0xE0E0D02F, 32, (uint8_t)decode_type_t::SAMSUNG},
    {"CH+", 0xE0E048B7, 32, (uint8_t)decode_type_t::SAMSUNG},
    {"CH-", 0xE0E008F7, 32, (uint8_t)decode_type_t::SAMSUNG},
    {"MUTE", 0xE0E0F00F, 32, (uint8_t)decode_type_t::SAMSUNG}};
static const IrKey TV_LG[] = {
    {"POWER", 0x20DF10EF, 32, (uint8_t)decode_type_t::NEC},
    {"VOL+", 0x20DF40BF, 32, (uint8_t)decode_type_t::NEC},
    {"VOL-", 0x20DFC03F, 32, (uint8_t)decode_type_t::NEC},
    {"CH+", 0x20DF00FF, 32, (uint8_t)decode_type_t::NEC},
    {"CH-", 0x20DF807F, 32, (uint8_t)decode_type_t::NEC},
    {"MUTE", 0x20DF906F, 32, (uint8_t)decode_type_t::NEC}};
static const IrKey TV_SONY[] = {
    {"POWER", 0xA90, 12, (uint8_t)decode_type_t::SONY},
    {"VOL+", 0x490, 12, (uint8_t)decode_type_t::SONY},
    {"VOL-", 0xC90, 12, (uint8_t)decode_type_t::SONY},
    {"CH+", 0x090, 12, (uint8_t)decode_type_t::SONY},
    {"CH-", 0x890, 12, (uint8_t)decode_type_t::SONY},
    {"MUTE", 0x290, 12, (uint8_t)decode_type_t::SONY}};
static const IrKey TV_PHILIPS[] = {
    {"POWER", 0x0C, 12, (uint8_t)decode_type_t::RC5},
    {"VOL+", 0x10, 12, (uint8_t)decode_type_t::RC5},
    {"VOL-", 0x11, 12, (uint8_t)decode_type_t::RC5},
    {"CH+", 0x20, 12, (uint8_t)decode_type_t::RC5},
    {"CH-", 0x21, 12, (uint8_t)decode_type_t::RC5},
    {"MUTE", 0x0D, 12, (uint8_t)decode_type_t::RC5}};

static const TvBrand TV_BRANDS[] = {
    {"Samsung", TV_SAMSUNG, 6}, {"LG", TV_LG, 6}, {"Sony", TV_SONY, 6}, {"Philips", TV_PHILIPS, 6}};
static const AcBrand AC_BRANDS[] = {
    {"Haier", (uint8_t)decode_type_t::HAIER_AC},
    {"Gree", (uint8_t)decode_type_t::GREE},
    {"Daikin", (uint8_t)decode_type_t::DAIKIN},
    {"Midea", (uint8_t)decode_type_t::MIDEA},
    {"Mitsubishi", (uint8_t)decode_type_t::MITSUBISHI_AC},
    {"LG", (uint8_t)decode_type_t::LG},
    {"Samsung", (uint8_t)decode_type_t::SAMSUNG_AC},
    {"Panasonic", (uint8_t)decode_type_t::PANASONIC_AC}};

static int tab;  // 0 — ТВ, 1 — климат
static JetSpring tab_s;
static int tv_brand, ac_brand = 1;  // Gree
static bool ac_power;
static int ac_temp = 24;
static IrState ac_mode = IRS_COOL, ac_fan = IRS_MED;

static const char *const MODE_NAMES[5] = {"COOL", "HEAT", "DRY", "FAN", "AUTO"};
static const IrState MODE_ST[5] = {IRS_COOL, IRS_HEAT, IRS_DRY, IRS_FAN, IRS_AUTO};
static const char *const FAN_NAMES[4] = {"LOW", "MED", "HIGH", "AUTO"};
static const IrState FAN_ST[4] = {IRS_LOW, IRS_MED, IRS_HIGH, IRS_FAUTO};

static void send_ac() {
  int mi = 0, fi = 0;
  for (int i = 0; i < 5; i++) if (ac_mode == MODE_ST[i]) mi = i;
  for (int i = 0; i < 4; i++) if (ac_fan == FAN_ST[i]) fi = i;
  ir_send_ac(AC_BRANDS[ac_brand].proto, ac_power, ac_temp, mi, fi);
}

static void mid_text(const JetFont &f, const char *s, float cx, float cy, uint32_t c, float a, int32_t bg = -1) {
  jet_text(f, s, cx, cy - jet_text_mid(f, s), c, a, 1, bg);
}

static void title(float a, float dy) {
  const char *s = "Пульт";
  const int tw = jet_text_width(jet_font_24, s);
  const float sc = tw > 158 ? 158.0f / tw : 1.0f;
  jet_text(jet_font_24, s, 136, 18 + dy + (jet_font_24.line - jet_font_24.line * sc) * 0.5f,
           0xFFF8EE, a, 1, -1, sc);
}

static void tabs(float a, float dy) {
  jet_rrect(14, 54 + dy, 226, 82 + dy, 14, 0x17171A, a);
  const float tx = 16 + tab_s.x * 106.0f;
  jet_rrect(tx, 56 + dy, tx + 102, 80 + dy, 12, 0x2E2A36, a);
  jet_text(jet_font_12, "ТВ", 68, 62 + dy, tab == 0 ? 0xFFF8EE : 0x9E9E9E, a, 1, -1);
  jet_text(jet_font_12, "Климат", 174, 62 + dy, tab == 1 ? 0xFFF8EE : 0x9E9E9E, a, 1, -1);
}

static void brand_row(float a, float dy) {
  jet_rrect(14, 90 + dy, 226, 122 + dy, 13, 0x17171A, a);
  jet_line(28, 100 + dy, 22, 106 + dy, 2, 0x9E9E9E, a);
  jet_line(22, 106 + dy, 28, 112 + dy, 2, 0x9E9E9E, a);
  jet_line(212, 100 + dy, 218, 106 + dy, 2, 0x9E9E9E, a);
  jet_line(218, 106 + dy, 212, 112 + dy, 2, 0x9E9E9E, a);
  const char *name = tab == 0 ? TV_BRANDS[tv_brand].name : AC_BRANDS[ac_brand].name;
  const int w = jet_text_width(jet_font_16, name);
  const float sc = w > 140 ? 140.0f / w : 1.0f;
  jet_text(jet_font_16, name, 120, 96 + dy, 0xFFF8EE, a, 1, -1, sc);
}

static void tv_grid(float a, float dy) {
  const TvBrand &b = TV_BRANDS[tv_brand];
  // Главная кнопка — крупная, вверху: палец не закрывает ИК-светодиод снизу.
  const float py = 125 + dy;
  const bool ppress = jet_finger.down && jet_finger.x > 24 && jet_finger.x < 216 &&
                      jet_finger.y > py && jet_finger.y < py + 44;
  jet_rrect(24, py, 216, py + 44, 15, ppress ? 0xFFB64A : 0xF0A030, a);
  jet_ring(48, py + 22, 8, 2, 0.82f, 0x2B1A05, a);
  jet_line(48, py + 14, 48, py + 22, 2, 0x2B1A05, a);
  jet_text(jet_font_16, "Питание", 136, py + 12, 0x2B1A05, a, 1, -1);

  // Остальные клавиши — крупные, двумя рядами; отправка идёт после отпускания.
  static const float X[5] = {14, 89, 164, 14, 126};
  static const float Y[5] = {178, 178, 178, 210, 210};
  static const float Wt[5] = {62, 62, 62, 96, 96};
  for (int j = 0; j < 5; j++) {
    const int i = j + 1;
    const float x = X[j], y = Y[j] + dy, w = Wt[j];
    const bool press = jet_finger.down && jet_finger.x > x && jet_finger.x < x + w &&
                       jet_finger.y > y && jet_finger.y < y + 28;
    jet_rrect(x, y, x + w, y + 28, 10, press ? 0x34343C : 0x1C1C20, a);
    const int tw = jet_text_width(jet_font_12, b.keys[i].label);
    const float sc = tw > w - 8 ? (w - 8) / (float)tw : 1.0f;
    jet_text(jet_font_12, b.keys[i].label, x + w / 2, y + 7, 0xE8E8EE, a, 1, -1, sc);
  }
}

static void ac_panel(float a, float dy) {
  const uint32_t pc = col_now(pwr_col);
  // Крупная кнопка питания вверху.
  jet_rrect(24, 124 + dy, 216, 168 + dy, 16, pc, a);
  jet_text(jet_font_16, ac_power ? "Включён" : "Выключен", 120, 136 + dy, 0x101014, a, 1, -1);

  // Температура — крупно, по центру.
  jet_circle(48, 192 + dy, 18, 0x222227, a);
  jet_line(42, 192 + dy, 54, 192 + dy, 2, 0xE8E8EE, a);
  jet_circle(192, 192 + dy, 18, 0x222227, a);
  jet_line(186, 192 + dy, 198, 192 + dy, 2, 0xE8E8EE, a);
  jet_line(192, 186 + dy, 192, 198 + dy, 2, 0xE8E8EE, a);
  char t[8];
  snprintf(t, sizeof(t), "%d°", ac_temp);
  mid_text(jet_font_40, t, 120, 192 + dy, 0xFFF8EE, a, -1);

  const uint32_t mc = col_now(mode_col);
  const uint32_t fc = col_now(fan_col);
  jet_rrect(18, 210 + dy, 116, 236 + dy, 11, mc, a);
  jet_rrect(124, 210 + dy, 222, 236 + dy, 11, fc, a);
  for (int i = 0; i < 5; i++) {
    if (ac_mode == MODE_ST[i]) jet_text(jet_font_12, MODE_NAMES[i], 67, 215 + dy, 0x101014, a, 1, -1);
  }
  for (int i = 0; i < 4; i++) {
    if (ac_fan == FAN_ST[i]) jet_text(jet_font_12, FAN_NAMES[i], 173, 215 + dy, 0x101014, a, 1, -1);
  }
}

}  // namespace

void ir_app_enter() {
  tab_s.x = tab_s.target = tab;
  tab_s.v = 0;
  pwr_col.t = mode_col.t = fan_col.t = 1;
  pwr_col.from = pwr_col.to = IR_COLORS[ac_power ? IRS_ON : IRS_OFF];
  mode_col.from = mode_col.to = IR_COLORS[ac_mode];
  fan_col.from = fan_col.to = IR_COLORS[ac_fan];
  jet_damage_all();
}

void ir_app_set_tab(int t) {
  tab = t ? 1 : 0;
  tab_s.x = tab_s.target = tab;
}

void ir_app_draw(float a, float dy) {
  title(a, dy);
  tabs(a, dy);
  brand_row(a, dy);
  if (tab == 0) tv_grid(a, dy);
  else ac_panel(a, dy);
}

void ir_app_update(float dt) {
  const float before = tab_s.x;
  jet_spring_run(tab_s, jet_spring(0.5f, 0.9f), dt);
  if (fabsf(tab_s.x - before) > 0.001f) jet_damage(12, 52, 228, 84);

  bool animating = false;
  ColAnim *cs[3] = {&pwr_col, &mode_col, &fan_col};
  for (auto *c : cs) {
    if (c->t < 1) {
      c->t = fminf(1, c->t + dt * 3.5f);
      animating = true;
    }
  }
  if (animating) jet_damage(16, 128, 224, 238);
  if (!jet_finger.tap) return;

  const float x = jet_finger.x, y = jet_finger.y;
  if (y > 52 && y < 86) {
    const int m = x < 120 ? 0 : 1;
    if (m != tab) {
      tab = m;
      tab_s.target = m;
      haptics_click();
      jet_damage_all();
    }
    return;
  }
  if (y > 88 && y < 124) {
    if (x < 70) {
      if (tab == 0) tv_brand = (tv_brand + 3) % 4;
      else ac_brand = (ac_brand + 7) % 8;
    } else if (x > 170) {
      if (tab == 0) tv_brand = (tv_brand + 1) % 4;
      else ac_brand = (ac_brand + 1) % 8;
    } else return;
    haptics_tick();
    jet_damage(14, 88, 226, 124);
    return;
  }

  if (tab == 0) {
    const TvBrand &b = TV_BRANDS[tv_brand];
    if (x > 24 && x < 216 && y > 125 && y < 170) {
      ir_send_tv(b.keys[0].proto, b.keys[0].code, b.keys[0].bits);
      haptics_click();
      jet_damage(20, 122, 220, 174);
      return;
    }
    static const float X[5] = {14, 89, 164, 14, 126};
    static const float Y[5] = {178, 178, 178, 210, 210};
    static const float Wt[5] = {62, 62, 62, 96, 96};
    for (int j = 0; j < 5; j++) {
      const int i = j + 1;
      if (x > X[j] && x < X[j] + Wt[j] && y > Y[j] && y < Y[j] + 28) {
        ir_send_tv(b.keys[i].proto, b.keys[i].code, b.keys[i].bits);
        haptics_click();
        jet_damage(12, 174, 228, 238);
        return;
      }
    }
    return;
  }

  if (y > 122 && y < 170) {
    ac_power = !ac_power;
    set_col(pwr_col, ac_power ? IRS_ON : IRS_OFF);
    send_ac();
    haptics_click();
    jet_damage(20, 120, 220, 174);
    return;
  }
  if (y > 170 && y < 206) {
    if (x < 68) ac_temp = ac_temp > 16 ? ac_temp - 1 : 16;
    else if (x > 172) ac_temp = ac_temp < 30 ? ac_temp + 1 : 30;
    else return;
    send_ac();
    haptics_tick();
    jet_damage(16, 170, 224, 210);
    return;
  }
  if (y > 206 && y < 238) {
    if (x < 120) {
      int m = 0;
      for (int i = 0; i < 5; i++) if (ac_mode == MODE_ST[i]) m = i;
      m = (m + 1) % 5;
      ac_mode = MODE_ST[m];
      set_col(mode_col, ac_mode);
    } else {
      int f = 0;
      for (int i = 0; i < 4; i++) if (ac_fan == FAN_ST[i]) f = i;
      f = (f + 1) % 4;
      ac_fan = FAN_ST[f];
      set_col(fan_col, ac_fan);
    }
    send_ac();
    haptics_click();
    jet_damage(16, 206, 224, 238);
  }

}
