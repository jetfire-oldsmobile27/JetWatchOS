#!/usr/bin/env python3
"""Soak/navigation test for JetWatchOS fast UI.

Finds the T-Watch USB CDC port, continuously mirrors the watch log into a file,
walks every app/list via the USB debug commands, optionally screenshots every
step, and checks frame rate, heap/PSRAM drift and CPU load.

Run with the PlatformIO Python (it has pyserial):
  ~/.platformio/penv/bin/python tests/watch_soak.py --minutes 10 --screenshots
"""
from __future__ import annotations

import argparse
import binascii
import codecs
import json
import os
import re
import statistics
import struct
import sys
import threading
import time
import zlib
from dataclasses import dataclass, field
from datetime import datetime
from pathlib import Path

try:
    import serial
    from serial.tools import list_ports
except Exception as exc:  # pragma: no cover
    print("pyserial is required: use ~/.platformio/penv/bin/python", file=sys.stderr)
    raise

W, H = 240, 240
SHOT_MARK = f"SHOT {W} {H}\n".encode()
SHOT_SIZE = W * H * 2
FRAME_RE = re.compile(
    r"frames:\s*(\d+)/5s,\s*avg\s*([0-9.]+)\s*ms\s*\(draw\s*([0-9.]+),\s*flush\s*([0-9.]+)\),\s*max\s*([0-9.]+)"
)
TICK_RE = re.compile(r"ticks:\s*(\d+)/5s")
SYS_RE = re.compile(
    r"sys:\s*heap=(\d+)\s+min=(\d+)\s+ps=(\d+)\s+pmin=(\d+)\s+cpu0=([0-9.]+)\s+cpu1=([0-9.]+)"
)


def write_png(path: Path, rgb565: bytes) -> None:
    """RGB565 display-order bytes -> RGB PNG using only the standard library."""
    raw = bytearray()
    for y in range(H):
        raw.append(0)  # PNG filter: none
        row = y * W * 2
        for x in range(W):
            i = row + x * 2
            v = (rgb565[i] << 8) | rgb565[i + 1]
            r = (v >> 11) & 31
            g = (v >> 5) & 63
            b = v & 31
            raw += bytes(((r * 255) // 31, (g * 255) // 63, (b * 255) // 31))

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", binascii.crc32(tag + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 6))
    png += chunk(b"IEND", b"")
    path.write_bytes(png)


@dataclass
class FrameSample:
    t: float
    frames: int
    avg_ms: float
    draw_ms: float
    flush_ms: float
    max_ms: float

    @property
    def fps(self) -> float:
        return self.frames / 5.0


@dataclass
class SysSample:
    t: float
    heap: int
    heap_min: int
    ps: int
    ps_min: int
    cpu0: float
    cpu1: float


@dataclass
class Metrics:
    started: float = field(default_factory=time.monotonic)
    frames: list[FrameSample] = field(default_factory=list)
    ticks: list[tuple[float, int]] = field(default_factory=list)
    sys: list[SysSample] = field(default_factory=list)

    def parse(self, line: str) -> None:
        m = TICK_RE.search(line)
        if m:
            self.ticks.append((time.monotonic() - self.started, int(m.group(1))))
            return
        m = FRAME_RE.search(line)
        if m:
            self.frames.append(
                FrameSample(
                    time.monotonic() - self.started,
                    int(m.group(1)), float(m.group(2)), float(m.group(3)),
                    float(m.group(4)), float(m.group(5)),
                )
            )
            return
        m = SYS_RE.search(line)
        if m:
            self.sys.append(
                SysSample(
                    time.monotonic() - self.started,
                    *[int(m.group(i)) for i in range(1, 5)],
                    float(m.group(5)), float(m.group(6)),
                )
            )


class WatchLink:
    """Reader owns the serial port; writes every text byte to the log and
    strips framebuffer dumps from the text stream."""

    def __init__(self, port: str, log_path: Path, shots_dir: Path | None):
        self.ser = serial.Serial(port, 115200, timeout=0.1, write_timeout=2)
        self.log_path = log_path
        self.shots_dir = shots_dir
        self.log = log_path.open("w", encoding="utf-8", errors="replace", buffering=1)
        self.lock = threading.Lock()
        self.buf = bytearray()
        self.line_buf = ""
        self.decoder = codecs.getincrementaldecoder("utf-8")("replace")
        self.metrics = Metrics()
        self.stop_flag = threading.Event()
        self.shot_name: str | None = None
        self.shot_event = threading.Event()
        self.shot_count = 0
        self.thread = threading.Thread(target=self._reader, name="watch-reader", daemon=True)
        self.thread.start()

    def _save_shot(self, data: bytes) -> None:
        name = self.shot_name or f"shot-{self.shot_count:03d}"
        if self.shots_dir:
            self.shots_dir.mkdir(parents=True, exist_ok=True)
            path = self.shots_dir / f"{name}.png"
            try:
                write_png(path, data)
            except Exception as exc:
                print(f"[shot] save failed: {exc}", file=sys.stderr)
        self.shot_count += 1
        self.shot_name = None
        self.shot_event.set()

    def _emit_text(self, data: bytes) -> None:
        if not data:
            return
        text = self.decoder.decode(data)
        if not text:
            return
        with self.lock:
            self.log.write(text)
            self.log.flush()
        self.line_buf += text
        while "\n" in self.line_buf:
            line, self.line_buf = self.line_buf.split("\n", 1)
            self.metrics.parse(line.strip("\r"))

    def _reader(self) -> None:
        try:
            while not self.stop_flag.is_set():
                try:
                    chunk = self.ser.read(4096)
                except Exception as exc:
                    if not self.stop_flag.is_set():
                        print(f"[reader] {exc}", file=sys.stderr)
                    break
                if not chunk:
                    continue
                self.buf += chunk
                while True:
                    idx = self.buf.find(SHOT_MARK)
                    if idx < 0:
                        keep = len(SHOT_MARK) - 1
                        if len(self.buf) > keep:
                            cut = len(self.buf) - keep
                            self._emit_text(bytes(self.buf[:cut]))
                            del self.buf[:cut]
                        break
                    self._emit_text(bytes(self.buf[:idx]))
                    need = idx + len(SHOT_MARK) + SHOT_SIZE
                    if len(self.buf) < need:
                        break
                    start = idx + len(SHOT_MARK)
                    self._save_shot(bytes(self.buf[start:start + SHOT_SIZE]))
                    del self.buf[:need]
        finally:
            try:
                with self.lock:
                    self.log.flush()
                    self.log.close()
            except Exception:
                pass

    def send(self, data: bytes) -> None:
        self.ser.write(data)
        self.ser.flush()

    def cmd(self, text: str) -> None:
        self.send(text.encode())

    def screenshot(self, name: str, timeout: float = 10.0) -> bool:
        if not self.shots_dir:
            return True
        for attempt in range(2):
            self.shot_name = name
            self.shot_event.clear()
            self.cmd("!S")
            if self.shot_event.wait(timeout):
                return True
            print(f"[shot] timeout: {name} (attempt {attempt + 1})", file=sys.stderr)
            time.sleep(0.4)
        return False

    def close(self) -> None:
        self.stop_flag.set()
        try:
            self.ser.close()
        except Exception:
            pass
        self.thread.join(timeout=2)


def probe_port(port: str) -> bool:
    try:
        s = serial.Serial(port, 115200, timeout=0.2, write_timeout=1)
        time.sleep(0.15)
        s.reset_input_buffer()
        s.write(b'!j{"id":1,"cmd":"ping"}\n')
        s.flush()
        time.sleep(0.7)
        data = s.read(4096)
        s.close()
        return b'"fw"' in data or b'"ok":true' in data
    except Exception:
        return False


def find_port(explicit: str | None) -> str:
    if explicit:
        return explicit
    candidates = []
    for p in list_ports.comports():
        text = f"{p.device} {p.description} {p.manufacturer}".lower()
        score = 0
        if p.vid == 0x303A:
            score += 10
        if p.vid == 0x303A and p.pid == 0x1001:
            score += 10
        if "espressif" in text or "t-watch" in text or "jtag" in text:
            score += 3
        if "ttyacm" in text or "usbmodem" in text:
            score += 1
        candidates.append((score, p.device))
    candidates.sort(reverse=True)
    for _, dev in candidates:
        if probe_port(dev):
            return dev
    if candidates:
        print(f"[port] ping not answered, using {candidates[0][1]}", file=sys.stderr)
        return candidates[0][1]
    raise SystemExit("Watch serial port not found (pass --port /dev/ttyACM0)")


STEPS = [
    ("face", "!f", 3.0),
    ("list", "!l", 3.0),
    ("steps", "!s", 4.0),
    ("timer", "!t", 4.0),
    ("timer-tab", "!T", 3.0),
    ("music", "!m", 4.0),
    ("phone", "!c", 4.0),
    ("notifications", "!n", 4.0),
    ("settings", "!d", 4.0),
    ("alarm", "!a", 4.0),
    ("about", "!i", 4.0),
    ("about-battery", "!h", 4.0),
    ("ir-tv", "!r", 4.0),
    ("ir-ac", "!E", 4.0),
    ("pc-wifi", "!w", 5.0),
    ("flashlight", "!g", 3.0),
    ("back-list", "!l", 3.0),
]


def pct(values: list[float], q: float) -> float:
    if not values:
        return 0.0
    vals = sorted(values)
    return vals[min(len(vals) - 1, max(0, int(q * (len(vals) - 1))))]


def evaluate(m: Metrics, warmup: float, min_fps: float, max_heap_drop: int, min_heap: int) -> tuple[dict, list[str]]:
    frames_all = [s for s in m.frames if s.t >= warmup] or m.frames
    # ticks are the 60 Hz scheduler cadence; frames are only the drawn ones.
    # Static screens draw nothing, so fps must come from ticks.
    ticks = [v for t, v in m.ticks if t >= warmup] or [v for _, v in m.ticks]
    # For render cost only consider windows where the UI rendered constantly.
    frames = [s for s in frames_all if s.frames >= 60]
    if not frames:
        frames = frames_all
    syss = [s for s in m.sys if s.t >= warmup] or m.sys
    if ticks:
        fps = [v / 5.0 for v in ticks]
    else:
        fps = [s.fps for s in frames]
    avgs = [s.avg_ms for s in frames]
    maxs = [s.max_ms for s in frames]
    heaps = [s.heap for s in syss]
    heap_mins = [s.heap_min for s in syss]
    pss = [s.ps for s in syss]
    ps_mins = [s.ps_min for s in syss]
    c0 = [s.cpu0 for s in syss]
    c1 = [s.cpu1 for s in syss]

    heap_start = heaps[0] if heaps else 0
    heap_end = heaps[-1] if heaps else 0
    heap_drop = heap_start - heap_end
    heap_low = min(heap_mins) if heap_mins else 0
    ps_drop = (pss[0] - pss[-1]) if pss else 0

    result = {
        "duration_s": round(time.monotonic() - m.started, 1),
        "frame_samples": len(frames_all),
        "active_frame_samples": len(frames),
        "sys_samples": len(syss),
        "tick_samples": len(ticks),
        "fps_source": "ticks" if ticks else "frames",
        "render_fps_avg": round(statistics.fmean(s.fps for s in frames), 1) if frames else 0,
        "fps_avg": round(statistics.fmean(fps), 1) if fps else 0,
        "fps_p10": round(pct(fps, 0.10), 1),
        "fps_min": round(min(fps), 1) if fps else 0,
        "frame_avg_ms": round(statistics.fmean(avgs), 2) if avgs else 0,
        "frame_max_ms": round(max(maxs), 2) if maxs else 0,
        "heap_start": heap_start,
        "heap_end": heap_end,
        "heap_drop": heap_drop,
        "heap_min": heap_low,
        "psram_drop": ps_drop,
        "cpu0_avg": round(statistics.fmean(c0), 1) if c0 else 0,
        "cpu0_max": round(max(c0), 1) if c0 else 0,
        "cpu1_avg": round(statistics.fmean(c1), 1) if c1 else 0,
        "cpu1_max": round(max(c1), 1) if c1 else 0,
    }

    fails: list[str] = []
    if not ticks and not frames_all:
        fails.append("no tick/frame statistics received")
    elif not ticks:
        fails.append("no tick cadence statistics received")
    elif result["fps_p10"] < min_fps:
        fails.append(f"fps p10 {result['fps_p10']} < {min_fps}")
    if not syss:
        fails.append("no sys telemetry received (flash the current firmware)")
    else:
        if heap_drop > max_heap_drop:
            fails.append(f"heap dropped {heap_drop} B > {max_heap_drop} B")
        if heap_low and heap_low < min_heap:
            fails.append(f"heap minimum {heap_low} B < {min_heap} B")
    return result, fails


def main() -> int:
    ap = argparse.ArgumentParser(description="JetWatchOS menu/soak test")
    ap.add_argument("--port", help="serial port (auto-detect by default)")
    ap.add_argument("--minutes", type=float, default=10.0, help="run duration; 0 = one cycle")
    ap.add_argument("--screenshots", action="store_true", help="save a PNG after every step")
    ap.add_argument("--log-dir", default="tests/logs", help="directory for log/PNG/metrics")
    ap.add_argument("--step-delay", type=float, default=1.0, help="multiplier for step waits")
    ap.add_argument("--warmup", type=float, default=2.0, help="ignore metrics before this many seconds")
    ap.add_argument("--min-fps", type=float, default=40.0, help="fail if p10 fps is below")
    ap.add_argument("--max-heap-drop", type=int, default=12288, help="fail if internal free heap drops more")
    ap.add_argument("--min-heap", type=int, default=15360, help="fail if minimum free heap is below")
    ap.add_argument("--stress", action="store_true", help="add a forced full-frame stress step")
    args = ap.parse_args()

    port = find_port(args.port)
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    log_dir = Path(args.log_dir)
    log_dir.mkdir(parents=True, exist_ok=True)
    log_path = log_dir / f"soak-{stamp}.log"
    shots_dir = (log_dir / f"shots-{stamp}") if args.screenshots else None
    print(f"[watch] port={port}")
    print(f"[watch] log={log_path}")
    if shots_dir:
        print(f"[watch] shots={shots_dir}")

    link = WatchLink(port, log_path, shots_dir)
    try:
        # Make sure we start from a known screen and that the app is alive.
        link.cmd("!q")  # force_full off, even after an interrupted previous run
        link.cmd("!f")
        time.sleep(1.0)
        link.cmd('!j{"id":1,"cmd":"ping"}\n')
        time.sleep(0.5)
        link.cmd("!l")
        time.sleep(1.0)
        # Baseline full-frame stress: gives a meaningful 60 Hz sample and
        # catches a panel/SPI regression before the long walk.
        print("[stress] full-frame baseline 6 s")
        link.cmd("!x")
        time.sleep(6.0)
        link.cmd("!q")
        time.sleep(0.5)

        start = time.monotonic()
        end_at = start + args.minutes * 60 if args.minutes > 0 else None
        cycle = 0
        while True:
            for name, cmd, base_delay in STEPS:
                if end_at is not None and time.monotonic() >= end_at:
                    break
                step = f"{name}-c{cycle:02d}"
                with link.lock:
                    link.log.write(f"\n### host {datetime.now().isoformat(timespec='seconds')} {step} {cmd}\n")
                    link.log.flush()
                print(f"[step] {step} {cmd}")
                link.cmd(cmd)
                time.sleep(max(0.5, base_delay * args.step_delay))
                if name == "face" and args.stress:
                    link.cmd("!x")
                    time.sleep(2.0)
                    link.cmd("!q")
                    time.sleep(0.4)
                link.screenshot(step)
            cycle += 1
            if end_at is None:
                break
            if time.monotonic() >= end_at:
                break

        link.cmd("!f")
        time.sleep(1.0)
        # Let the last stats tick arrive.
        time.sleep(1.0)
    finally:
        link.close()

    result, fails = evaluate(link.metrics, args.warmup, args.min_fps, args.max_heap_drop, args.min_heap)
    result["port"] = port
    result["log"] = str(log_path)
    result["screenshots"] = str(shots_dir) if shots_dir else None
    result["failures"] = fails
    metrics_path = log_dir / f"soak-{stamp}.json"
    metrics_path.write_text(json.dumps(result, indent=2, ensure_ascii=False), encoding="utf-8")

    print("\n=== JetWatch soak report ===")
    for key in (
        "duration_s", "frame_samples", "active_frame_samples", "tick_samples", "sys_samples", "fps_source", "fps_avg", "fps_p10", "fps_min", "render_fps_avg",
        "frame_avg_ms", "frame_max_ms", "heap_start", "heap_end", "heap_drop", "heap_min",
        "psram_drop", "cpu0_avg", "cpu0_max", "cpu1_avg", "cpu1_max",
    ):
        print(f"{key:15s} {result[key]}")
    print(f"metrics          {metrics_path}")
    if fails:
        print("\nFAIL:")
        for f in fails:
            print("  -", f)
        return 1
    print("\nPASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
