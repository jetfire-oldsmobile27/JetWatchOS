#define HOSTSIM
#include "../noise_fx.cpp"
// sim_noise t head L R peakL peakR min leq max flags(c=clip,l=deadL,r=deadR,n=nodata,f=below floor) out.ppm out.txt
int main(int argc, char **argv) {
  NoiseView v; v.t = atof(argv[1]); v.head_db = atof(argv[2]); v.bar_db[0] = atof(argv[3]); v.bar_db[1] = atof(argv[4]);
  v.peak_db[0] = atof(argv[5]); v.peak_db[1] = atof(argv[6]); v.min_db = atof(argv[7]); v.leq_db = atof(argv[8]); v.max_db = atof(argv[9]);
  std::string fl = argv[10]; v.valid = fl.find('n') == std::string::npos; v.clip = fl.find('c') != std::string::npos; v.below_floor = fl.find('f') != std::string::npos;
  v.dead[0] = fl.find('l') != std::string::npos; v.dead[1] = fl.find('r') != std::string::npos;
  noise_fx_init(); jet_clear(0, 0, 239, 239, 0);
  jet_rrect(6, 6, 233, 233, 34, 0x2A2C30, 1); jet_rrect(8, 8, 231, 231, 32, 0, 1);
  N_PX = 0; for (auto &c : N_CALL) c = 0; TEXTS.clear();
  noise_fx_draw(v, 0);
  fprintf(stderr, "STATS px=%ld circle=%ld line=%ld glow=%ld text=%ld rrect=%ld\n", N_PX, N_CALL[0], N_CALL[1], N_CALL[3], N_CALL[4], N_CALL[5]);
  FILE *f = fopen(argv[11], "wb"); fprintf(f, "P6\n240 240\n255\n");
  for (int y = 0; y < 240; y++) for (int x = 0; x < 240; x++) for (int k = 0; k < 3; k++) fputc((int)(clampf(FB[y][x][k], 0, 1) * 255 + .5f), f);
  fclose(f); FILE *g = fopen(argv[12], "w");
  for (auto &c : TEXTS) fprintf(g, "%d\t%d\t%.2f\t%.2f\t%.3f\t%.3f\t%06X\t%s\n", c.px, c.align, c.x, c.y, c.a, c.scale, c.rgb, c.s.c_str()); fclose(g);
}
