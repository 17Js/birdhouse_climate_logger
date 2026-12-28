#!/usr/bin/env python3
"""Terminal dashboard for birdhouse climate logger CSV logs.

Usage:
    python3 tools/analyze.py <log.csv>            # one file
    python3 tools/analyze.py /path/to/logs/       # all *.csv in a folder
    python3 tools/analyze.py                      # interactive: pick a file/folder
    python3 tools/analyze.py log.csv --chart sht41_humidity_rh
    python3 tools/analyze.py log.csv --from "2026-12-27 00:00" --to "2026-12-28 00:00"
    python3 tools/analyze.py log.csv --no-color

A copy of this script is also written by the firmware to
/sdcard/data/analyze.py, so it can be run straight from the card
(e.g. after downloading a log with tools/debug.py).

Stdlib only -- no numpy/matplotlib needed. Failed measurements are
the firmware's -999.00 sentinel and are excluded from statistics
(counted separately under "Data quality"). Each log's first line
is a '#' comment noting its timestamp basis ("timestamps: utc",
"local (...)", or "utc+local (...)"); rows use timestamp_utc when
present, else timestamp_local as wall-clock time.
"""

import argparse
import csv
import datetime
import glob
import os
import statistics
import sys

FAIL = -900.0  # sentinel is -999.00; anything this low is a failed read
SPARK = "▁▂▃▄▅▆▇█"

COLUMNS = [
    ("sht41_temperature_c", "SHT41 temp", "°C"),
    ("sht41_humidity_rh", "SHT41 humidity", "%RH"),
    ("bme280_temperature_c", "BME280 temp", "°C"),
    ("bme280_humidity_rh", "BME280 humidity", "%RH"),
    ("bme280_pressure_hpa", "BME280 pressure", "hPa"),
    ("temperature_c", "Fused temp", "°C"),
    ("humidity_rh", "Fused humidity", "%RH"),
    ("temperature_delta_c", "Δ temp SHT41-BME280", "°C"),
    ("humidity_delta_rh", "Δ humidity SHT41-BME280", "%RH"),
    ("battery_voltage", "Battery", "V"),
]

# Header aliases accepted for each canonical COLUMNS key, with a
# converter normalising the value to the canonical unit (deg C /
# hPa). The firmware writes temperature/pressure column suffixes
# from config.temperature_unit / config.pressure_unit, so files
# from different settings can be mixed in one run.
ALIASES = {
    "sht41_temperature_c": [("sht41_temperature_c", lambda v: v),
                            ("sht41_temperature_f", lambda v: (v - 32) * 5 / 9)],
    "bme280_temperature_c": [("bme280_temperature_c", lambda v: v),
                             ("bme280_temperature_f", lambda v: (v - 32) * 5 / 9)],
    "temperature_c": [("temperature_c", lambda v: v),
                      ("temperature_f", lambda v: (v - 32) * 5 / 9)],
    "temperature_delta_c": [("temperature_delta_c", lambda v: v),
                            ("temperature_delta_f", lambda v: v * 5 / 9)],
    "bme280_pressure_hpa": [("bme280_pressure_hpa", lambda v: v),
                            ("bme280_pressure_kpa", lambda v: v * 10),
                            ("bme280_pressure_atm", lambda v: v * 1013.25),
                            ("bme280_pressure_pa", lambda v: v / 100)],
}

# ANSI helpers -- disabled when stdout is not a TTY or --no-color.
class UI:
    def __init__(self, color):
        self.color = color and sys.stdout.isatty()

    def paint(self, text, *codes):
        if not self.color:
            return text
        return "\033[" + ";".join(str(c) for c in codes) + "m" + text + "\033[0m"

    def dim(self, s): return self.paint(s, 2)
    def bold(self, s): return self.paint(s, 1)
    def green(self, s): return self.paint(s, 32)
    def yellow(self, s): return self.paint(s, 33)
    def red(self, s): return self.paint(s, 31)
    def cyan(self, s): return self.paint(s, 36)

    def header(self, title):
        width = min(shutil_width(), 72)
        print()
        print(self.cyan("─" * width))
        print(self.bold(f"  {title}"))
        print(self.cyan("─" * width))

    def ok(self, s): return self.green("✓ " + s)
    def warn(self, s): return self.yellow("! " + s)
    def bad(self, s): return self.red("✗ " + s)


def shutil_width():
    import shutil
    return shutil.get_terminal_size().columns


def parse_time(text):
    for fmt in ("%Y-%m-%d %H:%M:%S", "%Y-%m-%d %H:%M", "%Y-%m-%dT%H:%M:%S"):
        try:
            return datetime.datetime.strptime(text, fmt)
        except ValueError:
            continue
    raise ValueError(f"cannot parse timestamp {text!r}; expected 'YYYY-MM-DD HH:MM:SS'")


def load_rows(paths):
    """Read CSV(s), returning (rows, errors). Rows are dicts with a
    parsed `dt` (UTC) and floats (None for missing/failed)."""
    rows, errors = [], []
    for path in paths:
        try:
            with open(path, newline="") as f:
                # Skip the firmware's leading '#' comment line(s) so
                # DictReader takes the real header as fieldnames.
                lines = (ln for ln in f if not ln.startswith("#"))
                for lineno, rec in enumerate(csv.DictReader(lines), start=2):
                    try:
                        row = {"source": path}
                        ts = (rec.get("timestamp_utc") or "").strip() or (rec.get("timestamp_local") or "").strip()
                        if not ts:
                            raise ValueError("no timestamp_utc or timestamp_local column")
                        row["dt"] = parse_time(ts)
                        for key, _label, _unit in COLUMNS:
                            v = None
                            for header, convert in ALIASES.get(key, [(key, lambda x: x)]):
                                raw = (rec.get(header) or "").strip()
                                if not raw:
                                    continue
                                try:
                                    v = convert(float(raw))
                                except ValueError:
                                    v = None
                                break
                            row[key] = v if (v is not None and v > FAIL) else None
                        row["timestamp_fallback"] = (rec.get("timestamp_fallback") or "0").strip() == "1"
                        rows.append(row)
                    except Exception as e:  # bad timestamp / short row: skip, don't abort
                        errors.append(f"{path}:{lineno}: {e}")
        except OSError as e:
            errors.append(f"{path}: {e}")
    rows.sort(key=lambda r: r["dt"])
    return rows, errors


def collect_paths(arg):
    if arg is None:
        return None
    if os.path.isdir(arg):
        found = sorted(glob.glob(os.path.join(arg, "*.csv")))
        return found
    return [arg] if os.path.isfile(arg) else []


def fmt(v, digits=2):
    return "  --  " if v is None else f"{v:>{digits + 4}.{digits}f}"


def stats(values):
    if not values:
        return None
    return {
        "n": len(values), "min": min(values), "max": max(values),
        "mean": statistics.fmean(values),
        "median": statistics.median(values),
        "stdev": statistics.pstdev(values) if len(values) > 1 else 0.0,
    }


def print_summary(ui, rows):
    ui.header("SUMMARY")
    if not rows:
        print(ui.bad("No valid rows."))
        return
    timed = [r for r in rows if not r["timestamp_fallback"]] or rows
    print(f"  Samples: {ui.bold(str(len(rows)))}   "
          f"Range: {ui.bold(timed[0]['dt'].strftime('%Y-%m-%d %H:%M'))}"
          f"  →  {ui.bold(timed[-1]['dt'].strftime('%Y-%m-%d %H:%M'))} UTC")
    print()
    print(f"  {'Metric':<20} {'n':>5} {'min':>10} {'max':>10} {'mean':>10} {'median':>10} {'±stdev':>10}")
    print(f"  {'-' * 20} {'-' * 5} {'-' * 10} {'-' * 10} {'-' * 10} {'-' * 10} {'-' * 10}")
    for key, label, unit in COLUMNS:
        s = stats([r[key] for r in rows if r[key] is not None])
        if s is None:
            print(f"  {label + ' (' + unit + ')':<20} {'0':>5}   (no valid readings)")
            continue
        print(f"  {label + ' (' + unit + ')':<20} {s['n']:>5} "
              f"{fmt(s['min']):>10} {fmt(s['max']):>10} {fmt(s['mean']):>10} "
              f"{fmt(s['median']):>10} {fmt(s['stdev']):>10}")


def print_comparison(ui, rows):
    """SHT41 vs BME280 side-by-side: they will be stationed in two
    different locations, so a constant offset is expected -- this
    shows the delta per row rather than merging them."""
    pairs_t = [(r["sht41_temperature_c"], r["bme280_temperature_c"]) for r in rows
               if r["sht41_temperature_c"] is not None and r["bme280_temperature_c"] is not None]
    pairs_h = [(r["sht41_humidity_rh"], r["bme280_humidity_rh"]) for r in rows
               if r["sht41_humidity_rh"] is not None and r["bme280_humidity_rh"] is not None]
    if not pairs_t and not pairs_h:
        return
    ui.header("SENSOR COMPARISON  (SHT41 − BME280, per row)")
    if pairs_t:
        d = [a - b for a, b in pairs_t]
        print(f"  Temperature: {len(d)} paired rows  "
              f"mean Δ {d and statistics.fmean(d):+.2f} °C   "
              f"median Δ {statistics.median(d):+.2f} °C   "
              f"range {min(d):+.2f} … {max(d):+.2f} °C")
    if pairs_h:
        d = [a - b for a, b in pairs_h]
        print(f"  Humidity:    {len(d)} paired rows  "
              f"mean Δ {d and statistics.fmean(d):+.2f} %RH   "
              f"median Δ {statistics.median(d):+.2f} %RH   "
              f"range {min(d):+.2f} … {max(d):+.2f} %RH")
    print(ui.dim("  A steady offset between sensors is normal (different locations);"))
    print(ui.dim("  a drifting or spiky Δ is the thing to watch."))


def print_quality(ui, rows, errors):
    ui.header("DATA QUALITY")
    fails = {key: sum(1 for r in rows if r[key] is None) for key, _l, _u in COLUMNS}
    for key, label, _u in COLUMNS:
        n = fails[key]
        print(f"  {label:<20} {ui.ok('all valid') if n == 0 else ui.bad(f'{n} failed / {len(rows)} rows')}")
    fb = sum(1 for r in rows if r["timestamp_fallback"])
    print(f"  {'Fallback timestamps':<20} {ui.ok('none') if fb == 0 else ui.warn(f'{fb} rows (RTC unreadable)')}")
    timed = [r for r in rows if not r["timestamp_fallback"]]
    if len(timed) > 1:
        gaps = [(b["dt"] - a["dt"]).total_seconds() for a, b in zip(timed, timed[1:])]
        print(f"  {'Median interval':<20} {statistics.median(gaps) / 60:.1f} min")
        print(f"  {'Largest gap':<20} {max(gaps) / 60:.1f} min")
    for e in errors[:10]:
        print(ui.warn(e))
    if len(errors) > 10:
        print(ui.dim(f"  ... and {len(errors) - 10} more parse errors"))


def sparkline(values, width):
    """Unicode block sparkline, downsampled by averaging to `width`."""
    if not values:
        return ""
    if len(values) > width:
        chunk = len(values) / width
        values = [statistics.fmean(values[int(i * chunk):max(int((i + 1) * chunk), int(i * chunk) + 1)])
                  for i in range(width)]
    lo, hi = min(values), max(values)
    if hi == lo:
        return SPARK[3] * len(values)
    return "".join(SPARK[min(7, int((v - lo) / (hi - lo) * 8))] for v in values)


def print_chart(ui, rows, key):
    label = next((l for k, l, _u in COLUMNS if k == key), key)
    unit = next((u for k, _l, u in COLUMNS if k == key), "")
    values = [r[key] for r in rows if r[key] is not None]
    ui.header(f"CHART — {label} ({unit})")
    if len(values) < 2:
        print(ui.bad(f"Need at least 2 valid readings; found {len(values)}."))
        return
    width = max(20, min(shutil_width() - 4, 100))
    print(f"  {ui.cyan(sparkline(values, width))}")
    print(f"  min {min(values):.2f} {unit}   max {max(values):.2f} {unit}   "
          f"mean {statistics.fmean(values):.2f} {unit}   ({len(values)} points, "
          f"{rows[0]['dt']:%Y-%m-%d %H:%M} → {rows[-1]['dt']:%Y-%m-%d %H:%M} UTC)")


def print_hourly(ui, rows, key=None):
    """Mean of each metric (or one metric) bucketed by UTC hour."""
    key = key or "sht41_temperature_c"
    label = next((l for k, l, _u in COLUMNS if k == key), key)
    unit = next((u for k, _l, u in COLUMNS if k == key), "")
    buckets = {}
    for r in rows:
        if r[key] is not None:
            buckets.setdefault(r["dt"].replace(minute=0, second=0), []).append(r[key])
    ui.header(f"HOURLY AVERAGE — {label} ({unit})")
    if not buckets:
        print(ui.bad("No valid readings for this metric."))
        return
    vals = [statistics.fmean(v) for v in buckets.values()]
    top = max(vals) if vals else 0
    for hour in sorted(buckets):
        mean = statistics.fmean(buckets[hour])
        bar = "█" * max(1, int(mean / top * 40)) if top else ""
        print(f"  {hour:%Y-%m-%d %H:00}  {mean:7.2f} {unit}  n={len(buckets[hour]):<3} {ui.cyan(bar)}")


def print_recent(ui, rows, count=15):
    ui.header(f"RECENT ROWS (last {count})")
    print(f"  {'UTC':<20} {'SHT41 °C':>9} {'SHT41 %RH':>10} {'BME °C':>8} {'BME %RH':>8} {'hPa':>9} {'Batt V':>8}")
    for r in rows[-count:]:
        print(f"  {r['dt']:%Y-%m-%d %H:%M:%S} {fmt(r['sht41_temperature_c']):>9} "
              f"{fmt(r['sht41_humidity_rh']):>10} {fmt(r['bme280_temperature_c']):>8} "
              f"{fmt(r['bme280_humidity_rh']):>8} {fmt(r['bme280_pressure_hpa']):>9} "
              f"{fmt(r['battery_voltage']):>8}")


def dashboard(ui, rows, chart_key, hourly_key, recent):
    print_summary(ui, rows)
    print_comparison(ui, rows)
    print_quality(ui, rows, [])
    if chart_key:
        print_chart(ui, rows, chart_key)
    if hourly_key:
        print_hourly(ui, rows, hourly_key)
    if recent:
        print_recent(ui, rows)


def interactive(ui, paths, rows, errors):
    """Menu loop: re-renders views on demand until 'q'."""
    while True:
        print()
        print(ui.bold("  Views: [1] summary  [2] comparison  [3] quality  "
                      "[4] chart  [5] hourly  [6] recent  [q] quit"))
        try:
            choice = input("  view> ").strip().lower()
        except (EOFError, KeyboardInterrupt):
            return
        if choice in ("q", "quit", ""):
            return
        if choice == "1":
            print_summary(ui, rows)
        elif choice == "2":
            print_comparison(ui, rows)
        elif choice == "3":
            print_quality(ui, rows, errors)
        elif choice == "4":
            key = input(f"  metric ({'/'.join(k for k, _l, _u in COLUMNS)})> ").strip()
            if key in {k for k, _l, _u in COLUMNS}:
                print_chart(ui, rows, key)
            else:
                print(ui.bad(f"Unknown metric {key!r}"))
        elif choice == "5":
            key = input(f"  metric ({'/'.join(k for k, _l, _u in COLUMNS)})> ").strip()
            print_hourly(ui, rows, key if key in {k for k, _l, _u in COLUMNS} else "sht41_temperature_c")
        elif choice == "6":
            print_recent(ui, rows)
        else:
            print(ui.warn("Unknown choice -- try 1-6 or q"))


def main():
    ap = argparse.ArgumentParser(description="Terminal dashboard for birdhouse logger CSVs.")
    ap.add_argument("path", nargs="?", help="a .csv file or a folder containing *.csv")
    ap.add_argument("--from", dest="start", metavar="YYYY-MM-DD[ HH:MM[:SS]]",
                    help="only rows at/after this UTC time")
    ap.add_argument("--to", dest="end", metavar="YYYY-MM-DD[ HH:MM[:SS]]",
                    help="only rows at/before this UTC time")
    ap.add_argument("--chart", choices=[k for k, _l, _u in COLUMNS],
                    help="draw a sparkline for this metric")
    ap.add_argument("--hourly", choices=[k for k, _l, _u in COLUMNS],
                    help="draw hourly averages for this metric")
    ap.add_argument("--recent", type=int, metavar="N", default=0,
                    help="show the last N rows")
    ap.add_argument("--interactive", action="store_true",
                    help="open the view menu after the summary")
    ap.add_argument("--no-color", action="store_true", help="disable ANSI colours")
    args = ap.parse_args()

    ui = UI(not args.no_color)
    paths = collect_paths(args.path)
    if paths is None:  # no argument: pick from the current directory
        paths = sorted(glob.glob("*.csv"))
        if not paths:
            print(ui.warn("No .csv files in the current directory."))
            try:
                typed = input("  Path to a .csv file or folder: ").strip()
            except (EOFError, KeyboardInterrupt):
                return
            paths = collect_paths(typed) or []
    if not paths:
        sys.exit(f"No CSV files found for {args.path!r}.")
    print(ui.dim(f"Loading {len(paths)} file(s): " + ", ".join(os.path.basename(p) for p in paths)))

    rows, errors = load_rows(paths)
    if args.start:
        rows = [r for r in rows if r["dt"] >= parse_time(args.start)]
    if args.end:
        rows = [r for r in rows if r["dt"] <= parse_time(args.end)]
    if errors:
        print(ui.warn(f"{len(errors)} row(s) could not be parsed (see quality view)."))

    dashboard(ui, rows, args.chart or "sht41_temperature_c",
              args.hourly or "sht41_temperature_c", args.recent)
    if args.interactive or (args.path is None and sys.stdin.isatty()):
        interactive(ui, paths, rows, errors)


if __name__ == "__main__":
    main()
