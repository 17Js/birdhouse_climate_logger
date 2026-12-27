#ifndef DEBUG_CONSOLE_H
#define DEBUG_CONSOLE_H

/* Interactive serial debug console, opened from app_main() after a
 * sample is written and before shutdown, only when
 * config.debug_console is true. Runs with the SD card mounted and
 * the load rail on, blocks until 'q' is typed, then returns so the
 * normal shutdown/deep-sleep path runs. Read-only: it can inspect
 * the card, config, RTC and identity, but changes nothing.
 *
 * Commands: help, ls [path], tree [path], cat <path>, info, config,
 *           time, q
 * Paths are confined to /sdcard (relative paths are treated as
 * relative to /sdcard; '..' and other escapes are rejected). */
void debug_console_run(void);

#endif // DEBUG_CONSOLE_H
