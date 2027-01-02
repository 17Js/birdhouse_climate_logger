#include "ota_manager.h"

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "config_manager.h"

static const char *TAG = "OTA";
#define SD_ROOT "/sdcard"
#define LEGACY_FIRMWARE_PATH "/sdcard/firmware.bin"
#define UPDATE_CHUNK 4096
#define MAX_FIRMWARE_PATH 128

/* ------------------------------------------------------------------ */
/* Version handling                                                    */
/* ------------------------------------------------------------------ */

typedef struct { uint32_t major, minor, patch; } semver_t;

/* Strict "X.Y.Z" parse: three decimal numbers separated by dots,
 * nothing else. Returns false on any malformed input. */
static bool parse_semver(const char *s, semver_t *out) {
    if (s == NULL || out == NULL) return false;
    uint32_t parts[3] = {0, 0, 0};
    const char *p = s;
    for (int i = 0; i < 3; i++) {
        if (*p < '0' || *p > '9') return false;
        uint32_t v = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10U + (uint32_t)(*p - '0');
            if (v > 99999U) return false; /* absurd version number */
            p++;
        }
        parts[i] = v;
        if (i < 2) {
            if (*p != '.') return false;
            p++;
        }
    }
    if (*p != '\0') return false;
    out->major = parts[0];
    out->minor = parts[1];
    out->patch = parts[2];
    return true;
}

static int semver_cmp(const semver_t *a, const semver_t *b) {
    if (a->major != b->major) return a->major < b->major ? -1 : 1;
    if (a->minor != b->minor) return a->minor < b->minor ? -1 : 1;
    if (a->patch != b->patch) return a->patch < b->patch ? -1 : 1;
    return 0;
}

static bool ci_equal(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        /* Never read past a NUL: a short name must fail, not be
         * compared against whatever bytes follow it. */
        if (a[i] == '\0' || b[i] == '\0') return false;
        char ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

/* Parse a card-root filename of the form "firmware-<X.Y.Z>.bin"
 * (case-insensitive prefix/extension, as FAT is case-insensitive).
 * Returns false for anything else. */
static bool parse_firmware_filename(const char *name, semver_t *out) {
    static const char prefix[] = "firmware-";
    if (!ci_equal(name, prefix, sizeof(prefix) - 1)) return false;
    const char *p = name + sizeof(prefix) - 1;
    uint32_t parts[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++) {
        if (*p < '0' || *p > '9') return false;
        uint32_t v = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10U + (uint32_t)(*p - '0');
            if (v > 99999U) return false;
            p++;
        }
        parts[i] = v;
        if (i < 2) {
            if (*p != '.') return false;
            p++;
        }
    }
    if (!ci_equal(p, ".bin", 4) || p[4] != '\0') return false;
    out->major = parts[0];
    out->minor = parts[1];
    out->patch = parts[2];
    return true;
}

static void format_semver(const semver_t *v, char *out, size_t out_size) {
    snprintf(out, out_size, "%lu.%lu.%lu",
             (unsigned long)v->major, (unsigned long)v->minor, (unsigned long)v->patch);
}

/* ------------------------------------------------------------------ */
/* Embedded app version (esp_app_desc)                                 */
/* ------------------------------------------------------------------ */

/* Scan one image segment's payload for the app descriptor
 * (esp_app_desc_t, 256 bytes): little-endian magic
 * 0xABCD5432, then secure_version[4] and reserv1[2], then
 * version[32] at offset 16. The descriptor lives in a segment (not at a fixed
 * file offset), so segments are walked by the caller. Reads
 * exactly `remaining` bytes from f. */
static bool scan_segment_for_app_desc(FILE *f, uint32_t remaining, semver_t *out) {
    static const uint8_t magic[4] = {0x32, 0x54, 0xCD, 0xAB};
    uint8_t carry[40];
    size_t carry_len = 0;
    /* Static buffers: chunk + window would otherwise be ~8 KB
     * on the main task's ~4 KB stack (stack-protection fault
     * found on first hardware test). Single-threaded use only. */
    static uint8_t chunk[UPDATE_CHUNK];
    static uint8_t window[sizeof(carry) + UPDATE_CHUNK];
    while (remaining > 0) {
        size_t want = remaining < UPDATE_CHUNK ? remaining : UPDATE_CHUNK;
        if (fread(chunk, 1, want, f) != want) return false;
        size_t total = carry_len + want;
        memcpy(window, carry, carry_len);
        memcpy(window + carry_len, chunk, want);
        if (total >= sizeof(magic)) {
            for (size_t i = 0; i + sizeof(magic) <= total; i++) {
                if (memcmp(window + i, magic, sizeof(magic)) != 0) continue;
                /* Candidate: need magic + secure_version + reserv1 + version[32] = 48 bytes. */
                if (total - i >= 48) {
                    char ver[33];
                    memcpy(ver, window + i + 16, 32);
                    ver[32] = '\0';
                    /* A magic hit whose version field is not a valid
                     * semver is payload data, not the descriptor:
                     * keep scanning instead of giving up. */
                    if (memchr(ver, '\0', 32) != NULL && parse_semver(ver, out))
                        return true;
                    continue;
                }
                /* Descriptor straddles the chunk boundary: read
                 * the shortfall straight from the file and
                 * reassemble the full 48-byte prefix. */
                size_t need = 48 - (total - i);
                uint8_t full[48];
                memcpy(full, window + i, total - i);
                if (fread(full + (total - i), 1, need, f) != need) return false;
                char ver[33];
                memcpy(ver, full + 16, 32);
                ver[32] = '\0';
                if (memchr(ver, '\0', 32) == NULL) return false;
                return parse_semver(ver, out);
            }
        }
        /* Keep the tail so a descriptor split across chunks is
         * still found on the next pass. */
        if (total > sizeof(carry)) {
            carry_len = sizeof(carry);
            memmove(carry, window + total - carry_len, carry_len);
        } else {
            carry_len = total;
            memcpy(carry, window, total);
        }
        remaining -= (uint32_t)want;
    }
    return false;
}

/* Read the embedded firmware version from an open ESP app image
 * (file position is rewound by the caller). Returns false if the
 * image header/segments are malformed or no descriptor is found. */
static bool read_embedded_version(FILE *f, semver_t *out) {
    if (fseek(f, 0, SEEK_SET) != 0) return false;
    uint8_t hdr[24]; /* esp_image_header */
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || hdr[0] != 0xE9) return false;
    uint8_t segments = hdr[1];
    if (segments == 0 || segments > 16) return false;
    for (int i = 0; i < segments; i++) {
        uint8_t seg_hdr[8]; /* lma[4], size[4] */
        if (fread(seg_hdr, 1, sizeof(seg_hdr), f) != sizeof(seg_hdr)) return false;
        uint32_t size = (uint32_t)seg_hdr[4] | ((uint32_t)seg_hdr[5] << 8) |
                        ((uint32_t)seg_hdr[6] << 16) | ((uint32_t)seg_hdr[7] << 24);
        if (scan_segment_for_app_desc(f, size, out)) return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Candidate discovery                                                 */
/* ------------------------------------------------------------------ */

/* Find the update candidate in the card root. A versioned
 * "firmware-<X.Y.Z>.bin" (highest version wins, numerically --
 * 1.10.0 > 1.9.0, which plain string order gets wrong) takes
 * precedence over the legacy "firmware.bin". Returns false when
 * no candidate exists. *has_file_version is true when the chosen
 * file's name carried a version. */
static bool find_firmware_candidate(char *out_path, size_t out_size,
                                    semver_t *file_version, bool *has_file_version) {
    *has_file_version = false;
    DIR *dir = opendir(SD_ROOT);
    if (dir != NULL) {
        char best_name[MAX_FIRMWARE_PATH];
        semver_t best = {0, 0, 0};
        bool have_best = false;
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (ent->d_name[0] == '.') continue;
            semver_t ver;
            if (!parse_firmware_filename(ent->d_name, &ver)) continue;
            char full[MAX_FIRMWARE_PATH];
            if (snprintf(full, sizeof(full), "%s/%s", SD_ROOT, ent->d_name) >= (int)sizeof(full))
                continue;
            struct stat st;
            if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
            if (!have_best || semver_cmp(&ver, &best) > 0) {
                if (strlen(ent->d_name) >= sizeof(best_name)) continue;
                strncpy(best_name, ent->d_name, sizeof(best_name) - 1);
                best_name[sizeof(best_name) - 1] = '\0';
                best = ver;
                have_best = true;
            }
        }
        closedir(dir);
        if (have_best) {
            if (snprintf(out_path, out_size, "%s/%s", SD_ROOT, best_name) >= (int)out_size)
                return false;
            *file_version = best;
            *has_file_version = true;
            return true;
        }
    }
    struct stat st;
    if (stat(LEGACY_FIRMWARE_PATH, &st) == 0 && S_ISREG(st.st_mode)) {
        snprintf(out_path, out_size, "%s", LEGACY_FIRMWARE_PATH);
        return true;
    }
    return false;
}

/* When no candidate was found, say so -- and name any *.bin file
 * in the card root that did not match, so a misnamed image
 * (e.g. birdhouse_climate_logger.bin, or firmware-2.3.1.bin.zip)
 * shows up in the log instead of failing silently. */
static void log_no_candidate(void) {
    ESP_LOGI(TAG, "No firmware-<X.Y.Z>.bin or firmware.bin in card root; no update");
    DIR *dir = opendir(SD_ROOT);
    if (dir == NULL) return;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        size_t len = strlen(ent->d_name);
        if (len < 4 || !ci_equal(ent->d_name + len - 4, ".bin", 4)) continue;
        semver_t ver;
        if (parse_firmware_filename(ent->d_name, &ver)) continue;
        if (ci_equal(ent->d_name, "firmware.bin", 12)) continue;
        char full[MAX_FIRMWARE_PATH];
        if (snprintf(full, sizeof(full), "%s/%s", SD_ROOT, ent->d_name) >= (int)sizeof(full))
            continue;
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        ESP_LOGW(TAG, "Unrecognised %s in card root (expected firmware-<X.Y.Z>.bin); ignored", ent->d_name);
    }
    closedir(dir);
}

void ota_manager_init(void) {
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (running == NULL) {
        ESP_LOGW(TAG, "No running partition reported");
        return;
    }
    esp_ota_img_states_t state = ESP_OTA_IMG_NEW;
    esp_err_t err = esp_ota_get_state_partition(running, &state);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not read OTA state of %s: %s", running->label, esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "Running partition: %s (%s, state %d%s)",
             running->label, config_firmware_version(), (int)state,
             state == ESP_OTA_IMG_PENDING_VERIFY ? " -- pending verify (check-in required)" : "");
}

bool ota_manager_is_pending_verify(void) {
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (running == NULL) return false;
    esp_ota_img_states_t state = ESP_OTA_IMG_NEW;
    return esp_ota_get_state_partition(running, &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

bool ota_manager_check_in(bool cycle_written) {
    if (!cycle_written || !ota_manager_is_pending_verify()) return false;
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Check-in: %s confirmed valid, rollback cancelled",
                 config_firmware_version());
        return true;
    }
    ESP_LOGW(TAG, "Check-in mark_app_valid failed: %s (bootloader may roll back)",
             esp_err_to_name(err));
    return false;
}

bool ota_manager_maybe_update(void) {
    if (!config_sd_firmware_update()) return false;
    /* Interactive modes own the console / block indefinitely;
     * never surprise them with a partition switch. */
    if (config_wait_for_time_sync() || config_debug_console()) {
        ESP_LOGI(TAG, "Skipping SD firmware update: wait_for_time_sync or debug_console active");
        return false;
    }
    /* A freshly installed firmware must get its first cycle to
     * check in before anything else is flashed over its slot. */
    if (ota_manager_is_pending_verify()) {
        ESP_LOGI(TAG, "Skipping SD firmware update: current firmware still pending verify");
        return false;
    }
    char path[MAX_FIRMWARE_PATH];
    semver_t file_version = {0, 0, 0};
    bool has_file_version = false;
    if (!find_firmware_candidate(path, sizeof(path), &file_version, &has_file_version)) {
        log_no_candidate();
        return false;
    }
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 0) return false;
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (target == NULL) {
        ESP_LOGE(TAG, "No OTA target partition available");
        return false;
    }
    if ((size_t)st.st_size > target->size) {
        ESP_LOGE(TAG, "%s is %ld bytes, exceeds %s (%lu bytes); leaving in place",
                 path, (long)st.st_size, target->label, (unsigned long)target->size);
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        ESP_LOGE(TAG, "Cannot open %s", path);
        return false;
    }
    /* ESP image magic: first byte 0xE9. esp_ota_end() also
     * validates the image CRC32, so a truncated/corrupt file
     * cannot become the boot partition. */
    unsigned char magic = 0;
    if (fread(&magic, 1, 1, f) != 1 || magic != 0xE9) {
        ESP_LOGE(TAG, "%s is not an ESP app image (bad magic); leaving in place", path);
        fclose(f);
        return false;
    }
    /* Determine the candidate's version from the embedded app
     * descriptor, falling back to the filename version. The
     * embedded version decides the same-version skip, so a
     * misnamed file cannot trick the device into re-flashing
     * itself every wake. If neither source yields a version,
     * skip: installing blindly would re-flash on every wake
     * because the source file is never deleted. */
    semver_t candidate_version = {0, 0, 0};
    if (read_embedded_version(f, &candidate_version)) {
        if (has_file_version && semver_cmp(&candidate_version, &file_version) != 0) {
            char embedded[16], named[16];
            format_semver(&candidate_version, embedded, sizeof(embedded));
            format_semver(&file_version, named, sizeof(named));
            ESP_LOGW(TAG, "%s: embedded version %s differs from filename version %s; using embedded",
                     path, embedded, named);
        }
    } else if (has_file_version) {
        ESP_LOGW(TAG, "%s: no embedded version found; trusting filename version", path);
        candidate_version = file_version;
    } else {
        ESP_LOGE(TAG, "%s: cannot determine firmware version (no embedded descriptor, no versioned name); leaving in place", path);
        fclose(f);
        return false;
    }
    semver_t current_version = {0, 0, 0};
    char ver_str[16];
    format_semver(&candidate_version, ver_str, sizeof(ver_str));
    if (parse_semver(config_firmware_version(), &current_version) &&
        semver_cmp(&candidate_version, &current_version) == 0) {
        ESP_LOGI(TAG, "%s is version %s, same as the running firmware; skipping update (source file left in place)",
                 path, ver_str);
        fclose(f);
        return false;
    }
    esp_ota_handle_t handle;
    esp_err_t err = esp_ota_begin(target, (size_t)st.st_size, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin(%s) failed: %s", target->label, esp_err_to_name(err));
        fclose(f);
        return false;
    }
    ESP_LOGI(TAG, "Flashing %s (version %s, %ld bytes) to %s...", path, ver_str,
             (long)st.st_size, target->label);
    static uint8_t buf[UPDATE_CHUNK];
    if (fseek(f, 0, SEEK_SET) != 0) {
        ESP_LOGE(TAG, "Cannot rewind %s; aborting update", path);
        esp_ota_abort(handle);
        fclose(f);
        return false;
    }
    size_t remaining = (size_t)st.st_size;
    while (remaining > 0) {
        size_t want = remaining < sizeof(buf) ? remaining : (size_t)sizeof(buf);
        if (fread(buf, 1, want, f) != want) {
            ESP_LOGE(TAG, "Short read from %s; aborting update", path);
            esp_ota_abort(handle);
            fclose(f);
            return false;
        }
        if (esp_ota_write(handle, buf, want) != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed; aborting update");
            esp_ota_abort(handle);
            fclose(f);
            return false;
        }
        remaining -= want;
    }
    fclose(f);
    if (esp_ota_end(handle) != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed (image validation); leaving %s in place", path);
        esp_ota_abort(handle);
        return false;
    }
    if (esp_ota_set_boot_partition(target) != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition(%s) failed; leaving %s in place",
                 target->label, path);
        return false;
    }
    /* The source file is deliberately NOT deleted: it stays on
     * the card as a record of what is installed, and the
     * same-version check above makes the next wake skip it.
     * A power cut anywhere before set_boot_partition leaves
     * the current partition booting (the target slot is only
     * committed by esp_ota_end + set_boot_partition). */
    ESP_LOGI(TAG, "Update installed to %s; booting it on the next wake (rollback armed until check-in); source %s left in place",
             target->label, path);
    return true;
}
