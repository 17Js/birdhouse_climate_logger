#include "debug_console.h"

#include "config_manager.h"
#include "rtc_manager.h"
#include "sd_card_manager.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static const char *TAG = "DEBUG";

#define ROOT "/sdcard"
#define MAX_ENTRIES 256
#define MAX_TREE_ENTRIES 512
#define MAX_TREE_DEPTH 4
#define CAT_MAX_BYTES (64 * 1024)

/* Same blocking-read pattern as the time-set prompt in main.c: the
 * first read after a reset can return spurious EOF, so retry until
 * a newline arrives instead of giving up. */
static bool read_line_blocking(char *out, size_t out_size) {
    size_t n = 0;
    for (;;) {
        int c = getchar();
        if (c == EOF) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (c == '\n') {
            out[n] = '\0';
            return true;
        }
        if (c == '\r' || n + 1 >= out_size) {
            continue;
        }
        out[n++] = (char)c;
    }
}

static void print_help(void) {
    printf("Debug console commands:\n"
           "  ls [path]       List a directory (default /sdcard), sorted by name\n"
           "  tree [path]     Recursive listing (default /sdcard, max depth %d)\n"
           "  cat <path>      Print a file (first %d bytes only)\n"
           "  info            Identity, config summary, wake cause, SD state\n"
           "  config          Print the active config values\n"
           "  time            Print UTC and local RTC time\n"
           "  help            This help\n"
           "  q               Quit the console and go to deep sleep\n"
           "Paths may be absolute under /sdcard or relative to /sdcard.\n",
           MAX_TREE_DEPTH, CAT_MAX_BYTES);
    fflush(stdout);
}

/* Resolve `input` (absolute under /sdcard, or relative to /sdcard)
 * into an absolute path under ROOT. Rejects '..' components and
 * anything that would escape the card. Returns false on rejection. */
static bool resolve_path(const char *input, char *out, size_t out_size) {
    const char *rel = input;
    if (rel[0] == '/') {
        if (strncmp(rel, ROOT, strlen(ROOT)) != 0 ||
            (rel[strlen(ROOT)] != '\0' && rel[strlen(ROOT)] != '/')) {
            return false;
        }
        rel += strlen(ROOT);
        if (rel[0] == '/') rel++;
        if (rel[0] == '\0') {
            snprintf(out, out_size, "%s", ROOT);
            return true;
        }
    }
    /* Reject '..' as a whole component (a filename like 'a..b' is fine). */
    for (const char *p = rel; *p; ) {
        while (*p == '/') p++;
        const char *start = p;
        while (*p && *p != '/') p++;
        if (p - start == 2 && start[0] == '.' && start[1] == '.') return false;
    }
    if (snprintf(out, out_size, "%s/%s", ROOT, rel) >= (int)out_size) return false;
    return true;
}

static void format_mtime(time_t t, char *buf, size_t size) {
    struct tm local_tm;
    if (localtime_r(&t, &local_tm) == NULL) {
        snprintf(buf, size, "----/--/-- --:--:--");
        return;
    }
    format_timestamp(&local_tm, buf, size);
}

typedef struct {
    char name[256];
    char full[256];
    bool is_dir;
    long size;
    time_t mtime;
} dir_entry_t;

static int entry_cmp(const void *a, const void *b) {
    return strcmp(((const dir_entry_t *)a)->name, ((const dir_entry_t *)b)->name);
}

static bool collect_dir(const char *path, dir_entry_t *entries, size_t max_entries, size_t *count) {
    DIR *d = opendir(path);
    if (d == NULL) {
        printf("Cannot open directory '%s' (errno %d)\n", path, errno);
        fflush(stdout);
        return false;
    }
    *count = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        if (*count >= max_entries) {
            printf("  ... (listing truncated at %d entries)\n", (int)max_entries);
            break;
        }
        dir_entry_t *e = &entries[*count];
        snprintf(e->name, sizeof(e->name), "%s", ent->d_name);
        if (snprintf(e->full, sizeof(e->full), "%s/%s", path, ent->d_name) >= (int)sizeof(e->full)) {
            continue; /* Path too deep for the entry buffer; skip it. */
        }
        struct stat st;
        if (stat(e->full, &st) == 0) {
            e->is_dir = S_ISDIR(st.st_mode);
            e->size = (long)st.st_size;
            e->mtime = st.st_mtime;
        } else {
            e->is_dir = false;
            e->size = -1;
            e->mtime = 0;
        }
        (*count)++;
    }
    closedir(d);
    qsort(entries, *count, sizeof(dir_entry_t), entry_cmp);
    return true;
}

static void cmd_ls(const char *arg) {
    char path[256];
    if (arg == NULL || arg[0] == '\0') {
        snprintf(path, sizeof(path), "%s", ROOT);
    } else if (!resolve_path(arg, path, sizeof(path))) {
        printf("Invalid path '%s' -- paths must stay under /sdcard\n", arg);
        fflush(stdout);
        return;
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        printf("No such file or directory: '%s' (errno %d)\n", path, errno);
        fflush(stdout);
        return;
    }
    if (!S_ISDIR(st.st_mode)) {
        char mtime[32];
        format_mtime(st.st_mtime, mtime, sizeof(mtime));
        printf("%s  %ld bytes  %s\n", path, (long)st.st_size, mtime);
        fflush(stdout);
        return;
    }
    dir_entry_t entries[MAX_ENTRIES];
    size_t count = 0;
    if (!collect_dir(path, entries, MAX_ENTRIES, &count)) return;
    printf("%s:\n", path);
    for (size_t i = 0; i < count; i++) {
        char mtime[32];
        format_mtime(entries[i].mtime, mtime, sizeof(mtime));
        if (entries[i].is_dir) {
            printf("  d  %-48s  %s\n", entries[i].name, mtime);
        } else {
            printf("  -  %-48s  %6ld bytes  %s\n", entries[i].name, entries[i].size, mtime);
        }
    }
    if (count == 0) printf("  (empty)\n");
    fflush(stdout);
}

static int s_tree_count;
static void tree_walk(const char *path, int depth) {
    if (depth > MAX_TREE_DEPTH || s_tree_count >= MAX_TREE_ENTRIES) {
        if (depth == MAX_TREE_DEPTH + 1 || s_tree_count >= MAX_TREE_ENTRIES) {
            printf("%*s... (truncated)\n", depth * 2, "");
        }
        return;
    }
    dir_entry_t entries[MAX_ENTRIES];
    size_t count = 0;
    if (!collect_dir(path, entries, MAX_ENTRIES, &count)) return;
    for (size_t i = 0; i < count; i++) {
        if (s_tree_count >= MAX_TREE_ENTRIES) return;
        s_tree_count++;
        printf("%*s%s%s\n", depth * 2, "", entries[i].is_dir ? "d " : "- ", entries[i].name);
        fflush(stdout);
        if (entries[i].is_dir) tree_walk(entries[i].full, depth + 1);
    }
}

static void cmd_tree(const char *arg) {
    char path[256];
    if (arg == NULL || arg[0] == '\0') {
        snprintf(path, sizeof(path), "%s", ROOT);
    } else if (!resolve_path(arg, path, sizeof(path))) {
        printf("Invalid path '%s' -- paths must stay under /sdcard\n", arg);
        fflush(stdout);
        return;
    }
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        printf("Not a directory: '%s'\n", path);
        fflush(stdout);
        return;
    }
    printf("%s\n", path);
    s_tree_count = 0;
    tree_walk(path, 1);
    if (s_tree_count >= MAX_TREE_ENTRIES) {
        printf("... (tree truncated at %d entries)\n", MAX_TREE_ENTRIES);
    }
    fflush(stdout);
}

static void cmd_cat(const char *arg) {
    if (arg == NULL || arg[0] == '\0') {
        printf("Usage: cat <path>\n");
        fflush(stdout);
        return;
    }
    char path[256];
    if (!resolve_path(arg, path, sizeof(path))) {
        printf("Invalid path '%s' -- paths must stay under /sdcard\n", arg);
        fflush(stdout);
        return;
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        printf("No such file: '%s' (errno %d)\n", path, errno);
        fflush(stdout);
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        printf("'%s' is a directory -- use 'ls' or 'tree'\n", path);
        fflush(stdout);
        return;
    }
    FILE *f = fopen(path, "r");
    if (f == NULL) {
        printf("Cannot open '%s' (errno %d)\n", path, errno);
        fflush(stdout);
        return;
    }
    printf("--- %s (%ld bytes) ---\n", path, (long)st.st_size);
    char line[256];
    long shown = 0;
    while (shown < CAT_MAX_BYTES && fgets(line, sizeof(line), f) != NULL) {
        fputs(line, stdout);
        shown += (long)strlen(line);
    }
    if (shown >= CAT_MAX_BYTES) {
        printf("... (truncated at %d bytes; file is %ld bytes)\n", CAT_MAX_BYTES, (long)st.st_size);
    }
    printf("--- end ---\n");
    fclose(f);
    fflush(stdout);
}

static void cmd_info(void) {
    const app_config_t *cfg = config_get();
    const sdmmc_card_t *card = sd_card_get_card();
    printf("card_id:          %s\n"
           "hardware_id:      %s\n"
           "firmware_version: %s\n"
           "sample_interval:  %g min\n"
           "timezone:         %s (%s)\n"
           "timestamp_mode:   %s\n"
           "sensor_columns:   %s\n"
           "include_deltas:   %s\n"
           "humidity_averaging_enabled: %s\n"
           "humidity_average_samples: %u\n"
           "sht41_humidity_offset_rh: %g\n"
           "bme280_humidity_offset_rh: %g\n"
           "calibrate_humidity: %s\n"
           "temperature_unit: %s\n"
           "pressure_unit:    %s\n"
           "sd_firmware_update: %s\n"
           "min_battery_voltage: %g\n"
           "error_log_max_bytes: %u\n"
           "wait_for_time_sync: %s\n"
           "awake_hold_sec:   %u\n"
           "simulated_deep_sleep: %s\n"
           "sd_fail_hold_sec: %u\n"
           "debug_console:    %s\n"
           "status_led_indicators: %s\n"
           "new_log_on_poweron: %s\n"
           "custom_log_name:  \"%s\"\n"
           "active_log_READ_ONLY: \"%s\"\n"
           "log_level_serial: %s\n"
           "log_level_file:   %s\n"
           "wakeup_causes:    0x%lx%s\n"
           "sd_mounted:       %s%s\n",
           cfg != NULL ? cfg->card_id : "(config not loaded)",
           config_hardware_id(), config_firmware_version(),
           cfg != NULL ? cfg->sample_interval_min : 0.0,
           cfg != NULL ? cfg->timezone : "?", config_timezone_posix(),
           config_timestamp_mode(),
           config_sensor_columns(),
           config_include_deltas() ? "true" : "false",
           config_humidity_averaging_enabled() ? "true" : "false",
           (unsigned int)config_humidity_average_samples(),
           (double)config_sht41_humidity_offset_rh(),
           (double)config_bme280_humidity_offset_rh(),
           config_calibrate_humidity() ? "true" : "false",
           config_temperature_unit(),
           config_pressure_unit(),
           config_sd_firmware_update() ? "true" : "false",
           cfg != NULL ? (double)cfg->min_battery_voltage : 3.5,
           cfg != NULL ? (unsigned int)cfg->error_log_max_bytes : 65536u,
           cfg != NULL && cfg->wait_for_time_sync ? "true" : "false",
           cfg != NULL ? (unsigned int)cfg->awake_hold_sec : 0u,
           config_simulated_deep_sleep() ? "true" : "false",
           cfg != NULL ? (unsigned int)cfg->sd_fail_hold_sec : 10u,
           cfg != NULL && cfg->debug_console ? "true" : "false",
           config_status_led_indicators() ? "true" : "false",
           cfg != NULL && cfg->new_log_on_poweron ? "true" : "false",
           cfg != NULL ? cfg->custom_log_name : "",
           cfg != NULL ? cfg->active_log_read_only : "",
           cfg != NULL ? cfg->log_level_serial : "?",
           cfg != NULL ? cfg->log_level_file : "?",
           (unsigned long)esp_sleep_get_wakeup_causes(),
           (esp_reset_reason() == ESP_RST_POWERON) ? " (power-on)" : (esp_reset_reason() == ESP_RST_DEEPSLEEP) ? " (deep-sleep timer)" : (esp_reset_reason() == ESP_RST_SW) ? " (simulated deep sleep)" : " (other reset)",
           sd_card_is_mounted() ? "yes" : "no",
           card ? " (max freq " : "");
    if (card) {
        printf("%lu kHz)\n", (unsigned long)card->max_freq_khz);
    } else {
        printf("\n");
    }
    fflush(stdout);
}

static void cmd_config(void) {
    printf("Active config (from /sdcard/config.json, as loaded):\n");
    cmd_info();
}

static void cmd_time(void) {
    struct tm utc_tm;
    if (ds3231_get_time(&utc_tm) != ESP_OK) {
        printf("RTC read failed\n");
        fflush(stdout);
        return;
    }
    char utc_str[32], local_str[32];
    format_timestamp(&utc_tm, utc_str, sizeof(utc_str));
    struct tm local_tm;
    time_t epoch = utc_tm_to_epoch(&utc_tm);
    if (localtime_r(&epoch, &local_tm) != NULL) {
        format_timestamp(&local_tm, local_str, sizeof(local_str));
    } else {
        snprintf(local_str, sizeof(local_str), "?");
    }
    printf("UTC: %s   Local: %s (%s)\n", utc_str, local_str, config_timezone_posix());
    fflush(stdout);
}

void debug_console_run(void) {
    if (!sd_card_is_mounted()) {
        ESP_LOGW(TAG, "debug_console requested but SD card is not mounted; skipping");
        return;
    }
    printf("\n=== Debug console (debug_console=true) ===\n"
           "SD card mounted, load rail on. Type 'help' for commands, 'q' to quit and sleep.\n");
    print_help();
    for (;;) {
        printf("debug> ");
        fflush(stdout);
        char line[256];
        if (!read_line_blocking(line, sizeof(line))) continue;

        /* Split into command + first argument (rest of line). */
        char *arg = NULL;
        char *space = strchr(line, ' ');
        if (space != NULL) {
            *space = '\0';
            char *p = space + 1;
            while (*p == ' ') p++;
            arg = p[0] ? p : NULL;
        }
        /* Case-insensitive command match. */
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "%s", line);
        for (char *p = cmd; *p; p++) *p = (char)tolower((unsigned char)*p);

        if (strcmp(cmd, "q") == 0 || strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0) {
            ESP_LOGI(TAG, "Debug console closed by user; shutting down");
            printf("Leaving debug console...\n");
            fflush(stdout);
            return;
        } else if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
            print_help();
        } else if (strcmp(cmd, "ls") == 0) {
            cmd_ls(arg);
        } else if (strcmp(cmd, "tree") == 0) {
            cmd_tree(arg);
        } else if (strcmp(cmd, "cat") == 0) {
            cmd_cat(arg);
        } else if (strcmp(cmd, "info") == 0) {
            cmd_info();
        } else if (strcmp(cmd, "config") == 0) {
            cmd_config();
        } else if (strcmp(cmd, "time") == 0) {
            cmd_time();
        } else if (cmd[0] == '\0') {
            /* Blank line: just re-prompt. */
        } else {
            printf("Unknown command '%s' -- try 'help'\n", line);
            fflush(stdout);
        }
    }
}
