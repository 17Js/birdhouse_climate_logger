#!/usr/bin/env python3
"""Serial monitor for the Birdhouse Climate Logger, sleep-aware.

The board deep-sleeps between samples and deep sleep takes the
native USB interface down with it, so /dev/cu.usbmodem* simply
doesn't exist most of the time. A plain serial monitor dies on the
first disconnect; this one polls for the port, opens it when the
board wakes, prints what it says, and reopens on the next wake --
for as long as you leave it running.

When stdin is a terminal, lines you type are forwarded to the board
(so the serial time-set prompt and debug console work from here).

Usage (use the ESP-IDF venv Python, which has pyserial):
    ~/.espressif/tools/python/v6.1.1/venv/bin/python tools/monitor.py
    python3 tools/monitor.py --timeout 120   # stop after 120 s
    python3 tools/monitor.py --reset         # reset the chip on connect
    python3 tools/monitor.py --log logs/monitor.log  # tee output to a file
    python3 tools/monitor.py --port /dev/cu.usbmodem101  # fixed port
"""

import argparse
import os
import re
import sys
import threading
import time

try:
    import serial
except ImportError:
    sys.exit("pyserial not found -- run with the ESP-IDF venv Python "
             "(~/.espressif/tools/python/v6.1.1/venv/bin/python)")

PORT_RE = re.compile(r"^(?:cu|tty)\.(?:usbmodem\d+|usbserial.*)$")


def find_port():
    names = sorted(os.listdir("/dev"))
    # Prefer the tty node over the cu (callout) node: on macOS the
    # cu node frequently reports "Resource busy" while the device
    # is still settling after enumeration.
    for prefix in ("tty.", "cu."):
        for name in names:
            if name.startswith(prefix) and PORT_RE.match(name):
                return os.path.join("/dev", name)
    return None


def pulse_reset(ser):
    """Default-reset style reset: RTS pulse (EN) via the serial lines.

    Mirrors what esptool's --before default-reset does, so the chip
    restarts into the app (or the bootloader, if BOOT is held).
    """
    ser.setDTR(False)
    ser.setRTS(True)
    time.sleep(0.1)
    ser.setRTS(False)
    time.sleep(0.2)


def main():
    ap = argparse.ArgumentParser(description="Sleep-aware serial monitor.")
    ap.add_argument("--baud", type=int, default=115200,
                    help="console baud rate (default 115200)")
    ap.add_argument("--port", help="fixed port, no polling")
    ap.add_argument("--timeout", type=int, default=0,
                    help="stop after this many seconds (0 = run forever)")
    ap.add_argument("--reset", action="store_true",
                    help="pulse reset on each (re)connect")
    ap.add_argument("--log", help="also append output to this file")
    args = ap.parse_args()

    log_f = open(args.log, "a", buffering=1) if args.log else None

    def emit(data):
        try:
            sys.stdout.buffer.write(data)
            sys.stdout.buffer.flush()
        except BrokenPipeError:
            pass
        if log_f:
            try:
                log_f.write(data.decode("utf-8", "replace"))
            except OSError:
                pass

    deadline = time.monotonic() + args.timeout if args.timeout else None
    interactive = sys.stdin.isatty()
    stop = threading.Event()

    while not stop.is_set():
        if deadline and time.monotonic() >= deadline:
            break
        port = args.port or find_port()
        if not port or (not args.port and not os.path.exists(port)):
            # Sleep unconditionally: with a fixed --port the previous
            # guard skipped this and busy-spun on a sleeping board.
            time.sleep(0.2)
            continue
        try:
            ser = serial.Serial(port, args.baud, timeout=0.5,
                                exclusive=False)
        except serial.SerialException as e:
            print(f"\n[monitor] open {port} failed: {e}; retrying...", flush=True)
            time.sleep(0.5)
            continue
        print(f"\n[monitor] connected to {port} @ {args.baud} -- "
              f"waiting for output (Ctrl-C to stop)", flush=True)
        if args.reset:
            pulse_reset(ser)

        def forward_stdin():
            try:
                while not stop.is_set() and ser.is_open:
                    line = sys.stdin.readline()
                    if not line:
                        break
                    ser.write(line.encode())
            except (KeyboardInterrupt, OSError):
                pass

        stdin_thread = None
        if interactive:
            stdin_thread = threading.Thread(target=forward_stdin, daemon=True)
            stdin_thread.start()
        try:
            while not stop.is_set():
                if deadline and time.monotonic() >= deadline:
                    break
                try:
                    data = ser.read(256)
                except serial.SerialException:
                    break  # port vanished: board went to deep sleep
                if data:
                    emit(data)
                elif not ser.is_open:
                    break
        except KeyboardInterrupt:
            stop.set()
        finally:
            try:
                ser.close()
            except Exception:
                pass
            if stdin_thread:
                stdin_thread.join(timeout=0.2)
        if not stop.is_set() and not (deadline and time.monotonic() >= deadline):
            print(f"\n[monitor] {port} gone (deep sleep?) -- polling for next wake...",
                  flush=True)
            time.sleep(0.2)
    if log_f:
        log_f.close()
    print("\n[monitor] stopped", flush=True)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
