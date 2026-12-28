#!/usr/bin/env python3
"""Flash the Birdhouse Climate Logger firmware, even while asleep.

The board deep-sleeps between samples and its USB port disappears
from /dev/cu.* during sleep, so a plain `esptool write-flash` usually
lands on a missing port. This script polls /dev for cu.usbmodem*
every 0.1 s and flashes immediately when the port appears. If the
wake window closes before the connection is made, it keeps polling
until the timeout instead of giving up on the first attempt.

esptool is used as a library (imported once, in this process) rather
than as a subprocess: spawning a fresh esptool takes ~1 s, longer
than a wake window when awake_hold_sec is small, whereas an
in-process connect can grab the port within milliseconds of it
appearing.

Usage:
    python3 tools/flash.py                  # poll up to 180 s, flash
    python3 tools/flash.py --timeout 60     # shorter poll window
    python3 tools/flash.py --rebuild        # ninja build first
    python3 tools/flash.py --port /dev/cu.usbmodem101  # fixed port
    python3 tools/flash.py --dry-run        # just wait for a port

Requires a built firmware in build/ (run with --rebuild, or build
with ninja first). esptool must be importable by the Python running
this script -- use the ESP-IDF venv, e.g.:
    ~/.espressif/tools/python/v6.1.1/venv/bin/python tools/flash.py
"""

import argparse
import glob
import os
import re
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD_DIR = os.path.join(ROOT, "build")
PORT_RE = re.compile(r"^(?:cu|tty)\.usbmodem\d+$")

_ESPTOOL = None


def find_port():
    names = sorted(os.listdir("/dev"))
    # Prefer the tty node over the cu (callout) node: on macOS the
    # cu node frequently reports "Resource busy" while the device
    # is still settling after enumeration (see tools/monitor.py).
    for prefix in ("tty.", "cu."):
        for name in names:
            if name.startswith(prefix) and PORT_RE.match(name):
                return os.path.join("/dev", name)
    return None


def run(cmd, **kw):
    print("+", " ".join(cmd), flush=True)
    return subprocess.run(cmd, **kw)


def rebuild():
    idf_path = os.environ.get("IDF_PATH") or os.path.expanduser(
        "~/.espressif/v6.1.1/esp-idf")
    env = dict(os.environ)
    if idf_path and os.path.isdir(idf_path):
        env["IDF_PATH"] = idf_path
        env["IDF_TOOLS_PATH"] = os.path.expanduser("~/.espressif/tools")
    ninja = os.path.expanduser("~/.espressif/tools/ninja/1.12.1/ninja")
    if not os.path.isfile(ninja):
        ninja = "ninja"
    ret = run([ninja, "-C", BUILD_DIR], env=env)
    if ret.returncode != 0:
        sys.exit(f"ninja build failed (exit {ret.returncode})")


def load_flash_args():
    """Parse build/flash_args into (flash_kwargs, [(addr, path), ...]).

    Lines are either `--flag value` pairs or `0x<addr> <path>`
    entries, paths relative to BUILD_DIR. Mirrors what esptool's
    write-flash @flash_args does.
    """
    kwargs = {}
    entries = []
    with open(os.path.join(BUILD_DIR, "flash_args")) as f:
        for line in f:
            parts = line.split()
            if len(parts) == 2 and parts[0].startswith("--flash-"):
                key = parts[0].removeprefix("--flash-").replace("-", "_")
                kwargs[key] = parts[1]
            elif len(parts) == 2 and parts[0].startswith("0x"):
                entries.append((int(parts[0], 16),
                                os.path.join(BUILD_DIR, parts[1])))
    if not entries:
        raise RuntimeError("no flash entries parsed from flash_args")
    return kwargs, entries


def get_esptool():
    global _ESPTOOL
    if _ESPTOOL is None:
        import esptool.cmds  # noqa: F401  (imported once, reused)
        _ESPTOOL = esptool.cmds
    return _ESPTOOL


def flash_once(port):
    """Connect and write all flash_args entries. Returns True on success.

    write_flash verifies each written block against its hash, so a
    clean return means the flash contents were confirmed on-chip.
    """
    cmds = get_esptool()
    kwargs, entries = load_flash_args()
    # ESPLoader opens ports with exclusive=True, which macOS
    # rejects with EBUSY while the device is still settling
    # after enumeration (tools/monitor.py opens non-exclusively
    # and works). Force non-exclusive opens for this process.
    import serial as _serial
    _orig_for_url = _serial.serial_for_url
    def _for_url(port, exclusive=True, **kw):
        return _orig_for_url(port, exclusive=False, **kw)
    _serial.serial_for_url = _for_url
    esp = None
    try:
        # default-reset pulses DTR/RTS to put the chip in the
        # bootloader and hold it there, so once we connect the
        # wake window no longer matters.
        # Single attempt only: the wake window is a fraction of a
        # second, so retries inside the connect would burn it.
        # flash_once() returning quickly lets the caller re-poll
        # for the next wake instead. Once the stub flasher is
        # running, the chip stays in the bootloader and the USB
        # link is stable for the whole transfer, so no baud
        # upgrade is needed -- write_flash() alone failed during
        # its internal erase/stub handling, hence the explicit
        # run_stub() first (verified against the real board).
        esp = cmds.detect_chip(
            port=port, baud=115200, connect_mode="default-reset",
            connect_attempts=1)
        esp = cmds.run_stub(esp)
        cmds.write_flash(esp, entries, **kwargs)
        esp.hard_reset()
        print("Flash complete (hash verified by esptool).")
        return True
    except Exception as e:
        print(f"Flash via {port} failed: {type(e).__name__}: {e}", flush=True)
        return False
    finally:
        _serial.serial_for_url = _orig_for_url
        if esp is not None:
            try:
                esp.close()
            except Exception:
                pass


def main():
    ap = argparse.ArgumentParser(description="Poll for the ESP32-C3 and flash it.")
    ap.add_argument("--timeout", type=int, default=180,
                    help="seconds to keep polling (default 180)")
    ap.add_argument("--port", help="flash this fixed port once, no polling")
    ap.add_argument("--rebuild", action="store_true", help="ninja build first")
    ap.add_argument("--dry-run", action="store_true",
                    help="only wait for a port; do not flash")
    args = ap.parse_args()

    if not os.path.isfile(os.path.join(BUILD_DIR, "flash_args")):
        print(f"{BUILD_DIR}/flash_args missing -- building first", flush=True)
        args.rebuild = True
    if args.rebuild:
        rebuild()

    deadline = time.monotonic() + args.timeout
    attempt = 0
    while True:
        port = args.port or find_port()
        if port and (args.port or os.path.exists(port)):
            attempt += 1
            if args.dry_run:
                print(f"PORT UP: {port} (dry-run, not flashing)")
                return 0
            print(f"PORT UP: {port} (attempt {attempt}) -- flashing", flush=True)
            if flash_once(port):
                return 0
            print("Will keep polling until the timeout.", flush=True)
            if args.port:
                return 1
        if time.monotonic() >= deadline:
            print(f"Timed out after {args.timeout} s"
                  f" (port seen {attempt} time(s)).", flush=True)
            return 1
        time.sleep(0.02)  # wake windows can be a fraction of a second


if __name__ == "__main__":
    sys.exit(main())
