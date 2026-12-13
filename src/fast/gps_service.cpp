// gps_service.cpp — UART GPS T-Watch S3 (RX41/TX42, 9600) + NMEA RMC/GGA/GSV.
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
static uint32_t s_last_epoch;

static bool nmea_ok(const char *line) {
  if (line[0] != '$') return false;
  const char *star = strchr(line, '*');
  if (!star) return true;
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

static void handle_line(char *line) {
  if (!nmea_ok(line)) return;
  char *star = strchr(line, '*');
  if (star) *star = 0;
  char *f[24]; int n = 0;
  split_fields(line, f, 24, n);
  if (n < 1) return;
  const char *type = f[0] + 3;  // skip $GN/$GP/$GL/$GA
  if (!strcmp(type, "GGA") && n > 9) {
    s_sats_used = atoi(f[7]);
    s_hdop = atof(f[8]);
    s_gga_fix = atoi(f[6]) > 0;
    if (s_sats_view < s_sats_used) s_sats_view = s_sats_used;
  } else if (!strcmp(type, "GSV") && n > 3) {
    const int in_view = atoi(f[3]);
    if (in_view > s_sats_view) s_sats_view = in_view;
  } else if (!strcmp(type, "RMC") && n > 9) {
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
    s_last_epoch = e.ms;
    if (!fix) s_sats_view = 0;
  }
}

void gps_app_start() {
  if (s_started) return;
  s_started = true;
  s_off_retries = 0;
  s_n = 0;
  s_sats_used = s_sats_view = 0;
  s_hdop = 99.f;
  s_gga_fix = false;
  jet_gps_power(true);
  delay(60);
  Serial1.begin(38400, SERIAL_8N1, 41, 42);
  s_session.enter(millis());
  JET_LOG("gps: UART started\n");
}

void gps_app_stop() {
  if (!s_started) return;
  s_started = false;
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
    s_session.on_bytes(millis());
    if (c == '\n' || c == '\r') {
      if (s_n > 0) { s_line[s_n] = 0; handle_line(s_line); s_n = 0; }
    } else if (s_n < (int)sizeof(s_line) - 1) {
      s_line[s_n++] = c;
    }
  }
  s_session.tick(millis());
}

const gps::GpsSession &gps_session() { return s_session; }
