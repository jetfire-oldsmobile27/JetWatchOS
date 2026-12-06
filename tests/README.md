# JetWatchOS fast-UI soak test

`watch_soak.py` finds the T-Watch USB CDC port, mirrors the serial log to a file,
walks all apps/lists via the debug commands, optionally writes a PNG after every
step, and checks scheduler frame cadence (`ticks`), render cost (`frames`),
free heap/PSRAM and CPU load (`sys`).

Use the PlatformIO Python environment — it has `pyserial`:

```bash
~/.platformio/penv/bin/python tests/watch_soak.py --minutes 10 --screenshots
```

Options:

| option | meaning |
| --- | --- |
| `--port /dev/ttyACM0` | skip auto-detection |
| `--minutes 10` | run time; `0` = one pass |
| `--screenshots` | save `tests/logs/shots-*/<step>.png` |
| `--step-delay 1` | multiply the per-screen wait |
| `--stress` | add a forced full-frame (`!x`) stress step |
| `--warmup 2` | ignore metrics for the first N seconds |
| `--min-fps 40` | fail if the p10 frame rate is below |
| `--max-heap-drop 12288` | fail if internal free heap drops more than this |
| `--min-heap 15360` | fail if minimum free heap is below |

The watch log is written **live** to `tests/logs/soak-*.log`; the same directory
gets `soak-*.json` with the report. The firmware logs `frames:` every 5 s and
`sys: heap=... min=... ps=... pmin=... cpu0=... cpu1=...` every 5 s.

The test starts with a 6-second forced full-frame stress segment (`!x`/`!q`),
then walks the apps. FPS is measured only from samples where the UI actually
rendered continuously; static screens produce no frame lines. It does not reset
the watch; start it with the watch connected and the fast firmware running. It
returns non-zero on a failed threshold.
