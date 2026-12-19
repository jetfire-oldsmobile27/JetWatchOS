#define HOSTSIM
#include "../charge_fx.cpp"
// usage: sim <t> <pct> <ma> out.ppm out.txt
int main(int argc, char **argv) {
  float t = atof(argv[1]); int pct = atoi(argv[2]); float ma = atof(argv[3]);
  charge_fx_init();
  jet_clear(0, 0, JET_W - 1, JET_H - 1, 0);
  CfxLayout L = charge_fx_layout(t, pct);
  // stand-in for draw_face(): normal frame track + time/date, alpha = face_a
  TEXTS.clear();
  if (L.face_a > 0.01f) {
    jet_rrect(6, 6, 233, 233, 34, mixc(0, 0x2A2C30, L.face_a), 1); jet_rrect(8, 8, 231, 231, 32, 0, 1);
    jet_text(jet_font_60, "21:29", 120, 120 - jet_text_mid(jet_font_60, "21:29"), 0xFFFFFF, L.face_a, 1, 0, 1);
    jet_text(jet_font_16, "СР, 9 дек", 120, 172, 0x8E8E93, L.face_a, 1, 0, 1);
  }
  charge_fx_draw(t, pct, ma, 0);
  FILE *f = fopen(argv[4], "wb"); fprintf(f, "P6\n240 240\n255\n");
  for (int y = 0; y < 240; y++) for (int x = 0; x < 240; x++) for (int k = 0; k < 3; k++) fputc((int)(clampf(FB[y][x][k], 0, 1) * 255 + .5f), f);
  fclose(f);
  FILE *g = fopen(argv[5], "w");
  for (auto &c : TEXTS) fprintf(g, "%d\t%d\t%.2f\t%.2f\t%.3f\t%.3f\t%06X\t%s\n", c.px, c.align, c.x, c.y, c.a, c.scale, c.rgb, c.s.c_str());
  fclose(g);
}
