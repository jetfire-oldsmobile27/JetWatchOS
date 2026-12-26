// face_styles.h — the twenty extra watch faces adapted from PopkaStudio's
// PopkaWatch presets for the JetWatch 240x240 engine.
//
// The faces are procedural: there are no bitmap assets.  Each one is composed
// here from jet_* primitives, the 240x240 screen's own fonts and the clock /
// battery data passed by main_fast.cpp.  PopkaStudio's source faces are made
// for the 410x502 AMOLED 2.06 and use its own Halo fonts and weather service;
// these are 240x240 adaptations, not pixel copies.
#pragma once
#include <stdint.h>

namespace facealt {

constexpr int COUNT = 20;

struct Data {
  int hour, minute, second;
  float sec_frac;
  int wday;          // 0 = Sunday
  int mday;
  int mon;           // 0 = January
  int year;
  bool batt_known;
  uint8_t pct;
  bool charging;
  bool usb;
  bool power_save;
};

// idx is 1..COUNT (the stock watch face is handled in main_fast.cpp).
void draw(int idx, float alpha, float dy, const Data &d);
const char *name(int idx);  // 1..COUNT, Russian as on the PopkaWatch face deck
bool needs_second(int idx); // the face visibly changes every second (seconds hand/blink)

}  // namespace facealt
