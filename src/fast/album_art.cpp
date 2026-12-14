// album_art.cpp — буфер обложки в PSRAM (RGB565, little-endian с телефона).
#include "album_art.h"

#include <Arduino.h>

#include "gfx/jet.h"
#include "psram_allocator.h"

static jet::mem::Block s_px_block;
static uint16_t *s_px;
static int s_w, s_h;
static int s_got;
static bool s_ready;
static uint32_t s_ver;
static uint32_t s_accent, s_accent_ver = 0xFFFFFFFF;

void art_clear() {
  s_px_block.reset();
  s_px = nullptr;
  s_w = s_h = s_got = 0;
  s_ready = false;
  s_ver++;
}

void art_begin(int w, int h) {
  if (w < 8 || h < 8 || w > 128 || h > 128) return;
  art_clear();
  auto block = jet::mem::Block::create((size_t)w * h * 2, alignof(uint16_t));
  if (!block) return;
  s_px_block = std::move(*block);
  s_px = static_cast<uint16_t *>(s_px_block.data());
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

uint32_t art_accent() {
  if (!s_px || !s_ready) return 0;
  if (s_accent_ver == s_ver) return s_accent;
  uint32_t sr = 0, sg = 0, sb = 0, n = 0;
  const int step = s_w * s_h > 4096 ? 4 : 2;
  for (int i = 0; i < s_w * s_h; i += step) {
    const uint16_t v = s_px[i];
    const int r = ((v >> 11) & 31), g = ((v >> 5) & 63), b = (v & 31);
    // лёгкий сдвиг к насыщенности, чтобы фон не был серым
    const int mx = r * 255 / 31, my = g * 255 / 63, mz = b * 255 / 31;
    const int m = mx > my ? (mx > mz ? mx : mz) : (my > mz ? my : mz);
    if (m < 8) continue;
    sr += (uint32_t)mx * 3 + (uint32_t)m;
    sg += (uint32_t)my * 3 + (uint32_t)m;
    sb += (uint32_t)mz * 3 + (uint32_t)m;
    n += 4;
  }
  if (!n) { s_accent = 0; s_accent_ver = s_ver; return 0; }
  const uint32_t r = (sr / n) & 0xFF, g = (sg / n) & 0xFF, b = (sb / n) & 0xFF;
  s_accent = (r << 16) | (g << 8) | b;
  s_accent_ver = s_ver;
  return s_accent;
}
