Host tools (g++ -std=c++17, python3 + Pillow). Nothing here is linked into the firmware.

  # screens: preview without a watch
  g++ -O2 -std=c++17 -o hostsim/sim_noise hostsim/sim_noise.cpp
  g++ -O2 -std=c++17 -o hostsim/sim_speed hostsim/sim_speed.cpp
  python3 hostsim/render2.py noise noise.png --cols 3        # scenes are listed in render2.py (NOISE / SPEED)
  python3 hostsim/render2.py speed speed.png --cols 4
  # charge animation (previous task)
  g++ -O2 -std=c++17 -o hostsim/sim hostsim/sim.cpp && python3 hostsim/render.py 80 300 0.0 0.5 1.0 1.8 3.4 4.1 --cols 6 -o sheet.png

  # algorithm tests (synthetic signals / synthetic drive)
  g++ -O2 -std=c++17 -o hostsim/dsp_test hostsim/dsp_test.cpp && ./hostsim/dsp_test
  g++ -O2 -std=c++17 -o hostsim/gps_test hostsim/gps_test.cpp && ./hostsim/gps_test

mock_jet.h stands in for the jet_* engine (same signatures, analytic AA). Text metrics in the mock are approximate.
The sims print "STATS px=.. circle=.. glow=.." to stderr: pixels blended and primitives per frame.

--- alarm redesign (JetWatchOS) ---
  g++ -O2 -std=c++17 -o hostsim/alarm_core_test hostsim/alarm_core_test.cpp && ./hostsim/alarm_core_test   # scheduler, snooze, repeat, DST, clock steps
  g++ -O2 -std=c++17 -o hostsim/wheel_test hostsim/wheel_test.cpp && ./hostsim/wheel_test                  # drag 1:1, tap-to-go, hold-to-ramp, wrap, tremble
  g++ -O2 -std=c++17 -o hostsim/app_test hostsim/app_test.cpp && ./hostsim/app_test                        # glue (alarm_app.h) end to end with stubs
  g++ -O2 -std=c++17 -o hostsim/sim_alarm hostsim/sim_alarm.cpp && python3 hostsim/render3.py edit|ring|misc out.png --cols 3
  g++ -O2 -std=c++17 -o hostsim/demo_alarm hostsim/demo_alarm.cpp && mkdir -p /tmp/demo && ./hostsim/demo_alarm && python3 hostsim/make_gif.py out.gif strip.png
