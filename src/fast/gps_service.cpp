// gps_service.cpp — UART GPS T-Watch S3 Plus (RX41/TX42) + NMEA RMC/GGA/GSV.
// Plus-платы встречаются с двумя приёмниками: u-blox MIA-M10Q (38400) и
// Quectel LS550G (115200 по умолчанию). На старте пробуем несколько скоростей,
// пока не увидим настоящую NMEA-строку, и дальше держим найденную скорость.
#include "gps_service.h"
#include <Arduino.h>
#include "gfx/jet.h"

static gps::GpsSession s_session;
static bool s_started;
static uint8_t s_off_retries;
static uint32_t s_off_retry_at;
static char s_line[128];
static int s_n;
static int s_sats_used = 0, s_sats_view = 0;
static float s_hdop = 99.f;
static bool s_gga_fix;
static int s_gsv_total;

// GSV приходит по одной группе на созвездие (GP/GL/GA/GB), и в каждом
// сообщении field[3] — число спутников этого созвездия в обзоре. Суммируем
// последние значения по разным talker'ам, иначе на многосистемном приёмнике
// показывается только самое большое созвездие, а не все спутники.
struct GsvTalker { char a, b; uint8_t n; uint32_t at; };
static GsvTalker s_gsv[8];
static int s_gsv_n;

static const uint32_t kBauds[] = {115200, 38400, 9600, 57600, 230400, 460800};
static const int kBaudCount = (int)(sizeof(kBauds) / sizeof(kBauds[0]));
static int s_baud_idx;
static bool s_baud_locked;
static uint32_t s_baud_at;
static uint32_t s_baud_bytes;
static uint32_t s_last_nmea_ms;
static uint32_t s_nmea_lines;
static uint32_t s_rx_bytes;

static bool nmea_ok(const char *line) {
  if (line[0] != '$') return false;
  const char *star = strchr(line, '*');
  if (!star || !star[1] || !star[2]) return false;
  uint8_t sum = 0;
  for (const char *p = line + 1; p < star; p++) sum ^= (uint8_t)*p;
  char hex[3] = {star[1], star[2], 0};
  return (uint8_t)strtol(hex, nullptr, 16) == sum;
}

static void split_fields(char *line, char **out, int max, int &count) {
  count = 0;
  char *p = line;
  while (count < max) {
    out[count++] = p;
    char *comma = strchr(p, ',');
    if (!comma) break;
    *comma = 0;
    p = comma + 1;
  }
}

// true — строка распознана как NMEA, по которой можно считать, что UART
// работает на правильной скорости.
static bool handle_line(char *line) {
  if (!nmea_ok(line)) return false;
  char *star = strchr(line, '*');
  if (star) *star = 0;
  char *f[24]; int n = 0;
  split_fields(line, f, 24, n);
  if (n < 1 || strlen(f[0]) < 6) return false;
  const char *type = f[0] + 3;  // skip $GN/$GP/$GL/$GA
  bool recognized = false;
  if (!strcmp(type, "GGA") && n > 9) {
    recognized = true;
    s_sats_used = atoi(f[7]);
    s_hdop = atof(f[8]);
    s_gga_fix = atoi(f[6]) > 0;
    s_sats_view = s_gsv_total > s_sats_used ? s_gsv_total : s_sats_used;
  } else if (!strcmp(type, "GSV") && n > 3) {
    recognized = true;
    const char ta = f[0][1], tb = f[0][2];
    const uint8_t in_view = (uint8_t)atoi(f[3]);
    const uint32_t now = millis();
    int slot = -1;
    for (int i = 0; i < s_gsv_n; i++)
      if (s_gsv[i].a == ta && s_gsv[i].b == tb) { slot = i; break; }
    if (slot < 0 && s_gsv_n < (int)(sizeof(s_gsv) / sizeof(s_gsv[0]))) {
      slot = s_gsv_n++;
      s_gsv[slot].a = ta; s_gsv[slot].b = tb;
    }
    if (slot >= 0) { s_gsv[slot].n = in_view; s_gsv[slot].at = now; }
    int sum = 0;
    for (int i = 0; i < s_gsv_n; i++) {
      if ((uint32_t)(now - s_gsv[i].at) < 6000) sum += s_gsv[i].n;
    }
    s_gsv_total = sum;
    s_sats_view = s_gsv_total > s_sats_used ? s_gsv_total : s_sats_used;
  } else if (!strcmp(type, "RMC") && n > 9) {
    recognized = true;
    const bool fix = f[2][0] == 'A' && s_gga_fix;
    const float knots = atof(f[7]);
    gps::Epoch e;
    e.ms = millis();
    e.fix = fix;
    e.sats_used = (uint8_t)s_sats_used;
    e.sats_view = (uint8_t)s_sats_view;
    e.hdop = s_hdop;
    e.speed_kmh = knots * 1.852f;
    s_session.on_epoch(e);
    // Не обнуляем число видимых спутников, пока нет фикса: GSV уже может
    // показывать, например, 15 спутников, а холодный старт ещё идёт.
  } else if (!strcmp(type, "GSA") || !strcmp(type, "GLL") ||
             !strcmp(type, "VTG") || !strcmp(type, "TXT")) {
    recognized = true;  // достаточно для определения скорости UART
  }
  return recognized;
}

static void serial_open(uint32_t baud) {
  Serial1.end();
  Serial1.setRxBufferSize(2048);  // до begin(); иначе длинные пакеты NMEA теряются
  Serial1.begin(baud, SERIAL_8N1, 41, 42);
}

void gps_app_start() {
  if (s_started) return;
  s_started = true;
  s_off_retries = 0;
  s_n = 0;
  s_sats_used = s_sats_view = 0;
  s_hdop = 99.f;
  s_gga_fix = false;
  s_gsv_total = 0;
  s_gsv_n = 0;
  jet_gps_power(true);
  delay(150);  // приёмнику нужно время подняться после включения рельсов
  s_baud_idx = 0;
  s_baud_locked = false;
  s_baud_at = millis();
  s_baud_bytes = 0;
  s_last_nmea_ms = 0;
  s_nmea_lines = 0;
  s_rx_bytes = 0;
  serial_open(kBauds[s_baud_idx]);
  s_session.enter(millis());
  JET_LOG("gps: UART started, probing %lu baud\n", (unsigned long)kBauds[s_baud_idx]);
}

void gps_app_stop() {
  if (!s_started) return;
  s_started = false;
  s_baud_locked = false;
  s_session.leave();
  Serial1.end();
  // Пока GNSS-рейка выключена, линии UART не должны подпитывать модуль
  // через свои защитные диоды. Отпускаем их в open-drain/вход.
  pinMode(41, OPEN_DRAIN);
  pinMode(42, OPEN_DRAIN);
  if (!jet_gps_power(false)) {
    // Полная перерисовка GPS-циферблата может вытеснить loop() так, что
    // I2C-запись не успеет. Добиваем рельсы из loop(), когда экран уже
    // погашен/приложение закрыто.
    s_off_retries = 4;
    s_off_retry_at = millis() + 100;
  }
  JET_LOG("gps: UART stopped, rails off\n");
}

void gps_power_tick() {
  if (!s_off_retries) return;
  if ((int32_t)(millis() - s_off_retry_at) < 0) return;
  if (jet_gps_power(false)) {
    s_off_retries = 0;
    return;
  }
  if (--s_off_retries == 0) JET_LOG("gps: rails off failed after retries\n");
  else s_off_retry_at = millis() + 250;
}

void gps_app_tick() {
  if (!s_started) return;
  while (Serial1.available()) {
    const char c = (char)Serial1.read();
    s_baud_bytes++;
    s_rx_bytes++;
    if (s_baud_locked) s_session.on_bytes(millis());
    if (c == '\n' || c == '\r') {
      if (s_n > 0) {
        s_line[s_n] = 0;
        const bool recognized = handle_line(s_line);
        s_n = 0;
        if (recognized) {
          s_nmea_lines++;
          s_last_nmea_ms = millis();
          if (!s_baud_locked) {
            s_baud_locked = true;
            s_session.enter(millis());
            JET_LOG("gps: NMEA at %lu baud (bytes=%lu lines=%lu)\n",
                    (unsigned long)kBauds[s_baud_idx],
                    (unsigned long)s_baud_bytes, (unsigned long)s_nmea_lines);
          }
        }
      }
    } else if (s_n < (int)sizeof(s_line) - 1) {
      s_line[s_n++] = c;
    }
  }
  if (s_baud_locked) {
    s_session.tick(millis());
    // Если NMEA пропала после захвата скорости (приёмник перезапустился или
    // его скорость изменили), снова проходим по списку скоростей.
    if (s_last_nmea_ms && (uint32_t)(millis() - s_last_nmea_ms) > 8000) {
      s_baud_locked = false;
      s_baud_at = millis();
      s_baud_bytes = 0;
      s_n = 0;
      s_baud_idx = (s_baud_idx + 1) % kBaudCount;
      serial_open(kBauds[s_baud_idx]);
      s_session.enter(millis());
      JET_LOG("gps: no NMEA for 8 s, probing %lu baud\n", (unsigned long)kBauds[s_baud_idx]);
    }
  } else {
    // Пока идёт перебор скоростей, сессия не должна навсегда оставаться в
    // Powering: через 3 с без NMEA она переходит в Error («не отвечает»),
    // а после захвата скорости снова станет Searching.
    s_session.tick(millis());
    if ((uint32_t)(millis() - s_baud_at) >= 1200) {
      JET_LOG("gps: probe %lu baud: %lu bytes, no NMEA\n",
              (unsigned long)kBauds[s_baud_idx], (unsigned long)s_baud_bytes);
      s_baud_idx = (s_baud_idx + 1) % kBaudCount;
      s_baud_at = millis();
      s_baud_bytes = 0;
      s_n = 0;
      serial_open(kBauds[s_baud_idx]);
    }
  }
}

const gps::GpsSession &gps_session() { return s_session; }

void gps_debug_report() {
  JET_LOG("gps: started=%d baud=%lu locked=%d state=%d sats=%d/%d lines=%lu rx=%lu\n",
          s_started ? 1 : 0, (unsigned long)kBauds[s_baud_idx], s_baud_locked ? 1 : 0,
          (int)s_session.state(), s_sats_used, s_sats_view,
          (unsigned long)s_nmea_lines, (unsigned long)s_rx_bytes);
}
