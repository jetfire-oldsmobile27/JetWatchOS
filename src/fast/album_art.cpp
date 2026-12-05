// album_art.cpp — буфер обложки в PSRAM (RGB565, little-endian с телефона).
#include "album_art.h"

#include <Arduino.h>
#include <esp_heap_caps.h>

#include "gfx/jet.h"

static uint16_t *s_px;
static int s_w, s_h;
static int s_got;
static bool s_ready;
static uint32_t s_ver;

void art_clear() {
  if (s_px) heap_caps_free(s_px);
  s_px = nullptr;
  s_w = s_h = s_got = 0;
  s_ready = false;
  s_ver++;
}

void art_begin(int w, int h) {
  if (w < 8 || h < 8 || w > 128 || h > 128) return;
  art_clear();
  s_px = (uint16_t *)heap_caps_malloc((size_t)w * h * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_px) s_px = (uint16_t *)heap_caps_malloc((size_t)w * h * 2, MALLOC_CAP_8BIT);
  if (!s_px) return;
  s_w = w;
  s_h = h;
  s_got = 0;
  s_ready = false;
}

bool art_data(int off, const uint8_t *data, int len) {
  if (!s_px || off < 0 || len <= 0) return false;
  const int total = s_w * s_h * 2;
  if (off + len > total) return false;
  memcpy((uint8_t *)s_px + off, data, len);
  if (off + len > s_got) s_got = off + len;
  return true;
}

void art_end() {
  if (s_px && s_got >= s_w * s_h * 2) {
    s_ready = true;
    s_ver++;
  }
}

bool art_ready() { return s_ready; }
uint32_t art_version() { return s_ver; }
const uint16_t *art_pixels(int &w, int &h) {
  w = s_w;
  h = s_h;
  return s_px;
}
