#define HOSTSIM
#include "../speed_fx.cpp"
// sim_speed mode t t_state speed scale sats_used sats_view hdop vmax dist search_s out.ppm out.txt
int main(int argc, char **argv) {
  SpeedView v; std::string md = argv[1]; v.mode = md == "search" ? SpeedMode::Searching : md == "track" ? SpeedMode::Tracking : md == "lost" ? SpeedMode::Lost : SpeedMode::Error;
  v.t = atof(argv[2]); v.t_state = atof(argv[3]); v.speed_kmh = atof(argv[4]); v.scale_kmh = atof(argv[5]); v.sats_used = atoi(argv[6]); v.sats_view = atoi(argv[7]);
  v.hdop = atof(argv[8]); v.vmax_kmh = atof(argv[9]); v.dist_km = atof(argv[10]); v.search_s = atof(argv[11]);
  speed_fx_init(); jet_clear(0, 0, 239, 239, 0);
  jet_rrect(6, 6, 233, 233, 34, 0x2A2C30, 1); jet_rrect(8, 8, 231, 231, 32, 0, 1);
  N_PX = 0; for (auto &c : N_CALL) c = 0; TEXTS.clear();
  speed_fx_draw(v, 0);
  fprintf(stderr, "STATS px=%ld circle=%ld line=%ld glow=%ld text=%ld rrect=%ld\n", N_PX, N_CALL[0], N_CALL[1], N_CALL[3], N_CALL[4], N_CALL[5]);
  FILE *f = fopen(argv[12], "wb"); fprintf(f, "P6\n240 240\n255\n");
  for (int y = 0; y < 240; y++) for (int x = 0; x < 240; x++) for (int k = 0; k < 3; k++) fputc((int)(clampf(FB[y][x][k], 0, 1) * 255 + .5f), f);
  fclose(f); FILE *g = fopen(argv[13], "w");
  for (auto &c : TEXTS) fprintf(g, "%d\t%d\t%.2f\t%.2f\t%.3f\t%.3f\t%06X\t%s\n", c.px, c.align, c.x, c.y, c.a, c.scale, c.rgb, c.s.c_str()); fclose(g);
}
