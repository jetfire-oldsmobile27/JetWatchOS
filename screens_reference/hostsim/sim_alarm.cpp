#define HOSTSIM
#include "../alarm_fx.cpp"
// sim_alarm <scene> <key=value>... out.ppm out.txt
//   scene: edit | sheet | ring | toast
#include <map>
#include <string>
static std::map<std::string, float> kv;
static float G(const char *k, float d) { auto it = kv.find(k); return it == kv.end() ? d : it->second; }
int main(int argc, char **argv) {
  std::string scene = argv[1];
  for (int i = 2; i < argc - 2; i++) { std::string a = argv[i]; size_t e = a.find('='); if (e != std::string::npos) kv[a.substr(0, e)] = (float)atof(a.substr(e + 1).c_str()); }
  alarmui::init(); jet_clear(0, 0, 239, 239, 0);
  N_PX = 0; for (auto &c : N_CALL) c = 0;
  if (scene == "edit") { alarmui::EditView v; v.t = G("t", 3); v.vis_h = G("vh", 7); v.vis_m = G("vm", 30); v.hour = (int)G("h", 7); v.minute = (int)G("m", 30); v.act_h = G("ah", 0); v.act_m = G("am", 0);
    v.roll_h = G("rh", 0); v.roll_m = G("rm", 0); v.ramp_level = (int)G("lvl", 0); v.ramp_dir = (int)G("dir", 1); v.enabled = G("on", 1) > 0.5f; v.days = (uint8_t)G("days", 127); v.minutes_until = (int)G("until", 492); v.sw = v.enabled ? 1.f : 0.f; v.press_pill = G("pp", 0);
    alarmui::edit_draw(v, 0); }
  else if (scene == "sheet") { alarmui::SheetView v; v.days = (uint8_t)G("days", 31); v.snooze_min = (uint8_t)G("snz", 10); v.press = (int)G("press", -1); alarmui::sheet_draw(v, 0); }
  else if (scene == "ring") { alarmui::RingView v; v.t = G("t", 0.3f); v.minutes = (int)G("min", 450); v.days = (uint8_t)G("days", 31); v.snooze_min = (int)G("snz", 10); v.snooze_count = (int)G("sc", 0); v.auto_left = G("left", 1); v.press = (int)G("press", 0); alarmui::ringing_draw(v, 0); }
  else { alarmui::ToastView v; v.t = G("t", 1.0f); v.until_minutes = (int)G("until", 460); alarmui::toast_draw(v, 0); }
  fprintf(stderr, "STATS px=%ld circle=%ld line=%ld glow=%ld text=%ld rrect=%ld\n", N_PX, N_CALL[0], N_CALL[1], N_CALL[3], N_CALL[4], N_CALL[5]);
  FILE *f = fopen(argv[argc - 2], "wb"); fprintf(f, "P6\n240 240\n255\n");
  for (int y = 0; y < 240; y++) for (int x = 0; x < 240; x++) for (int k = 0; k < 3; k++) fputc((int)(clampf(FB[y][x][k], 0, 1) * 255 + .5f), f);
  fclose(f); FILE *g = fopen(argv[argc - 1], "w");
  for (auto &c : TEXTS) fprintf(g, "%d\t%d\t%.2f\t%.2f\t%.3f\t%.3f\t%06X\t%s\n", c.px, c.align, c.x, c.y, c.a, c.scale, c.rgb, c.s.c_str());
  fclose(g);
}
