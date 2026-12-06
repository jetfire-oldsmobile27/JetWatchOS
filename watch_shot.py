#!/usr/bin/env python3
"""Сделать PNG-снимок текущего экрана часов JetWatch.

Запуск (из корня проекта):
    ~/.platformio/penv/bin/python watch_shot.py
    ~/.platformio/penv/bin/python watch_shot.py -o art.png
    ~/.platformio/penv/bin/python watch_shot.py --port /dev/ttyACM0 --wake

Скрипт только читает кадр по USB; ничего не прошивает и не коммитит.
"""
import argparse
import struct
import sys
import time
import zlib

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    sys.exit("Нужен pyserial: ~/.platformio/penv/bin/python -m pip install pyserial")

W, H = 240, 240
RAW = W * H * 2
MARK = b"SHOT 240 240\n"


def find_port(explicit=None):
    if explicit:
        return explicit
    ports = list(list_ports.comports())
    candidates = [p.device for p in ports if (p.vid, p.pid) == (0x303A, 0x1001)]
    candidates += [p.device for p in ports if "ttyACM" in p.device]
    candidates += [p.device for p in ports if "usbmodem" in p.device or "usbserial" in p.device]
    seen = []
    for c in candidates:
        if c not in seen:
            seen.append(c)
    if not seen:
        raise SystemExit("Часы не найдены. Укажите --port /dev/ttyACM0")
    return seen[0]


def read_shot(ser, timeout=12.0):
    ser.reset_input_buffer()
    ser.write(b"!S")
    ser.flush()
    buf = bytearray()
    deadline = time.monotonic() + timeout
    marker = -1
    while time.monotonic() < deadline:
        chunk = ser.read(65536)
        if chunk:
            buf.extend(chunk)
            if marker < 0:
                marker = buf.find(MARK)
            if marker >= 0 and len(buf) >= marker + len(MARK) + RAW:
                break
        else:
            time.sleep(0.01)
    if marker < 0:
        raise RuntimeError("часы не ответили 'SHOT 240 240' (экран/порт?)")
    if len(buf) < marker + len(MARK) + RAW:
        raise RuntimeError(f"получено мало данных: {len(buf)} байт")
    return bytes(buf[marker + len(MARK): marker + len(MARK) + RAW])


def write_png(path, raw):
    rows = bytearray()
    for y in range(H):
        rows.append(0)  # filter None
        base = y * W * 2
        for x in range(W):
            v = (raw[base + 2 * x] << 8) | raw[base + 2 * x + 1]
            r = ((v >> 11) & 0x1F) * 255 // 31
            g = ((v >> 5) & 0x3F) * 255 // 63
            b = (v & 0x1F) * 255 // 31
            rows += bytes((r, g, b))

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    png = (b"\x89PNG\r\n\x1a\n" +
           chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0)) +
           chunk(b"IDAT", zlib.compress(bytes(rows), 9)) +
           chunk(b"IEND", b""))
    with open(path, "wb") as f:
        f.write(png)


def main():
    ap = argparse.ArgumentParser(description="PNG-снимок экрана JetWatch")
    ap.add_argument("-o", "--out", default="watch_current.png", help="выходной PNG")
    ap.add_argument("--port", help="последовательный порт (по умолчанию авто)")
    ap.add_argument("--wake", action="store_true", help="включить экран перед снимком")
    ap.add_argument("--delay", type=float, default=0.15, help="пауза после включения экрана, с")
    args = ap.parse_args()

    port = find_port(args.port)
    with serial.Serial(port, 115200, timeout=0.1) as ser:
        time.sleep(0.15)
        if args.wake:
            ser.write(b"!p")
            ser.flush()
            time.sleep(max(0.0, args.delay))
        raw = read_shot(ser)
    write_png(args.out, raw)
    print(f"Снимок сохранён: {args.out}  ({port})")


if __name__ == "__main__":
    main()
