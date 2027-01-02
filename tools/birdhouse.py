#!/usr/bin/env python3
"""Unified command-line front-end for the Birdhouse Climate Logger.

One entry point over the existing tools, which are left untouched
and invoked as subprocesses so their behaviour (port polling,
reset pulses, esptool invocation, dashboard rendering) is exactly
what was tested:

    tools/birdhouse.py flash [--timeout SECONDS]      # build + USB flash (tools/flash.sh)
    tools/birdhouse.py build [--release [--bump major|minor|patch]]
                                                      # ninja build; --release
                                                      # bumps the version in
                                                      # CMakeLists.txt first
                                                      # (patch by default), builds,
                                                      # then copies the image to
                                                      # builds/firmware-<VERSION>.bin
    tools/birdhouse.py monitor [--reset] [--timeout N] [--port P] [--log FILE]
                                                      # sleep-aware monitor (tools/monitor.py);
                                                      # defaults --log to logs/monitor.log
    tools/birdhouse.py debug [--port P] [--no-reset] [--wait N] [--timeout N]
                             [--cmd CMD]...           # on-device debug console (tools/debug.py)
    tools/birdhouse.py time [LOCAL_TIME] [--port P] [--timeout N]
                                                      # set DS3231 RTC (tools/set_time.py)
    tools/birdhouse.py analyze [PATH] [analyze.py flags...]
                                                      # CSV dashboard (tools/analyze.py)
    tools/birdhouse.py config validate [FILE]         # check a local config.json copy
    tools/birdhouse.py config example [DEST]          # copy tools/config.example.json
    tools/birdhouse.py ports                          # list USB serial ports seen

Run with no arguments for an interactive menu (terminal only);
`tools/birdhouse.py --help` / `... <command> --help` for details.

Serial tools run under the ESP-IDF venv Python (pyserial lives
there); analyze/config use the current interpreter (stdlib only).
Override the venv Python with BIRDHOUSE_PYTHON.

Visibility: every run tees its stdout/stderr -- including
subprocess output from ninja/esptool/monitor -- to a timestamped
file in logs/ (logs/birdhouse-<YYYYMMDD-HHMMSS>-<command>.log)
and, for build/flash/monitor/debug/time, opens that file at
start so the run can be watched live. Suppress opening with
--no-open or BIRDHOUSE_NO_OPEN=1; the log is still written.
"""

import argparse
import contextlib
import datetime
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import threading

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(ROOT, "tools")
DEFAULT_VENV_PYTHON = os.path.expanduser(
    "~/.espressif/tools/python/v6.1.1/venv/bin/python")


def venv_python():
    override = os.environ.get("BIRDHOUSE_PYTHON")
    if override:
        return override
    if os.path.isfile(DEFAULT_VENV_PYTHON):
        return DEFAULT_VENV_PYTHON
    return sys.executable


# --- Run visibility: tee everything to a log file and open it ---
# Commands whose output the user wants to watch live; quick
# commands (ports/config/analyze/--help) are still logged but
# not opened, to avoid popping an editor for a one-liner.
OPEN_COMMANDS = {"build", "flash", "monitor", "debug", "time"}
_COMMANDS = OPEN_COMMANDS | {"analyze", "config", "ports"}
_tee_active = False
_orig_stdout = None
_orig_stderr = None
_log_f = None


def _no_open():
    return os.environ.get("BIRDHOUSE_NO_OPEN", "").strip().lower() in (
        "1", "true", "yes")


def _open_log(path):
    """Open the log in the OS default editor, detached and best-effort."""
    if _no_open():
        return
    opener = "open" if sys.platform == "darwin" else "xdg-open"
    if not shutil.which(opener):
        return
    try:
        subprocess.Popen([opener, path], stdin=subprocess.DEVNULL,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                         start_new_session=True)
    except OSError:
        pass


class _TeeText:
    """Text stream writing to the original stream and the run log."""

    def __init__(self, original):
        self._original = original

    def write(self, text):
        self._original.write(text)
        if _log_f is not None:
            try:
                _log_f.write(text.encode("utf-8", "replace"))
                _log_f.flush()
            except OSError:
                pass
        return len(text)

    def flush(self):
        self._original.flush()
        if _log_f is not None:
            try:
                _log_f.flush()
            except OSError:
                pass

    def __getattr__(self, name):
        return getattr(self._original, name)


@contextlib.contextmanager
def tee_log(command):
    """Log this run to logs/birdhouse-<timestamp>-<command>.log.

    Subprocess output is captured separately by popen_tee(); this
    context only tees birdhouse's own print() output. Nested
    invocations (the interactive menu re-entering main()) share
    the outer log instead of opening a new one.
    """
    global _tee_active, _orig_stdout, _orig_stderr, _log_f
    if _tee_active:
        yield None
        return
    _tee_active = True
    _orig_stdout, _orig_stderr = sys.stdout, sys.stderr
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    log_dir = os.path.join(ROOT, "logs")
    os.makedirs(log_dir, exist_ok=True)
    path = os.path.join(log_dir, f"birdhouse-{stamp}-{command}.log")
    _log_f = open(path, "wb", buffering=0)
    header = (f"# birdhouse {command}  {datetime.datetime.now().isoformat(timespec='seconds')}\n"
              f"# argv: {sys.argv[1:]}\n\n")
    _log_f.write(header.encode())
    sys.stdout, sys.stderr = _TeeText(_orig_stdout), _TeeText(_orig_stderr)
    if command in OPEN_COMMANDS:
        _open_log(path)
    print(f"[birdhouse] logging to {os.path.relpath(path, ROOT)}",
          file=sys.stderr)
    try:
        yield path
    finally:
        sys.stdout, sys.stderr = _orig_stdout, _orig_stderr
        _log_f.close()
        _log_f = None
        _tee_active = False


def popen_tee(argv, cwd=ROOT, env=None):
    """Run argv, echoing stdout/stderr to the terminal and the run log.

    stdin is inherited so interactive tools (monitor/debug) still
    get typed input. Returns the child's exit code.
    """
    if env is not None:
        env = dict(env)
        env["BIRDHOUSE_TEE_ACTIVE"] = "1"
    else:
        env = dict(os.environ)
        env["BIRDHOUSE_TEE_ACTIVE"] = "1"
    print(f"$ {' '.join(argv)}", file=sys.stderr)
    proc = subprocess.Popen(argv, cwd=cwd, env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def pump(stream, target):
        try:
            while True:
                chunk = stream.read(65536)
                if not chunk:
                    break
                try:
                    target.buffer.write(chunk)
                    target.buffer.flush()
                except (BrokenPipeError, ValueError):
                    pass
                if _log_f is not None:
                    try:
                        _log_f.write(chunk)
                        _log_f.flush()
                    except OSError:
                        pass
        except OSError:
            pass

    threads = [threading.Thread(target=pump, args=(proc.stdout, _orig_stdout or sys.stdout), daemon=True),
               threading.Thread(target=pump, args=(proc.stderr, _orig_stderr or sys.stderr), daemon=True)]
    for t in threads:
        t.start()
    rc = proc.wait()
    for t in threads:
        t.join(timeout=5)
    return rc


def run(argv, python=None):
    """Run a tool as a subprocess from the repo root; return its exit code."""
    if python is None:
        python = venv_python()
    return popen_tee(argv)


def firmware_version():
    with open(os.path.join(ROOT, "CMakeLists.txt")) as f:
        m = re.search(r"project\(\S+\s+VERSION\s+([0-9.]+)\)", f.read())
    return m.group(1) if m else "unknown"


def parse_version(text):
    """'X.Y.Z' -> (X, Y, Z) of ints, or None if not exactly three numbers."""
    parts = text.split(".")
    if len(parts) != 3 or not all(p.isdigit() for p in parts):
        return None
    return tuple(int(p) for p in parts)


def bump_version(version, part):
    """Next version after bumping major/minor/patch; resets lower parts."""
    v = parse_version(version)
    if v is None:
        return None
    major, minor, patch = v
    if part == "major":
        major, minor, patch = major + 1, 0, 0
    elif part == "minor":
        minor, patch = minor + 1, 0
    else:  # patch
        patch += 1
    return f"{major}.{minor}.{patch}"


def set_cmakelists_version(new_version):
    """Rewrite only the VERSION argument of project(); return False on no match."""
    path = os.path.join(ROOT, "CMakeLists.txt")
    with open(path) as f:
        text = f.read()
    new_text, n = re.subn(r"(project\(\S+\s+VERSION\s+)[0-9.]+\)",
                         rf"\g<1>{new_version})", text, count=1)
    if n != 1:
        return False
    with open(path, "w") as f:
        f.write(new_text)
    return True


def cmd_build(args):
    if args.bump is not None and not args.release:
        print("--bump only applies with --release", file=sys.stderr)
        return 2
    env = dict(os.environ)
    env.setdefault("IDF_PATH", os.path.expanduser("~/.espressif/v6.1.1/esp-idf"))
    env.setdefault("IDF_TOOLS_PATH", os.path.expanduser("~/.espressif/tools"))
    ninja = os.path.expanduser("~/.espressif/tools/ninja/1.12.1/ninja")
    if not os.path.isfile(ninja):
        print(f"ninja not found at {ninja}", file=sys.stderr)
        return 1
    version = None
    if args.release:
        # Bump BEFORE building: the version is baked into the
        # binary via esp_app_desc, and the SD updater skips an
        # image whose embedded version matches the running one --
        # so a release must never reuse the previous number. If
        # the build then fails, CMakeLists.txt stays bumped and
        # the next --release bumps again (a skipped number is
        # harmless); the copy below only happens on success.
        current = firmware_version()
        version = bump_version(current, args.bump or "patch")
        if version is None:
            print(f"Cannot bump unrecognised version '{current}' in CMakeLists.txt; "
                  "fix it by hand and retry", file=sys.stderr)
            return 1
        if not set_cmakelists_version(version):
            print("Could not find a project() VERSION line in CMakeLists.txt", file=sys.stderr)
            return 1
        print(f"Bumping version {current} -> {version} in CMakeLists.txt")
    rc = popen_tee([ninja, "-C", "build"], cwd=ROOT, env=env)
    if rc != 0:
        if args.release:
            print(f"Build failed; CMakeLists.txt is already bumped to {version} "
                  "(no builds/ copy made)", file=sys.stderr)
        return rc
    if not args.release:
        return 0
    dest_dir = os.path.join(ROOT, "builds")
    os.makedirs(dest_dir, exist_ok=True)
    dest = os.path.join(dest_dir, f"firmware-{version}.bin")
    shutil.copyfile(os.path.join(ROOT, "build", "birdhouse_climate_logger.bin"), dest)
    print(f"Release image: {os.path.relpath(dest, ROOT)} (version {version})")
    return 0


def cmd_flash(args):
    argv = ["bash", os.path.join(TOOLS, "flash.sh")]
    if args.timeout is not None:
        argv += ["--timeout", str(args.timeout)]
    return popen_tee(argv)


def cmd_monitor(args):
    argv = [venv_python(), os.path.join(TOOLS, "monitor.py")]
    if args.reset:
        argv.append("--reset")
    if args.timeout:
        argv += ["--timeout", str(args.timeout)]
    if args.port:
        argv += ["--port", args.port]
    argv += ["--log", args.log or os.path.join(ROOT, "logs", "monitor.log")]
    return run(argv)


def cmd_debug(args):
    argv = [venv_python(), os.path.join(TOOLS, "debug.py")]
    if args.port:
        argv += ["--port", args.port]
    if args.no_reset:
        argv.append("--no-reset")
    if args.wait is not None:
        argv += ["--wait", str(args.wait)]
    if args.timeout is not None:
        argv += ["--timeout", str(args.timeout)]
    for cmd in args.cmd or []:
        argv += ["--cmd", cmd]
    return run(argv)


def cmd_time(args):
    argv = [venv_python(), os.path.join(TOOLS, "set_time.py")]
    if args.local_time:
        argv.append(args.local_time)
    if args.port:
        argv += ["--port", args.port]
    if args.timeout is not None:
        argv += ["--timeout", str(args.timeout)]
    return run(argv)


def _config_schema():
    """Key -> expected JSON type, mirroring config_manager.c's loader."""
    return {
        "card_id": str, "firmware_id": str, "software_id": str,
        "sample_interval_min": (int, float), "sample_interval_sec": (int, float),
        "timezone": str, "timestamp_mode": str, "sensor_columns": str,
        "include_deltas": bool, "humidity_averaging_enabled": bool,
        "humidity_average_samples": (int, float),
        "sht41_humidity_offset_rh": (int, float), "bme280_humidity_offset_rh": (int, float),
        "calibrate_humidity": bool, "sht41_temperature_offset_c": (int, float),
        "bme280_temperature_offset_c": (int, float), "calibrate_temperature": bool,
        "temperature_unit": str, "pressure_unit": str,
        "sd_firmware_update": bool, "min_battery_voltage": (int, float),
        "wait_for_time_sync": bool, "awake_hold_sec": (int, float),
        "sd_fail_hold_sec": (int, float), "log_level_serial": str,
        "log_level_file": str, "new_log_on_poweron": bool,
        "custom_log_name": str, "active_log_READ_ONLY": str, "active_log": str,
        "debug_console": bool, "status_led_indicators": bool,
        "simulated_deep_sleep": bool,
        "error_log_max_bytes": (int, float),
    }


def _strip_json_comments(text):
    """Remove // and /* */ comments outside string literals, so
    commented config files validate the same way the firmware
    parses them. Unterminated block comments swallow the rest."""
    out, i, in_str = [], 0, False
    while i < len(text):
        c = text[i]
        if in_str:
            out.append(c)
            if c == "\\" and i + 1 < len(text):
                out.append(text[i + 1]); i += 2; continue
            if c == '"':
                in_str = False
            i += 1; continue
        if c == '"':
            in_str = True; out.append(c); i += 1; continue
        if text.startswith("//", i):
            while i < len(text) and text[i] != "\n":
                out.append(" "); i += 1
            continue
        if text.startswith("/*", i):
            i += 2
            while i < len(text) and not text.startswith("*/", i):
                out.append("\n" if text[i] == "\n" else " "); i += 1
            i = min(i + 2, len(text))
            continue
        out.append(c); i += 1
    return "".join(out)


def cmd_config_validate(args):
    path = args.path or os.path.join(ROOT, "config.json")
    try:
        with open(path) as f:
            cfg = json.loads(_strip_json_comments(f.read()))
    except FileNotFoundError:
        print(f"not found: {path} (use 'birdhouse config example <dest>' to start one)")
        return 1
    except json.JSONDecodeError as e:
        print(f"INVALID JSON: {path}: {e}")
        return 1
    if not isinstance(cfg, dict):
        print(f"INVALID: {path} top level must be a JSON object")
        return 1
    problems = []
    for key, expected in _config_schema().items():
        if key not in cfg:
            continue
        value = cfg[key]
        # bool is a subclass of int in Python; keep the checks honest.
        if expected is bool:
            ok = isinstance(value, bool)
        elif isinstance(expected, tuple):
            ok = isinstance(value, expected) and not isinstance(value, bool)
        else:
            ok = isinstance(value, expected)
        if not ok:
            problems.append(f"{key}: expected {expected}, got {type(value).__name__}")
    # Enum and range checks mirroring the firmware loader (which
    # clamps/rejects out-of-range values, so flagging them here
    # catches hand edits before they hit the card). Numeric
    # checks skip bools, which are ints in Python.
    _enums = {
        "timestamp_mode": {"both", "utc", "local"},
        "sensor_columns": {"both", "sht41", "bme280", "fused"},
        "temperature_unit": {"celsius", "c", "fahrenheit", "f"},
        "pressure_unit": {"hpa", "kpa", "atm", "pa"},
        "log_level_serial": {"none", "error", "warn", "warning", "info", "debug", "verbose"},
        "log_level_file": {"none", "error", "warn", "warning", "info", "debug", "verbose"},
    }
    _ranges = {
        "sample_interval_min": (0.05, 1440), "awake_hold_sec": (0, 3600),
        "sd_fail_hold_sec": (0, 3600), "min_battery_voltage": (0, 4.2),
        "humidity_average_samples": (1, 10),
        "sht41_humidity_offset_rh": (-20, 20), "bme280_humidity_offset_rh": (-20, 20),
        "sht41_temperature_offset_c": (-10, 10), "bme280_temperature_offset_c": (-10, 10),
        "error_log_max_bytes": (4096, 1048576),
    }
    for key, allowed in _enums.items():
        if isinstance(cfg.get(key), str) and cfg[key].lower() not in allowed:
            problems.append(f"{key}: expected one of {sorted(allowed)}, got {cfg[key]!r}")
    for key, (lo, hi) in _ranges.items():
        v = cfg.get(key)
        if isinstance(v, (int, float)) and not isinstance(v, bool) and not (lo <= v <= hi):
            problems.append(f"{key}: expected {lo}..{hi}, got {v!r}")
    unknown = sorted(set(cfg) - set(_config_schema()))
    if problems:
        print(f"INVALID {path}:")
        for p in problems:
            print(f"  - {p}")
        return 1
    print(f"OK {path}: {len(cfg)} keys, types valid"
          + (f"; unknown keys (ignored by firmware): {', '.join(unknown)}" if unknown else ""))
    return 0


def cmd_config_example(args):
    dest = args.dest or os.path.join(ROOT, "config.json")
    shutil.copyfile(os.path.join(TOOLS, "config.example.json"), dest)
    print(f"wrote {dest}")
    return 0


def cmd_ports(_args):
    ports = sorted(glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/cu.usbserial*"))
    if not ports:
        print("no USB serial ports present (board is deep-sleeping or unplugged)")
        return 1
    for p in ports:
        print(p)
    return 0


def interactive_menu():
    menu = [
        ("flash", "Build and flash via USB (polls for a wake window)"),
        ("monitor", "Serial monitor (sleep-aware, logs to logs/monitor.log)"),
        ("debug", "On-device debug console (needs debug_console: true)"),
        ("time", "Set the DS3231 RTC from this machine"),
        ("analyze", "CSV log dashboard"),
        ("build", "Build only (--release bumps version and copies to builds/)"),
        ("ports", "List USB serial ports"),
        ("quit", "Exit"),
    ]
    while True:
        print("\nBirdhouse Climate Logger — pick a tool:")
        for i, (name, desc) in enumerate(menu, 1):
            print(f"  {i}) {name:8} {desc}")
        try:
            choice = input("choice: ").strip()
        except (EOFError, KeyboardInterrupt):
            print()
            return 0
        if not choice:
            continue
        if choice.isdigit() and 1 <= int(choice) <= len(menu):
            name, _ = menu[int(choice) - 1]
        elif choice in dict(menu):
            name = choice
        else:
            print("unknown choice")
            continue
        if name == "quit":
            return 0
        # Re-enter the real parser for this subcommand, with no extra
        # args; each tool then uses its own defaults/prompts. Loop
        # back to the menu afterwards instead of exiting the tool.
        main([name])
        continue


def main(argv):
    parser = argparse.ArgumentParser(
        prog="birdhouse", description=__doc__.splitlines()[1])
    sub = parser.add_subparsers(dest="command")

    p = sub.add_parser("build", help="ninja build")
    p.add_argument("--release", action="store_true",
                   help="bump the version in CMakeLists.txt first, then build and "
                        "copy the image to builds/firmware-<VERSION>.bin")
    p.add_argument("--bump", choices=["major", "minor", "patch"], default=None,
                   help="which part to bump with --release (default: patch)")
    p.set_defaults(func=cmd_build)

    p = sub.add_parser("flash", help="build + poll + flash (tools/flash.sh)")
    p.add_argument("--timeout", type=int, default=None,
                   help="seconds to poll for a wake window (flash.sh default: 180)")
    p.set_defaults(func=cmd_flash)

    p = sub.add_parser("monitor", help="sleep-aware serial monitor")
    p.add_argument("--reset", action="store_true", help="reset the chip on connect")
    p.add_argument("--timeout", type=int, default=0, help="stop after N seconds (0 = forever)")
    p.add_argument("--port", help="fixed port, no polling")
    p.add_argument("--log", help="log file (default: logs/monitor.log)")
    p.set_defaults(func=cmd_monitor)

    p = sub.add_parser("debug", help="on-device debug console")
    p.add_argument("--port", help="serial port (default: poll /dev/cu.usbmodem*)")
    p.add_argument("--no-reset", action="store_true")
    p.add_argument("--wait", type=float, default=None)
    p.add_argument("--timeout", type=float, default=None)
    p.add_argument("--cmd", action="append", default=[],
                   help="batch command (repeatable; then exit)")
    p.set_defaults(func=cmd_debug)

    p = sub.add_parser("time", help="set the DS3231 RTC via USB")
    p.add_argument("local_time", nargs="?", metavar="LOCAL_TIME",
                   help="local time 'YYYY-MM-DD HH:MM:SS' (default: now)")
    p.add_argument("--port")
    p.add_argument("--timeout", type=float, default=None)
    p.set_defaults(func=cmd_time)

    # "analyze" is intercepted in main() before argparse runs, so
    # every flag after it forwards verbatim to tools/analyze.py.
    # This entry only keeps it visible in --help listings.
    sub.add_parser("analyze", help="CSV log dashboard (all flags forwarded to tools/analyze.py)")

    p = sub.add_parser("config", help="inspect local config.json copies")
    config_sub = p.add_subparsers(dest="config_command", required=True)
    pv = config_sub.add_parser("validate", help="check JSON validity and key types")
    pv.add_argument("path", nargs="?", default=None)
    pv.set_defaults(func=cmd_config_validate)
    pe = config_sub.add_parser("example", help="copy tools/config.example.json")
    pe.add_argument("dest", nargs="?", default=None)
    pe.set_defaults(func=cmd_config_example)

    p = sub.add_parser("ports", help="list USB serial ports")
    p.set_defaults(func=cmd_ports)

    if not argv:
        if sys.stdin.isatty():
            return interactive_menu()
        parser.print_help()
        return 0
    if argv[0] == "analyze":
        # Forward everything verbatim. Routing through argparse's
        # REMAINDER breaks when the first forwarded token is a flag
        # (e.g. `analyze --help` / `analyze --no-color <path>`):
        # argparse intercepts it as its own option.
        return popen_tee(
            [sys.executable, os.path.join(TOOLS, "analyze.py")] + argv[1:])
    args = parser.parse_args(argv)
    if not hasattr(args, "func"):
        parser.print_help()
        return 0
    return args.func(args)


def _dispatch(argv):
    """main() body, wrapped so every run is teed to logs/."""
    # Strip a global --no-open before the subcommand token only;
    # a --no-open after it belongs to the subcommand's own args
    # (analyze forwards everything verbatim). Set the env flag
    # BEFORE entering tee_log, or the log opens first.
    rest = list(argv)
    no_open = False
    while rest and rest[0] == "--no-open":
        rest.pop(0)
        no_open = True
    if rest and rest[0] in ("-h", "--help"):
        return main(rest)  # help is instant; skip the log file
    if no_open:
        os.environ["BIRDHOUSE_NO_OPEN"] = "1"
    command = rest[0] if rest and rest[0] in _COMMANDS else "menu"
    with tee_log(command) as log_path:
        rc = main(rest)
        if log_path is not None and _log_f is not None:
            try:
                _log_f.write(f"\n# exit {rc}\n".encode())
            except OSError:
                pass
        return rc


# main() is re-entered by _dispatch() and by the interactive menu;
# guard against infinite recursion with a flag on the function.
_real_main = main


def main(argv):  # noqa: F811 - wrapper installed below
    if getattr(main, "_in_dispatch", False):
        return _real_main(argv)
    main._in_dispatch = True
    try:
        return _dispatch(argv)
    finally:
        main._in_dispatch = False


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
