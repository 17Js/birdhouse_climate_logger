#!/usr/bin/env python3
"""Set the birdhouse logger's DS3231 RTC from the host.

Usage:
    python3 tools/set_time.py                    # use this machine's current local time
    python3 tools/set_time.py "2026-12-26 17:30:00"   # explicit local time
    python3 tools/set_time.py --port /dev/cu.usbmodem1101

Requires pyserial. The ESP-IDF venv has it:
    . ~/.espressif/tools/activate_idf_v6.1.1.sh
or install it yourself:  pip install pyserial

The script resets the board, waits for the serial time prompt, and
sends the time in the timezone configured in SD-card config.json
(the firmware converts local -> UTC with DST rules).

Prerequisite: set "wait_for_time_sync": true in config.json first
(the prompt is skipped otherwise). A successful set flips the flag
back to false in config.json automatically, so run this only when
you actually want a resync.
"""

import argparse
import datetime
import glob
import sys
import time

try:
    import serial
except ImportError:
    sys.exit(
        "pyserial not found. Activate the ESP-IDF environment first:\n"
        "  . ~/.espressif/tools/activate_idf_v6.1.1.sh\n"
        "or run:  pip install pyserial"
    )


def find_port(explicit, timeout=120.0):
    if explicit:
        return explicit
    # The board deep-sleeps between wakes and the USB port vanishes
    # with it, so poll instead of giving up on the first scan -- a
    # single-shot lookup failed whenever the board happened to be
    # asleep, even though a reset would have woken it.
    deadline = time.time() + timeout
    while True:
        ports = sorted(glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/cu.usbserial*"))
        if len(ports) == 1:
            return ports[0]
        if len(ports) > 1:
            sys.exit(f"Multiple serial devices found {ports}; pass --port explicitly.")
        if time.time() >= deadline:
            sys.exit("No /dev/cu.usbmodem* device found. Is the board plugged in? "
                     f"(Waited {timeout:g} s for a wake.)")
        time.sleep(0.2)


def main():
    ap = argparse.ArgumentParser(description="Set the logger's DS3231 RTC via USB.")
    ap.add_argument("local_time", nargs="?", metavar="LOCAL_TIME",
                    help="'YYYY-MM-DD HH:MM:SS' in the config timezone (default: now)")
    ap.add_argument("--port", help="serial port (default: first /dev/cu.usbmodem*)")
    ap.add_argument("--timeout", type=float, default=20.0,
                    help="seconds to wait for the prompt / confirmation")
    args = ap.parse_args()

    if args.local_time:
        try:
            datetime.datetime.strptime(args.local_time, "%Y-%m-%d %H:%M:%S")
        except ValueError:
            sys.exit(f"Bad LOCAL_TIME '{args.local_time}'; expected 'YYYY-MM-DD HH:MM:SS'")
        when = args.local_time
    else:
        when = datetime.datetime.now().astimezone().strftime("%Y-%m-%d %H:%M:%S")

    port = find_port(args.port, timeout=args.timeout)
    print(f"Setting RTC to local time {when} via {port} ...")
    ser = serial.Serial(port, 115200, timeout=0.2)
    # Reset the board (RTS pulse), then let it boot to the time prompt.
    ser.dtr = False
    ser.rts = True
    time.sleep(0.15)
    ser.rts = False

    deadline = time.time() + args.timeout
    buf = b""
    sent = False
    utc_seen_at = None
    while time.time() < deadline:
        try:
            data = ser.read(4096)
        except serial.SerialException as e:
            sys.exit(f"Serial error: {e}")
        if data:
            buf += data
            if utc_seen_at is None and b"[Time] UTC:" in buf:
                utc_seen_at = time.time()
        # Send on the prompt itself, or -- the prompt bytes are
        # occasionally lost in the reset race -- 2 s after the UTC
        # line, since the firmware blocks at the prompt either way.
        if not sent and (b"to skip" in buf or
                         (utc_seen_at is not None and time.time() - utc_seen_at > 2.0)):
            print("Sending time ...")
            ser.write(f"t {when}\n".encode())
            sent = True
        if sent and (b"RTC set:" in buf or b"Bad time format" in buf):
            break
        if b"Lifecycle cycle complete" in buf:
            break
    ser.close()

    out = buf.decode(errors="replace")
    tail = out[out.find("[Time]"):] if "[Time]" in out else out
    print(tail.strip())
    if b"RTC set:" in buf:
        print(f"OK: RTC set to {when} (local).")
    elif sent:
        sys.exit("Sent the time but saw no 'RTC set:' confirmation -- check the output above.")
    else:
        sys.exit('Timed out waiting for the time prompt. Is "wait_for_time_sync": true ' 
                 'in config.json, and is the board awake with an SD card present?')


if __name__ == "__main__":
    main()
