// album_art.h — обложка текущего трека с телефона (RGB565, маленькая).
#pragma once
#include <stdint.h>

void art_begin(int w, int h);
bool art_data(int off, const uint8_t *data, int len);
void art_end();
void art_clear();
bool art_ready();
uint32_t art_version();
const uint16_t *art_pixels(int &w, int &h);
uint32_t art_accent();  // средний цвет обложки (RGB888), 0 если обложки нет
