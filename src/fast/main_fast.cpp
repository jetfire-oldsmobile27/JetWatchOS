// main_fast.cpp — новый интерфейс JetWatch (ветка hw-refactor).
//
// Ни LVGL, ни LilyGoLib: всё рисуется движком из src/gfx.  Периферия (Wi-Fi,
// BLE, звук, GPS, LoRa) в этой сборке не поднимается вообще — только экран,
// тач, кнопка BOOT и питание.  Это стенд для плавности UI.
//
// Экран 1 — циферблат: часы с прокруткой цифр, секундная дуга, дата, заряд.
// Экран 2 — лаунчер: карточки приложений, инерционная прокрутка, пружины.
// Экран 3 — приложение: шаги, настройки (яркость), секундомер, музыка.
// Переходы — слайд + затухание, кадры 60 Гц, в покое кадры не рисуются.
#include "gfx/jet.h"
#include "gfx/jet_fonts.h"
#include "ble_service.h"
#include "steps_service.h"
#include "haptics_service.h"
#include "alarm_service.h"
#include "album_art.h"
#include "charge_fx.h"
#include "face_battery.h"
#include "face_styles.h"
#include "about_service.h"
#include "ir_app.h"
#include "ir_service.h"
#include "wifi_service.h"
#include "noise_service.h"
#include "noise_fx.h"
#include "speed_fx.h"
#include "gps_service.h"
#include "boot_image.h"
#include "psram_allocator.h"
#include <FFat.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <freertos/queue.h>
#include <ctype.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#pragma GCC optimize("O3", "fast-math")

// ---------------- цвета ----------------
enum : uint32_t {
  C_BG = 0x000000,
  C_TEXT = 0xFFFFFF,
  C_TEXT2 = 0x9E9E9E,
  C_TEXT3 = 0x6A6A6A,
  C_ACCENT = 0xFF7A1A,
  C_BLUE = 0x3A9EFF,
  C_GREEN = 0x34C759,
  C_PURPLE = 0xBF5AF2,
  C_CARD = 0x17171A,
  C_CARD_PRESS = 0x26262B,
  C_TRACK = 0x232326,
};

// ---------------- экраны ----------------
enum { SC_FACE, SC_LIST, SC_DETAIL, SC_ABOUT, SC_FLASHLIGHT, SC_COUNT };
static int screen = SC_FACE;
static int detail_app = -1;
static void app_services_suspend();
static void app_services_resume();
static void app_services_stop();
static void face_badge_sync();
static volatile bool face_badge_dirty;   // BLE-поток только просит пересинхронизацию
static void face_carousel_cancel();

struct AppDef {
  const char *name;
  const char *sub;
  uint32_t color;
  uint8_t icon;
};
enum AppId {
  APP_FACE = 0,
  APP_STEPS,
  APP_MUSIC,
  APP_PHONE,
  APP_NOTIF,
  APP_SETTINGS,
  APP_TIMER,
  APP_ALARM,
  APP_IR,
  APP_FLASHLIGHT,
  APP_PC,
  APP_NOISE,
  APP_GPS,
  APP_ABOUT,
  APP_N
};
static const AppDef APPS[APP_N] = {
    {"Циферблат", "Вернуться на главный", 0x8E8E93, 0},
    {"Шаги", "8 432 из 10 000", C_ACCENT, 1},
    {"Музыка", "Сейчас играет", C_PURPLE, 4},
    {"Телефон", "Связь с телефоном", C_BLUE, 5},
    {"Уведомления", "Нет новых", C_GREEN, 6},
    {"Настройки", "Яркость и звук", C_BLUE, 2},
    {"Таймер", "Секундомер и таймер", C_GREEN, 3},
    {"Будильник", "07:00 · выкл", C_ACCENT, 7},
    {"Пульт", "Инфракрасный", 0xE0A030, 8},
    {"Фонарик", "Максимальная яркость", 0xFFE082, 9},
    {"ПК", "Wi-Fi пульт", 0x6DD58C, 11},
    {"Шумомер", "Уровень звука", 0xFFD60A, 12},
    {"Скорость", "GPS-спидометр", 0x32D2FF, 13},
    {"Об устройстве", "Процессор и память", C_TEXT2, 10},
};

// ---------------- переходы ----------------
static bool trans_active;
static bool trans_horizontal;
static bool trans_exit_right;
static uint16_t *trans_snap;
static bool swipe_back, swipe_close, swipe_commit;
static bool back_used;
static float swipe_x, swipe_x0;
static int swipe_target, swipe_saved_detail;
static int trans_from, trans_to;
static float trans_t;
static int trans_enter_dir;   // 0 = вертикально; -1 въезд справа; +1 въезд слева
static int trans_h_sign = 1;  // знак горизонтального сдвига старого снимка
#define TRANS_DUR 0.26f

static void flashlight_leave();

static void go(int to) {
  if (trans_active || to == screen) return;
  if (screen == SC_FLASHLIGHT && to != SC_FLASHLIGHT) flashlight_leave();
  if (screen == SC_DETAIL && to != SC_DETAIL) {
    app_services_stop();
    if (wifi_app_state() != WIFI_APP_OFF) wifi_app_leave();
  }
  trans_horizontal = false;
  trans_h_sign = 1;
  if (trans_enter_dir != 0) {
    // Горизонтальный въезд карточки: старый экран уезжает, новый приезжает
    // с той же стороны, куда свайпал палец.
    if (!trans_snap) trans_snap = (uint16_t *)heap_caps_malloc((size_t)JET_W * JET_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (trans_snap) {
      jet_snapshot(trans_snap);
      trans_horizontal = true;
      trans_h_sign = trans_enter_dir;
    }
  }
  trans_enter_dir = 0;
  JET_LOG("go %d -> %d (app %d)\n", screen, to, detail_app);
  trans_active = true;
  trans_from = screen;
  trans_to = to;
  trans_t = 0;
  haptics_bump();
  // повреждения поставит update по мере въезда нового экрана: старый не стираем
}


static int about_detail = -1;  // -1 — сетка About, иначе открытая карточка
static int detail_back = SC_LIST;  // куда возвращается открытое приложение
static void app_services_stop();

// Единая карта возврата: куда уходит текущая карточка.
static int back_screen_target() {
  if (screen == SC_DETAIL) return detail_back;
  if (screen == SC_LIST) return SC_FACE;
  if (screen == SC_ABOUT) return SC_LIST;
  if (screen == SC_FLASHLIGHT) return SC_LIST;
  return -1;
}

static void go_back_to(int to) {
  if (trans_active) return;
  if (screen == SC_DETAIL) app_services_stop();
  if (!trans_snap) trans_snap = (uint16_t *)heap_caps_malloc((size_t)JET_W * JET_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (trans_snap) jet_snapshot(trans_snap);
  go(to);
  trans_exit_right = trans_snap != nullptr && trans_active;
}

static void ui_back() {
  if (screen == SC_DETAIL) app_services_stop();
  if (screen == SC_ABOUT && about_detail >= 0) {
    about_detail = -1;
    haptics_bump();
    jet_damage_all();
    return;
  }
  const int to = back_screen_target();
  if (to >= 0) go_back_to(to);
}

// ---------------- время ----------------
static struct tm now_tm;
static float sec_frac;
static int last_sec = -1;
static char date_str[32];
static char clock_str[8] = "00:00";
static char clock_old[8] = "00:00";
static bool clock_scramble;
static bool scramble_on = true;
static bool dock_ignore;
static bool power_save_on;
static int dock_period = 10;
static bool dock_active;
static float dock_t, dock_anim_t;
static int dock_card;
static int dock_prev_card;
static int dock_slide_dir;
static float dock_slide_t = 1.0f;
static uint16_t *dock_snap;
static uint32_t scramble_at;
static uint32_t last_scramble;
static bool scramble_swallow_touch;
static bool last_display_on;
static int last_face_screen = -1;
static char fresh_clock[8] = "00:00";
static bool date_dirty;

// Выбор циферблата: 0 — текущий (стоковый), 1..20 — face_styles.h.
static int face_index;
static int face_preview;
static bool face_carousel;
static bool face_slide_active;
static float face_slide_t;
static int face_slide_dir;
static uint16_t *face_snap;
static uint16_t *face_next_snap;
static bool face_slide_snap_ready;
static int8_t face_slide_req;
static int alt_last_sec = -1;
static int alt_last_min = -1;
static bool face_hold_fired;
static bool face_carousel_swipe;

static void clock_update() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  const time_t t = tv.tv_sec;
  localtime_r(&t, &now_tm);
  sec_frac = now_tm.tm_sec + tv.tv_usec * 1e-6f;
  snprintf(fresh_clock, sizeof(fresh_clock), "%02d:%02d", now_tm.tm_hour, now_tm.tm_min);
  static const char *wd[] = {"ВС", "ПН", "ВТ", "СР", "ЧТ", "ПТ", "СБ"};
  static const char *mo[] = {"янв", "фев", "мар", "апр", "мая", "июн",
                             "июл", "авг", "сен", "окт", "ноя", "дек"};
  char buf[32];
  snprintf(buf, sizeof(buf), "%s, %d %s", wd[now_tm.tm_wday], now_tm.tm_mday, mo[now_tm.tm_mon]);
  if (strcmp(buf, date_str)) {
    memcpy(date_str, buf, sizeof(date_str));
    date_dirty = true;
  }
}

// ---------------- цифры часов с прокруткой ----------------
static float digit_w, colon_w;
static float roll_t = 1;
static bool roll_anim;

static void roll_init() {
  for (char c = '0'; c <= '9'; c++) {
    const JetMask *m = jet_glyph(jet_font_60, c);
    if (m && m->adv > digit_w) digit_w = m->adv;
  }
  const JetMask *col = jet_glyph(jet_font_60, ':');
  colon_w = col ? col->adv : 16;
}

static void roll_set(const char *s) {
  if (!strncmp(s, clock_str, 5)) return;
  JET_LOG("clock %s -> %s\n", clock_str, s);
  bool diff = false;
  for (int i = 0; i < 5; i++)
    if (clock_str[i] != s[i]) diff = true;
  if (!diff) return;
  memcpy(clock_old, clock_str, 5);
  memcpy(clock_str, s, 5);
  roll_t = 0;
  roll_anim = true;
  if (!trans_active && screen == SC_FACE && jet_display_is_on()) haptics_tick();
}

static float time_top() {
  return 120.0f - jet_text_mid(jet_font_60, "0");
}

static float cell_x(int i) {
  static const float total = 0;  // не используется
  const float start = 120.0f - (4 * digit_w + colon_w) * 0.5f;
  (void)total;
  if (i < 2) return start + i * digit_w;
  if (i == 2) return start + 2 * digit_w;
  return start + 2 * digit_w + colon_w + (i - 3) * digit_w;
}

static float cell_w(int i) {
  return i == 2 ? colon_w : digit_w;
}

static void time_box_damage() {
  jet_damage(12, (int)time_top() - 10, 228, (int)time_top() + 72);
}

static void draw_clock(float a, float dy) {
  const float top = time_top() + dy;
  char txt[2] = {0, 0};
  const float e = roll_anim ? jet_ease_out(roll_t) : 1;
  // Перебор для «потряхивания»: цифры едут вертикально, как при смене минуты,
  // а не щёлкают. 800 мс = 10 шагов по 80 мс, затем возврат к реальному времени.
  int scr_step = 0;
  float scr_frac = 0;
  if (clock_scramble) {
    const uint32_t el = jet_ms() - scramble_at;
    scr_step = (int)(el / 80);
    if (scr_step > 10) scr_step = 10;
    scr_frac = jet_ease_in_out((el % 80) / 80.0f);
  }
  for (int i = 0; i < 5; i++) {
    const float x = cell_x(i), w = cell_w(i);
    const char actual = clock_str[i];
    const char old = clock_old[i];
    if (a <= 0) break;
    jet_clip((int)x - 2, (int)top - 2, (int)(x + w) + 2, (int)(top + 70));
    if (clock_scramble && i != 2 && actual >= '0' && actual <= '9') {
      const int k = scr_step % 10;
      const char cur = (char)('0' + (actual - '0' + k) % 10);
      const char nxt = (char)('0' + (actual - '0' + k + 1) % 10);
      txt[0] = cur;
      jet_text(jet_font_60, txt, x + w * 0.5f, top - scr_frac * 52.0f, C_TEXT, a * (1 - scr_frac), 1);
      txt[0] = nxt;
      jet_text(jet_font_60, txt, x + w * 0.5f, top + (1 - scr_frac) * 52.0f, C_TEXT, a * scr_frac, 1);
    } else if (!roll_anim || actual == old) {
      txt[0] = actual;
      jet_text(jet_font_60, txt, x + w * 0.5f, top, C_TEXT, a, 1, 0);
    } else {
      txt[0] = old;
      jet_text(jet_font_60, txt, x + w * 0.5f, top - e * 52.0f, C_TEXT, a * (1 - e), 1);
      txt[0] = actual;
      jet_text(jet_font_60, txt, x + w * 0.5f, top + (1 - e) * 52.0f, C_TEXT, a * e, 1);
    }
  }
  jet_clip_clear();
}

// ---------------- квадратное обрамление и секундная метка ----------------
// Рамка скруглённого квадрата; t = 0..1 — от середины верхней стороны по часовой.
#define FR_X0 6.0f
#define FR_Y0 6.0f
#define FR_X1 233.0f
#define FR_Y1 233.0f
#define FR_R 34.0f

static void frame_point(float t, float &x, float &y) {
  t -= floorf(t);
  const float straight = (FR_X1 - FR_X0) - 2 * FR_R;
  const float arc = 1.5707963f * FR_R;
  const float per = 4 * straight + 6.2831853f * FR_R;
  const float top_half = straight * 0.5f;
  const float cxt = FR_X0 + FR_R + top_half;
  float s = t * per;
  if (s <= top_half) {
    x = cxt + s, y = FR_Y0;
    return;
  }
  s -= top_half;
  if (s <= arc) {
    const float a = -1.5707963f + s / FR_R;
    x = (FR_X1 - FR_R) + FR_R * cosf(a), y = (FR_Y0 + FR_R) + FR_R * sinf(a);
    return;
  }
  s -= arc;
  if (s <= straight) {
    x = FR_X1, y = (FR_Y0 + FR_R) + s;
    return;
  }
  s -= straight;
  if (s <= arc) {
    const float a = s / FR_R;
    x = (FR_X1 - FR_R) + FR_R * cosf(a), y = (FR_Y1 - FR_R) + FR_R * sinf(a);
    return;
  }
  s -= arc;
  if (s <= straight) {
    x = (FR_X1 - FR_R) - s, y = FR_Y1;
    return;
  }
  s -= straight;
  if (s <= arc) {
    const float a = 1.5707963f + s / FR_R;
    x = (FR_X0 + FR_R) + FR_R * cosf(a), y = (FR_Y1 - FR_R) + FR_R * sinf(a);
    return;
  }
  s -= arc;
  if (s <= straight) {
    x = FR_X0, y = (FR_Y1 - FR_R) - s;
    return;
  }
  s -= straight;
  if (s <= arc) {
    const float a = 3.14159265f + s / FR_R;
    x = (FR_X0 + FR_R) + FR_R * cosf(a), y = (FR_Y0 + FR_R) + FR_R * sinf(a);
    return;
  }
  s -= arc;
  x = (FR_X0 + FR_R) + s, y = FR_Y0;
}

static void draw_frame(float a, float dy) {
  jet_rrect(FR_X0, FR_Y0 + dy, FR_X1, FR_Y1 + dy, FR_R, C_TRACK, a);
  jet_rrect(FR_X0 + 2, FR_Y0 + 2 + dy, FR_X1 - 2, FR_Y1 - 2 + dy, FR_R - 2, 0, a);
}

static void draw_seconds(float a, float dy) {
  // хвост на 2,2 секунды — видно движение, но повреждение остаётся маленьким
  const float head = sec_frac / 60.0f;
  const float tail = head - 2.2f / 60.0f;
  float px, py, x, y;
  frame_point(tail, px, py);
  for (int i = 1; i <= 14; i++) {
    frame_point(tail + (head - tail) * (i / 14.0f), x, y);
    jet_line(px, py + dy, x, y + dy, 3.5f, C_ACCENT, a);
    px = x, py = y;
  }
  jet_circle(px, py + dy, 3.0f, C_ACCENT, a);
}

static bool cap_ok;
static bool force_full;

static void seconds_damage() {
  if (!cap_ok) {
    cap_ok = true;
    return;
  }
  const float head = sec_frac / 60.0f;
  const float tail = head - 2.2f / 60.0f;
  float x, y;
  float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
  for (int i = 0; i <= 14; i++) {
    frame_point(tail + (head - tail) * (i / 14.0f), x, y);
    if (x < x0) x0 = x;
    if (y < y0) y0 = y;
    if (x > x1) x1 = x;
    if (y > y1) y1 = y;
  }
  jet_damage((int)x0 - 6, (int)y0 - 6, (int)x1 + 6, (int)y1 + 6);
}

// ---------------- уведомления ----------------
struct Notif {
  char app[24];
  char title[64];
  char body[128];
  char icon[8];
  uint32_t at;
};
#define NOTIF_MAX 8
static Notif notifs[NOTIF_MAX];
static int notif_n;
static int notif_unread;

struct NotifMsg {
  char app[24];
  char title[64];
  char body[128];
  char icon[8];
  bool fullscreen;
};
static QueueHandle_t notif_q;
static StaticQueue_t notif_q_ctl;
static jet::mem::Block notif_q_store;

static bool swallow_touch;
static bool banner_on;
static bool notif_full_active;
static uint32_t notif_full_at;
static float banner_t;
static float notif_scroll;
static JetSpring notif_s;
static bool notif_drag;
static float notif_last_y;
static float notif_last_scroll;

static uint32_t notif_color(const char *icon, const char *app) {
  if (icon && icon[0] && strcmp(icon, "app")) {
    if (!strcmp(icon, "tg")) return 0x2AABEE;
    if (!strcmp(icon, "wa")) return 0x25D366;
    if (!strcmp(icon, "vk")) return 0x0077FF;
    if (!strcmp(icon, "ig")) return 0xE1306C;
    if (!strcmp(icon, "mail")) return 0xEA4335;
    if (!strcmp(icon, "sms") || !strcmp(icon, "call")) return 0x34C759;
  }
  uint32_t h = 2166136261u;
  for (const char *p = app; p && *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
  static const uint32_t pal[] = {0xE53935, 0x8E24AA, 0x3949AB, 0x1E88E5, 0x00897B, 0x43A047, 0xFB8C00, 0x6D4C41};
  return (app && app[0]) ? pal[h & 7] : 0x666666;
}

static char notif_letter(const Notif &n) {
  if (n.icon[0] && strcmp(n.icon, "app")) return (char)toupper((unsigned char)n.icon[0]);
  for (const char *p = n.app; *p; p++)
    if ((uint8_t)*p < 128 && isalpha((unsigned char)*p)) return (char)toupper((unsigned char)*p);
  return '?';
}

static void fit_text(const JetFont &f, const char *s, float x, float y, float maxw, uint32_t c, float a, int32_t bg) {
  const int w = jet_text_width(f, s);
  const float sc = w > maxw ? maxw / w : 1.0f;
  jet_text(f, s, x, y, c, a, 0, bg, sc);
}

static void ui_notify(const char *app, const char *title, const char *body, const char *icon) {
  if (!notif_q) return;
  NotifMsg m = {};
  strlcpy(m.app, app ? app : "App", sizeof(m.app));
  strlcpy(m.title, title ? title : "", sizeof(m.title));
  strlcpy(m.body, body ? body : "", sizeof(m.body));
  strlcpy(m.icon, icon ? icon : "app", sizeof(m.icon));
  m.fullscreen = !jet_display_is_on();
  xQueueSend(notif_q, &m, 0);
  haptics_notify();
}

static void notif_push(const NotifMsg &m) {
  if (notif_n < NOTIF_MAX) notif_n++;
  for (int i = notif_n - 1; i > 0; i--) notifs[i] = notifs[i - 1];
  Notif &n = notifs[0];
  strlcpy(n.app, m.app, sizeof(n.app));
  strlcpy(n.title, m.title, sizeof(n.title));
  strlcpy(n.body, m.body, sizeof(n.body));
  strlcpy(n.icon, m.icon, sizeof(n.icon));
  n.at = jet_ms();
  notif_unread++;
  if (m.fullscreen) {
    notif_full_active = true;
    notif_full_at = jet_ms();
    banner_on = false;
  } else {
    notif_full_active = false;
    banner_on = true;
    banner_t = 0;
  }
}

static void open_notifications() {
  if (banner_on) jet_damage(0, 0, JET_W - 1, 92);
  banner_on = false;
  swallow_touch = false;
  notif_unread = 0;
  detail_app = APP_NOTIF;
  notif_scroll = 0;
  notif_s.x = notif_s.target = 0;
  if (screen == SC_DETAIL) {
    jet_damage_all();  // уже на экране приложения — просто сменили содержимое
  } else {
    go(SC_DETAIL);
  }
}

// ---------------- состояние ----------------
static float list_scroll;
static float last_list_scroll;
static bool list_dragging;
static uint32_t list_tap_guard;
static float list_last_y;
static JetSpring scroll_s;
static bool scroll_ready;
static bool back_gesture;
static float bright = 255;
static bool timer_run;
static float stopwatch;

// ---------------- таймер (режим приложения «Таймер») ----------------
static int tm_mode;  // 0 — секундомер, 1 — обратный отсчёт
static float tmr_left = 300.0f;
static float tmr_dur = 300.0f;  // длительность, сек (1..180 мин)
static bool tmr_run;
static uint8_t tmr_alert_n;
static uint32_t tmr_alert_at;
static uint32_t tmr_flash_until;
static bool tmr_finished;
static float tmr_anim, tmr_beat;
static bool tmr_done_static;
static float tmr_sweep_prev;
static uint32_t tmr_pulse_at;
static bool tmr_dial_drag, tmr_inertia;
static JetSpring tab_s;
static float tmr_prev_angle, tmr_accum, tmr_vel;

static void tmr_tick(float dt) {
  if (tmr_run) {
    tmr_left -= dt;
    if (tmr_left <= 0) {
      tmr_left = 0;
      tmr_run = false;
      tmr_alert_n = 0;
      tmr_alert_at = 0;
      tmr_flash_until = jet_ms() + 540;
      tmr_finished = true;
      haptics_timer_alert();
      tmr_done_static = false;
      tmr_anim = 0;
      tmr_beat = 1;
      tmr_pulse_at = 0;
      if (jet_display_is_on()) jet_damage_all();
    } else if (jet_display_is_on() && detail_app == APP_TIMER && tm_mode == 1) {
      static int seen = -1;
      if ((int)tmr_left != seen) {
        seen = (int)tmr_left;
        jet_damage(0, 86, JET_W - 1, 200);
      }
    }
  }
}
static bool music_play = true;
static float music_t;

// ---------------- музыка: состояние (звук подключим на следующем шаге) ----------------
struct PlTrack {
  const char *title;
  const char *artist;
  float len;
};
static const PlTrack PL_TRACKS[] = {
    {"Midnight City", "M83", 244.0f},
    {"Ветер", "Дельфин", 215.0f},
    {"Sunset Lover", "Petit Biscuit", 201.0f},
    {"Ночной эфир", "Мумий Тролль", 238.0f},
};
static const int PL_N = sizeof(PL_TRACKS) / sizeof(PL_TRACKS[0]);
static int pl_track;
static float pl_pos;
static float pl_wave;
static float pl_marq, pl_marq_wait = 1.5f;
static int pl_marq_track = -1;
static bool pl_vol_open;
static uint32_t pl_vol_at;
static uint8_t pl_vol = 60;
static bool pl_like[PL_N];
static int pl_last_sec = -1;

// ---------------- настройки и таймаут экрана ----------------
static Preferences ui_prefs;
static uint16_t charge_ma = 200;
static uint16_t disp_timeout_s = 30;
static bool sound_on = true;
static bool vibro_on = true;
static bool sw_steps_on = false;
static bool wave_wake_on = false;
// Прокрутка настроек
static float set_scroll, set_last_scroll;
static JetSpring set_s;
static bool set_drag, set_ready;
static float set_last_y;
static uint32_t set_tap_guard;
static bool wave_wake_req;
static bool wave_init;
static uint32_t wave_last, wave_motion_at, wave_pose_at;
static float wave_g;
static uint32_t splash_until = 0xFFFFFFFE;
static bool splash_active = true;
static bool face_clear_needed = true;
static bool display_was_on = true;
static char splash_flash_str[40] = "постоянная память: …";
static uint32_t last_activity;
static uint32_t off_at_ms;
static int off_screen = SC_FACE;
static bool boot_held, boot_woke, boot_long_done;
static uint32_t boot_hold_at;

static void note_display_off() {
  off_at_ms = jet_ms();
  off_screen = screen;
}

static void apply_deep_fallback() {
  if (!off_at_ms) return;
  const uint32_t dur = jet_ms() - off_at_ms;
  off_at_ms = 0;
  if (dur <= 120000 || off_screen == SC_FACE) return;
  if (wifi_app_state() != WIFI_APP_OFF) wifi_app_leave();
  if (off_screen == SC_FLASHLIGHT) flashlight_leave();
  JET_LOG("display: fallback to face after %lu s (from %d)\n", (unsigned long)(dur / 1000), off_screen);
  screen = SC_FACE;
  detail_app = -1;
  about_detail = -1;
  trans_active = false;
  trans_horizontal = false;
  trans_exit_right = false;
  swipe_back = false;
  swallow_touch = true;
  jet_damage_all();
}

static void alarm_wake_cb() {
  if (!jet_display_is_on()) {
    apply_deep_fallback();
    jet_display_on(true);
    JET_LOG("display: wake on alarm\n");
  }
}

static void alarm_leave_cb() { ui_back(); }

static const uint16_t TIMEOUTS[] = {15, 30, 60, 0};
static int timeout_idx = 1;

bool ui_power_save_state() { return power_save_on; }

static void ui_apply_power_save(bool on) {
  power_save_on = on;
  jet_power_save(on);
  ui_prefs.putBool("psave", on);
  face_badge_dirty = true;
}

static void save_ui() {
  ui_prefs.putUChar("bright", (uint8_t)bright);
  ui_prefs.putUShort("timeout", disp_timeout_s);
  ui_prefs.putBool("sound", sound_on);
  ui_prefs.putBool("vib", vibro_on);
  ui_prefs.putBool("swstep", sw_steps_on);
  ui_prefs.putBool("wave", wave_wake_on);
  ui_prefs.putBool("scramble", scramble_on);
  ui_prefs.putBool("dockign", dock_ignore);
  ui_prefs.putUChar("dockper", (uint8_t)dock_period);
  ui_prefs.putBool("psave", power_save_on);
  ui_prefs.putUShort("chg", charge_ma);
}

static void ui_set_timeout(int s) {
  last_activity = jet_ms();
  if (s < 0) s = 0;
  if (s > 3600) s = 3600;
  disp_timeout_s = (uint16_t)s;
  for (int i = 0; i < 4; i++)
    if (TIMEOUTS[i] == disp_timeout_s) timeout_idx = i;
  save_ui();
  jet_damage(20, 112, 220, 150);
}

static const char *timeout_text(uint16_t s) {
  static char b[12];
  if (!s) return "не гасить";
  snprintf(b, sizeof(b), "%u с", (unsigned)s);
  return b;
}
static bool pl_remote;                 // играет телефон, метаданные пришли по BLE
static char pl_rtitle[64];
static char pl_rartist[64];
static int pl_vol_sent = 60;
static float pl_len;
static bool pl_seek_drag, pl_seek_guard, pl_vol_drag;
static float pl_seek_frac;
static uint32_t pl_seek_touch_at;

static void ui_media_state(const char *title, const char *artist, bool playing, int vol, int vol_max, int pos_ms, int dur_ms) {
  const char *t = title ? title : "";
  const char *ar = artist ? artist : "";
  const bool new_track = strcmp(pl_rtitle, t) != 0;
  if (new_track) {
    pl_marq = 0;
    pl_marq_wait = 1.5f;
    pl_marq_track = -1;
    pl_pos = pos_ms > 0 ? pos_ms / 1000.0f : 0;
  }
  if (dur_ms > 0) pl_len = dur_ms / 1000.0f;
  strlcpy(pl_rtitle, t, sizeof(pl_rtitle));
  strlcpy(pl_rartist, ar, sizeof(pl_rartist));
  pl_remote = true;
  music_play = playing;
  if (vol_max > 0) {
    int pct = (vol * 100 + vol_max / 2) / vol_max;
    pl_vol = (uint8_t)(pct < 0 ? 0 : pct > 100 ? 100 : pct);
    pl_vol_sent = pl_vol;
  }
  jet_damage_all();
}

// ---------------- Bluetooth / телефон ----------------
static uint32_t bt_sure_at;  // первое нажатие «Отключить»: до этого момента второе подтверждает
static bool bt_unpair_armed;
static int bt_last_state = -1;
static volatile int bt_req;  // 1 — включить, 2 — отмена, 3 — отключить (выполняется из loop)

static uint8_t battery_pct = 100;
static bool battery_charging;
static uint16_t battery_ma;
static uint32_t battery_at;
#define BATT_HIST 64
static float batt_hist[BATT_HIST];
static int batt_hist_n;
static uint32_t batt_hist_at;
static time_t charge_end_at;
static uint8_t batt_unplug_pct;
static bool charge_active;
static bool charge_dbg;
static float charge_t;
static float ma_disp;
static bool usb_prev;
static bool battery_usb;
static bool battery_boot_poll = true;
static facebat::Badge face_badge;
static uint32_t battery_ok_ms;   // последнее успешное чтение уровня заряда
static uint8_t charge_pct;       // уровень, замороженный на время зарядной анимации
static NoiseUi noise_ui;
static float noise_t;
static float speed_t, speed_scale = 60.f;
static float steps_anim;
static char steps_txt[16], steps_old_txt[16];
static float steps_roll_t = 1;
static bool steps_roll_anim;

static float list_max() {
  const float content = APP_N * 74.0f - 10.0f;
  const float view = 180.0f;
  return content > view ? content - view : 0;
}

// ============================================================================
//  Рисование
// ============================================================================
static void text_mid(const JetFont &f, const char *s, float cx, float cy, uint32_t c, float a, int32_t bg = 0) {
  jet_text(f, s, cx, cy - jet_text_mid(f, s), c, a, 1, bg);
}

static uint32_t mix(uint32_t a, uint32_t b, float t) {
  const int r = (int)(((a >> 16 & 255) * (1 - t) + (b >> 16 & 255) * t) + 0.5f);
  const int g = (int)(((a >> 8 & 255) * (1 - t) + (b >> 8 & 255) * t) + 0.5f);
  const int bl = (int)(((a & 255) * (1 - t) + (b & 255) * t) + 0.5f);
  return (uint32_t)(r << 16 | g << 8 | bl);
}

static void draw_icon(int id, float cx, float cy, uint32_t c, float a) {
  switch (id) {
    case 0:  // часы
      jet_ring(cx, cy, 9, 2, 1.0f, c, 0, a);
      jet_line(cx, cy, cx, cy - 6, 1.6f, c, a);
      jet_line(cx, cy, cx + 5, cy + 2, 1.6f, c, a);
      break;
    case 1:  // следы
      jet_circle(cx - 3.5f, cy - 2, 4.2f, c, a);
      jet_circle(cx + 3.5f, cy + 4, 4.2f, c, a);
      jet_line(cx - 3.5f, cy + 4, cx - 3.5f, cy + 8, 2, c, a);
      jet_line(cx + 3.5f, cy + 10, cx + 3.5f, cy + 14, 2, c, a);
      break;
    case 2:  // шестерёнка
      jet_ring(cx, cy, 8, 2.4f, 1.0f, c, 0, a);
      jet_circle(cx, cy, 2.6f, c, a);
      for (int i = 0; i < 6; i++) {
        const float t = i * 1.0471976f;
        jet_circle(cx + sinf(t) * 9.5f, cy - cosf(t) * 9.5f, 1.6f, c, a);
      }
      break;
    case 3:  // секундомер
      jet_ring(cx, cy + 1, 9, 2, 1.0f, c, 0, a);
      jet_line(cx, cy + 1, cx, cy - 5, 1.8f, c, a);
      jet_line(cx, cy - 10, cx, cy - 12, 2, c, a);
      break;
    case 4:  // нота
      jet_circle(cx - 4, cy + 6, 4.2f, c, a);
      jet_line(cx, cy + 6, cx, cy - 9, 1.8f, c, a);
      jet_line(cx, cy - 9, cx + 7, cy - 5, 1.8f, c, a);
      break;
    case 5:  // Bluetooth
      jet_line(cx, cy - 9, cx, cy + 9, 1.8f, c, a);
      jet_line(cx, cy - 9, cx + 7, cy - 3, 1.8f, c, a);
      jet_line(cx + 7, cy - 3, cx - 7, cy + 5, 1.8f, c, a);
      jet_line(cx, cy + 9, cx + 7, cy + 3, 1.8f, c, a);
      jet_line(cx + 7, cy + 3, cx - 7, cy - 5, 1.8f, c, a);
      break;
    case 6:  // уведомления: колокольчик
      jet_circle(cx, cy - 3, 7, c, a);
      jet_rrect(cx - 7, cy - 3, cx + 7, cy + 6, 3, c, a);
      jet_circle(cx, cy - 11, 1.6f, c, a);
      jet_circle(cx, cy + 9, 2.6f, c, a);
      break;
    case 7:  // будильник
      jet_ring(cx, cy + 1, 8, 2, 1.0f, c, 0, a);
      jet_line(cx, cy + 1, cx, cy - 4, 1.6f, c, a);
      jet_line(cx, cy + 1, cx + 4, cy + 3, 1.6f, c, a);
      jet_circle(cx - 7, cy - 8, 2.4f, c, a);
      jet_circle(cx + 7, cy - 8, 2.4f, c, a);
      break;
    case 8:  // ИК-пульт
      jet_rrect(cx - 8, cy - 5, cx + 8, cy + 7, 3, c, a);
      jet_circle(cx, cy + 1, 2.2f, c, a);
      jet_ring(cx, cy - 10, 4, 1.4f, 1, c, 0, a);
      break;
    case 9:  // фонарик
      jet_rrect(cx - 4, cy - 3, cx + 4, cy + 9, 2, c, a);
      jet_triangle(cx - 4, cy - 3, cx - 4, cy + 3, cx - 10, cy, c, a);
      jet_line(cx + 6, cy - 8, cx + 11, cy - 12, 1.4f, c, a);
      jet_line(cx + 8, cy - 2, cx + 13, cy - 2, 1.4f, c, a);
      break;
    case 11:  // ПК
      jet_rrect(cx - 9, cy - 7, cx + 9, cy + 3, 2, c, a);
      jet_line(cx - 5, cy + 8, cx + 5, cy + 8, 2, c, a);
      jet_line(cx, cy + 3, cx, cy + 8, 1.6f, c, a);
      break;
    case 12:  // шумомер
      for (int k = 0; k < 4; k++) {
        const float h = 4 + k * 3;
        jet_rrect(cx - 11 + k * 6, cy + 8 - h, cx - 7 + k * 6, cy + 8, 1.2f, c, a);
      }
      break;
    case 13:  // GPS
      jet_ring(cx, cy, 9, 2, 1, c, 0, a);
      jet_line(cx, cy + 2, cx, cy + 13, 2, c, a);
      jet_circle(cx, cy + 15, 2, c, a);
      break;
    default:  // инфо
      jet_ring(cx, cy, 9, 1.8f, 1, c, 0, a);
      jet_circle(cx, cy - 4, 1.6f, c, a);
      jet_line(cx, cy - 1, cx, cy + 5, 2, c, a);
      break;
  }
}

static bool flash_on;
static uint8_t flash_saved_bright;

static void flashlight_leave() {
  if (!flash_on) return;
  flash_on = false;
  jet_brightness(flash_saved_bright ? flash_saved_bright : 180);
}

static void flashlight_enter() {
  if (flash_on) return;
  flash_saved_bright = jet_brightness_get();
  flash_on = true;
  jet_brightness(255);
  detail_app = -1;
  go(SC_FLASHLIGHT);
}

bool ui_brightness_locked() { return screen == SC_FLASHLIGHT; }

static void draw_flashlight(float dy) {
  jet_clear(0, (int)dy, JET_W - 1, (int)(JET_H - 1 + dy), 0xFFFFFF);
}

static void draw_frame(float a, float dy);
static void draw_seconds(float a, float dy);


static void draw_stock_face(float a, float dy, bool draw_frame_ = true, bool draw_pct_ = true) {
  if (a <= 0.002f) return;
  // После пробуждения/заставки в буфере остаются старые пиксели (хвост секундной
  // дуги, логотип). Полный clear убирает «задвоение» индикатора.
  if (face_clear_needed) {
    jet_clear(0, 0, JET_W - 1, JET_H - 1, C_BG);
    face_clear_needed = false;
  }
  // квадратное обрамление по краю экрана
  if (draw_frame_) { draw_frame(a, dy); draw_seconds(a, dy); }

  // часы
  draw_clock(a, dy);

  // дата
  jet_text(jet_font_16, date_str, 120, 172 + dy, C_TEXT2, a, 1, 0);

  // Постоянный индикатор батареи: на батарее — тихая капсула с процентом,
  // при USB — та же крупная зелёная цифра, в которую прилетает зарядная
  // анимация.  Во время самой анимации draw_pct_=false, поэтому дубля нет.
  if (draw_pct_) face_badge.draw(a, dy);

}

static const char *face_name(int idx) {
  return idx == 0 ? "Классика" : facealt::name(idx);
}

static facealt::Data face_alt_data() {
  facealt::Data d;
  d.hour = now_tm.tm_hour;
  d.minute = now_tm.tm_min;
  d.second = now_tm.tm_sec;
  d.sec_frac = sec_frac;
  d.wday = now_tm.tm_wday;
  d.mday = now_tm.tm_mday;
  d.mon = now_tm.tm_mon;
  d.year = now_tm.tm_year + 1900;
  d.batt_known = battery_ok_ms != 0 && (uint32_t)(jet_ms() - battery_ok_ms) < 10000;
  d.pct = battery_pct;
  d.charging = battery_charging;
  d.usb = battery_usb;
  d.power_save = power_save_on;
  return d;
}

static void draw_face_carousel(float a, float dy) {
  char label[64];
  const int total = 1 + facealt::COUNT;
  snprintf(label, sizeof(label), "%d/%d · %s", face_preview + 1, total, face_name(face_preview));
  // The face is dimmed by jet_dim() in draw_face(); here only the compact
  // chrome is opaque.
  jet_rrect(30, 4 + dy, 210, 32 + dy, 14, 0x0B0B0F, a * 0.94f);
  text_mid(jet_font_16, label, 120, 18 + dy, C_TEXT, a, -1);

  jet_rrect(34, 214 + dy, 206, 234 + dy, 10, 0x0B0B0F, a * 0.86f);
  text_mid(jet_font_12, "Свайп · тап — выбрать", 120, 224 + dy, C_TEXT2, a, -1);
}

// One picker card: dimmed live face + name/hint chrome.  Used both for the
// visible card and to pre-render the next card into PSRAM for a swipe.
static void draw_carousel_card(int idx, float a, float dy) {
  // Dim the face at paint time.  A full-screen alpha rectangle performed a
  // 57k-pixel blend every frame and was the main reason the carousel dragged:
  // the picker's slide could only manage ~10 fps.  jet_dim scales colours
  // without touching every pixel of the framebuffer.
  jet_dim(0.66f);
  if (idx == 0) draw_stock_face(a, dy, true, true);
  else facealt::draw(idx, a, dy, face_alt_data());
  jet_dim(1.0f);
  draw_face_carousel(a, dy);
}

static void draw_face(float a, float dy, bool draw_frame_ = true, bool draw_pct_ = true) {
  if (face_carousel) {
    if (face_slide_active && face_slide_snap_ready) {
      // Both cards are snapshots: the swipe no longer pays for face rasterising
      // on every frame, only for two row-memcpy blits plus the SPI send.
      const float p = jet_ease_in_out(jet_clamp01(face_slide_t / 0.24f));
      const int old_x = (int)(-face_slide_dir * p * JET_W);
      const int new_x = (int)(face_slide_dir * (1.0f - p) * JET_W);
      jet_clip_clear();
      if (face_next_snap) jet_blit_display(new_x, 0, face_next_snap, JET_W, JET_H, 1.0f);
      if (face_snap) jet_blit_display(old_x, 0, face_snap, JET_W, JET_H, 1.0f);
      return;
    }
    draw_carousel_card(face_preview, a, dy);
    if (face_slide_active && face_snap) {
      const float p = jet_ease_in_out(jet_clamp01(face_slide_t / 0.24f));
      const int x = (int)(-face_slide_dir * p * JET_W);
      jet_clip_clear();
      jet_blit_display(x, 0, face_snap, JET_W, JET_H, 1.0f);
    }
    return;
  }
  if (face_index == 0) draw_stock_face(a, dy, draw_frame_, draw_pct_);
  else facealt::draw(face_index, a, dy, face_alt_data());
}

static void draw_app_row(int i, float y, float a, bool pressed, float sc) {
  const AppDef &d = APPS[i];
  const float cx = 120, cy = y + 32;
  auto X = [&](float dx) { return cx + dx * sc; };
  auto Y = [&](float dy) { return cy + dy * sc; };
  jet_rrect(X(-112), Y(-32), X(112), Y(32), 20 * sc, pressed ? C_CARD_PRESS : C_CARD, a);
  const uint32_t bg = pressed ? C_CARD_PRESS : C_CARD;
  jet_circle(X(-80), Y(0), 20 * sc, mix(bg, d.color, 0.16f), a);
  draw_icon(d.icon, X(-80), Y(0), d.color, a);
  const int bw = jet_text_width(jet_font_24, d.name);
  const float tsc = bw > 136 ? 136.0f / bw : 1.0f;
  jet_text(jet_font_24, d.name, X(-52), Y(-23), C_TEXT, a, 0, bg, tsc * sc);
  char sub[40];
  if (i == APP_STEPS) snprintf(sub, sizeof(sub), "%lu из 10 000", (unsigned long)steps_today());
  else if (i == APP_TIMER) snprintf(sub, sizeof(sub), "%s · %s", tm_mode ? "Таймер" : "Секундомер",
                             tm_mode ? (tmr_run ? "идёт" : "пауза") : (timer_run ? "идёт" : "пауза"));
  else if (i == APP_NOTIF) snprintf(sub, sizeof(sub), notif_unread ? "%d новых" : "Нет новых", notif_unread);
  else if (i == APP_ALARM) {
    if (alarm_enabled()) {
      char d[24];
      alarmui::days_label(alarm_days(), d, sizeof(d));
      snprintf(sub, sizeof(sub), "%02u:%02u · %s", alarm_minutes() / 60, alarm_minutes() % 60, d);
    } else {
      snprintf(sub, sizeof(sub), "%02u:%02u · выкл", alarm_minutes() / 60, alarm_minutes() % 60);
    }
  }
  jet_text(jet_font_12, (i == APP_STEPS || i == APP_NOTIF || i == APP_ALARM) ? sub : d.sub, X(-52), Y(10), C_TEXT2, a, 0, bg, sc);
  jet_line(X(100), Y(-6), X(106), Y(0), 1.8f * sc, C_TEXT3, a);
  jet_line(X(106), Y(0), X(100), Y(6), 1.8f * sc, C_TEXT3, a);
}

static void draw_list(float a, float dy) {
  if (a <= 0.002f) return;
  // заголовок
  jet_text(jet_font_24, "Приложения", 16, 16 + dy, C_TEXT, a, 0, 0);

  jet_clip(0, (int)(52 + dy), 239, 239);
  for (int i = 0; i < APP_N; i++) {
    const float y = 56 + i * 74 - list_scroll + dy;
    if (y + 64 < 50 || y > 242) continue;
    bool pressed = jet_finger.down && !list_dragging && jet_finger.y > y && jet_finger.y < y + 64 &&
                   jet_finger.x > 8 && jet_finger.x < 232;
    const float cy = y + 32.0f;
    const float d = jet_clamp01(fabsf(cy - 146.0f) / 94.0f);
    const float sc = 0.86f + 0.14f * (1.0f - d);
    draw_app_row(i, y, a, pressed, sc);
  }
  jet_clip_clear();
}

static void steps_day_label(int32_t key, char *out, int n) {
  const int year = key / 400, yday = key % 400;
  struct tm t = {};
  t.tm_year = year - 1900;
  t.tm_mon = 0;
  t.tm_mday = 1;
  t.tm_hour = 12;
  time_t tt = mktime(&t);
  if (tt < 0) { strlcpy(out, "--", n); return; }
  tt += (time_t)yday * 86400;
  struct tm r;
  localtime_r(&tt, &r);
  static const char *const wd[7] = {"Вс", "Пн", "Вт", "Ср", "Чт", "Пт", "Сб"};
  strlcpy(out, wd[r.tm_wday], n);
}

static void draw_steps_number(float a, float dy) {
  if (!steps_txt[0]) return;
  const float top = 84 + dy - jet_text_mid(jet_font_40, steps_txt);
  const float e = steps_roll_anim ? jet_ease_out(jet_clamp01(steps_roll_t)) : 1;
  if (!steps_roll_anim || !strcmp(steps_txt, steps_old_txt)) {
    text_mid(jet_font_40, steps_txt, 120, 84 + dy, C_TEXT, a, -1);
    return;
  }
  if (strlen(steps_txt) == strlen(steps_old_txt)) {
    const int total = jet_text_width(jet_font_40, steps_txt);
    float x = 120 - total * 0.5f;
    char one[2] = {0, 0};
    for (size_t i = 0; i < strlen(steps_txt); i++) {
      const JetMask *g = jet_glyph(jet_font_40, (uint8_t)steps_txt[i]);
      const float w = g ? g->adv : 12;
      if (steps_old_txt[i] == steps_txt[i]) {
        one[0] = steps_txt[i];
        jet_text(jet_font_40, one, x, top, C_TEXT, a, 0);
      } else {
        jet_clip((int)x - 2, (int)(50 + dy), (int)(x + w) + 2, (int)(122 + dy));
        one[0] = steps_old_txt[i];
        jet_text(jet_font_40, one, x, top - e * 40, C_TEXT, a * (1 - e), 0);
        one[0] = steps_txt[i];
        jet_text(jet_font_40, one, x, top + (1 - e) * 40, C_TEXT, a * e, 0);
        jet_clip_clear();
      }
      x += w;
    }
    jet_clip_clear();
  } else {
    jet_clip(30, (int)(50 + dy), 210, (int)(122 + dy));
    jet_text(jet_font_40, steps_old_txt, 120, top - e * 40, C_TEXT, a * (1 - e), 1);
    jet_text(jet_font_40, steps_txt, 120, top + (1 - e) * 40, C_TEXT, a * e, 1);
    jet_clip_clear();
  }
}

static void draw_detail_steps(float a, float dy) {
  const uint32_t n = steps_today();
  draw_steps_number(a, dy);
  char b[32];
  jet_text(jet_font_12, "из 10 000", 120, 112 + dy, C_TEXT3, a, 1, -1);
  jet_text(jet_font_12, "Сегодня", 120, 54 + dy, C_TEXT2, a, 1, -1);
  // зелёная точка на 1 с после события шагомера
  const uint32_t ems = steps_event_ms();
  if (ems && jet_ms() - ems < 1000) jet_circle(214, 32 + dy, 6, 0x34C759, a);

  int32_t hk[16];
  uint32_t hc[16];
  const int nr = steps_history(hk, hc, 16);
  const time_t now = time(nullptr);
  uint32_t shown[7] = {0};
  char lab[7][8] = {};
  uint32_t mx = 10000;
  for (int i = 0; i < 7; i++) {
    const time_t tt = now - (time_t)(6 - i) * 86400;
    struct tm r;
    localtime_r(&tt, &r);
    const int32_t key = (int32_t)(r.tm_year + 1900) * 400 + r.tm_yday;
    for (int j = 0; j < nr; j++)
      if (hk[j] == key) { shown[i] = hc[j]; break; }
    if (i == 6) shown[i] = n;
    static const char *const wd[7] = {"Вс", "Пн", "Вт", "Ср", "Чт", "Пт", "Сб"};
    strlcpy(lab[i], wd[r.tm_wday], sizeof(lab[i]));
    if (shown[i] > mx) mx = shown[i];
  }

  const float top = 132 + dy, bot = 198 + dy;
  const float goal_y = bot - (bot - top) * (10000.0f / (mx * 1.08f));
  for (int x = 22; x < 218; x += 10)
    jet_line(x, goal_y, x + 5, goal_y, 1.2f, 0x5A5A60, a);
  const float slot = 196.0f / 7.0f;
  for (int i = 0; i < 7; i++) {
    const float x = 22 + i * slot + slot * 0.5f;
    const float h = (bot - top) * (shown[i] / (mx * 1.08f)) * steps_anim;
    if (h > 1.5f) {
      const uint32_t col = (i == 6) ? C_ACCENT : (shown[i] >= 10000 ? C_GREEN : 0x5A6B9A);
      jet_rrect(x - 8, bot - h, x + 8, bot, 5, col, a);
    }
    jet_text(jet_font_12, lab[i], x, 204 + dy, i == 6 ? C_TEXT2 : C_TEXT3, a, 1, -1);
  }
  if (n >= 10000) snprintf(b, sizeof(b), "Цель достигнута");
  else snprintf(b, sizeof(b), "Осталось %lu", (unsigned long)(10000 - n));
  jet_text(jet_font_12, b, 120, 222 + dy, C_TEXT3, a, 1, -1);
}

static void draw_switch(float x, float y, bool on, float a) {
  jet_rrect(x, y, x + 42, y + 24, 12, on ? C_BLUE : 0x3A3A3E, a);
  jet_circle(x + (on ? 30 : 12), y + 12, 9, 0xFFFFFF, a);
}

static float settings_max() {
  const float content = 10 * 76.0f - 12.0f;
  const float view = 186.0f;
  return content > view ? content - view : 0;
}

static void draw_setting_icon(int i, float cx, float cy, float a) {
  const uint32_t c = C_TEXT2;
  switch (i) {
    case 0:  // яркость
      jet_circle(cx, cy, 6, C_ACCENT, a);
      for (int k = 0; k < 8; k++) {
        const float t = k * 0.785398f;
        jet_line(cx + sinf(t) * 8.5f, cy - cosf(t) * 8.5f,
                 cx + sinf(t) * 12.0f, cy - cosf(t) * 12.0f, 2.0f, C_ACCENT, a);
      }
      break;
    case 1:  // экран
      jet_rrect(cx - 9, cy - 7, cx + 9, cy + 7, 3, C_BLUE, a);
      jet_line(cx - 5, cy + 10, cx + 5, cy + 10, 2, C_BLUE, a);
      break;
    case 2:  // звук
      jet_rrect(cx - 9, cy - 3, cx - 4, cy + 3, 1.5f, C_GREEN, a);
      jet_triangle(cx - 4, cy - 7, cx - 4, cy + 7, cx + 4, cy + 3, C_GREEN, a);
      jet_triangle(cx - 4, cy - 7, cx + 4, cy - 3, cx + 4, cy + 3, C_GREEN, a);
      jet_arc(cx + 3, cy, 8, 1.2f, -0.8f, 0.8f, C_GREEN, a);
      break;
    case 3:  // вибрация
      jet_rrect(cx - 6, cy - 8, cx + 6, cy + 8, 3, C_PURPLE, a);
      jet_line(cx - 11, cy - 5, cx - 11, cy + 5, 2, C_PURPLE, a);
      jet_line(cx + 11, cy - 5, cx + 11, cy + 5, 2, C_PURPLE, a);
      break;
    case 4:  // шагомер: два следа
      jet_rrect(cx - 9, cy - 9, cx - 2, cy + 4, 3.5f, 0xFFB067, a);
      jet_circle(cx - 5.5f, cy - 6, 2.4f, 0xFFB067, a);
      jet_rrect(cx + 2, cy - 2, cx + 9, cy + 11, 3.5f, 0xFFB067, a);
      jet_circle(cx + 5.5f, cy + 1, 2.4f, 0xFFB067, a);
      break;
    case 6:  // цифры часов
      jet_ring(cx, cy, 9, 2, 1.0f, C_TEXT2, 0, a);
      jet_line(cx, cy, cx, cy - 6, 1.6f, C_TEXT2, a);
      jet_line(cx, cy, cx + 5, cy + 3, 1.6f, C_TEXT2, a);
      break;
    case 7:  // док-станция
      jet_rrect(cx - 9, cy + 2, cx + 9, cy + 9, 2, C_TEXT2, a);
      jet_rrect(cx - 5, cy - 7, cx + 5, cy + 1, 3, C_TEXT2, a);
      jet_line(cx, cy + 2, cx, cy - 1, 2, C_TEXT2, a);
      break;
    case 8:  // интервал
      jet_ring(cx, cy, 9, 2, 0.72f, C_TEXT2, 0x2A2A30, a);
      jet_line(cx, cy, cx, cy - 6, 1.6f, C_TEXT2, a);
      jet_line(cx, cy, cx + 5, cy + 2, 1.6f, C_TEXT2, a);
      break;
    case 9:  // энергосбережение
      jet_rrect(cx - 7, cy - 9, cx + 7, cy + 9, 3, C_TEXT2, a);
      jet_rrect(cx - 4, cy - 6, cx + 4, cy + 6, 2, 0x000000, a);
      jet_line(cx + 6, cy + 2, cx + 10, cy - 4, 2, C_TEXT2, a);
      break;
    default:  // пробуждение взмахом: ладонь + дуга движения
      jet_rrect(cx - 5, cy - 1, cx + 5, cy + 9, 3, 0x6DD58C, a);
      jet_line(cx - 4, cy - 1, cx - 4, cy - 8, 2, 0x6DD58C, a);
      jet_line(cx - 1, cy - 1, cx - 1, cy - 10, 2, 0x6DD58C, a);
      jet_line(cx + 2, cy - 1, cx + 2, cy - 8, 2, 0x6DD58C, a);
      jet_arc(cx + 1, cy + 2, 11, 1.8f, 2.2f, 3.9f, 0x6DD58C, a);
      break;
  }
}

static void draw_setting_tile(int i, float y, float a, bool pressed, float sc) {
  const float cx = 120, cy = y + 32;
  auto X = [&](float dx) { return cx + dx * sc; };
  auto Y = [&](float dy) { return cy + dy * sc; };
  jet_rrect(X(-112), Y(-32), X(112), Y(32), 20 * sc, pressed ? C_CARD_PRESS : C_CARD, a);
  const uint32_t bg = pressed ? C_CARD_PRESS : C_CARD;
  jet_circle(X(-80), Y(0), 20 * sc, mix(bg, C_TEXT2, 0.16f), a);
  draw_setting_icon(i, X(-80), Y(0), a);
  char b[40];
  static const char *const titles[10] = {"Яркость", "Экран", "Звук касаний", "Вибрация", "Шагомер", "Пробуждение", "Цифры часов", "Док-режим", "Переключение", "Энергосбережение"};
  const float tw = jet_text_width(jet_font_16, titles[i]);
  const float tmax = (i <= 1) ? 100.0f : 92.0f;
  const float tsc = tw > tmax ? tmax / tw : 1.0f;
  jet_text(jet_font_16, titles[i], X(-52), Y(-21), C_TEXT, a, 0, bg, tsc * sc);

  if (i == 0) {
    snprintf(b, sizeof(b), "%d%%", (int)(bright * 100 / 255));
    jet_text(jet_font_12, b, X(104), Y(-21), C_TEXT2, a, 2, bg, sc);
    const float sx0 = X(-52), sx1 = X(104);
    jet_rrect(sx0, Y(18), sx1, Y(24), 3, C_TRACK, a);
    const float kx = sx0 + (bright / 255.0f) * (sx1 - sx0);
    jet_rrect(sx0, Y(18), kx, Y(24), 3, C_BLUE, a);
    jet_circle(kx, Y(21), 7 * sc, 0xFFFFFF, a);
    return;
  }
  if (i == 1) {
    jet_text(jet_font_12, timeout_text(disp_timeout_s), X(104), Y(-21), C_TEXT2, a, 2, bg, sc);
    const char *sub = "Скорость гашения";
    const float sw = jet_text_width(jet_font_12, sub);
    const float ssc = sw > 100 ? 100.0f / sw : 1.0f;
    jet_text(jet_font_12, sub, X(-52), Y(13), C_TEXT3, a, 0, bg, ssc * sc);
    return;
  }
  if (i == 2) {
    { const char *sub = sound_on ? "включён" : "выключен";
      const int sw = jet_text_width(jet_font_12, sub); const float ssc = sw > 92 ? 92.0f / sw : 1.0f;
      jet_text(jet_font_12, sub, X(-52), Y(13), C_TEXT3, a, 0, bg, ssc * sc); }
    draw_switch(X(48), Y(-12), sound_on, a);
    return;
  }
  if (i == 3) {
    { const char *sub = vibro_on ? "включена" : "выключена";
      const int sw = jet_text_width(jet_font_12, sub); const float ssc = sw > 92 ? 92.0f / sw : 1.0f;
      jet_text(jet_font_12, sub, X(-52), Y(13), C_TEXT3, a, 0, bg, ssc * sc); }
    draw_switch(X(48), Y(-12), vibro_on, a);
    return;
  }
  if (i == 4) {
    { const char *sub = sw_steps_on ? "программный · вкл" : "программный · выкл";
      const int sw = jet_text_width(jet_font_12, sub); const float ssc = sw > 92 ? 92.0f / sw : 1.0f;
      jet_text(jet_font_12, sub, X(-52), Y(13), C_TEXT3, a, 0, bg, ssc * sc); }
    draw_switch(X(48), Y(-12), sw_steps_on, a);
    return;
  }
  if (i == 5) {
    { const char *sub = wave_wake_on ? "взмахом · вкл" : "взмахом · выкл";
      const int sw = jet_text_width(jet_font_12, sub); const float ssc = sw > 92 ? 92.0f / sw : 1.0f;
      jet_text(jet_font_12, sub, X(-52), Y(13), C_TEXT3, a, 0, bg, ssc * sc); }
    draw_switch(X(48), Y(-12), wave_wake_on, a);
    return;
  }
  if (i == 6) {
    { const char *sub = scramble_on ? "раз в минуту" : "выключено";
      const int sw = jet_text_width(jet_font_12, sub); const float ssc = sw > 92 ? 92.0f / sw : 1.0f;
      jet_text(jet_font_12, sub, X(-52), Y(13), C_TEXT3, a, 0, bg, ssc * sc); }
    draw_switch(X(48), Y(-12), scramble_on, a);
    return;
  }
  if (i == 7) {
    { const char *sub = dock_ignore ? "игнорировать · вкл" : "игнорировать · выкл";
      const int sw = jet_text_width(jet_font_12, sub); const float ssc = sw > 92 ? 92.0f / sw : 1.0f;
      jet_text(jet_font_12, sub, X(-52), Y(13), C_TEXT3, a, 0, bg, ssc * sc); }
    draw_switch(X(48), Y(-12), dock_ignore, a);
    return;
  }
  if (i == 8) {
    char pb[12]; snprintf(pb, sizeof(pb), "%d с", dock_period);
    jet_text(jet_font_12, pb, X(104), Y(-21), C_TEXT2, a, 2, bg, sc);
    { const char *sub = "карусель карточек";
      const int sw = jet_text_width(jet_font_12, sub); const float ssc = sw > 92 ? 92.0f / sw : 1.0f;
      jet_text(jet_font_12, sub, X(-52), Y(13), C_TEXT3, a, 0, bg, ssc * sc); }
    return;
  }
  if (i == 9) {
    { const char *sub = power_save_on ? "160 МГц · вкл" : "выключено";
      const int sw = jet_text_width(jet_font_12, sub); const float ssc = sw > 92 ? 92.0f / sw : 1.0f;
      jet_text(jet_font_12, sub, X(-52), Y(13), C_TEXT3, a, 0, bg, ssc * sc); }
    draw_switch(X(48), Y(-12), power_save_on, a);
    return;
  }
}

static void draw_detail_settings(float a, float dy) {
  if (!set_ready) {
    set_ready = true;
    set_scroll = 0;
    set_s.x = set_s.target = 0;
  }
  jet_clip(0, 52, 239, 239);
  for (int i = 0; i < 10; i++) {
    const float y = 52 + i * 76 - set_scroll + dy;
    if (y + 64 < 50 || y > 242) continue;
    const bool pressed = jet_finger.down && !set_drag && jet_finger.y > y && jet_finger.y < y + 64 &&
                         jet_finger.x > 8 && jet_finger.x < 232;
    draw_setting_tile(i, y, a, pressed, 1.0f);
  }
  jet_clip_clear();
  if (settings_max() > 0) {
    const float h = 186.0f * 186.0f / (186.0f + settings_max());
    const float ty = 52 + (set_scroll / settings_max()) * (186.0f - h);
    jet_rrect(234, ty, 237, ty + h, 1.5f, 0x3A3A40, a);
  }
}

static void draw_detail_timer(float a, float dy) {
  // слайдер-вкладка с плавным бегунком
  jet_rrect(14, 54 + dy, 226, 82 + dy, 14, 0x17171A, a);
  const float tx = 16 + tab_s.x * 106.0f;
  jet_rrect(tx, 56 + dy, tx + 102, 80 + dy, 12, 0x2E2A36, a);
  jet_text(jet_font_12, "Секундомер", 68, 62 + dy, tm_mode == 0 ? C_TEXT : C_TEXT2, a, 1, 0);
  jet_text(jet_font_12, "Таймер", 174, 62 + dy, tm_mode == 1 ? C_TEXT : C_TEXT2, a, 1, 0);

  if (tm_mode == 0) {
    const int cs = (int)(stopwatch * 100) % 100;
    const int sec = ((int)stopwatch) % 60;
    const int min = ((int)stopwatch) / 60;
    char b[24];
    snprintf(b, sizeof(b), "%02d:%02d.%02d", min, sec, cs);
    text_mid(jet_font_40, b, 120, 126 + dy, C_TEXT, a);
    jet_text(jet_font_12, timer_run ? "ИДЁТ" : "ПАУЗА", 120, 166 + dy, timer_run ? C_GREEN : C_TEXT3, a, 1);
    jet_circle(116, 210 + dy, 24, timer_run ? 0x3A1F14 : 0x18351F, a);
    if (timer_run) {
      jet_rrect(109, 199 + dy, 114, 221 + dy, 2.5f, C_ACCENT, a);
      jet_rrect(120, 199 + dy, 125, 221 + dy, 2.5f, C_ACCENT, a);
    } else {
      jet_triangle(110, 198 + dy, 110, 222 + dy, 128, 210 + dy, C_GREEN, a);
    }
    // сброс — крупнее
    jet_circle(198, 210 + dy, 19, 0x222227, a);
    jet_ring(198, 210 + dy, 8, 2.0f, 0.78f, C_TEXT2, 0, a);
    jet_triangle(203, 197 + dy, 194, 201 + dy, 199, 207 + dy, C_TEXT2, a);
    return;
  }

  const float cx = 120, cy = 144 + dy, R = 54;
  const float total = fmaxf(1.0f, tmr_dur);
  const float frac = jet_clamp01(tmr_left / total);
  const bool flash = tmr_flash_until > (uint32_t)jet_ms() && ((tmr_flash_until - (uint32_t)jet_ms()) / 90) % 2 == 0;
  jet_ring(cx, cy, R, 4, 0, 0, 0x232428, a);
  jet_ring(cx, cy, R, 4, frac, C_GREEN, 0, a);

  const float shown = tmr_left;
  char t[8];
  snprintf(t, sizeof(t), "%02d:%02d", (int)shown / 60, (int)shown % 60);
  char sub[24];
  snprintf(sub, sizeof(sub), "из %d мин", (int)(tmr_dur / 60));
  text_mid(jet_font_40, t, cx, cy - 4, flash ? 0xFF453A : C_TEXT, a);
  jet_text(jet_font_12, sub, cx, cy + 24, C_TEXT2, a, 1, 0);

  // ручка установки длительности (когда не идёт)
  const float ang = (tmr_run ? frac : jet_clamp01(tmr_dur / (180 * 60.0f))) * 6.2831853f;
  const float kx = cx + sinf(ang) * R, ky = cy - cosf(ang) * R;
  jet_circle(kx, ky, 6, C_GREEN, a);

  jet_circle(30, cy, 18, 0x222227, a);
  jet_ring(30, cy, 8, 2.0f, 0.78f, C_TEXT2, 0, a);
  jet_triangle(35, cy - 11, 25, cy - 7, 31, cy - 2, C_TEXT2, a);

  jet_rrect(40, 202, 200, 236, 17, C_GREEN, a);
  if (tmr_run) {
    jet_rrect(72, 210, 77, 228, 2.5f, 0x06210F, a);
    jet_rrect(83, 210, 88, 228, 2.5f, 0x06210F, a);
    jet_text(jet_font_16, "Пауза", 136, 211, 0x06210F, a, 1, -1);
  } else {
    jet_triangle(72, 209, 72, 229, 88, 219, 0x06210F, a);
    jet_text(jet_font_16, "Старт", 136, 211, 0x06210F, a, 1, -1);
  }
}

// ---------------- музыка: плеер ----------------
#define PL_PRIMARY 0xE9DDFF
#define PL_INK 0x210F48
#define PL_TRACK 0x2B2634
#define PL_SMALL 0x2A2433
#define PL_LIKE 0xFF8BCB

static void icon_play(float cx, float cy, float s, uint32_t c, float a) {
  jet_triangle(cx - s * 0.42f, cy - s * 0.55f, cx - s * 0.42f, cy + s * 0.55f, cx + s * 0.55f, cy, c, a);
}
static void icon_pause(float cx, float cy, float s, uint32_t c, float a) {
  jet_rrect(cx - s * 0.34f, cy - s * 0.5f, cx - s * 0.1f, cy + s * 0.5f, 1.2f, c, a);
  jet_rrect(cx + s * 0.1f, cy - s * 0.5f, cx + s * 0.34f, cy + s * 0.5f, 1.2f, c, a);
}
static void icon_prev(float cx, float cy, float s, uint32_t c, float a) {
  jet_rrect(cx - s * 0.5f, cy - s * 0.45f, cx - s * 0.38f, cy + s * 0.45f, 1, c, a);
  jet_triangle(cx + s * 0.4f, cy - s * 0.45f, cx + s * 0.4f, cy + s * 0.45f, cx - s * 0.26f, cy, c, a);
}
static void icon_next(float cx, float cy, float s, uint32_t c, float a) {
  jet_rrect(cx + s * 0.38f, cy - s * 0.45f, cx + s * 0.5f, cy + s * 0.45f, 1, c, a);
  jet_triangle(cx - s * 0.4f, cy - s * 0.45f, cx - s * 0.4f, cy + s * 0.45f, cx + s * 0.26f, cy, c, a);
}
static void icon_volume(float cx, float cy, uint32_t c, float a) {
  // корпус + конус динамика
  jet_rrect(cx - 10, cy - 3.5f, cx - 5, cy + 3.5f, 1.2f, c, a);
  jet_triangle(cx - 5, cy - 7, cx - 5, cy + 7, cx + 3, cy, c, a);
  jet_arc(cx + 3, cy, 8, 1.2f, -0.9f, 0.9f, c, a);
  jet_arc(cx + 3, cy, 12, 1.2f, -0.75f, 0.75f, c, a);
}
static void icon_heart(float cx, float cy, float s, uint32_t c, float a) {
  jet_circle(cx - s * 0.32f, cy - s * 0.2f, s * 0.42f, c, a);
  jet_circle(cx + s * 0.32f, cy - s * 0.2f, s * 0.42f, c, a);
  jet_triangle(cx - s * 0.72f, cy - s * 0.05f, cx + s * 0.72f, cy - s * 0.05f, cx, cy + s * 0.72f, c, a);
}

static void fmt_time(char *o, int n, float sec) {
  int t = (int)sec;
  if (t < 0) t = 0;
  snprintf(o, n, "%d:%02d", t / 60, t % 60);
}


#define MP_TITLE_Y  126
#define MP_ARTIST_Y 146
#define MP_PLAY_X   120
#define MP_PLAY_Y   182
#define MP_PLAY_R   22
#define MP_SIDE_DX  46
#define MP_SIDE_R   16
#define MP_BAR_X0   32
#define MP_BAR_X1   208
#define MP_BAR_Y    212
#define MP_VOL_X    206
#define MP_VOL_Y    30
#define MP_ART_X    68
#define MP_ART_Y    10
#define MP_ART_S    104

static void mp_title(const char *title, const char *artist, int key, float a, float dy) {
  const float X0 = 20, X1 = 220;
  const int tw = jet_text_width(jet_font_24, title);
  const float top = MP_TITLE_Y + dy - jet_text_mid(jet_font_24, title);
  if (tw <= (int)(X1 - X0)) {
    jet_text(jet_font_24, title, 120, top, C_TEXT, a, 1, 0);
  } else {
    if (pl_marq_track != key) pl_marq = 0, pl_marq_wait = 1.5f, pl_marq_track = key;
    jet_clip((int)X0, (int)(top - 2), (int)X1, (int)(top + 30));
    jet_text(jet_font_24, title, X0 - pl_marq, top, C_TEXT, a, 0, 0);
    jet_text(jet_font_24, title, X0 - pl_marq + tw + 40, top, C_TEXT, a, 0, 0);
    // Затухание убрано: на цветном фоне C_BG давал чёрные прямоугольники.
    jet_clip_clear();
  }
  const int aw = jet_text_width(jet_font_16, artist);
  const float asc = aw > 200 ? 200.0f / aw : 1.0f;
  jet_text(jet_font_16, artist, 120, MP_ARTIST_Y + dy - jet_text_mid(jet_font_16, artist) * asc,
           C_TEXT2, a, 1, 0, asc);
}

static void mp_volume_overlay(float a, float dy) {
  jet_clear(0, (int)dy, JET_W - 1, (int)(JET_H - 1 + dy), 0x0B0910);
  jet_circle(34, 30 + dy, 17, 0x1C1C1F, a);
  jet_line(38, 23 + dy, 30, 30 + dy, 2, C_TEXT, a);
  jet_line(30, 30 + dy, 38, 37 + dy, 2, C_TEXT, a);
  jet_text(jet_font_16, "Громкость", 120, 21 + dy, C_TEXT2, a, 1, 0x0B0910);

  char v[8];
  snprintf(v, sizeof(v), "%d%%", pl_vol);
  text_mid(jet_font_40, v, 120, 84 + dy, C_TEXT, a);

  const float y0 = 124 + dy, y1 = 152 + dy;
  jet_rrect(28, y0, 212, y1, 14, 0x2B2634, a);
  jet_rrect(28, y0, 56 + 156.0f * (pl_vol / 100.0f), y1, 14, PL_PRIMARY, a);

  jet_circle(72, 196 + dy, 24, PL_SMALL, a);
  jet_line(63, 196 + dy, 81, 196 + dy, 3.0f, C_TEXT, a);
  jet_circle(168, 196 + dy, 24, PL_SMALL, a);
  jet_line(159, 196 + dy, 177, 196 + dy, 3.0f, C_TEXT, a);
  jet_line(168, 187 + dy, 168, 205 + dy, 3.0f, C_TEXT, a);
}

static void draw_detail_music(float a, float dy) {
  // фон из палитры обложки; шапку «назад» перерисовываем после очистки
  const uint32_t accent = art_accent();
  uint32_t bg = 0x0B0910;
  if (accent) bg = mix(0x0B0910, accent, 0.18f);
  jet_clear(0, 0, JET_W - 1, JET_H - 1, bg);
  if (accent) {
    jet_circle(26, 54 + dy, 104, mix(bg, accent, 0.30f), 0.42f);
    jet_circle(226, 222 + dy, 108, mix(bg, accent, 0.22f), 0.28f);
  }
  jet_circle(34, 30 + dy, 17, 0x1C1C1F, a);
  jet_line(38, 23 + dy, 30, 30 + dy, 2, C_TEXT, a);
  jet_line(30, 30 + dy, 38, 37 + dy, 2, C_TEXT, a);

  if (pl_vol_open) { mp_volume_overlay(a, dy); return; }

  const char *title = pl_remote ? pl_rtitle : PL_TRACKS[pl_track].title;
  const char *artist = pl_remote ? pl_rartist : PL_TRACKS[pl_track].artist;
  if (!title[0]) title = "Музыка";
  const float plen = pl_len > 0 ? pl_len : PL_TRACKS[pl_track].len;

  // обложка-герой 108×108 с мягкой подложкой
  int aw, ah;
  const uint16_t *ap = art_ready() ? art_pixels(aw, ah) : nullptr;
  jet_rrect(MP_ART_X - 5, MP_ART_Y - 5 + dy, MP_ART_X + MP_ART_S + 5, MP_ART_Y + MP_ART_S + 5 + dy,
            16, 0x1B1622, a);
  if (ap) {
    jet_image565(MP_ART_X, MP_ART_Y + dy, MP_ART_S, MP_ART_S, ap, aw, ah, a);
  } else {
    jet_rrect(MP_ART_X, MP_ART_Y + dy, MP_ART_X + MP_ART_S, MP_ART_Y + MP_ART_S + dy, 14, 0x1E1A28, a);
    draw_icon(4, MP_ART_X + MP_ART_S / 2, MP_ART_Y + MP_ART_S / 2 + dy, PL_PRIMARY, a);
  }
  jet_circle(MP_VOL_X, MP_VOL_Y + dy, 17, PL_SMALL, a);
  icon_volume(MP_VOL_X - 2, MP_VOL_Y + dy, C_TEXT2, a);

  mp_title(title, artist, pl_remote ? -2 : pl_track, a, dy);

  const float cy = MP_PLAY_Y + dy;
  const bool press = jet_finger.down && !pl_seek_drag &&
      (jet_finger.x - MP_PLAY_X) * (jet_finger.x - MP_PLAY_X) +
      (jet_finger.y - MP_PLAY_Y) * (jet_finger.y - MP_PLAY_Y) < MP_PLAY_R * MP_PLAY_R;
  jet_circle(120 - MP_SIDE_DX, cy, MP_SIDE_R, PL_SMALL, a);
  icon_prev(120 - MP_SIDE_DX, cy, 13, C_TEXT, a);
  jet_circle(120 + MP_SIDE_DX, cy, MP_SIDE_R, PL_SMALL, a);
  icon_next(120 + MP_SIDE_DX, cy, 13, C_TEXT, a);
  jet_circle(MP_PLAY_X, cy, press ? MP_PLAY_R - 2 : MP_PLAY_R, PL_PRIMARY, a);
  if (music_play) icon_pause(MP_PLAY_X, cy, 15, PL_INK, a);
  else icon_play(MP_PLAY_X, cy, 17, PL_INK, a);

  const float f = pl_seek_drag ? pl_seek_frac : jet_clamp01(plen > 0 ? pl_pos / plen : 0);
  const float by = MP_BAR_Y + dy, th = pl_seek_drag ? 8.0f : 4.0f;
  const float fx = MP_BAR_X0 + (MP_BAR_X1 - MP_BAR_X0) * f;
  jet_rrect(MP_BAR_X0, by - th * 0.5f, MP_BAR_X1, by + th * 0.5f, th * 0.5f, 0x2B2634, a);
  if (fx > MP_BAR_X0 + th) jet_rrect(MP_BAR_X0, by - th * 0.5f, fx, by + th * 0.5f, th * 0.5f, PL_PRIMARY, a);
  if (pl_seek_drag) jet_circle(fx, by, 7, 0xFFFFFF, a);

  char el[8], tot[8];
  fmt_time(el, sizeof(el), pl_seek_drag ? pl_seek_frac * plen : pl_pos);
  fmt_time(tot, sizeof(tot), plen);
  jet_text(jet_font_12, el, MP_BAR_X0, 223 + dy, C_TEXT3, a, 0, 0);
  jet_text(jet_font_12, tot, MP_BAR_X1, 223 + dy, C_TEXT3, a, 2, 0);
}

static void draw_bt_rune(float cx, float cy, float k, uint32_t c, float a) {
  jet_line(cx, cy - 10 * k, cx, cy + 10 * k, 2.0f * k, c, a);
  jet_line(cx, cy - 10 * k, cx + 7 * k, cy - 3 * k, 2.0f * k, c, a);
  jet_line(cx + 7 * k, cy - 3 * k, cx - 7 * k, cy + 5 * k, 2.0f * k, c, a);
  jet_line(cx, cy + 10 * k, cx + 7 * k, cy + 3 * k, 2.0f * k, c, a);
  jet_line(cx + 7 * k, cy + 3 * k, cx - 7 * k, cy - 5 * k, 2.0f * k, c, a);
}

static void draw_phone_button(float dy, float a, const char *label, uint32_t fill, uint32_t ink) {
  jet_rrect(28, 194 + dy, 212, 232 + dy, 19, fill, a);
  jet_text(jet_font_16, label, 120, 205 + dy, ink, a, 1, -1);
}

static void draw_detail_phone(float a, float dy) {
  // шапка рисуется в draw_detail; тут — состояние
  const int st = ble_ui_state();
  if (st == 0) {
    jet_circle(120, 112 + dy, 32, 0x1A1A1D, a);
    draw_bt_rune(120, 112 + dy, 1.7f, C_TEXT3, a);
    jet_text(jet_font_16, "Bluetooth выключен", 120, 158 + dy, C_TEXT, a, 1, 0);
    jet_text(jet_font_12, "Подключите часы к телефону", 120, 178 + dy, C_TEXT2, a, 1, 0);
    draw_phone_button(dy, a, "Включить", C_BLUE, 0x081A2E);
  } else if (st == 1) {
    static const char *STEPS[3] = {"Включите Bluetooth", "Откройте приложение", "Нажмите Pair"};
    for (int i = 0; i < 3; i++) {
      const float y = 82 + 28 * i + dy;
      const bool done = i < 2;
      jet_circle(46, y, 14, done ? C_GREEN : 0x24242A, a);
      if (done) {
        jet_line(40, y, 44, y + 4, 2.0f, 0x06210F, a);
        jet_line(44, y + 4, 53, y - 5, 2.0f, 0x06210F, a);
      } else {
        char n[2] = {(char)('1' + i), 0};
        jet_text(jet_font_16, n, 46, y - 9, C_TEXT, a, 1, -1);
      }
      const int sw = jet_text_width(jet_font_16, STEPS[i]);
      const float ssc = sw > 160 ? 160.0f / sw : 1.0f;
      jet_text(jet_font_16, STEPS[i], 70, y - jet_text_mid(jet_font_16, STEPS[i]) * ssc,
               done ? C_TEXT2 : C_TEXT, a, 0, 0, ssc);
    }
    const int left = ble_ui_left_s();
    if (left > 0) {
      const float k = 1.0f - left / 120.0f;
      jet_rrect(30, 166 + dy, 210, 172 + dy, 3, 0x26262C, a);
      jet_rrect(30, 166 + dy, 30 + 180 * k, 172 + dy, 3, C_BLUE, a);
      char t[32];
      snprintf(t, sizeof(t), "Осталось %d:%02d", left / 60, left % 60);
      jet_text(jet_font_12, t, 120, 182 + dy, C_TEXT2, a, 1, 0);
      draw_phone_button(dy, a, "Отмена", 0x222227, C_TEXT);
    } else {
      jet_text(jet_font_12, "Ожидание подключения", 120, 182 + dy, C_TEXT2, a, 1, 0);
      draw_phone_button(dy, a, "Выключить", 0x222227, C_TEXT);
    }
  } else {
    jet_circle(120, 100 + dy, 32, C_GREEN, a);
    jet_line(108, 100 + dy, 116, 108 + dy, 2.6f, 0x06210F, a);
    jet_line(116, 108 + dy, 134, 90 + dy, 2.6f, 0x06210F, a);
    jet_text(jet_font_16, "Телефон подключён", 120, 150 + dy, C_TEXT, a, 1, 0);
    const int since = ble_ui_since_s();
    char line[40];
    if (since < 0) snprintf(line, sizeof(line), "Ожидание телефона");
    else if (since < 5) snprintf(line, sizeof(line), "Обновлено только что");
    else if (since < 60) snprintf(line, sizeof(line), "Обновлено %d с назад", since);
    else snprintf(line, sizeof(line), "Обновлено %d мин назад", since / 60);
    jet_text(jet_font_12, line, 120, 170 + dy, C_TEXT2, a, 1, 0);
    if (bt_unpair_armed) draw_phone_button(dy, a, "Ещё раз", 0x8B1E1E, 0xFFFFFF);
    else draw_phone_button(dy, a, "Отключить", 0x222227, 0xFF8A80);
  }
}

static void notif_wrap(const JetFont &f, const char *text, float cx, float y, float maxw,
                       uint32_t c, float a, int max_lines, int align = 1) {
  char line[128] = {0};
  int lines = 0;
  const char *p = text;
  while (*p && lines < max_lines) {
    while (*p == ' ') p++;
    char word[64];
    int wn = 0;
    while (*p && *p != ' ' && wn < (int)sizeof(word) - 1) word[wn++] = *p++;
    word[wn] = 0;
    if (!wn) break;
    char trial[160];
    if (line[0]) snprintf(trial, sizeof(trial), "%s %s", line, word);
    else snprintf(trial, sizeof(trial), "%s", word);
    if (line[0] && jet_text_width(f, trial) > maxw) {
      jet_text(f, line, cx, y + lines * (f.line + 2), c, a, align, 0);
      lines++;
      strlcpy(line, word, sizeof(line));
    } else {
      strlcpy(line, trial, sizeof(line));
    }
  }
  if (line[0] && lines < max_lines)
    jet_text(f, line, cx, y + lines * (f.line + 2), c, a, align, 0);
}

static void draw_notif_full(float a, float dy) {
  if (notif_n == 0) return;
  const Notif &n = notifs[0];
  jet_clear(0, 0, JET_W - 1, JET_H - 1, 0x0B0B0D);
  jet_rrect(10, 14 + dy, 230, 226 + dy, 22, 0x17171A, a);
  const uint32_t col = notif_color(n.icon, n.app);
  jet_circle(120, 54 + dy, 29, col, a);
  char l[2] = {notif_letter(n), 0};
  text_mid(jet_font_40, l, 120, 54 + dy, 0xFFFFFF, a, 0x17171A);
  const int aw = jet_text_width(jet_font_16, n.app);
  const float asc = aw > 166 ? 166.0f / aw : 1.0f;
  jet_text(jet_font_16, n.app, 120, 88 + dy, C_TEXT2, a, 1, 0x17171A, asc);
  const int tw = jet_text_width(jet_font_24, n.title);
  const float tsc = tw > 196 ? 196.0f / tw : 1.0f;
  jet_text(jet_font_24, n.title, 120, 108 + dy, C_TEXT, a, 1, 0x17171A, tsc);
  if (n.body[0]) notif_wrap(jet_font_16, n.body, 120, 142 + dy, 196, C_TEXT2, a, 4);
  jet_line(28, 205 + dy, 212, 205 + dy, 1.0f, 0x34343A, a);
  jet_text(jet_font_12, "Коснитесь, чтобы открыть", 120, 212 + dy, C_TEXT3, a, 1, 0x17171A);
}

static const float NOTIF_H = 104.0f, NOTIF_STRIDE = 112.0f, NOTIF_VIEW = 172.0f;
static float notif_max_scroll() {
  const float content = notif_n * NOTIF_STRIDE - 8.0f;
  return content > NOTIF_VIEW ? content - NOTIF_VIEW : 0;
}

static void draw_detail_notifications(float a, float dy) {
  if (notif_n == 0) {
    jet_text(jet_font_16, "Нет уведомлений", 120, 118 + dy, C_TEXT2, a, 1, 0);
    jet_text(jet_font_12, "Приходят с телефона по Bluetooth", 120, 140 + dy, C_TEXT3, a, 1, 0);
    return;
  }
  const float top = 60 + dy;
  jet_clip(0, (int)top, 239, 236);
  for (int i = 0; i < notif_n; i++) {
    const float y = 60 + i * NOTIF_STRIDE - notif_scroll + dy;
    if (y + NOTIF_H < top || y > 236) continue;
    const Notif &n = notifs[i];
    jet_rrect(8, y, 232, y + NOTIF_H, 18, 0x17171A, a);
    jet_circle(36, y + 52, 21, notif_color(n.icon, n.app), a);
    char l[2] = {notif_letter(n), 0};
    text_mid(jet_font_24, l, 36, y + 52, 0xFFFFFF, a);
    fit_text(jet_font_12, n.app, 66, y + 8, 154, C_TEXT2, a, 0x17171A);
    fit_text(jet_font_24, n.title, 66, y + 23, 154, C_TEXT, a, 0x17171A);
    notif_wrap(jet_font_16, n.body, 66, y + 58, 154, C_TEXT2, a, 2, 0);
  }
  jet_clip_clear();
  const float maxs = notif_max_scroll();
  if (maxs > 0) {
    const float k = notif_scroll / maxs;
    const float h = NOTIF_VIEW * NOTIF_VIEW / (notif_n * NOTIF_STRIDE - 8.0f);
    jet_rrect(234, 60 + dy + k * (NOTIF_VIEW - h), 236, 60 + dy + k * (NOTIF_VIEW - h) + h, 1, 0x3A3A40, a);
  }
}

static float banner_y() {
  float e = 1.0f;
  if (banner_t < 0.25f) e = jet_ease_out(banner_t / 0.25f);
  else if (banner_t > 6.0f) e = 1.0f - jet_clamp01((banner_t - 6.0f) / 0.4f);
  return 8.0f - (1.0f - e) * 84.0f;
}

static void draw_banner() {
  if (!banner_on || notif_n == 0) return;
  const float y = banner_y();
  if (y + 70 < 0) return;
  const Notif &n = notifs[0];
  jet_rrect(10, y, 230, y + 68, 18, 0x202024, 1);
  jet_circle(38, y + 34, 18, notif_color(n.icon, n.app), 1);
  char l[2] = {notif_letter(n), 0};
  text_mid(jet_font_16, l, 38, y + 34, 0xFFFFFF, 1);
  fit_text(jet_font_12, n.app, 60, y + 8, 156, C_TEXT2, 1, 0x202024);
  fit_text(jet_font_16, n.title, 60, y + 24, 156, C_TEXT, 1, 0x202024);
  fit_text(jet_font_12, n.body, 60, y + 46, 156, C_TEXT2, 1, 0x202024);
  if (notif_unread) jet_circle(222, y + 12, 3, C_ACCENT, 1);
}

static void draw_timer_done() {
  jet_clip_clear();
  jet_dim(1);
  jet_clear(0, 0, JET_W - 1, JET_H - 1, 0);
  const float cx = 120, cy = 120;
  const float sweep = tmr_anim * 1.1f;

  if (!tmr_done_static) {
    jet_circle(cx, cy, 58, C_GREEN, 0.06f);
    tmr_done_static = true;
  }
  for (int i = 0; i < 16; i++) {
    const float an = i * (6.2831853f / 16);
    const float s = sinf(an), c = cosf(an);
    jet_line(cx + s * 142, cy - c * 142, cx + s * 112, cy - c * 112, 3.0f, C_GREEN, 0.30f);
    float d = an - sweep;
    while (d > 3.14159265f) d -= 6.2831853f;
    while (d < -3.14159265f) d += 6.2831853f;
    const float k = fmaxf(0.0f, 1.0f - fabsf(d) / 0.5f);
    if (k > 0.01f) {
      const float len = 8.0f + 16.0f * k + 8.0f * tmr_beat;
      jet_line(cx + s * 112, cy - c * 112, cx + s * (112 - len), cy - c * (112 - len), 3.6f,
               (i % 2 == 0) ? 0xA8F0C0 : 0xD4FFE2, (0.55f + 0.45f * k));
    }
  }
  text_mid(jet_font_60, "00:00", 120, 96, C_TEXT, 1, -1);
  jet_text(jet_font_16, "Время вышло", 120, 132, C_GREEN, 1, 1, -1);
  jet_rrect(58, 156, 182, 192, 17, C_GREEN, 1);
  jet_text(jet_font_16, "Выключить", 120, 166, 0x06210F, 1, 1, -1);
}

// ---------------- «Об устройстве» ----------------
#define AB_CARD_H 90.0f
#define AB_STEP 98.0f
#define AB_TOP 54.0f
#define AB_BOTTOM (JET_H - 2)
static int about_n = 5;
static float about_scroll;
static JetSpring about_s;
static bool about_drag;
static float about_last_y, about_last_scroll;
static uint32_t about_seen_ver, about_seen_mver;
static JetSpring about_msx, about_msy;

static float about_max_scroll() {
  const float content = about_n * AB_STEP - 8.0f;
  const float view = AB_BOTTOM - AB_TOP;
  return content > view ? content - view : 0;
}

static void about_open() {
  about_scroll = 0;
  about_s.x = about_s.target = 0;
  about_s.v = 0;
  about_drag = false;
  const AboutData &d = about_data();
  about_msx.x = about_msx.target = d.ax;
  about_msy.x = about_msy.target = d.ay;
  about_seen_ver = about_version();
  about_seen_mver = about_motion_version();
  about_detail = -1;
  detail_app = -1;
  go(SC_ABOUT);
}

static void batt_glow_chart(float x0, float y0, float x1, float y1, const float *v, int n, float lo, float hi,
                             uint32_t c, float a) {
  if (n < 1) return;
  float px[BATT_HIST], py[BATT_HIST];
  const float slot = (x1 - x0) / fmaxf(1.0f, (float)(n - 1));
  for (int i = 0; i < n; i++) {
    px[i] = x1 - (n - 1 - i) * slot;
    const float t = jet_clamp01((v[i] - lo) / fmaxf(0.001f, hi - lo));
    py[i] = y1 - t * (y1 - y0);
  }
  if (n == 1) {
    jet_circle(px[0], py[0], 3.5f, c, a);
    jet_line(px[0], py[0], px[0], y1, 2.0f, c, 0.15f * a);
    return;
  }
  // заливка под кривой + свечение + яркая линия
  for (int i = 0; i < n; i++) jet_line(px[i], py[i], px[i], y1, 2.0f, c, 0.14f * a);
  for (int i = 1; i < n; i++) jet_line(px[i-1], py[i-1], px[i], py[i], 7.0f, c, 0.22f * a);
  for (int i = 1; i < n; i++) jet_line(px[i-1], py[i-1], px[i], py[i], 2.0f, c, a);
  jet_circle(px[n-1], py[n-1], 3.5f, c, a);
}

static void about_chart(float x0, float y0, float x1, float y1, const float *v, int n, float lo, float hi,
                        uint32_t c, float a) {
  if (n < 2) return;
  const float slot = (x1 - x0) / fmaxf(1.0f, (float)(n - 1));
  float px = 0, py = 0;
  for (int i = 0; i < n; i++) {
    const float x = x1 - (n - 1 - i) * slot;
    const float t = jet_clamp01((v[i] - lo) / fmaxf(0.001f, hi - lo));
    const float y = y1 - t * (y1 - y0);
    if (i) jet_line(px, py, x, y, 2.0f, c, a);
    px = x, py = y;
  }
  jet_circle(px, py, 3.2f, c, a);
}

static void about_icon(int k, float x, float y, uint32_t c, float a) {
  if (k == 0) {
    jet_rrect(x - 7, y - 7, x + 7, y + 7, 2, c, a);
    for (int i = -1; i <= 1; i++) {
      jet_line(x + i * 4.5f, y - 11, x + i * 4.5f, y - 7, 1.6f, c, a);
      jet_line(x + i * 4.5f, y + 7, x + i * 4.5f, y + 11, 1.6f, c, a);
      jet_line(x - 11, y + i * 4.5f, x - 7, y + i * 4.5f, 1.6f, c, a);
      jet_line(x + 7, y + i * 4.5f, x + 11, y + i * 4.5f, 1.6f, c, a);
    }
  } else if (k == 1) {
    for (int i = 0; i < 3; i++) jet_rrect(x - 9, y - 8 + i * 6, x + 9, y - 4 + i * 6, 1.5f, c, a);
  } else if (k == 2) {
    jet_rrect(x - 9, y - 6, x + 7, y + 6, 3, c, a);
    jet_rrect(x + 8, y - 3, x + 11, y + 3, 1.5f, c, a);
    jet_rect(x - 6, y - 3, x + 3, y + 3, 0x17171A);
  } else if (k == 3) {
    jet_ring(x, y, 9, 1.8f, 1, c, 0, a);
    jet_circle(x + 3, y - 2, 3, c, a);
  } else {
    jet_rrect(x - 3, y - 9, x + 3, y + 7, 3, c, a);
    jet_circle(x, y + 9, 4, c, a);
  }
}

static const char *const ABOUT_NAMES[5] = {"Процессор", "Память", "Батарея", "Движение", "Температура"};

static void about_card(int k, float y, float a, float sc) {
  const AboutData &d = about_data();
  static const uint32_t col[5] = {C_ACCENT, C_BLUE, C_GREEN, 0xF04A2A, 0xFFB067};
  const char *const *name = ABOUT_NAMES;
  const uint32_t c = col[k];
  const float cx = 120, cy = y + AB_CARD_H * 0.5f;
  auto X = [&](float dx) { return cx + dx * sc; };
  auto Y = [&](float dy) { return cy + dy * sc; };

  jet_rrect(X(-112), Y(-45), X(112), Y(45), 18 * sc, 0x17171A, a);
  jet_circle(X(-90), Y(-21), 14 * sc, c, 0.16f * a);
  about_icon(k, X(-90), Y(-21), c, a);
  jet_text(jet_font_12, name[k], X(-66), Y(-31), C_TEXT2, a, 0, 0x17171A, sc);

  char val[24], sub[40];
  if (k == 0) {
    const int l0 = (int)(d.load0 + 0.5f), l1 = (int)(d.load1 + 0.5f);
    snprintf(val, sizeof(val), "%d%%", (l0 + l1) / 2);
    snprintf(sub, sizeof(sub), "CPU0 %d%% · CPU1 %d%%", l0, l1);
    float hi = 20;
    for (int i = 0; i < d.hist_n; i++) hi = fmaxf(hi, fmaxf(d.cpu0_hist[i], d.cpu1_hist[i]) * 1.2f);
    about_chart(X(-2), Y(-27), X(102), Y(17), d.cpu1_hist, d.hist_n, 0, hi, 0xFFD3A8, 0.65f * a);
    about_chart(X(-2), Y(-27), X(102), Y(17), d.cpu0_hist, d.hist_n, 0, hi, c, a);
  } else if (k == 1) {
    const uint32_t used = d.heap_total - d.heap_free;
    snprintf(val, sizeof(val), "%u КБ", (unsigned)(d.heap_free / 1024));
    snprintf(sub, sizeof(sub), "RAM %u%% · PSRAM %u%%",
             (unsigned)(100 * used / fmaxf(1, (float)d.heap_total)),
             (unsigned)(100 * (d.ps_total - d.ps_free) / fmaxf(1, (float)d.ps_total)));
    const float ru = jet_clamp01(used / fmaxf(1, (float)d.heap_total));
    const float pu = jet_clamp01((d.ps_total - d.ps_free) / fmaxf(1, (float)d.ps_total));
    jet_text(jet_font_12, "RAM", X(-8), Y(-19), C_TEXT3, a, 0, 0x17171A, sc);
    jet_rrect(X(20), Y(-16), X(102), Y(-9), 3.5f * sc, 0x2B2B31, a);
    jet_rrect(X(20), Y(-16), X(20 + 82 * ru), Y(-9), 3.5f * sc, C_BLUE, a);
    jet_text(jet_font_12, "PS", X(-8), Y(5), C_TEXT3, a, 0, 0x17171A, sc);
    jet_rrect(X(20), Y(8), X(102), Y(15), 3.5f * sc, 0x2B2B31, a);
    jet_rrect(X(20), Y(8), X(20 + 82 * pu), Y(15), 3.5f * sc, 0xFFB3AB, a);
  } else if (k == 2) {
    if (d.batt_ok && d.batt_present && d.batt_pct >= 0) snprintf(val, sizeof(val), "%d%%", d.batt_pct);
    else snprintf(val, sizeof(val), "--");
    snprintf(sub, sizeof(sub), "%.2f В · %s", d.batt_mv / 1000.0f, d.usb ? "USB" : (d.charging ? "заряд" : "батарея"));
    const float f = d.batt_pct < 0 ? 0 : d.batt_pct / 100.0f;
    jet_ring(X(70), Y(-4), 22 * sc, 6 * sc, 0, 0, 0x2B2B31, a);
    jet_ring(X(70), Y(-4), 22 * sc, 6 * sc, f, c, 0, a);
    if (d.charging || d.usb) {
      jet_line(X(70), Y(-13), X(64), Y(-1), 2, 0xFFFFFF, a);
      jet_line(X(64), Y(-1), X(70), Y(-1), 2, 0xFFFFFF, a);
      jet_line(X(70), Y(-1), X(76), Y(-9), 2, 0xFFFFFF, a);
    }
  } else if (k == 3) {
    snprintf(val, sizeof(val), "%.2f g", d.g);
    const float tilt = atan2f(sqrtf(d.ax * d.ax + d.ay * d.ay), fabsf(d.az)) * 57.2958f;
    snprintf(sub, sizeof(sub), "наклон %d°", (int)(tilt + 0.5f));
    jet_ring(X(70), Y(-4), 24 * sc, 1.8f, 1, 0x3A3A42, 0, a);
    jet_line(X(46), Y(-4), X(94), Y(-4), 1.2f, 0x303038, a);
    jet_line(X(70), Y(-28), X(70), Y(20), 1.2f, 0x303038, a);
    float bx = fmaxf(-1.0f, fminf(1.0f, about_msx.x)) * 21 * sc;
    float by = -fmaxf(-1.0f, fminf(1.0f, about_msy.x)) * 21 * sc;
    const float m = sqrtf(bx * bx + by * by);
    if (m > 18 * sc) bx *= 18 * sc / m, by *= 18 * sc / m;
    jet_circle(X(70) + bx, Y(-4) + by, 7 * sc, c, a);
  } else {
    snprintf(val, sizeof(val), "%.1f°", d.temp_c);
    snprintf(sub, sizeof(sub), "сенсор BMA423");
    about_chart(X(-2), Y(-27), X(102), Y(17), d.temp_hist, d.hist_n, 20, 60, c, a);
  }

  jet_text(jet_font_24, val, X(-100), Y(-9), C_TEXT, a, 0, 0x17171A, sc);
  jet_text(jet_font_12, sub, X(-100), Y(23), C_TEXT3, a, 0, 0x17171A, sc);
}

// Оценка остатка по реальному расходу: от момента снятия с зарядки или по
// истории заряда. Если данных ещё нет — номинал 7 часов на полном заряде.
static int batt_remaining_min(uint8_t pct) {
  if (pct == 0) return 0;
  float rate = 0;  // %/час
  const time_t now = time(nullptr);
  if (charge_end_at > 0 && batt_unplug_pct > 0 && now > charge_end_at) {
    const int drop = (int)batt_unplug_pct - (int)pct;
    const float hours = (now - charge_end_at) / 3600.0f;
    if (drop >= 2 && hours > 0.15f) rate = drop / hours;
  }
  if (rate <= 0 && batt_hist_n >= 8) {
    const float drop = batt_hist[0] - batt_hist[batt_hist_n - 1];
    const float hours = (batt_hist_n - 1) / 60.0f;
    if (drop >= 2 && hours > 0.1f) rate = drop / hours;
  }
  if (rate < 0.3f || rate > 60.0f) rate = 100.0f / 7.0f;  // ~7 ч, не «30 ч»
  return (int)(pct * 60.0f / rate + 0.5f);
}

static void draw_about_detail(float a) {
  const AboutData &d = about_data();
  const int k = about_detail;
  if (k < 0 || k >= 5) return;
  const uint32_t c = (k == 0) ? C_ACCENT : (k == 1) ? C_BLUE : (k == 2) ? C_GREEN : (k == 3) ? 0xF04A2A : 0xFFB067;
  char b[48];
  if (k == 0) {
    const int l0 = (int)(d.load0 + 0.5f), l1 = (int)(d.load1 + 0.5f);
    snprintf(b, sizeof(b), "%d%%", (l0 + l1) / 2);
    text_mid(jet_font_60, b, 120, 96, C_TEXT, a, -1);
    snprintf(b, sizeof(b), "CPU0 %d%% · CPU1 %d%%", l0, l1);
    jet_text(jet_font_16, b, 120, 136, C_TEXT2, a, 1, -1);
    float hi = 20;
    for (int i = 0; i < d.hist_n; i++) hi = fmaxf(hi, fmaxf(d.cpu0_hist[i], d.cpu1_hist[i]) * 1.2f);
    about_chart(24, 156, 216, 204, d.cpu1_hist, d.hist_n, 0, hi, 0xFFD3A8, 0.65f * a);
    about_chart(24, 156, 216, 204, d.cpu0_hist, d.hist_n, 0, hi, c, a);
    snprintf(b, sizeof(b), "Задач %u · готовы %u · 240 МГц", (unsigned)d.task_count, (unsigned)d.task_ready);
    jet_text(jet_font_12, b, 120, 210, C_TEXT3, a, 1, -1);
    snprintf(b, sizeof(b), "мин. свободный стек %u Б", (unsigned)d.stack_min);
    jet_text(jet_font_12, b, 120, 224, C_TEXT3, a, 1, -1);
  } else if (k == 1) {
    const uint32_t used = d.heap_total - d.heap_free;
    snprintf(b, sizeof(b), "%u КБ", (unsigned)(d.heap_free / 1024));
    text_mid(jet_font_60, b, 120, 96, C_TEXT, a, -1);
    jet_text(jet_font_12, "свободно во внутренней RAM", 120, 134, C_TEXT3, a, 1, -1);
    const float ru = jet_clamp01(used / fmaxf(1, (float)d.heap_total));
    const float pu = jet_clamp01((d.ps_total - d.ps_free) / fmaxf(1, (float)d.ps_total));
    jet_text(jet_font_12, "RAM", 28, 160, C_TEXT2, a, 0, -1);
    jet_rrect(72, 161, 216, 173, 6, 0x2B2B31, a);
    jet_rrect(72, 161, 72 + 144 * ru, 173, 6, C_BLUE, a);
    snprintf(b, sizeof(b), "%u%%", (unsigned)(ru * 100));
    jet_text(jet_font_12, b, 216, 145, C_TEXT3, a, 2, -1);
    jet_text(jet_font_12, "PSRAM", 28, 194, C_TEXT2, a, 0, -1);
    jet_rrect(72, 195, 216, 207, 6, 0x2B2B31, a);
    jet_rrect(72, 195, 72 + 144 * pu, 207, 6, 0xFFB3AB, a);
    snprintf(b, sizeof(b), "%u%%", (unsigned)(pu * 100));
    jet_text(jet_font_12, b, 216, 179, C_TEXT3, a, 2, -1);
    jet_text(jet_font_12, "PSRAM 8 МБ · heap_caps", 120, 224, C_TEXT3, a, 1, -1);
  } else if (k == 2) {
    const int pct = d.batt_pct < 0 ? 0 : d.batt_pct;
    snprintf(b, sizeof(b), "%d%%", pct);
    text_mid(jet_font_40, b, 120, 70, C_TEXT, a, -1);
    // сколько прошло с момента снятия с зарядки / зарядка
    if (d.charging) {
      snprintf(b, sizeof(b), "заряжается · %.2f В", d.batt_mv / 1000.0f);
    } else if (charge_end_at > 0) {
      const time_t now = time(nullptr);
      uint32_t secs = now > charge_end_at ? (uint32_t)(now - charge_end_at) : 0;
      snprintf(b, sizeof(b), "снято с зарядки %u ч %u мин назад", (unsigned)(secs / 3600), (unsigned)((secs % 3600) / 60));
    } else {
      snprintf(b, sizeof(b), "нет данных о зарядке");
    }
    jet_text(jet_font_12, b, 120, 92, C_TEXT3, a, 1, -1);
    // график заряда с glow-эффектом
    batt_glow_chart(22, 110, 218, 160, batt_hist, batt_hist_n, 0, 100, c, a);
    // прогноз остатка по фактическому расходу (fallback 7 ч)
    if (d.charging) {
      snprintf(b, sizeof(b), "до 100%% · %s", d.usb ? "USB" : "зарядка");
    } else {
      const int remain_min = batt_remaining_min((uint8_t)pct);
      snprintf(b, sizeof(b), "осталось ~%d ч %d мин", remain_min / 60, remain_min % 60);
    }
    jet_text(jet_font_12, b, 120, 176, C_TEXT2, a, 1, -1);
    // ток заряда (не более 400 мА)
    static const uint16_t CHG[] = {100, 200, 300, 400};
    for (int i = 0; i < 4; i++) {
      const float x = 18 + i * 52;
      const bool on = charge_ma == CHG[i];
      jet_rrect(x, 198, x + 48, 224, 11, on ? C_GREEN : 0x222227, a);
      snprintf(b, sizeof(b), "%u", CHG[i]);
      jet_text(jet_font_12, b, x + 24, 204, on ? 0x06210F : C_TEXT2, a, 1, -1);
    }
  } else if (k == 3) {
    snprintf(b, sizeof(b), "%.2f g", d.g);
    text_mid(jet_font_40, b, 120, 74, C_TEXT, a, -1);
    const float tilt = atan2f(sqrtf(d.ax * d.ax + d.ay * d.ay), fabsf(d.az)) * 57.2958f;
    snprintf(b, sizeof(b), "наклон %d°", (int)(tilt + 0.5f));
    jet_text(jet_font_12, b, 120, 102, C_TEXT3, a, 1, -1);
    const float cx = 120, cy = 166, rr = 52;
    jet_ring(cx, cy, rr, 2, 1, 0x3A3A42, 0, a);
    jet_line(cx - rr, cy, cx + rr, cy, 1.2f, 0x303038, a);
    jet_line(cx, cy - rr, cx, cy + rr, 1.2f, 0x303038, a);
    float bx = fmaxf(-1.0f, fminf(1.0f, about_msx.x)) * 42;
    float by = -fmaxf(-1.0f, fminf(1.0f, about_msy.x)) * 42;
    const float m = sqrtf(bx * bx + by * by);
    if (m > 38) bx *= 38 / m, by *= 38 / m;
    jet_circle(cx + bx, cy + by, 11, c, a);
    jet_text(jet_font_12, "BMA423 · акселерометр", 120, 224, C_TEXT3, a, 1, -1);
  } else {
    snprintf(b, sizeof(b), "%.1f°", d.temp_c);
    text_mid(jet_font_60, b, 120, 96, C_TEXT, a, -1);
    jet_text(jet_font_12, "температура чипа BMA423", 120, 134, C_TEXT3, a, 1, -1);
    about_chart(24, 156, 216, 210, d.temp_hist, d.hist_n, 20, 60, c, a);
    jet_text(jet_font_12, "диапазон 20-60 °C", 120, 224, C_TEXT3, a, 1, -1);
  }
}

static void draw_about(float a, float dy) {
  // шапка
  jet_circle(34, 30 + dy, 17, 0x1C1C1F, a);
  jet_line(38, 23 + dy, 30, 30 + dy, 2, C_TEXT, a);
  jet_line(30, 30 + dy, 38, 37 + dy, 2, C_TEXT, a);
  const char *ttl = about_detail >= 0 ? ABOUT_NAMES[about_detail] : "Об устройстве";
  const int tw = jet_text_width(jet_font_24, ttl);
  const float sc = tw > 158 ? 158.0f / tw : 1.0f;
  jet_text(jet_font_24, ttl, 136, 18 + dy + (jet_font_24.line - jet_font_24.line * sc) * 0.5f,
           C_TEXT, a, 1, 0, sc);
  if (about_detail >= 0) {
    draw_about_detail(a);
    return;
  }

  jet_clip(0, (int)(AB_TOP + dy), 239, (int)(AB_BOTTOM + dy));
  for (int i = 0; i < about_n; i++) {
    const float y = AB_TOP + i * AB_STEP - about_scroll + dy;
    if (y + AB_CARD_H < AB_TOP - 4 || y > AB_BOTTOM + 4) continue;
    const float cy = y + AB_CARD_H * 0.5f;
    const float mid = (AB_TOP + AB_BOTTOM) * 0.5f;
    const float d = jet_clamp01(fabsf(cy - mid) / ((AB_BOTTOM - AB_TOP) * 0.5f));
    const float sc = 0.84f + 0.16f * (1.0f - d);
    about_card(i, y, a, sc);
  }
  jet_clip_clear();
}

static void draw_detail_pc(float a, float dy) {
  const int st = wifi_app_state();
  const bool conn = st == WIFI_APP_CONNECTED;
  const uint32_t dot = conn ? 0x34C759 : 0xFF453A;  // красный, пока нет IP
  jet_circle(212, 30 + dy, 7, dot, a);
  if (conn) jet_circle(212, 30 + dy, 12, dot, 0.18f * a);

  char status_buf[112];
  const char *stt = wifi_app_status();
  const jw::result::ModuleError werr = wifi_app_error();
  if (werr != jw::result::ModuleError::Ok) {
    snprintf(status_buf, sizeof(status_buf), "%s · %s", jw::result::code(werr), stt);
    stt = status_buf;
  }
  const int sw = jet_text_width(jet_font_12, stt);
  const float ssc = sw > 210 ? 210.0f / sw : 1.0f;
  jet_text(jet_font_12, stt, 120, 54 + dy, conn ? 0x6DD58C : (st == WIFI_APP_CONNECTING ? 0xFFB300 : 0xFF8A80), a, 1, -1, ssc);
  const char *res = wifi_app_result();
  if (res && res[0]) {
    const int rw = jet_text_width(jet_font_12, res);
    const float rsc = rw > 210 ? 210.0f / rw : 1.0f;
    jet_text(jet_font_12, res, 120, 74 + dy, C_TEXT3, a, 1, -1, rsc);
  }

  // Две крупные кнопки. Пока нет зелёной точки, GET не отправляется.
  const uint32_t on_bg = conn ? 0x1E7A3C : 0x232326;
  const uint32_t off_bg = conn ? 0x7A2424 : 0x232326;
  jet_rrect(24, 96 + dy, 216, 156 + dy, 18, on_bg, a);
  text_mid(jet_font_16, "Включить ПК", 120, 126 + dy, conn ? 0xFFFFFF : 0x77777E, a, on_bg);
  jet_rrect(24, 168 + dy, 216, 228 + dy, 18, off_bg, a);
  text_mid(jet_font_16, "Выключить ПК", 120, 198 + dy, conn ? 0xFFFFFF : 0x77777E, a, off_bg);
}

static void draw_detail(float a, float dy) {
  if (a <= 0.002f) return;
  // У будильника собственный иммерсивный экран: шеврон и переключатель
  // рисует alarm_fx, поэтому общий header/back ему не нужен.
  if (detail_app != APP_ALARM) {
    jet_circle(34, 30 + dy, 17, 0x1C1C1F, a);
    jet_line(38, 23 + dy, 30, 30 + dy, 2, C_TEXT, a);
    jet_line(30, 30 + dy, 38, 37 + dy, 2, C_TEXT, a);
  }
  if (detail_app >= 0 && detail_app != APP_MUSIC && detail_app != APP_IR && detail_app != APP_NOISE && detail_app != APP_GPS && detail_app != APP_ALARM) {  // у плеера/пульта своя шапка
    const char *name = APPS[detail_app].name;
    const int bw = jet_text_width(jet_font_24, name);
    const float maxw = detail_app == APP_NOTIF ? 132.0f : 155.0f;
    const float sc = bw > maxw ? maxw / bw : 1.0f;
    const float tx = detail_app == APP_NOTIF ? 126.0f : 136.0f;
    jet_text(jet_font_24, name, tx, 18 + dy + (jet_font_24.line - jet_font_24.line * sc) * 0.5f,
             C_TEXT, a, 1, 0, sc);
    if (detail_app == APP_NOTIF) {  // очистить всё
      jet_circle(218, 30 + dy, 11, 0x2A1414, a);
      jet_line(214, 26 + dy, 222, 34 + dy, 1.6f, 0xFF8A80, a);
      jet_line(222, 26 + dy, 214, 34 + dy, 1.6f, 0xFF8A80, a);
    }
  }
  switch (detail_app) {
    case APP_STEPS: draw_detail_steps(a, dy); break;
    case APP_SETTINGS: draw_detail_settings(a, dy); break;
    case APP_TIMER: draw_detail_timer(a, dy); break;
    case APP_MUSIC: draw_detail_music(a, dy); break;
    case APP_PHONE: draw_detail_phone(a, dy); break;
    case APP_NOTIF: draw_detail_notifications(a, dy); break;
    case APP_ALARM: alarm_draw(dy); break;
    case APP_IR: ir_app_draw(a, dy); break;
    case APP_PC: draw_detail_pc(a, dy); break;
    case APP_NOISE: noise_fx_draw(noise_ui.view(noise_t), dy); break;
    case APP_GPS: {
      const gps::GpsSession &s = gps_session();
      SpeedView v;
      v.t = speed_t;
      switch (s.state()) {
        case gps::GpsSession::Tracking: v.mode = SpeedMode::Tracking; break;
        case gps::GpsSession::Lost: v.mode = SpeedMode::Lost; break;
        case gps::GpsSession::Error: v.mode = SpeedMode::Error; break;
        default: v.mode = SpeedMode::Searching; break;
      }
      v.t_state = s.state_ms(millis()) / 1000.0f;
      v.speed_kmh = s.speed().speed_kmh();
      v.scale_kmh = speed_scale;
      v.sats_used = s.sats_used();
      // Во время поиска показываем видимые GSV-спутники, даже пока нет фикса.
      v.sats_view = s.sats_view();
      v.hdop = s.hdop();
      v.vmax_kmh = s.speed().vmax_kmh();
      v.dist_km = s.speed().dist_km();
      v.search_s = s.since_enter_ms(millis()) / 1000.0f;
      speed_fx_draw(v, dy);
      break;
    }
    default: break;
  }
}

static bool dock_timer_used() {
  return timer_run || tmr_finished || tmr_left < tmr_dur - 0.1f || tm_mode == 1;
}

static int dock_cards() {
  int n = 3;  // face, calendar, steps
  if (notif_n > 0) n++;
  if (alarm_enabled()) n++;
  if (dock_timer_used()) n++;
  return n;
}

static void dock_bg(float a) {
  // вертикальный градиент тёмно-красного
  for (int i = 0; i < 12; i++) {
    const float k = i / 11.0f;
    const uint32_t c = mix(0x120203, 0x421009, k);
    jet_rect(0, i * 20, 239, (i + 1) * 20, mix(0x000000, c, a));
  }
}

static void dock_frame(float a) {
  jet_rrect(6, 6, 233, 233, 34, mix(0x000000, 0xFF453A, 0.55f * a));
  jet_rrect(8, 8, 231, 231, 32, 0x000000);
}

static void dock_pct(int n, int cur, float a) {
  const float w = 7.0f;
  const float x0 = 120 - (n - 1) * w * 0.5f;
  for (int i = 0; i < n; i++)
    jet_circle(x0 + i * w, 222, i == cur ? 2.6f : 1.7f,
               i == cur ? 0xFF6B61 : mix(0x000000, 0x7A1A14, a), a);
}

static void draw_dock_face(float a, float dy) {
  dock_frame(a);
  jet_text(jet_font_12, "DOCK", 120, 24 + dy, 0x9E2A22, a, 1, 0);
  const float top = 84 + dy - jet_text_mid(jet_font_60, clock_str);
  jet_text(jet_font_60, clock_str, 120, top, 0xFF5A4E, a, 1, 0);
  jet_text(jet_font_16, date_str, 120, 172 + dy, 0xA83A31, a, 1, 0);
  jet_text(jet_font_12, "внешнее питание", 120, 196 + dy, 0x7A2A24, a, 1, 0);
}

static void draw_dock_calendar(float a, float dy) {
  dock_frame(a);
  static const char *const MON[] = {"ЯНВАРЬ", "ФЕВРАЛЬ", "МАРТ", "АПРЕЛЬ", "МАЙ", "ИЮНЬ",
                                    "ИЮЛЬ", "АВГУСТ", "СЕНТЯБРЬ", "ОКТЯБРЬ", "НОЯБРЬ", "ДЕКАБРЬ"};
  static const uint8_t DIM[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const int year = now_tm.tm_year + 1900, mon = now_tm.tm_mon, today = now_tm.tm_mday;
  char b[32];
  snprintf(b, sizeof(b), "%s %d", MON[mon], year);
  jet_text(jet_font_16, b, 120, 22 + dy, 0xFF5A4E, a, 1, 0);
  static const char *const WD[] = {"ПН", "ВТ", "СР", "ЧТ", "ПТ", "СБ", "ВС"};
  for (int i = 0; i < 7; i++) jet_text(jet_font_12, WD[i], 24 + i * 33, 48 + dy, 0x8D2B24, a, 1, 0);
  struct tm first = {};
  first.tm_year = now_tm.tm_year;
  first.tm_mon = mon;
  first.tm_mday = 1;
  first.tm_hour = 12;
  mktime(&first);
  int lead = (first.tm_wday + 6) % 7;
  int days = DIM[mon];
  if (mon == 1 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)) days = 29;
  for (int d = 1; d <= days; d++) {
    const int cell = lead + d - 1;
    const int col = cell % 7, row = cell / 7;
    const float x = 24 + col * 33, y = 70 + row * 25 + dy;
    if (d == today) jet_circle(x, y, 10, 0xFF453A, a);
    char t[4]; snprintf(t, sizeof(t), "%d", d);
    jet_text(jet_font_12, t, x, y - 7, d == today ? 0xFFFFFF : 0xC45A4F, a, 1, 0);
  }
}

static void draw_dock_steps(float a, float dy) {
  dock_frame(a);
  jet_text(jet_font_16, "ШАГИ", 120, 28 + dy, 0xA83A31, a, 1, 0);
  char b[16];
  snprintf(b, sizeof(b), "%lu", (unsigned long)steps_today());
  const float sc = strlen(b) > 4 ? 0.82f : 1.0f;
  jet_text(jet_font_60, b, 120, 82 + dy, 0xFF5A4E, a, 1, 0, sc);
  const float k = jet_clamp01(steps_today() / 10000.0f);
  jet_rrect(34, 164 + dy, 206, 174 + dy, 5, 0x2A0A08, a);
  jet_rrect(34, 164 + dy, 34 + 172 * k, 174 + dy, 5, 0xFF453A, a);
  jet_text(jet_font_16, "из 10 000", 120, 190 + dy, 0xC45A4F, a, 1, 0);
}

static void draw_dock_notif(float a, float dy) {
  dock_frame(a);
  if (!notif_n) return;
  const Notif &n = notifs[0];
  jet_text(jet_font_16, n.app, 120, 30 + dy, 0xA83A31, a, 1, 0);
  const int tw = jet_text_width(jet_font_24, n.title);
  const float sc = tw > 196 ? 196.0f / tw : 1.0f;
  jet_text(jet_font_24, n.title, 120, 64 + dy, 0xFF5A4E, a, 1, 0, sc);
  notif_wrap(jet_font_16, n.body, 120, 118 + dy, 196, 0xD86A5E, a, 4, 1);
}

static void draw_dock_alarm(float a, float dy) {
  dock_frame(a);
  jet_text(jet_font_16, "БУДИЛЬНИК", 120, 34 + dy, 0xA83A31, a, 1, 0);
  char b[8];
  snprintf(b, sizeof(b), "%02u:%02u", alarm_minutes() / 60, alarm_minutes() % 60);
  jet_text(jet_font_60, b, 120, 92 + dy, 0xFF5A4E, a, 1, 0);
  char sub[32];
  const int32_t until = alarm_minutes_until();
  if (until < 0) snprintf(sub, sizeof(sub), "включён");
  else if (until < 60) snprintf(sub, sizeof(sub), "через %d мин", (int)until);
  else if (until % 60 == 0) snprintf(sub, sizeof(sub), "через %d ч", (int)(until / 60));
  else snprintf(sub, sizeof(sub), "через %d ч %d мин", (int)(until / 60), (int)(until % 60));
  jet_text(jet_font_16, sub, 120, 170 + dy, 0xD86A5E, a, 1, 0);
}

static void draw_dock_timer(float a, float dy) {
  dock_frame(a);
  jet_text(jet_font_16, "ТАЙМЕР", 120, 30 + dy, 0xA83A31, a, 1, 0);
  char b[16];
  fmt_time(b, sizeof(b), tmr_left);
  jet_text(jet_font_60, b, 120, 88 + dy, 0xFF5A4E, a, 1, 0);
  jet_text(jet_font_16, tmr_finished ? "готово" : (timer_run ? "идёт" : "пауза"),
           120, 170 + dy, 0xD86A5E, a, 1, 0);
}

static void dock_switch(int dir) {
  const int total = dock_cards();
  if (total <= 1) return;
  if (!dock_snap) dock_snap = (uint16_t *)heap_caps_malloc((size_t)JET_W * JET_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (dock_snap) {
    jet_snapshot(dock_snap);
    dock_prev_card = dock_card;
    dock_slide_dir = dir;
    dock_slide_t = 0;
  }
  dock_card = (dock_card + (dir > 0 ? 1 : total - 1)) % total;
  dock_t = 0;
}

static void draw_dock(float a, float dy) {
  const float p = jet_clamp01(dock_anim_t / 0.5f);
  if (p < 1.0f) draw_face(a * (1.0f - p), dy, true, true);
  const float ra = a * p;
  dock_bg(ra);
  const int total = dock_cards();
  if (dock_card >= total) dock_card = 0;
  int idx = dock_card;
  const bool has_notif = notif_n > 0, has_alarm = alarm_enabled(), has_timer = dock_timer_used();
  if (idx == 0) draw_dock_face(ra, dy);
  else if (idx == 1) draw_dock_calendar(ra, dy);
  else if (idx == 2) draw_dock_steps(ra, dy);
  else if (has_notif && idx == 3) { draw_dock_notif(ra, dy); if (has_alarm) idx++; }
  else if (has_alarm && idx == (has_notif ? 4 : 3)) draw_dock_alarm(ra, dy);
  else if (has_timer) draw_dock_timer(ra, dy);
  if (dock_snap && dock_slide_t < 0.32f) {
    const float p = jet_ease_out(jet_clamp01(dock_slide_t / 0.32f));
    const float x = (dock_slide_dir > 0 ? -1.0f : 1.0f) * 240.0f * p;
    jet_blit_display((int)x, 0, dock_snap, 240, 240, 1.0f);
  }
  dock_pct(total, dock_card, ra);
}

static void draw_screen(int sc, float a, float dy) {
  jet_clip_clear();
  if (dock_active) { draw_dock(a, dy); return; }
  if (charge_active) {
    const CfxLayout L = charge_fx_layout(charge_t, charge_pct);
    if (L.done) {
      charge_active = false;
      face_badge.anim_finished();
      draw_face(a, dy, true, true);
      return;
    }
    // Рамка появляется вместе с часами, а не отдельным кадром после кольца.
    draw_face(a * L.face_a, dy, L.ring_a < 0.01f, false);
    charge_fx_draw(charge_t, charge_pct, ma_disp, dy);
    return;
  }
  if (notif_full_active) { draw_notif_full(a, dy); return; }
  switch (sc) {
    case SC_FACE: draw_face(a, dy, true, true); break;
    case SC_LIST: draw_list(a, dy); break;
    case SC_DETAIL: draw_detail(a, dy); break;
    case SC_ABOUT: draw_about(a, dy); break;
    case SC_FLASHLIGHT: draw_flashlight(dy); break;
    default: break;
  }
  jet_clip_clear();
}

// Въезжает снизу: список из циферблата и экран приложения; сверху — циферблат и список
static bool slide_from_bottom(int from, int to) {
  if (to == SC_ABOUT || to == SC_FLASHLIGHT) return true;
  if (to == SC_DETAIL && from != SC_ABOUT) return true;
  return (to == SC_LIST && from == SC_FACE);
}

static float trans_dy(int from, int to, float p) {
  const float d = (1.0f - p) * JET_H;
  return slide_from_bottom(from, to) ? d : -d;
}

static void draw_splash(float a) {
  jet_clear(0, 0, JET_W - 1, JET_H - 1, C_BG);
  // картинка в круге (границы круга по краям 128x128)
  jet_image565_circle(120, 88, 64, BOOT_IMG, BOOT_IMG_W, BOOT_IMG_H, a);
  jet_text(jet_font_24, "JetWatchOS", 120, 166, C_TEXT, a, 1, -1);
  jet_text(jet_font_12, splash_flash_str, 120, 196, C_TEXT3, a, 1, -1);
}

static void draw() {
  if (splash_active) {
    draw_splash(1);
    return;
  }
  if (alarm_modal()) {
    alarm_draw();
    return;
  }
  if (tmr_finished) {
    draw_timer_done();
    return;
  }
  if (swipe_back) {
    draw_screen(swipe_target, 1, 0);
    if (trans_snap) jet_blit_display((int)swipe_x, 0, trans_snap, JET_W, JET_H);
    return;
  }
  if (!trans_active) {
    draw_screen(screen, 1, 0);
    draw_banner();
    return;
  }
  if (trans_horizontal && trans_snap) {
    const float p = jet_ease_in_out(trans_t / TRANS_DUR);
    draw_screen(trans_to, 1, 0);
    jet_blit_display((int)(trans_h_sign * p * JET_W), 0, trans_snap, JET_W, JET_H);
    return;
  }
  if (trans_exit_right && trans_snap) {
    const float p = jet_ease_in_out(trans_t / TRANS_DUR);
    draw_screen(trans_to, 1, 0);
    jet_blit_display((int)(p * JET_W), 0, trans_snap, JET_W, JET_H);
    return;
  }
  // Новый экран едет поверх старого; старый не перерисовывается. На шину уходит
  // только та часть, которую новый экран уже закрыл, — переход дешевле полного кадра
  const float p = jet_ease_in_out(trans_t / TRANS_DUR);
  draw_screen(trans_to, 1, trans_dy(trans_from, trans_to, p));
  draw_banner();
}

// ============================================================================
//  Ввод и состояние
// ============================================================================
static int list_hit(float y) {
  const float yy = y - 56 + list_scroll;
  if (yy < 0) return -1;
  const int i = (int)(yy / 74);
  if (i < 0 || i >= APP_N) return -1;
  if (yy - i * 74 > 64) return -1;
  return i;
}

static void pl_goto(int i) {
  pl_track = (i % PL_N + PL_N) % PL_N;
  pl_len = PL_TRACKS[pl_track].len;
  pl_pos = 0;
  pl_last_sec = -1;
  pl_marq = 0;
  pl_marq_wait = 1.5f;
  pl_marq_track = -1;
}

static void app_services_stop() {
  if (detail_app == APP_NOISE) noise_stop();
  if (detail_app == APP_GPS) gps_app_stop();
  if (detail_app == APP_ALARM) alarm_close();
}

// Гасим тяжёлую периферию при выключении экрана: микрофон, GNSS, Wi-Fi.
// При пробуждении возвращаем её только если пользователь всё ещё в приложении.
static void app_services_suspend() {
  JET_LOG("app: suspend screen=%d detail=%d\n", screen, detail_app);
  if (detail_app == APP_NOISE) noise_stop();
  if (detail_app == APP_GPS) gps_app_stop();
  if (detail_app == APP_PC && wifi_app_state() != WIFI_APP_OFF) wifi_app_leave();
  if (detail_app == APP_ALARM) alarm_close();
}

static void app_services_resume() {
  JET_LOG("app: resume screen=%d detail=%d\n", screen, detail_app);
  if (screen != SC_DETAIL) return;
  if (detail_app == APP_NOISE) noise_start();
  if (detail_app == APP_GPS) gps_app_start();
  if (detail_app == APP_PC &&
      (wifi_app_state() == WIFI_APP_OFF || wifi_app_state() == WIFI_APP_STOPPING ||
       wifi_app_state() == WIFI_APP_ERROR)) {
    wifi_app_enter();
  }
  if (detail_app == APP_ALARM && !alarm_visible()) alarm_open();
}

static void open_app(int i, int origin = SC_LIST, int enter_dir = 0) {
  detail_back = origin;
  // Останавливаем службу прошлого приложения даже если экран ещё не успел
  // перейти в SC_DETAIL (например, при вызове из отладочной команды).
  if (i != detail_app) app_services_stop();
  trans_enter_dir = enter_dir;
  if (screen == SC_DETAIL && i != APP_PC && wifi_app_state() != WIFI_APP_OFF) wifi_app_leave();
  if (i == 0) {
    ui_back();
    return;
  }
  const bool switching_detail = (screen == SC_DETAIL);
  detail_app = i;
  // Прямая смена приложения внутри SC_DETAIL (например, из уведомления или
  // отладочной команды) не запускает go(); без полного кадра на экране
  // остаются куски предыдущего приложения.
  if (switching_detail) jet_damage_all();
  if (i == APP_ALARM) { alarm_open(); go(SC_DETAIL); return; }
  if (i == APP_ABOUT) { about_open(); return; }
  if (i == APP_FLASHLIGHT) { flashlight_enter(); return; }
  if (i == APP_PC) { wifi_app_enter(); detail_app = APP_PC; go(SC_DETAIL); return; }
  if (i == APP_TIMER) timer_run = false;
  if (i == APP_SETTINGS) { set_ready = false; }
  if (i == APP_STEPS) {
    steps_anim = 0;
    // Заполняем число сразу при входе: после перезапуска steps_txt пуст и
    // первая отрисовка не выводила бы цифру до её заполнения в update.
    snprintf(steps_txt, sizeof(steps_txt), "%lu", (unsigned long)steps_today());
    strlcpy(steps_old_txt, steps_txt, sizeof(steps_old_txt));
    steps_roll_anim = false;
  }
  if (i == APP_IR) { ir_app_enter(); detail_app = APP_IR; go(SC_DETAIL); return; }
  if (i == APP_NOISE) {
    noise_reset();
    noise_ui = NoiseUi();
    noise_t = 0;
    noise_start();
    detail_app = APP_NOISE;
    go(SC_DETAIL);
    return;
  }
  if (i == APP_GPS) {
    speed_t = 0;
    speed_scale = 60.f;
    gps_app_start();
    detail_app = APP_GPS;
    go(SC_DETAIL);
    return;
  }
  if (i == APP_MUSIC) {
    music_play = true;
    if (pl_len <= 0.1f) pl_len = PL_TRACKS[pl_track].len;
    pl_marq_track = -1;
    pl_last_sec = -1;
  }
  if (i == APP_NOTIF) {
    notif_unread = 0;
    banner_on = false;
    notif_scroll = 0;
    notif_drag = false;
    notif_s.x = notif_s.target = 0;
  }
  go(SC_DETAIL);
}

static void face_touch_nav() {
  static bool face_hsw;
  if (jet_finger.pressed) face_hsw = false;
  if (jet_finger.dragging && jet_finger.horiz) face_hsw = true;
  if (jet_finger.released && face_hsw) {
    face_hsw = false;
    const float dx = jet_finger.x - jet_finger.x0;
    const float dyy = jet_finger.y - jet_finger.y0;
    if (fabsf(dx) > 55 && fabsf(dyy) < 45) {
      if (dx < 0) open_app(APP_STEPS, SC_FACE, -1);   // свайп влево — въезд справа
      else open_app(APP_MUSIC, SC_FACE, +1);          // свайп вправо — въезд слева
      return;
    }
  }
  if (jet_finger.tap) {
    go(SC_LIST);
    return;
  }
  if (jet_finger.released && jet_finger.dragging && jet_finger.y < jet_finger.y0 - 50) go(SC_LIST);
}

static void face_carousel_open() {
  if (face_carousel || charge_active || dock_active || screen != SC_FACE ||
      banner_on || notif_full_active) return;
  face_carousel = true;
  face_preview = face_index;
  face_slide_active = false;
  face_slide_snap_ready = false;
  face_slide_req = 0;
  face_carousel_swipe = false;
  face_hold_fired = true;
  alt_last_sec = -1;
  alt_last_min = now_tm.tm_min;
  if (!face_snap)
    face_snap = (uint16_t *)heap_caps_malloc((size_t)JET_W * JET_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!face_next_snap)
    face_next_snap = (uint16_t *)heap_caps_malloc((size_t)JET_W * JET_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  last_activity = jet_ms();
  face_clear_needed = true;
  haptics_bump();
  jet_damage_all();
}

static void face_carousel_cancel() {
  if (!face_carousel) return;
  face_carousel = false;
  face_slide_active = false;
  face_slide_snap_ready = false;
  face_slide_req = 0;
  face_carousel_swipe = false;
  face_preview = face_index;
  face_clear_needed = true;
  last_activity = jet_ms();
  jet_damage_all();
}

static void face_carousel_commit() {
  if (!face_carousel) return;
  const int chosen = face_preview;
  face_carousel = false;
  face_slide_active = false;
  face_slide_snap_ready = false;
  face_slide_req = 0;
  face_carousel_swipe = false;
  if (chosen != face_index) {
    face_index = chosen;
    ui_prefs.putUChar("face", (uint8_t)face_index);
    JET_LOG("face: %d %s\n", face_index, face_name(face_index));
  }
  face_preview = face_index;
  alt_last_sec = -1;
  alt_last_min = -1;
  last_sec = -1;
  roll_anim = false;
  clock_scramble = false;
  scramble_swallow_touch = false;
  last_scramble = jet_ms();
  face_clear_needed = true;
  face_badge_sync();
  face_badge.snap();
  last_activity = jet_ms();
  haptics_click();
  jet_damage_all();
}

static void face_carousel_slide(int dir) {
  if (face_slide_active) return;
  const int total = 1 + facealt::COUNT;
  const int next = (face_preview + dir + total) % total;
  if (next == face_preview) return;
  face_slide_dir = dir;
  face_slide_t = 0;
  // The old card is the frame currently on the glass.  The next card is
  // rendered once into a PSRAM snapshot; every animation frame then only
  // copies two images.  This is what makes a swipe smooth on the 240x240 SPI
  // panel: the expensive face rasterisation happens once, not on every frame.
  if (face_snap) jet_snapshot(face_snap);
  face_preview = next;
  alt_last_sec = now_tm.tm_sec;
  alt_last_min = now_tm.tm_min;
  face_slide_snap_ready = false;
  if (face_snap && face_next_snap) {
    jet_clip_clear();
    jet_clear(0, 0, JET_W - 1, JET_H - 1, 0);
    draw_carousel_card(face_preview, 1.0f, 0.0f);
    jet_snapshot(face_next_snap);
    face_slide_snap_ready = true;
  }
  face_slide_active = true;
  haptics_tick();
  jet_damage_all();
}

static void face_carousel_update(float dt) {
  // While browsing, the previews are a picker rather than a live minute
  // display: no per-second full redraws.  A slide re-renders the next face
  // with the current time, and the chosen face goes live on commit.
  if (date_dirty || now_tm.tm_min != alt_last_min) {
    alt_last_min = now_tm.tm_min;
    date_dirty = false;
    jet_damage_all();
  }
  if (face_slide_req) {
    const int dir = face_slide_req;
    face_slide_req = 0;
    if (!face_slide_active) face_carousel_slide(dir);
    return;
  }
  if (face_slide_active) {
    face_slide_t += dt / 0.24f;
    if (face_slide_t >= 1.0f) {
      face_slide_t = 1.0f;
      face_slide_active = false;
    }
    jet_damage_all();
    return;
  }
  if (jet_finger.pressed) face_carousel_swipe = false;
  if (jet_finger.dragging && jet_finger.horiz) face_carousel_swipe = true;
  if (jet_finger.released && face_carousel_swipe) {
    face_carousel_swipe = false;
    const float dx = jet_finger.x - jet_finger.x0;
    if (fabsf(dx) > 28.f) face_carousel_slide(dx < 0 ? +1 : -1);
    return;
  }
  if (jet_finger.tap) face_carousel_commit();
}

static void face_update(float dt) {
  if (charge_active) return;
  if (face_carousel) { face_carousel_update(dt); return; }

  // Долгое удержание на циферблате — карусель.  Движение пальца отменяет
  // удержание, чтобы свайп «в приложения» не открывал карусель.
  if (!jet_finger.down) face_hold_fired = false;
  else if (jet_finger.dragging) face_hold_fired = true;
  if (!face_hold_fired && jet_finger.down && !jet_finger.dragging &&
      (uint32_t)(jet_ms() - jet_finger.t0) >= 3000) {
    face_carousel_open();
    return;
  }

  if (face_index == 0) {
    seconds_damage();
    if (roll_anim) time_box_damage();
    if (date_dirty) {
      date_dirty = false;
      jet_damage(0, 164, 239, 210);
    }
    if (last_sec >= 0 && now_tm.tm_sec < last_sec) {
      JET_LOG("minute wrap at %02d:%02d\n", now_tm.tm_hour, now_tm.tm_min);
      jet_damage_all();
    }
    last_sec = now_tm.tm_sec;

    if (!last_scramble) last_scramble = jet_ms();
    if (clock_scramble && jet_ms() - scramble_at >= 800) {
      clock_scramble = false;
      time_box_damage();   // вернуть реальное время, а не последний кадр перебора
    }
    if (scramble_on && !clock_scramble && jet_ms() - last_scramble >= 60000) {
      clock_scramble = true;
      scramble_at = jet_ms();
      last_scramble = scramble_at;
      scramble_swallow_touch = false;
    }
    if (clock_scramble) {
      time_box_damage();
      // Приоритет анимации: любые касания во время перебора не должны открывать
      // приложения, скроллить или запускать свайп. Держим «глушение» до отпускания.
      if (jet_finger.down || jet_finger.pressed || jet_finger.tap) scramble_swallow_touch = true;
      return;
    }
    if (scramble_swallow_touch) {
      if (!jet_touch_present() && !jet_finger.down) {
        scramble_swallow_touch = false;
        return;  // отпускание пальца после анимации не становится кликом
      }
      return;
    }
  } else {
    // Static faces only need the minute.  Faces with a seconds hand or a
    // blinking cursor refresh every second.  This keeps Day ring and most of
    // the gallery from forcing a 25 ms full-screen repaint every second.
    const bool sec_face = facealt::needs_second(face_index);
    if (date_dirty || now_tm.tm_min != alt_last_min ||
        (sec_face && now_tm.tm_sec != alt_last_sec)) {
      alt_last_min = now_tm.tm_min;
      alt_last_sec = now_tm.tm_sec;
      date_dirty = false;
      jet_damage_all();
    }
  }

  face_touch_nav();
}

static void list_update(float dt) {
  if (jet_finger.down && (fabsf(jet_finger.x - jet_finger.x0) > 8 || fabsf(jet_finger.y - jet_finger.y0) > 8))
    list_tap_guard = jet_ms() + 220;
  const float maxs = list_max();
  if (!scroll_ready) {
    scroll_ready = true;
    scroll_s.x = list_scroll = 0;
    scroll_s.target = 0;
  }

  // жест «назад» — свайп вниз от верхнего края
  if (jet_finger.drag_start && jet_finger.edge == JET_EDGE_TOP && !jet_finger.horiz && jet_finger.y > jet_finger.y0) {
    back_gesture = true;
    list_dragging = false;
  }
  if (back_gesture) {
    if (jet_finger.released) {
      back_gesture = false;
      if (jet_finger.y > jet_finger.y0 + 55) go_back_to(SC_FACE);
    }
  } else if (jet_finger.dragging && !jet_finger.horiz && jet_finger.down) {
    list_tap_guard = jet_ms() + 260;
    if (!list_dragging) {
      list_dragging = true;
      list_last_y = jet_finger.y;
      scroll_s.x = list_scroll;
      scroll_s.v = 0;
    }
    const float d = jet_finger.y - list_last_y;
    list_last_y = jet_finger.y;
    const float before = scroll_s.x;
    scroll_s.x -= d;
    if (scroll_s.x < 0) scroll_s.x = -jet_rubber(-scroll_s.x);
    else if (scroll_s.x > maxs) scroll_s.x = maxs + jet_rubber(scroll_s.x - maxs);
    if ((before >= 0 && scroll_s.x < 0) || (before <= maxs && scroll_s.x > maxs)) haptics_bump();
    scroll_s.target = scroll_s.x;
    list_scroll = scroll_s.x;
  } else {
    if (list_dragging && jet_finger.released) {
      list_dragging = false;
      float v = -jet_finger.vy;
      if (fabsf(v) < 40) v = 0;
      scroll_s.x = list_scroll;
      scroll_s.v = v;
      float target = list_scroll + v * 0.16f;
      target = target < 0 ? 0 : target > maxs ? maxs : target;
      scroll_s.target = target;
    }
    if (!list_dragging) {
      jet_spring_run(scroll_s, jet_spring(0.36f, 0.92f), dt);
      list_scroll = scroll_s.x;
    }
  }
  if (fabsf(list_scroll - last_list_scroll) > 0.05f) {
    static int list_tick = -9999;
    const int ti = (int)((list_scroll + 56.0f) / 74.0f);
    if (ti != list_tick) {
      list_tick = ti;
      haptics_tick();
    }
    jet_damage(0, 52, 239, 239);
    last_list_scroll = list_scroll;
  }

  if (jet_finger.tap) {
    const float mdx = fabsf(jet_finger.x - jet_finger.x0), mdy = fabsf(jet_finger.y - jet_finger.y0);
    if ((int32_t)(jet_ms() - list_tap_guard) < 0 || mdx > 8 || mdy > 12) return;
    // Левая часть плитки (иконка) — только скролл; открытие — по правой части.
    if (jet_finger.x < 62) return;
    const int i = list_hit(jet_finger.y);
    if (i >= 0) open_app(i);
  }
}

static void detail_update(float dt) {
  if (detail_app == APP_NOISE) {
    noise::Out o;
    if (noise_read(o)) noise_ui.update(dt, o);
    else noise_ui.update(dt, noise::Out());
    noise_t += dt;
    last_activity = jet_ms();
    jet_damage_all();
    return;
  }
  if (detail_app == APP_GPS) {
    gps_app_tick();
    const gps::GpsSession &gs = gps_session();
    speed_t += dt;
    const float target = gauge_scale_target(gs.speed().speed_kmh(), speed_scale);
    speed_scale += (target - speed_scale) * fminf(1.0f, dt * 4.0f);
    last_activity = jet_ms();
    jet_damage_all();
    return;
  }
  if (detail_app == APP_SETTINGS) {
    bright = jet_brightness_get();  // яркость могли поменять по BLE
    if (!set_ready) {
      set_ready = true;
      set_scroll = 0;
      set_s.x = set_s.target = 0;
      set_drag = false;
    }
    const float maxs = settings_max();
    if (jet_finger.dragging && !jet_finger.horiz && jet_finger.down) {
      if (!set_drag) {
        set_drag = true;
        set_last_y = jet_finger.y;
        set_s.x = set_scroll;
        set_s.v = 0;
      }
      const float d = jet_finger.y - set_last_y;
      set_last_y = jet_finger.y;
      const float before = set_s.x;
      set_s.x -= d;
      if (set_s.x < 0) set_s.x = -jet_rubber(-set_s.x);
      else if (set_s.x > maxs) set_s.x = maxs + jet_rubber(set_s.x - maxs);
      if ((before >= 0 && set_s.x < 0) || (before <= maxs && set_s.x > maxs)) haptics_bump();
      set_s.target = set_s.x;
      set_scroll = set_s.x;
      jet_damage(0, 52, 239, 239);
    } else {
      if (set_drag && jet_finger.released) {
        set_drag = false;
        float v = -jet_finger.vy;
        if (fabsf(v) < 40) v = 0;
        set_s.x = set_scroll;
        set_s.v = v;
        float target = set_scroll + v * 0.16f;
        target = target < 0 ? 0 : target > maxs ? maxs : target;
        set_s.target = target;
      }
      if (!set_drag) {
        jet_spring_run(set_s, jet_spring(0.36f, 0.92f), dt);
        set_scroll = set_s.x;
      }
    }
    if (fabsf(set_scroll - set_last_scroll) > 0.05f) {
      static int set_tick = -9999;
      const int ti = (int)((set_scroll + 52.0f) / 76.0f);
      if (ti != set_tick) { set_tick = ti; haptics_tick(); }
      jet_damage(0, 52, 239, 239);
      set_last_scroll = set_scroll;
    }
    if (jet_finger.down && (fabsf(jet_finger.x - jet_finger.x0) > 8 || fabsf(jet_finger.y - jet_finger.y0) > 8))
      set_tap_guard = jet_ms() + 220;
    if (jet_finger.tap) {
      const float mdx = fabsf(jet_finger.x - jet_finger.x0), mdy = fabsf(jet_finger.y - jet_finger.y0);
      if ((int32_t)(jet_ms() - set_tap_guard) < 0 || mdx > 10 || mdy > 12) set_tap_guard = 0;
      else if (jet_finger.x > 8 && jet_finger.x < 232 && jet_finger.y > 52 && jet_finger.y < 239) {
        const float yy = jet_finger.y - 52 + set_scroll;
        const int i = (int)(yy / 76.0f);
        if (i >= 0 && i < 10 && yy - i * 76.0f <= 64.0f) {
          if (i == 0) {
            float v = (jet_finger.x - 68.0f) / 148.0f;
            v = jet_clamp01(v);
            const uint8_t nv = (uint8_t)(20 + v * 235);
            if ((int)nv != (int)bright) {
              static int bright_tick = -1;
              const int bi = (int)nv / 24;
              if (bi != bright_tick) { bright_tick = bi; haptics_tick(); }
              bright = nv;
              jet_brightness(bright);
              save_ui();
              jet_damage(0, 52, 239, 239);
            }
          } else if (i == 1) {
            timeout_idx = (timeout_idx + 1) % 4;
            disp_timeout_s = TIMEOUTS[timeout_idx];
            save_ui();
            haptics_click();
            jet_damage(8, 52 + 76 - (int)set_scroll, 232, 52 + 76 + 64 - (int)set_scroll);
          } else if (i == 2) {
            sound_on = !sound_on;
            save_ui();
            haptics_click();
            jet_damage(0, 52, 239, 239);
          } else if (i == 3) {
            vibro_on = !vibro_on;
            haptics_enabled(vibro_on);
            if (vibro_on) haptics_click();
            save_ui();
            jet_damage(0, 52, 239, 239);
          } else if (i == 4) {
            sw_steps_on = !sw_steps_on;
            steps_sw_enabled(sw_steps_on);
            if (vibro_on) haptics_click();
            save_ui();
            jet_damage(0, 52, 239, 239);
          } else if (i == 5) {
            wave_wake_on = !wave_wake_on;
            wave_init = false;
            if (vibro_on) haptics_click();
            save_ui();
            jet_damage(0, 52, 239, 239);
          } else if (i == 6) {
            scramble_on = !scramble_on;
            if (scramble_on) last_scramble = jet_ms();
            if (vibro_on) haptics_click();
            save_ui();
            jet_damage(0, 52, 239, 239);
          } else if (i == 7) {
            dock_ignore = !dock_ignore;
            if (vibro_on) haptics_click();
            save_ui();
            jet_damage(0, 52, 239, 239);
          } else if (i == 8) {
            dock_period = dock_period == 5 ? 10 : dock_period == 10 ? 15 : 5;
            dock_t = 0;
            if (vibro_on) haptics_click();
            save_ui();
            jet_damage(0, 52, 239, 239);
          } else if (i == 9) {
            ui_apply_power_save(!power_save_on);
            if (vibro_on) haptics_click();
            save_ui();
            jet_damage(0, 52, 239, 239);
          }
        }
      }
    }
    if (jet_finger.released) save_ui();
  }

  if (detail_app == APP_STEPS) {
    static bool dot_on;
    const bool dnow = steps_event_ms() && jet_ms() - steps_event_ms() < 1000;
    if (dnow != dot_on) { dot_on = dnow; jet_damage(202, 22, 226, 42); }
    const uint32_t n = steps_today();
    char txt[16];
    snprintf(txt, sizeof(txt), "%lu", (unsigned long)n);
    if (!steps_txt[0]) {
      strlcpy(steps_txt, txt, sizeof(steps_txt));
      strlcpy(steps_old_txt, txt, sizeof(steps_old_txt));
    } else if (strcmp(txt, steps_txt)) {
      strlcpy(steps_old_txt, steps_txt, sizeof(steps_old_txt));
      strlcpy(steps_txt, txt, sizeof(steps_txt));
      steps_roll_t = 0;
      steps_roll_anim = true;
      jet_damage(24, 50, 216, 122);
      jet_damage(16, 120, 224, 236);
    }
    if (steps_roll_anim) {
      steps_roll_t = fminf(1.0f, steps_roll_t + dt / 0.34f);
      jet_damage(24, 50, 216, 122);
      if (steps_roll_t >= 1.0f) steps_roll_anim = false;
    }
    if (steps_anim < 1.0f) {
      steps_anim = fminf(1.0f, steps_anim + dt * 3.2f);
      jet_damage(16, 120, 224, 236);
    }
  }
  if (detail_app == APP_TIMER) {
    const float before = tab_s.x;
    jet_spring_run(tab_s, jet_spring(0.5f, 0.9f), dt);
    if (fabsf(tab_s.x - before) > 0.001f) jet_damage(12, 52, 228, 84);
    if (jet_finger.tap && jet_finger.y < 86) {
      const int m = jet_finger.x < 120 ? 0 : 1;
      if (m != tm_mode) {
        tm_mode = m;
        tab_s.target = m;
        tmr_dial_drag = tmr_inertia = false;
        haptics_click();
        jet_damage_all();
      }
    }
    if (tm_mode == 0) {
      if (timer_run) {
        stopwatch += dt;
        jet_damage(24, 96, 216, 150);
      }
      if (jet_finger.tap) {
        const float x = jet_finger.x, y = jet_finger.y;
        const float dx = x - 120, dyy = y - 210;
        if (dx * dx + dyy * dyy < 34 * 34) {
          timer_run = !timer_run;
          haptics_click();
          jet_damage(90, 180, 150, 240);
        } else if ((x - 198) * (x - 198) + (y - 210) * (y - 210) < 34 * 34) {
          stopwatch = 0;
          timer_run = false;
          haptics_bump();
          JET_LOG("timer: stopwatch reset\n");
          jet_damage(24, 90, 216, 240);
        }
      }
    } else {
      const float cx = 120, cy = 144, R = 54;
      const float ang = jet_clamp01(tmr_dur / (180 * 60.0f)) * 6.2831853f;
      const float kx = cx + sinf(ang) * R, ky = cy - cosf(ang) * R;
      const float pdx = jet_finger.x - kx, pdy = jet_finger.y - ky;

      if (!tmr_run && jet_finger.pressed && pdx * pdx + pdy * pdy < 26 * 26) {
        tmr_dial_drag = true;
        tmr_inertia = false;
        tmr_prev_angle = atan2f(jet_finger.x - cx, cy - jet_finger.y);
        tmr_accum = tmr_dur / 60.0f;
        tmr_vel = 0;
      }

      if (tmr_dial_drag && jet_finger.down && !tmr_run) {
        const float an = atan2f(jet_finger.x - cx, cy - jet_finger.y);
        float d = an - tmr_prev_angle;
        while (d > 3.14159265f) d -= 6.2831853f;
        while (d < -3.14159265f) d += 6.2831853f;
        tmr_prev_angle = an;
        const float arc = d * R;
        const float gain = 1.0f + 2.5f * jet_clamp01(fabsf(arc) / 9.0f);
        const float dm = arc * 0.25f * gain;
        tmr_vel = dm / fmaxf(dt, 0.001f);
        tmr_accum += dm;
        if (tmr_accum < 1.0f) tmr_accum = 1.0f;
        if (tmr_accum > 180.0f) tmr_accum = 180.0f;
        const int mins = (int)(tmr_accum + 0.5f);
        if (mins != (int)(tmr_dur / 60.0f + 0.5f)) {
          const int old = (int)(tmr_dur / 60.0f + 0.5f);
          tmr_dur = mins * 60.0f;
          tmr_left = tmr_dur;
          if (mins / 10 != old / 10) haptics_bump();
          else haptics_tick();
          jet_damage(20, 84, 220, 200);
        }
      }
      if (tmr_dial_drag && jet_finger.released) {
        tmr_dial_drag = false;
        tmr_inertia = fabsf(tmr_vel) > 0.5f;
      }
      if (tmr_inertia && !tmr_dial_drag && !tmr_run) {
        tmr_accum += tmr_vel * dt;
        tmr_vel *= expf(-dt * 4.0f);
        if (tmr_accum < 1.0f) tmr_accum = 1.0f, tmr_vel = 0;
        if (tmr_accum > 180.0f) tmr_accum = 180.0f, tmr_vel = 0;
        const int mins = (int)(tmr_accum + 0.5f);
        if (mins != (int)(tmr_dur / 60.0f + 0.5f)) {
          tmr_dur = mins * 60.0f;
          tmr_left = tmr_dur;
          haptics_tick();
          jet_damage(20, 84, 220, 200);
        }
        if (fabsf(tmr_vel) < 0.3f) tmr_inertia = false;
      }

      if (jet_finger.tap) {
        const float x = jet_finger.x, y = jet_finger.y;
        if (y > 198) {
          if (!tmr_run && tmr_left <= 0.1f) tmr_left = tmr_dur;
          tmr_flash_until = 0;
          tmr_run = !tmr_run;
          haptics_click();
          jet_damage_all();
        } else if ((x - 30) * (x - 30) + (y - 144) * (y - 144) < 30 * 30) {
          tmr_run = false;
          tmr_left = tmr_dur;
          tmr_flash_until = 0;
          haptics_bump();
          jet_damage_all();
        }
      }
    }
  }
  if (detail_app == APP_NOTIF) {
    const float maxs = notif_max_scroll();
    if (jet_finger.dragging && !jet_finger.horiz && jet_finger.down) {
      if (!notif_drag) {
        notif_drag = true;
        notif_last_y = jet_finger.y;
        notif_last_scroll = notif_scroll;
        notif_s.v = 0;
      }
      const float d = jet_finger.y - notif_last_y;
      notif_last_y = jet_finger.y;
      const float before = notif_s.x;
      notif_s.x -= d;
      if (notif_s.x < 0) notif_s.x = -jet_rubber(-notif_s.x);
      else if (notif_s.x > maxs) notif_s.x = maxs + jet_rubber(notif_s.x - maxs);
      if ((before >= 0 && notif_s.x < 0) || (before <= maxs && notif_s.x > maxs)) haptics_bump();
      notif_s.target = notif_s.x;
      notif_scroll = notif_s.x;
    } else {
      if (notif_drag && jet_finger.released) {
        notif_drag = false;
        float v = -jet_finger.vy;
        if (fabsf(v) < 40) v = 0;
        notif_s.v = v;
        float target = notif_scroll + v * 0.16f;
        target = target < 0 ? 0 : target > maxs ? maxs : target;
        notif_s.target = target;
      }
      if (!notif_drag) {
        jet_spring_run(notif_s, jet_spring(0.36f, 0.92f), dt);
        notif_scroll = notif_s.x;
      }
    }
    if (fabsf(notif_scroll - notif_last_scroll) > 0.05f) {
      static int notif_tick = -9999;
      const int ti = (int)((notif_scroll + 64.0f) / 82.0f);
      if (ti != notif_tick) {
        notif_tick = ti;
        haptics_tick();
      }
      jet_damage(0, 60, 239, 239);
      notif_last_scroll = notif_scroll;
    }
    if (jet_finger.tap) {
      const float x = jet_finger.x, y = jet_finger.y;
      if (x > 204 && y < 60) {
        notif_n = 0;
        notif_unread = 0;
        notif_scroll = 0;
        notif_s.x = notif_s.target = 0;
        jet_damage_all();
      }
    }
  }

  if (detail_app == APP_PC) {
    static uint32_t pc_seen;
    if (wifi_app_version() != pc_seen) {
      pc_seen = wifi_app_version();
      jet_damage(0, 48, JET_W - 1, 238);
    }
    if (jet_finger.tap) {
      const float y = jet_finger.y;
      const bool can = wifi_app_state() == WIFI_APP_CONNECTED;
      if (y > 96 && y < 156) {
        if (wifi_app_send("/push-power-button")) haptics_click();
        else haptics_bump();
        jet_damage(20, 50, 220, 240);
      } else if (y > 168 && y < 228) {
        if (wifi_app_send("/turn-off-pc-immidiatelly")) haptics_click();
        else haptics_bump();
        jet_damage(20, 50, 220, 240);
      }
      (void)can;
    }
  }
  if (detail_app == APP_PHONE) {
    const int st = ble_ui_state();
    if (st != bt_last_state) {
      bt_last_state = st;
      bt_unpair_armed = false;
      jet_damage(0, 64, JET_W - 1, JET_H - 1);
    }
    if (st == 1 && ble_ui_left_s() > 0) {
      jet_damage(28, 160, 212, 192);  // полоса окна и «осталось»
    } else if (st == 2) {
      static int last_since = -1;
      const int since = ble_ui_since_s();
      if (since != last_since) {
        last_since = since;
        jet_damage(20, 160, 220, 186);  // «обновлено …»
      }
    }
    if (bt_unpair_armed && jet_ms() - bt_sure_at > 3000) {
      bt_unpair_armed = false;
      jet_damage(24, 188, 216, 238);
    }
  }
  if (detail_app == APP_IR) { ir_app_update(dt); }
  if (detail_app == APP_MUSIC) {
    float plen = pl_remote ? pl_len : PL_TRACKS[pl_track].len;
    if (plen <= 0.1f) plen = PL_TRACKS[pl_track].len;
    if (music_play) {
      pl_pos += dt;
      if (pl_pos >= plen) {
        if (!pl_remote) { pl_goto(pl_track + 1); music_play = true; jet_damage_all(); }
        else pl_pos = plen;
      }
      static int last_px = -1;
      const int px = (int)(176.0f * jet_clamp01(pl_pos / plen));
      if (px != last_px && !pl_vol_open) { last_px = px; jet_damage(24, 200, 216, 220); }
      const int sec = (int)pl_pos;
      if (sec != pl_last_sec && !pl_vol_open) {
        pl_last_sec = sec;
        jet_damage(24, 222, 216, 239);
      }
    }
    const char *title = pl_remote ? pl_rtitle : PL_TRACKS[pl_track].title;
    if (!title[0]) title = "Музыка";
    const int track_key = pl_remote ? -2 : pl_track;
    const int tw = jet_text_width(jet_font_24, title);
    if (tw > 200 && !pl_vol_open) {
      if (pl_marq_track != track_key) pl_marq = 0, pl_marq_wait = 1.5f, pl_marq_track = track_key;
      if (pl_marq_wait > 0) pl_marq_wait -= dt;
      else {
        pl_marq += dt * 40.0f;
        jet_damage(16, 112, 224, 168);
        if (pl_marq > tw + 40) pl_marq = 0, pl_marq_wait = 1.5f;
      }
    }
    const bool seek_zone = !pl_vol_open && jet_finger.y > 198 && jet_finger.y < 232 &&
                           jet_finger.x > 20 && jet_finger.x < 220;
    if (!pl_seek_drag && jet_finger.pressed && seek_zone) pl_seek_drag = true;
    if (pl_seek_drag && (jet_finger.down || jet_finger.pressed)) {
      pl_seek_frac = jet_clamp01((jet_finger.x - MP_BAR_X0) / (float)(MP_BAR_X1 - MP_BAR_X0));
      jet_damage(16, 198, 224, 239);
    }
    if (pl_seek_drag && jet_finger.released) {
      pl_seek_drag = false;
      pl_seek_guard = jet_finger.tap;
      pl_pos = pl_seek_frac * plen;
      pl_last_sec = (int)pl_pos;
      if (pl_remote) ble_media_send_seek((int)(pl_pos * 1000.0f));
      haptics_tick();
      jet_damage(16, 198, 224, 239);
    }
    if (pl_vol_open) {
      if (!pl_vol_drag && jet_finger.pressed && jet_finger.y > 112 && jet_finger.y < 166 &&
          jet_finger.x > 20 && jet_finger.x < 220) pl_vol_drag = true;
      if (pl_vol_drag && (jet_finger.down || jet_finger.pressed)) {
        const uint8_t nv = (uint8_t)(jet_clamp01((jet_finger.x - 56.0f) / 156.0f) * 100.0f + 0.5f);
        if (nv != pl_vol) { pl_vol = nv; jet_damage(0, 60, 239, 170); }
        pl_vol_at = jet_ms();
      }
      if (pl_vol_drag && jet_finger.released) {
        pl_vol_drag = false;
        if (pl_remote) ble_media_send_vol(pl_vol);
        pl_vol_at = jet_ms();
      }
      if (pl_vol_at && jet_ms() - pl_vol_at > 4000) {
        pl_vol_open = false;
        pl_vol_drag = false;
        jet_damage_all();
      }
    }
  }
  if (jet_finger.tap) {
    const float x = jet_finger.x, y = jet_finger.y;
    if (!(detail_app == APP_MUSIC && pl_vol_open) &&
        (x - 34) * (x - 34) + (y - 30) * (y - 30) < 26 * 26) {
      ui_back();
      return;
    }
    if (detail_app == APP_PHONE && x > 28 && x < 212 && y > 194 && y < 232) {
      const int st = ble_ui_state();
      if (st == 0) bt_req = 1;
      else if (st == 1) bt_req = 2;
      else if (bt_unpair_armed) bt_req = 3;
      else { bt_unpair_armed = true; bt_sure_at = jet_ms(); jet_damage(24, 188, 216, 238); }
    }
    if (detail_app == APP_MUSIC) {
      if (pl_seek_guard) { pl_seek_guard = false; return; }
      auto near = [&](float px, float py, float r) {
        const float ex = x - px, ey = y - py;
        return ex * ex + ey * ey < r * r;
      };
      if (pl_vol_open) {
        if (near(34, 30, 26)) {
          pl_vol_open = false; pl_vol_drag = false; jet_damage_all();
        } else if (near(72, 196, 30) || near(168, 196, 30)) {
          const bool minus = x < 120;
          pl_vol = minus ? (pl_vol >= 5 ? pl_vol - 5 : 0) : (pl_vol <= 95 ? pl_vol + 5 : 100);
          pl_vol_at = jet_ms();
          if (pl_remote) ble_media_send_vol(pl_vol);
          haptics_tick();
          jet_damage(0, 60, 239, 239);
        }
        return;
      }
      if (near(MP_VOL_X, MP_VOL_Y, 26)) {
        pl_vol_open = true; pl_vol_at = jet_ms(); pl_vol_drag = false;
        jet_damage_all();
        return;
      }
      if (near(MP_PLAY_X, MP_PLAY_Y, 34)) {
        music_play = !music_play;
        if (pl_remote) ble_media_send("media_play_pause");
        jet_damage(84, 156, 156, 210);
      } else if (near(120 - MP_SIDE_DX, MP_PLAY_Y, 32)) {
        if (pl_remote) ble_media_send("media_prev");
        else { pl_goto(pl_track - 1); jet_damage_all(); }
      } else if (near(120 + MP_SIDE_DX, MP_PLAY_Y, 32)) {
        if (pl_remote) ble_media_send("media_next");
        else { pl_goto(pl_track + 1); jet_damage_all(); }
      }
    }
  }
}
static void about_update(float dt) {
  const AboutData &d = about_data();
  const bool detail = about_detail >= 0;

  // акселерометр — плавно пружиной
  about_msx.target = d.ax;
  about_msy.target = d.ay;
  const float mbx = about_msx.x, mby = about_msy.x;
  jet_spring_run(about_msx, jet_spring(0.42f, 0.86f), dt);
  jet_spring_run(about_msy, jet_spring(0.42f, 0.86f), dt);
  const bool motion_moved = fabsf(about_msx.x - mbx) > 0.001f || fabsf(about_msy.x - mby) > 0.001f;

  bool do_back = false;
  if (jet_finger.tap) {
    const float x = jet_finger.x, y = jet_finger.y;
    if ((x - 34) * (x - 34) + (y - 30) * (y - 30) < 26 * 26) do_back = true;
  }
  const bool back_edge = about_detail >= 0 && jet_finger.released && jet_finger.dragging &&
                         jet_finger.edge == JET_EDGE_LEFT && jet_finger.x > jet_finger.x0 + 55;

  if (detail) {
    if (about_detail == 2 && jet_finger.tap && jet_finger.y > 194 && jet_finger.y < 230) {
      const int i = (int)((jet_finger.x - 18) / 52);
      static const uint16_t CHG[] = {100, 200, 300, 400};
      if (i >= 0 && i < 4) {
        charge_ma = CHG[i];
        if (!jet_set_charge_current_ma(charge_ma)) charge_ma = jet_charge_current_ma();
        save_ui();
        haptics_click();
        jet_damage(16, 194, 224, 238);
      }
    }
    if (about_detail == 3 && motion_moved) jet_damage(44, 104, 200, 226);
    if (about_version() != about_seen_ver) {
      about_seen_ver = about_version();
      jet_damage_all();
    }
    if (do_back || back_edge) {
      about_detail = -1;
      haptics_bump();
      jet_damage_all();
    }
    return;
  }

  const float maxs = about_max_scroll();
  if (jet_finger.dragging && !jet_finger.horiz && jet_finger.down && jet_finger.y0 > AB_TOP - 6) {
    if (!about_drag) {
      about_drag = true;
      about_last_y = jet_finger.y;
      about_last_scroll = about_scroll;
      about_s.v = 0;
    }
    const float dd = jet_finger.y - about_last_y;
    about_last_y = jet_finger.y;
    const float before = about_s.x;
    about_s.x -= dd;
    if (about_s.x < 0) about_s.x = -jet_rubber(-about_s.x);
    else if (about_s.x > maxs) about_s.x = maxs + jet_rubber(about_s.x - maxs);
    if ((before >= 0 && about_s.x < 0) || (before <= maxs && about_s.x > maxs)) haptics_bump();
    about_s.target = about_s.x;
    about_scroll = about_s.x;
  } else {
    if (about_drag && jet_finger.released) {
      about_drag = false;
      float v = -jet_finger.vy;
      if (fabsf(v) < 40) v = 0;
      about_s.v = v;
      float target = about_scroll + v * 0.16f;
      target = target < 0 ? 0 : target > maxs ? maxs : target;
      about_s.target = target;
    }
    if (!about_drag) {
      jet_spring_run(about_s, jet_spring(0.36f, 0.92f), dt);
      about_scroll = about_s.x;
    }
  }
  if (fabsf(about_scroll - about_last_scroll) > 0.05f) {
    jet_damage(0, (int)AB_TOP, JET_W - 1, (int)AB_BOTTOM);
    about_last_scroll = about_scroll;
  }

  if (motion_moved) {
    const float y = AB_TOP + 3 * AB_STEP - about_scroll;
    if (y + AB_CARD_H > AB_TOP && y < AB_BOTTOM) jet_damage(0, (int)y, JET_W - 1, (int)(y + AB_CARD_H));
  }
  if (about_version() != about_seen_ver) {
    about_seen_ver = about_version();
    jet_damage(0, (int)AB_TOP, JET_W - 1, (int)AB_BOTTOM);
  }
  if (about_motion_version() != about_seen_mver) about_seen_mver = about_motion_version();

  if (do_back) {
    ui_back();
    return;
  }
  if (jet_finger.tap) {
    const float y = jet_finger.y;
    if (y > AB_TOP && y < AB_BOTTOM) {
      const int k = (int)((y - AB_TOP + about_scroll) / AB_STEP);
      if (k >= 0 && k < about_n) {
        about_detail = k;
        haptics_click();
        jet_damage_all();
      }
    }
  }
}
static void wave_wake_tick() {
  if (!wave_wake_on || jet_display_is_on()) {
    wave_init = false;
    wave_motion_at = wave_pose_at = 0;
    return;
  }
  const uint32_t now = jet_ms();
  if (now - wave_last < 40) return;  // 25 Гц опроса только при погашенном экране
  wave_last = now;
  float ax, ay, az;
  if (!steps_accel(ax, ay, az)) return;
  const float m = sqrtf(ax * ax + ay * ay + az * az);
  if (!wave_init) {
    wave_init = true;
    wave_g = m;
    return;
  }
  const float d = m - wave_g;
  wave_g += d * 0.05f;
  // 1) динамика взмаха, 2) после него экран в положении «перед лицом»:
  // верх часов поднят (ay > 0.35), плоскость не лежит на столе (az < 0.55).
  if (fabsf(d) > 0.28f) {
    wave_motion_at = now;
    wave_pose_at = 0;
  }
  const bool face_pose = ay > 0.35f && az < 0.55f && az > -0.80f;
  if (wave_motion_at && now - wave_motion_at < 1200 && face_pose) {
    if (!wave_pose_at) wave_pose_at = now;
    if (now - wave_pose_at > 150) {
      wave_wake_req = true;
      wave_motion_at = wave_pose_at = 0;
      wave_init = false;
      JET_LOG("wake: wave gesture\n");
    }
  } else {
    wave_pose_at = 0;
  }
  if (wave_motion_at && now - wave_motion_at > 1500) wave_motion_at = 0;
}

static void face_badge_sync() {
  facebat::Input in;
  in.pct = battery_pct;
  in.known = battery_ok_ms != 0 && (uint32_t)(jet_ms() - battery_ok_ms) < 10000;
  in.usb = battery_usb;
  in.charging = battery_charging;
  in.power_save = power_save_on;
  facebat::Rect r[2];
  const bool visible = screen == SC_FACE && !dock_active && jet_display_is_on();
  const int n = face_badge.update(in, charge_active, visible, r);
  for (int i = 0; i < n; i++) jet_damage(r[i].x0, r[i].y0, r[i].x1, r[i].y1);
}

// Плавные переходы значка и болта.  Тик не должен опережать последний кадр
// зарядной анимации: иначе болт начнёт проявляться ещё до первого кадра
// постоянного циферблата и стыковка «пиксель в пиксель» сломается.
static void face_badge_tick(float dt) {
  if (face_badge_dirty) {
    face_badge_dirty = false;
    face_badge_sync();
  }
  if (charge_active || dock_active || screen != SC_FACE || !jet_display_is_on()) return;
  facebat::Rect r[2];
  if (face_badge.tick(dt, r))
    jet_damage(r[0].x0, r[0].y0, r[0].x1, r[0].y1);
}

static void battery_poll() {
// батарея
const uint32_t batt_period = jet_display_is_on() ? 250 : 1000;
if (jet_ms() - battery_at > batt_period) {
  battery_at = jet_ms();
  const bool boot_poll = battery_boot_poll;
  bool left_dock = false;
  const JetBattery b = jet_battery_now();
  const uint8_t old_pct = battery_pct;
  const bool old_usb = battery_usb;
  const bool old_charging = battery_charging;
  const bool old_known = battery_ok_ms != 0 && (uint32_t)(jet_ms() - battery_ok_ms) < 10000;
  const bool was_charging = battery_charging;
  battery_charging = b.ok && b.charging;
  battery_usb = b.ok && b.usb;
  battery_ma = jet_charge_current_ma();
  // Нет батареи: present=0 или 0% при внешнем питании и почти нулевом BAT.
  const bool batt_absent = !b.present || (b.percent == 0 && b.mv < 1500);
  const bool dock_now = b.ok && b.usb && batt_absent && !dock_ignore;
  if (dock_now && !dock_active) {
    dock_active = true;
    dock_t = 0;
    dock_anim_t = 0;
    dock_card = 0;
    screen = SC_FACE;
    detail_app = -1;
    trans_active = false;
    face_clear_needed = true;
    swallow_touch = true;
    last_activity = jet_ms();
    if (!jet_display_is_on()) {
      apply_deep_fallback();
      jet_display_on(true);
    }
    jet_damage_all();
    JET_LOG("dock: battery absent, external power -> dock mode\n");
  } else if (!dock_now && dock_active) {
    dock_active = false;
    left_dock = true;
    face_clear_needed = true;
    jet_damage_all();
    JET_LOG("dock: exit\n");
  }
  if (battery_boot_poll) {
    usb_prev = battery_usb;
    battery_boot_poll = false;
  }
  if (b.ok && b.percent >= 0) {
    battery_pct = (uint8_t)b.percent;
    battery_ok_ms = jet_ms();
  }
  // старт по VBUS, а не по charging: при 100% charging==false, но анимация нужна
  if (!charge_dbg && battery_usb && b.present && !dock_active && !usb_prev) {
    if (face_carousel) face_carousel_cancel();
    charge_active = true;
    charge_pct = battery_pct;
    face_badge.anim_started();
    charge_t = 0;
    ma_disp = 0;
    screen = SC_FACE;
    detail_app = -1;
    trans_active = false;
    face_clear_needed = true;
    last_activity = jet_ms();
    if (!jet_display_is_on()) {
      apply_deep_fallback();
      jet_display_on(true);
    }
    jet_damage_all();
    JET_LOG("battery: charge fx start\n");
  }
  // выдернули кабель — не обрывать, а быстро доиграть хвост
  if (!charge_dbg && !battery_usb && usb_prev && charge_active) {
    charge_t = fmaxf(charge_t, charge_fx_shrink_start(charge_pct));
  }
  usb_prev = battery_usb;
  // переход из зарядки в работу — фиксируем момент снятия с зарядки
  if (was_charging && !battery_charging) {
    charge_end_at = time(nullptr);
    batt_unplug_pct = battery_pct;
    ui_prefs.putULong64("chgend", (uint64_t)charge_end_at);
    ui_prefs.putUChar("chgp", batt_unplug_pct);
    JET_LOG("battery: unplugged at %lu (%u%%),\n", (unsigned long)charge_end_at, batt_unplug_pct);
  }
  // история заряда раз в минуту
  if (jet_ms() - batt_hist_at > 60000) {
    batt_hist_at = jet_ms();
    if (batt_hist_n < BATT_HIST) batt_hist[batt_hist_n++] = battery_pct;
    else { memmove(batt_hist, batt_hist + 1, (BATT_HIST - 1) * sizeof(float)); batt_hist[BATT_HIST - 1] = battery_pct; }
  }
  face_badge_sync();
  if (boot_poll || left_dock) face_badge.snap();
  const bool new_known = battery_ok_ms != 0 && (uint32_t)(jet_ms() - battery_ok_ms) < 10000;
  if ((battery_pct != old_pct || battery_usb != old_usb || battery_charging != old_charging ||
       new_known != old_known) &&
      (face_index > 0 || face_carousel) && screen == SC_FACE &&
      jet_display_is_on() && !charge_active) {
    jet_damage_all();
  }
}
}

static void update(float dt) {
  if (face_carousel && (screen != SC_FACE || charge_active || !jet_display_is_on())) face_carousel_cancel();
  if (splash_active) {
    if (jet_ms() >= splash_until) {
      splash_active = false;
      screen = SC_FACE;
      detail_app = -1;
      face_clear_needed = true;
      last_activity = jet_ms();
      jet_damage_all();
      JET_LOG("splash: end\n");
    }
    return;
  }
  // Будильник: планировщик и редактор/звонок живут в alarm_app.  Вызываем
  // каждый кадр (в том числе при погашенном экране), чтобы не пропустить
  // срабатывание и обработать касание к колёсам.
  {
    const bool was_modal = alarm_modal();
    alarmui::Input in;
    in.touch.down = jet_finger.down;
    in.touch.pressed = jet_finger.pressed;
    in.touch.released = jet_finger.released;
    in.touch.x = jet_finger.x;
    in.touch.y = jet_finger.y;
    in.tap = jet_finger.tap;
    in.dt = dt;
    alarm_loop(in);
    // If the ring/toast started over the alarm editor, returning to the editor
    // is better than leaving the detail screen with a closed alarm page.
    if (!alarm_modal() && was_modal && screen == SC_DETAIL && detail_app == APP_ALARM) alarm_open();
    if (was_modal || alarm_modal()) last_activity = jet_ms();
    if (alarm_ringing() && !jet_display_is_on()) {
      apply_deep_fallback();
      jet_display_on(true);
    }
    if (alarm_modal()) return;
  }
  // Сброс таймера «сотрясения» на пробуждении и при возврате на циферблат:
  // иначе после выключенного экрана >60 с анимация выскакивает сразу.
  {
    const bool don = jet_display_is_on();
    if (don && !last_display_on) {
      last_scramble = jet_ms();
      clock_scramble = false;
      scramble_swallow_touch = false;
    }
    last_display_on = don;
    if (screen == SC_FACE && last_face_screen != SC_FACE) {
      last_scramble = jet_ms();
      clock_scramble = false;
      scramble_swallow_touch = false;
      // Возврат на циферблат — сразу в актуальную позу, без перехода из
      // состояния, которое было до ухода с экрана.
      if (!charge_active) { face_badge_sync(); face_badge.snap(); }
    }
    last_face_screen = screen;
  }
  face_badge_tick(dt);
  if (charge_active) {
    if (!charge_dbg) charge_t += dt;
    last_activity = jet_ms();
    const float total = charge_fx_layout(0, charge_pct).total;
    if (jet_finger.tap) charge_t = fmaxf(charge_t, charge_fx_shrink_start(charge_pct));
    if (charge_t >= total) {
      charge_active = false;
      face_badge.anim_finished();
      face_clear_needed = true;
      jet_damage_all();
    } else {
      jet_damage_all();
    }
    // анимация не блокирует update: шаги/BLE/жесты продолжают жить
    ma_disp += (battery_ma - ma_disp) * fminf(1.0f, dt * 8.0f);
  }
  if (wave_wake_req) {
    wave_wake_req = false;
    if (!jet_display_is_on()) {
      apply_deep_fallback();
      jet_display_on(true);
      last_activity = jet_ms();
      swallow_touch = true;
      face_clear_needed = true;
      jet_damage_all();
      JET_LOG("display: wake on wave\n");
    }
  }
  if (jet_finger.pressed) back_used = false;
  // уведомления из BLE-задачи: очередь разбираем здесь, в задаче кадров
  bool notif_wake = false;
  if (notif_q) {
    NotifMsg m;
    while (xQueueReceive(notif_q, &m, 0) == pdTRUE) {
      notif_push(m);
      notif_wake = true;
    }
  }
  if (notif_wake) {
    if (face_carousel) face_carousel_cancel();
    if (!jet_display_is_on()) {
      apply_deep_fallback();
      if (!jet_display_is_on()) jet_display_on(true);
      swallow_touch = true;
      JET_LOG("display: wake on notification\n");
    } else {
      apply_deep_fallback();
    }
    last_activity = jet_ms();
    jet_damage_all();
  }
  if (notif_full_active) {
    last_activity = jet_ms();
    if (jet_finger.tap) {
      notif_full_active = false;
      swallow_touch = false;
      open_notifications();
      return;
    }
    if (jet_ms() - notif_full_at > 9000) {
      notif_full_active = false;
      swallow_touch = false;
      jet_damage_all();
    } else {
      jet_damage_all();
      return;
    }
  }
  tmr_tick(dt);
  {
    static uint32_t art_seen;
    if (art_version() != art_seen) {
      art_seen = art_version();
      if (jet_display_is_on()) jet_damage_all();
    }
  }
  if (tmr_finished) {
    if (!jet_display_is_on()) {
      apply_deep_fallback();
      jet_display_on(true);
      JET_LOG("display: wake on timer\n");
    }
    last_activity = jet_ms();
    if (!tmr_done_static) jet_damage_all();
    tmr_anim += dt;
    tmr_beat *= expf(-dt * 3.2f);
    const float sweep = tmr_anim * 1.1f;
    for (int p = 0; p < 2; p++) {
      const float sw = p == 0 ? sweep : tmr_sweep_prev;
      const int sx = (int)(120 + sinf(sw) * 108), sy = (int)(120 - cosf(sw) * 108);
      jet_damage(sx - 38, sy - 38, sx + 38, sy + 38);
    }
    tmr_sweep_prev = sweep;
    if (jet_ms() - tmr_pulse_at > 1200) {
      tmr_pulse_at = jet_ms();
      tmr_beat = 1;
      haptics_timer_remind();
    }
    if (jet_finger.tap && jet_finger.y > 150 && jet_finger.y < 198 && jet_finger.x > 50 && jet_finger.x < 190) {
      tmr_finished = false;
      tmr_left = tmr_dur;
      tmr_done_static = false;
      jet_damage_all();
    }
    return;
  }
  battery_poll();
  if (dock_active) {
    if (!jet_display_is_on()) jet_display_on(true);
    last_activity = jet_ms();
    dock_anim_t += dt;
    if (dock_slide_t < 1.0f) dock_slide_t += dt;
    const int total = dock_cards();
    if (dock_card >= total) dock_card = 0;
    static bool dock_swipe;
    if (jet_finger.pressed) dock_swipe = false;
    if (jet_finger.dragging && jet_finger.horiz) dock_swipe = true;
    if (jet_finger.released && dock_swipe) {
      const float dx = jet_finger.x - jet_finger.x0;
      if (fabsf(dx) > 42) {
        dock_switch(dx < 0 ? 1 : -1);
        haptics_tick();
      }
      dock_swipe = false;
    }
    dock_t += dt;
    if (dock_t >= (float)dock_period) {
      dock_switch(1);
    }
    jet_damage_all();
    return;
  }
  const bool disp_on = jet_display_is_on();
  if (disp_on && !display_was_on) {
    face_clear_needed = true;
    // Пробуждение — это активность. Ставим метку до проверки таймаута ниже:
    // иначе первый же кадр после jet_display_on(true) может увидеть старое
    // last_activity и мгновенно погасить экран обратно.
    last_activity = jet_ms();
    // Панель выходила из sleep: в её GRAM мог остаться старый кадр, а
    // приложение — успеть смениться. Полный кадр обязателен.
    jet_damage_all();
    if (!charge_active) { face_badge_sync(); face_badge.snap(); }
    app_services_resume();
  }
  display_was_on = disp_on;
  const bool boot = jet_boot_pressed();
  const bool power = jet_power_pressed();
  const bool boot_down = jet_boot_down();
  if (power) {
    last_activity = jet_ms();
    if (!disp_on) {
      apply_deep_fallback();
      jet_display_on(true);
      swallow_touch = true;
      jet_damage_all();
      JET_LOG("display: wake on power key\n");
      return;
    }
    if (screen != SC_FACE && !trans_active) {
      haptics_click();
      ui_back();
      return;
    }
  }
  if (boot) {
    boot_held = true;
    boot_long_done = false;
    boot_hold_at = jet_ms();
    boot_woke = false;
    last_activity = jet_ms();
  }
  if (!disp_on) {
    if (boot || (!wave_wake_on && jet_touch_present())) {
      apply_deep_fallback();
      jet_display_on(true);
      last_activity = jet_ms();
      swallow_touch = true;
      if (boot) boot_woke = true;
      jet_damage_all();
      JET_LOG("display: wake\n");
    }
    if (!boot_down) boot_held = false;
    return;
  }
  // Боковая кнопка: короткое нажатие — назад, удержание — на циферблат.
  if (boot_held && boot_down && !boot_long_done && jet_ms() - boot_hold_at > 900) {
    boot_long_done = true;
    if (screen != SC_FACE) {
      haptics_bump();
      go_back_to(SC_FACE);
    }
  }
  if (boot_held && !boot_down) {
    const bool was_wake = boot_woke;
    boot_held = false;
    boot_woke = false;
    if (!was_wake && !boot_long_done) {
      if (screen != SC_FACE) {
        haptics_click();
        ui_back();
      }
    }
    return;  // отпускание боковой кнопки не должно попадать в тач
  }
  if (swallow_touch) {
    if (!jet_touch_present()) {
      swallow_touch = false;
      return;  // отпускание касания, которым разбудили, не должно стать кликом
    }
    return;
  }
  if (jet_finger.down || jet_finger.pressed) last_activity = jet_ms();
  if (jet_finger.tap) haptics_click();
  if (screen == SC_FLASHLIGHT) last_activity = jet_ms();
  if (disp_timeout_s && (int32_t)(jet_ms() - last_activity) > (int32_t)disp_timeout_s * 1000) {
    note_display_off();
    display_was_on = false;
    // Сначала гасим экран и снимаем нагрузку с кадровой задачи, потом
    // выключаем GNSS/микрофон/Wi-Fi: иначе I2C-запись рельсов может
    // не успеть из-за полной перерисовки GPS-циферблата.
    jet_display_on(false);
    app_services_suspend();
    JET_LOG("display: off after %u s\n", (unsigned)disp_timeout_s);
    return;
  }

  // баннер уведомления: выезд, удержание, автоскрытие
  if (banner_on) {
    if (banner_t < 0.3f || banner_t > 5.9f) jet_damage(0, 0, JET_W - 1, 92);
    banner_t += dt;
    if (banner_t > 6.4f) {
      banner_on = false;
      jet_damage(0, 0, JET_W - 1, 92);
    }
    if (banner_on && jet_finger.tap && !face_carousel) {
      const float y = banner_y();
      if (jet_finger.y >= y && jet_finger.y <= y + 68 && jet_finger.x >= 10 && jet_finger.x <= 230) {
        open_notifications();
        return;
      }
    }
  }

  clock_update();
  if (force_full) jet_damage_all();
  roll_set(fresh_clock);
  if (roll_anim) {
    roll_t += dt / 0.26f;
    if (roll_t >= 1) roll_t = 1, roll_anim = false;
  }


  if (trans_active) {
    trans_t += dt;
    const float p = jet_ease_in_out(trans_t >= TRANS_DUR ? 1.0f : trans_t / TRANS_DUR);
    if (trans_horizontal || trans_exit_right) {
      jet_damage_all();
    } else {
    const float dy = trans_dy(trans_from, trans_to, p);
    if (slide_from_bottom(trans_from, trans_to)) {
      const int y0 = dy < 0 ? 0 : (int)dy;
      jet_damage(0, y0, JET_W - 1, JET_H - 1);
    } else {
      const int y1 = (int)(dy + JET_H);
      jet_damage(0, 0, JET_W - 1, y1 > JET_H - 1 ? JET_H - 1 : y1);
    }
    }
    if (trans_t >= TRANS_DUR) {
      screen = trans_to;
      trans_active = false;
      trans_horizontal = false;
      trans_exit_right = false;
      trans_t = TRANS_DUR;
      if (screen == SC_FACE) cap_ok = false;
      jet_damage_all();
    }
    return;
  }

  // Интерактивный свайп назад: карточка следует за пальцем, отпускание
  // либо возвращает её, либо доводит уход.
  if (!swipe_back && !trans_active && jet_finger.down && !back_used &&
      jet_finger.dragging && jet_finger.horiz &&
      (jet_finger.edge == JET_EDGE_LEFT || (jet_finger.x0 < 48 && jet_finger.y0 > 42 && jet_finger.y0 < JET_H - 38)) &&
      jet_finger.x > jet_finger.x0 + 4) {
    int target = -1, saved = -1;
    if (screen == SC_ABOUT && about_detail >= 0) {
      target = SC_ABOUT;  // из детали карточки — назад в сетку About
      saved = about_detail;
    } else {
      target = back_screen_target();
    }
    if (target >= 0) {
      if (!trans_snap) trans_snap = (uint16_t *)heap_caps_malloc((size_t)JET_W * JET_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (trans_snap) {
        jet_snapshot(trans_snap);
        swipe_back = true;
        swipe_close = false;
        swipe_commit = false;
        swipe_target = target;
        swipe_saved_detail = saved;
        if (saved >= 0) about_detail = -1;
        swipe_x0 = jet_finger.x0;
        swipe_x = jet_finger.x - swipe_x0;
        if (swipe_x < 0) swipe_x = 0;
        if (swipe_x > JET_W) swipe_x = JET_W;
        back_used = true;
        jet_damage_all();
        return;
      }
    }
  }
  if (swipe_back) {
    if (!swipe_close) {
      if (jet_finger.down || jet_finger.pressed) {
        float x = jet_finger.x - swipe_x0;
        if (x < 0) x = 0;
        if (x > JET_W) x = JET_W;
        swipe_x = x;
        jet_damage_all();
        return;
      }
      if (jet_finger.released) {
        swipe_close = true;
        swipe_commit = swipe_x > JET_W * 0.20f || fabsf(jet_finger.vx) > 320;
      }
      jet_damage_all();
      return;
    }
    const float speed = JET_W / 0.14f;
    swipe_x += (swipe_commit ? speed : -speed) * dt;
    if (swipe_x >= JET_W) {
      if (screen == SC_FLASHLIGHT && swipe_target != SC_FLASHLIGHT) flashlight_leave();
      if (screen == SC_DETAIL && swipe_target != SC_DETAIL && wifi_app_state() != WIFI_APP_OFF) wifi_app_leave();
      if (swipe_target != screen) screen = swipe_target;
      swipe_back = false;
      swipe_close = false;
      swipe_saved_detail = -1;
      trans_active = false;
      jet_damage_all();
      return;
    }
    if (swipe_x <= 0) {
      swipe_x = 0;
      swipe_back = false;
      swipe_close = false;
      if (swipe_saved_detail >= 0) about_detail = swipe_saved_detail;
      swipe_saved_detail = -1;
      jet_damage_all();
      return;
    }
    jet_damage_all();
    return;
  }

  about_set_active(screen == SC_ABOUT || (trans_active && trans_to == SC_ABOUT));
  switch (screen) {
    case SC_FACE: face_update(dt); break;
    case SC_LIST: list_update(dt); break;
    case SC_DETAIL: detail_update(dt); break;
    case SC_ABOUT: about_update(dt); break;
  }
}

// ============================================================================
//  Запуск
// ============================================================================
static void time_init() {
  setenv("TZ", "MSK-3", 1);
  tzset();
  int y, mo, d, h, mi, s;
  if (jet_rtc_now(y, mo, d, h, mi, s)) {
    struct tm t = {};
    t.tm_year = y - 1900, t.tm_mon = mo - 1, t.tm_mday = d;
    t.tm_hour = h, t.tm_min = mi, t.tm_sec = s;
    const time_t tt = mktime(&t);
    if (tt > 1600000000) {
      struct timeval tv = {tt, 0};
      settimeofday(&tv, nullptr);
      JET_LOG("rtc: PCF8563 %04d-%02d-%02d %02d:%02d:%02d\n", y, mo, d, h, mi, s);
      return;
    }
  }
  // времени нет — ставим момент сборки
  static const char *mons = "JanFebMarAprMayJunJulAugSepOctNovDec";
  char mon[4];
  int day, year, hh, mm, ss;
  if (sscanf(__DATE__, "%3s %d %d", mon, &day, &year) == 3 && sscanf(__TIME__, "%d:%d:%d", &hh, &mm, &ss) == 3) {
    struct tm t = {};
    t.tm_year = year - 1900;
    t.tm_mon = (int)(strstr(mons, mon) - mons) / 3;
    t.tm_mday = day, t.tm_hour = hh, t.tm_min = mm, t.tm_sec = ss;
    const time_t tt = mktime(&t);
    struct timeval tv = {tt, 0};
    settimeofday(&tv, nullptr);
  }
  JET_LOG("rtc: PCF8563 not found, clock = build time\n");
}

void setup() {
  Serial.begin(115200);
  // Не блокировать кадры, если порт никто не читает: логи — по остаточному принципу.
  Serial.setTxTimeoutMs(0);
  delay(150);
  Serial.println("\nJetWatch fast UI (hw-refactor)");
  ui_prefs.begin("ui", false);
  bright = ui_prefs.getUChar("bright", 255);
  disp_timeout_s = ui_prefs.getUShort("timeout", 30);
  sound_on = ui_prefs.getBool("sound", true);
  vibro_on = ui_prefs.getBool("vib", true);
  sw_steps_on = ui_prefs.getBool("swstep", false);
  wave_wake_on = ui_prefs.getBool("wave", false);
  scramble_on = ui_prefs.getBool("scramble", true);
  dock_ignore = ui_prefs.getBool("dockign", false);
  if (ui_prefs.getUChar("dockv", 0) < 1) {
    // одноразовая миграция: в старых сборках переключатель строк настроек
    // мог случайно включить «игнорировать док».
    dock_ignore = false;
    ui_prefs.putBool("dockign", false);
    ui_prefs.putUChar("dockv", 1);
  }
  dock_period = ui_prefs.getUChar("dockper", 10);
  power_save_on = ui_prefs.getBool("psave", false);
  face_index = ui_prefs.getUChar("face", 0);
  if (face_index > facealt::COUNT) face_index = 0;
  face_preview = face_index;
  if (dock_period != 5 && dock_period != 10 && dock_period != 15) dock_period = 10;
  charge_ma = ui_prefs.getUShort("chg", 200);
  charge_end_at = (time_t)ui_prefs.getULong64("chgend", 0);
  batt_unplug_pct = ui_prefs.getUChar("chgp", 0);
  if (charge_ma != 100 && charge_ma != 200 && charge_ma != 300 && charge_ma != 400) charge_ma = 200;
  for (int i = 0; i < 4; i++) if (TIMEOUTS[i] == disp_timeout_s) timeout_idx = i;
  roll_init();
  scroll_s.x = 0, scroll_s.target = 0, scroll_s.v = 0;
  if (!jet_begin(update, draw, JetConfig{(uint8_t)bright, true})) {
    Serial.println("jet_begin failed");
  }
  jet_power_save(power_save_on);
  JET_LOG("psram: allocator %s\n", jet::mem::self_test() ? "ok" : "FAIL");
  // Никогда не оставляем на PMU ток выше 400 мА; если в регистре больше — сбрасываем на 200.
  if (jet_charge_current_ma() > 400) charge_ma = 200;
  if (!jet_set_charge_current_ma(charge_ma)) {
    charge_ma = jet_charge_current_ma();
    if (charge_ma > 400) { charge_ma = 200; jet_set_charge_current_ma(charge_ma); }
  }
  JET_LOG("pmu: charge current %u mA\n", (unsigned)charge_ma);
  time_init();
  steps_begin();
  steps_sw_enabled(sw_steps_on);
  about_begin();
  alarm_set_ui_hooks(alarm_wake_cb, alarm_leave_cb);
  alarm_begin();
  haptics_begin();
  ir_begin();
  wifi_app_begin();
  haptics_enabled(vibro_on);
  JET_LOG("haptics: enabled %d\n", vibro_on ? 1 : 0);
  // Заставка: показать 5 секунд, в начале — вибрация 1 секунда.
  {
    uint32_t free_kb = 0;
    bool fs_ok = false;
    if (FFat.begin(true, "/ffat", 10, "ffat")) {
      const uint64_t total = FFat.totalBytes();
      const uint64_t used = FFat.usedBytes();
      free_kb = (uint32_t)((total - used) / 1024);
      fs_ok = true;
      FFat.end();
    }
    if (fs_ok) snprintf(splash_flash_str, sizeof(splash_flash_str), "постоянная память: %u КБ свободно", (unsigned)free_kb);
    else snprintf(splash_flash_str, sizeof(splash_flash_str), "постоянная память: —");
    splash_until = jet_ms() + 5000;
    haptics_splash();
  }
  clock_update();
  memcpy(clock_str, fresh_clock, 5);
  memcpy(clock_old, fresh_clock, 5);
  date_str[0] = 0;
  clock_update();
  jet_damage_all();
  last_activity = jet_ms();
  batt_hist[0] = battery_pct;
  batt_hist_n = 1;
  batt_hist_at = jet_ms();
  if (!notif_q) {
    auto storage = jet::mem::Block::create(sizeof(NotifMsg) * 8);
    if (storage) {
      notif_q_store = std::move(*storage);
      notif_q = xQueueCreateStatic(8, sizeof(NotifMsg),
                                   static_cast<uint8_t *>(notif_q_store.data()), &notif_q_ctl);
    }
    if (!notif_q) notif_q = xQueueCreate(8, sizeof(NotifMsg));
  }
  ble_set_notify_sink(ui_notify);
  ble_set_media_sink(ui_media_state);
  ble_set_power_save_sink(ui_apply_power_save);
  charge_fx_init();
  noise_fx_init();
  speed_fx_init();
  ble_set_timeout_sink(ui_set_timeout);
  ble_ui_autostart();  // часы видны телефону сразу после загрузки
  JET_LOG("ui: ready, free heap %u, psram %u\n", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());
}

// Команды по USB-порту для проверки без рук.  Префикс '!' — чтобы служебный
// текст после прошивки (скрипт синхронизации времени) не срабатывал как команда:
//   !f — циферблат, !l — список, !s/!t/!m/!d — шаги/секундомер/музыка/настройки,
//   !S — снимок кадра (SHOT 240 240, пиксели RGB565, SHOT END),
//   !+ / !- — яркость, !p — погасить/включить экран, !x — полный кадр каждый тик
static void serial_cmd() {
  static bool armed;
  static bool dbg_mode;
  static char dbg[256];
  static int dbg_n;
  while (Serial.available()) {
    const int c = Serial.read();
    if (dbg_mode) {
      if (c == '\n' || c == '\r') {
        dbg[dbg_n] = 0;
        if (dbg_n) ble_debug_line(dbg);
        dbg_n = 0;
        dbg_mode = false;
      } else if (dbg_n < (int)sizeof(dbg) - 1) {
        dbg[dbg_n++] = (char)c;
      }
      continue;
    }
    if (!armed) {
      armed = c == '!';
      continue;
    }
    armed = false;
    switch (c) {
      case 'j':
        dbg_mode = true;
        dbg_n = 0;
        break;
      case 'f': go(SC_FACE); break;
      case 'l': go(SC_LIST); break;
      case 's': open_app(APP_STEPS); break;
      case 'c': open_app(APP_PHONE); break;
      case 'a':
        open_app(APP_ALARM);
        break;
      case 'A':
        alarm_force_ring();
        jet_damage_all();
        break;
      case 'X':
        alarm_dismiss();
        jet_damage_all();
        break;
      case 'n':
        open_app(APP_NOTIF);
        break;
      case 't': open_app(APP_TIMER); break;
      case 'i':
        about_open();
        break;
      case 'h':
        about_open();
        about_detail = 2;
        jet_damage_all();
        break;
      case 'r':
        open_app(APP_IR);
        break;
      case 'J':
        ir_test_tv();
        break;
      case 'E':
        open_app(APP_IR);
        ir_app_set_tab(1);
        break;
      case 'g':
        open_app(APP_FLASHLIGHT);
        break;
      case 'w':
        open_app(APP_PC);
        break;
      case 'T':
        tm_mode = tm_mode ? 0 : 1;
        tab_s.target = tm_mode;
        jet_damage_all();
        break;
      case 'F':
        tm_mode = 1;
        tmr_left = 0;
        tmr_run = true;
        break;
      case 'Y':
        stopwatch = 0;
        timer_run = false;
        jet_damage_all();
        break;
      case 'e': {
        last_activity = jet_ms();
        if (face_carousel) face_carousel_commit();
        else {
          face_index = (face_index + 1) % (1 + facealt::COUNT);
          face_preview = face_index;
          ui_prefs.putUChar("face", (uint8_t)face_index);
          alt_last_sec = -1;
          alt_last_min = -1;
          last_sec = -1;
          face_clear_needed = true;
          face_badge_sync();
          face_badge.snap();
          jet_damage_all();
        }
        break;
      }
      case 'C':
        last_activity = jet_ms();
        if (face_carousel) face_carousel_cancel();
        else face_carousel_open();
        break;
      case 'K':
        last_activity = jet_ms();
        if (face_carousel && !face_slide_active) face_slide_req = 1;
        break;
      case 'm': open_app(APP_MUSIC); break;
      case 'N': open_app(APP_NOISE); break;
      case 'G': open_app(APP_GPS); break;
      case 'Q': {
        if (charge_dbg) {
          charge_dbg = false;
          charge_active = false;
          face_badge.anim_finished();
          battery_usb = false;
          usb_prev = true;
          face_clear_needed = true;
          jet_damage_all();
          face_badge_sync();
          break;
        }
        charge_dbg = true;
        charge_active = true;
        charge_pct = 80;
        face_badge.anim_started();
        charge_t = 0;
        battery_pct = 80;
        battery_ok_ms = jet_ms();
        battery_ma = 300;
        ma_disp = 300;
        battery_usb = true;
        battery_charging = true;
        usb_prev = true;
        screen = SC_FACE;
        detail_app = -1;
        trans_active = false;
        if (!jet_display_is_on()) jet_display_on(true);
        last_activity = jet_ms();
        face_clear_needed = true;
        char qbuf[12]; int qn = 0;
        while (Serial.available() && qn < (int)sizeof(qbuf) - 1) {
          const int c2 = Serial.peek();
          if (!((c2 >= '0' && c2 <= '9') || c2 == '.')) break;
          qbuf[qn++] = (char)Serial.read();
        }
        qbuf[qn] = 0;
        if (qn) charge_t = atof(qbuf);
        jet_damage_all();
        face_badge_sync();
        break;
      }
      case 'd': open_app(APP_SETTINGS); break;
      case '+':
        bright = bright > 230 ? 255 : bright + 25;
        jet_brightness(bright);
        jet_damage_all();
        break;
      case '-':
        bright = bright < 50 ? 20 : bright - 25;
        jet_brightness(bright);
        jet_damage_all();
        break;
      case 'P':
        jet_power_report();
        alarm_debug_report();
        gps_debug_report();
        JET_LOG("ui: screen=%d detail=%d trans=%d display=%d off_at=%u alarm_visible=%d modal=%d ringing=%d\n",
                screen, detail_app, trans_active ? 1 : 0, jet_display_is_on() ? 1 : 0,
                (unsigned)off_at_ms, alarm_visible() ? 1 : 0, alarm_modal() ? 1 : 0,
                alarm_ringing() ? 1 : 0);
        break;
      case 'p': {
        const bool on = !jet_display_is_on();
        if (!on) {
          note_display_off();
          display_was_on = false;
          jet_display_on(false);
          app_services_suspend();
        } else {
          apply_deep_fallback();
          jet_display_on(true);
        }
        if (on) {
          last_activity = jet_ms();
          swallow_touch = true;
          jet_damage_all();
        }
        break;
      }
      case 'R':
        steps_clear_all();
        break;
      case 'v':
        haptics_click();
        break;
      case 'V':
        haptics_notify();
        break;
      case 'k':
        JET_LOG("steps: today %lu raw %lu\n", (unsigned long)steps_today(), (unsigned long)steps_raw());
        break;
      case 'z':
        sw_steps_on = !sw_steps_on;
        steps_sw_enabled(sw_steps_on);
        save_ui();
        break;
      case 'B':
        steps_dump();
        break;
      case 'O':
        steps_set_accel_legacy(true);
        break;
      case 'o':
        steps_set_accel_legacy(false);
        break;
      case 'u':
        steps_set_aps(true);
        break;
      case 'U':
        steps_set_aps(false);
        break;
      case 'b':
        if (ble_ui_state() == BLE_UI_OFF) ble_ui_pair();
        else ble_ui_cancel();
        JET_LOG("bt state %d\n", ble_ui_state());
        break;
      case 'x':
        force_full = !force_full;
        jet_damage_all();
        JET_LOG("force_full %d\n", force_full);
        break;
      case 'q':
        force_full = false;
        jet_damage_all();
        JET_LOG("force_full 0\n");
        break;
      case 'S': {
        jet_hold = true;
        Serial.setTxTimeoutMs(5000);  // снимку нужен полный буфер, не теряем байты
        delay(60);
        Serial.printf("SHOT %d %d\n", JET_W, JET_H);
        Serial.flush();
        const uint8_t *px = (const uint8_t *)jet_fb();
        size_t left = (size_t)JET_W * JET_H * 2;
        while (left) {
          const size_t n = Serial.write(px, left > 4096 ? 4096 : left);
          Serial.flush();
          if (!n) {
            delay(1);
            continue;
          }
          px += n;
          left -= n;
        }
        Serial.flush();
        Serial.println("SHOT END");
        Serial.setTxTimeoutMs(0);
        jet_hold = false;
        jet_damage_all();
        break;
      }
    }
  }
}

void loop() {
  serial_cmd();
  if (bt_req) {
    const int r = bt_req;
    bt_req = 0;
    if (r == 1) ble_ui_pair();
    else if (r == 2) ble_ui_cancel();
    else ble_ui_unpair();
    jet_damage(0, 64, JET_W - 1, JET_H - 1);
  }
  steps_tick();
  steps_sw_tick();
  gps_power_tick();
  wave_wake_tick();
  about_tick();
  static uint32_t sys_at = 0;
  if (millis() - sys_at >= 5000) {
    sys_at = millis();
    about_cpu_poll();
    const AboutData &d = about_data();
    JET_LOG("sys: heap=%u min=%u ps=%u pmin=%u cpu0=%.1f cpu1=%.1f\n",
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
            (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
            d.load0, d.load1);
  }
  ble_service_tick();
  {
    const int ws = wifi_app_state();
    const bool keep = detail_app == APP_PC &&
                      (screen == SC_DETAIL || (trans_active && trans_to == SC_DETAIL));
    if (ws != WIFI_APP_OFF && ws != WIFI_APP_STOPPING && !keep) wifi_app_leave();
  }
  wifi_app_tick();
  ble_service_poll();
  jet_loop();
}
