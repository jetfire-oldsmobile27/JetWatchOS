// jet_font.h — шрифт JetWatch: маски 4 бита на пиксель (0..15).
//
// Формат — как у LVGL-шрифтов, из которых он собран tools/jetfont.py: два пикселя в байте,
// левый — в старших 4 битах, строка — (w + 1) / 2 байт.  У каждой строки есть ext:
// первый и последний непустой столбец (первый > последнего — строка пустая), чтобы
// не перебирать пустые пиксели.
#pragma once
#include <stdint.h>

struct JetMask {
  int16_t w, h;
  int16_t ox, oy;   // сдвиг от пера: ox вправо, oy вниз от верха строки шрифта
  int16_t adv;      // шаг пера
  const uint8_t *bits;
  const uint8_t *ext;  // 2 байта на строку
};

struct JetGlyph {
  uint32_t code;
  const JetMask *m;
};

struct JetFont {
  int16_t size, line, ascent;
  uint16_t count;
  const JetGlyph *glyphs;
};

static inline const JetMask *jet_glyph(const JetFont &f, uint32_t code) {
  int lo = 0, hi = (int)f.count - 1;
  while (lo <= hi) {
    const int mid = (lo + hi) >> 1;
    if (f.glyphs[mid].code == code) return f.glyphs[mid].m;
    if (f.glyphs[mid].code < code) lo = mid + 1;
    else hi = mid - 1;
  }
  return nullptr;
}

// Следующая буква UTF-8; для битых последовательностей — сам байт.
static inline uint32_t jet_utf8_next(const char *&s) {
  const uint8_t c = (uint8_t)*s++;
  if (c < 0x80) return c;
  int n = 0;
  uint32_t cp = 0;
  if ((c & 0xE0) == 0xC0) cp = c & 0x1F, n = 1;
  else if ((c & 0xF0) == 0xE0) cp = c & 0x0F, n = 2;
  else if ((c & 0xF8) == 0xF0) cp = c & 0x07, n = 3;
  else return c;
  for (int i = 0; i < n; i++) {
    const uint8_t k = (uint8_t)*s;
    if ((k & 0xC0) != 0x80) return c;
    cp = (cp << 6) | (k & 0x3F);
    s++;
  }
  return cp;
}
