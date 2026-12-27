#!/usr/bin/env python3
"""Interactive serial debugging session for the birdhouse logger.

Waits for the board's USB port, (by default) resets it so it boots
straight into a fresh sample, then -- once the firmware's debug
console appears -- gives you a local menu that forwards commands to
the on-device console (`ls`, `tree`, `cat`, `info`, `config`,
`time`) and prints the replies. `q` quits the console and the board
goes back to deep sleep.

Usage:
    python3 tools/debug.py                       # interactive menu
    python3 tools/debug.py --cmd "tree" --cmd "info"   # batch, then exit
    python3 tools/debug.py --port /dev/cu.usbmodem101
    python3 tools/debug.py --no-reset            # wait passively for a wake

Requires pyserial. The ESP-IDF venv has it:
    . ~/.espressif/tools/activate_idf_v6.1.1.sh
or install it yourself:  pip install pyserial

Prerequisite: set "debug_console": true in /sdcard/config.json first.
The firmware only reads that flag when it loads the config, and
there is no serial command path to enable it before the console
opens (adding one would race the console's own stdin handling), so
the board must be reset with the flag already set. The script
resets the board for you once it finds the port; if the console
banner never appears, check the flag (and that an SD card is
present -- without one the console is skipped).
"""

import argparse
import glob
import os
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

BANNER = b"=== Debug console"
PROMPT = b"debug> "


def find_ports(explicit):
    if explicit:
        return [explicit]
    return sorted(glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/cu.usbserial*"))


def pulse_reset(ser):
    """RTS pulse: reboot the board (same as set_time.py)."""
    ser.dtr = False
    ser.rts = True
    time.sleep(0.15)
    ser.rts = False


def read_until(ser, needle, timeout, idle_timeout=1.5, start=b""):
    """Read until `needle` appears in the buffer or `timeout` expires.

    If no `needle` arrives but data stops flowing for `idle_timeout`
    seconds, return what was collected (the firmware may have
    printed a reply without the expected marker). Returns bytes.
    """
    buf = bytearray(start)
    deadline = time.time() + timeout
    last_data = time.time()
    while time.time() < deadline:
        try:
            chunk = ser.read(4096)
        except serial.SerialException as e:
            raise RuntimeError(f"serial error: {e}")
        if chunk:
            buf += chunk
            last_data = time.time()
            if needle in buf:
                return bytes(buf)
        elif time.time() - last_data > idle_timeout:
            return bytes(buf)
    return bytes(buf)


def open_port(port):
    ser = serial.Serial(port, 115200, timeout=0.2)
    # Opening with DTR/RTS defaults may reset the board; the caller
    # pulses explicitly when it wants a fresh boot, so settle the
    # lines first and drain any boot chatter.
    ser.dtr = False
    ser.rts = False
    time.sleep(0.1)
    ser.reset_input_buffer()
    return ser


def wait_for_console(port, timeout, do_reset):
    """Open `port` (resetting if asked) and wait for the banner."""
    print(f"Connecting to {port} ...")
    ser = open_port(port)
    if do_reset:
        pulse_reset(ser)
        print("Reset issued; waiting for the debug console ...")
    buf = read_until(ser, BANNER, timeout)
    if BANNER not in buf:
        ser.close()
        raise RuntimeError(
            "Debug console banner never appeared. Is \"debug_console\": true "
            "in /sdcard/config.json, and is an SD card present? "
            f"Last output received:\n{buf.decode(errors='replace')[-1200:]}"
        )
    # Consume up to and including the first prompt.
    buf = read_until(ser, PROMPT, timeout=10.0, start=buf)
    return ser, buf


def wait_for_port(explicit, wait_seconds, do_reset, banner_timeout):
    """Poll for a USB port, then connect. Returns (ser, banner_buf)."""
    deadline = time.time() + wait_seconds
    while True:
        ports = find_ports(explicit)
        if ports:
            if explicit or len(ports) == 1:
                return wait_for_console(ports[0], banner_timeout, do_reset)
            print(f"Multiple serial devices found {ports}; "
                  f"waiting for a single one or pass --port ...")
        if time.time() > deadline:
            raise RuntimeError(
                f"No usable USB port appeared within {wait_seconds:g} s. "
                "Is the board plugged in? With --reset it only needs to "
                "be awake once; without it, wait for a sample wake."
            )
        time.sleep(0.5)


def send_command(ser, line, timeout=15.0):
    """Send one command, return the raw reply (up to the next prompt)."""
    ser.write((line + "\n").encode())
    ser.flush()
    return read_until(ser, PROMPT, timeout)


def print_reply(raw):
    text = raw.decode(errors="replace")
    # Drop the trailing prompt and the command echo if present.
    text = text.split(PROMPT.decode())[0]
    if text.strip():
        print(text.rstrip())


def cmd_download(ser, path, dest):
    raw = send_command(ser, f"cat {path}")
    body = raw.decode(errors="replace")
    start = body.find("\n")
    end = body.rfind("\n--- end ---")
    if start == -1 or end == -1 or end <= start:
        print("Download failed -- 'cat' did not return a file body:")
        print_reply(raw)
        return False
    # end indexes the newline just before '--- end ---'; keep it so
    # the file's final newline survives the round trip.
    data = body[start + 1:end + 1].encode()
    with open(dest, "wb") as f:
        f.write(data)
    print(f"Saved {len(data)} bytes from {path} to {dest}")
    return True


LOCAL_HELP = """\
Local debug menu (commands are forwarded to the board):
  ls [path]            list a directory on the SD card
  tree [path]          recursive SD listing
  cat <path>            print a file (first 64 KiB)
  info | config         identity / active config
  time                 UTC + local RTC time
  download <path> [dest]  cat a file and save it locally (default dest: basename)
  reset                reset the board and re-wait for the console
  help                 this help
  q                    quit the console and go to deep sleep
"""


def run_batch(ser, cmds):
    for cmd in cmds:
        print(f"\n>>> {cmd}")
        print_reply(send_command(ser, cmd))
    print("\n>>> q")
    send_command(ser, "q", timeout=5.0)
    print("Console closed; board should now go to deep sleep.")


def run_interactive(ser, args):
    print(LOCAL_HELP)
    while True:
        try:
            line = input("debug> ").strip()
        except EOFError:
            line = "q"
        except KeyboardInterrupt:
            print("\n(interrupted -- quitting console)")
            line = "q"
        if not line:
            continue
        parts = line.split(None, 1)
        cmd = parts[0].lower()
        if cmd in ("q", "quit", "exit"):
            print(">>> q")
            send_command(ser, "q", timeout=5.0)
            print("Console closed; board should now go to deep sleep.")
            return
        if cmd == "help":
            print(LOCAL_HELP)
            continue
        if cmd == "reset":
            try:
                port = args.port or find_ports(None)[0]
                ser.close()
                print("Resetting and reconnecting ...")
                ser, _ = wait_for_console(port, args.timeout, True)
            except (RuntimeError, serial.SerialException) as e:
                print(f"Reset/reconnect failed: {e}")
                return
            continue
        if cmd == "download":
            if len(parts) < 2:
                print("Usage: download <path> [local-destination]")
                continue
            dest_parts = parts[1].split(None, 1)
            path = dest_parts[0]
            dest = dest_parts[1].strip() if len(dest_parts) > 1 else os.path.basename(path.rstrip("/"))
            try:
                cmd_download(ser, path, dest)
            except (RuntimeError, serial.SerialException) as e:
                print(f"Download failed: {e}")
            continue
        try:
            print_reply(send_command(ser, line))
        except (RuntimeError, serial.SerialException) as e:
            print(f"Send failed: {e}")
            return


def main():
    ap = argparse.ArgumentParser(description="Serial debug console for the birdhouse logger.")
    ap.add_argument("--port", help="serial port (default: poll /dev/cu.usbmodem*)")
    ap.add_argument("--wait", type=float, default=120.0,
                    help="seconds to poll for a USB port (default 120)")
    ap.add_argument("--timeout", type=float, default=20.0,
                    help="seconds to wait for the console banner after connect (default 20)")
    ap.add_argument("--no-reset", action="store_true",
                    help="do not reset the board; wait for a natural wake instead")
    ap.add_argument("--cmd", action="append", default=[],
                    help="run a firmware command and exit (repeatable)")
    args = ap.parse_args()

    try:
        ser, _banner = wait_for_port(args.port, args.wait, not args.no_reset, args.timeout)
    except RuntimeError as e:
        sys.exit(str(e))
    try:
        if args.cmd:
            run_batch(ser, args.cmd)
        else:
            run_interactive(ser, args)
    except (RuntimeError, serial.SerialException) as e:
        print(f"Session ended: {e}", file=sys.stderr)
        sys.exit(1)
    finally:
        ser.close()


if __name__ == "__main__":
    main()
