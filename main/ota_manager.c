#include "ota_manager.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "config_manager.h"

static const char *TAG = "OTA";
#define FIRMWARE_PATH "/sdcard/firmware.bin"
#define UPDATE_CHUNK 4096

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

void ota_manager_check_in(bool cycle_written) {
    if (!cycle_written || !ota_manager_is_pending_verify()) return;
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Check-in: %s confirmed valid, rollback cancelled",
                 config_firmware_version());
    } else {
        ESP_LOGW(TAG, "Check-in mark_app_valid failed: %s (bootloader may roll back)",
                 esp_err_to_name(err));
    }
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
    struct stat st;
    if (stat(FIRMWARE_PATH, &st) != 0 || st.st_size <= 0) return false;
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (target == NULL) {
        ESP_LOGE(TAG, "No OTA target partition available");
        return false;
    }
    if ((size_t)st.st_size > target->size) {
        ESP_LOGE(TAG, "%s is %ld bytes, exceeds %s (%lu bytes); leaving in place",
                 FIRMWARE_PATH, (long)st.st_size, target->label, (unsigned long)target->size);
        return false;
    }
    FILE *f = fopen(FIRMWARE_PATH, "rb");
    if (f == NULL) {
        ESP_LOGE(TAG, "Cannot open %s", FIRMWARE_PATH);
        return false;
    }
    /* ESP image magic: first byte 0xE9. esp_ota_end() also
     * validates the image CRC32, so a truncated/corrupt file
     * cannot become the boot partition. */
    unsigned char magic = 0;
    if (fread(&magic, 1, 1, f) != 1 || magic != 0xE9) {
        ESP_LOGE(TAG, "%s is not an ESP app image (bad magic); leaving in place", FIRMWARE_PATH);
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
    ESP_LOGI(TAG, "Flashing %s (%ld bytes) to %s...", FIRMWARE_PATH, (long)st.st_size, target->label);
    static uint8_t buf[UPDATE_CHUNK];
    if (fseek(f, 0, SEEK_SET) != 0) {
        ESP_LOGE(TAG, "Cannot rewind %s; aborting update", FIRMWARE_PATH);
        esp_ota_abort(handle);
        fclose(f);
        return false;
    }
    size_t remaining = (size_t)st.st_size;
    while (remaining > 0) {
        size_t want = remaining < sizeof(buf) ? remaining : sizeof(buf);
        if (fread(buf, 1, want, f) != want) {
            ESP_LOGE(TAG, "Short read from %s; aborting update", FIRMWARE_PATH);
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
        ESP_LOGE(TAG, "esp_ota_end failed (image validation); leaving %s in place", FIRMWARE_PATH);
        return false;
    }
    if (esp_ota_set_boot_partition(target) != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition(%s) failed; leaving %s in place",
                 target->label, FIRMWARE_PATH);
        return false;
    }
    /* Only now is the update committed: drop the source file so
     * the next wake does not flash it again. If this fails, the
     * boot partition has still switched, but the file will be
     * re-flashed on a later wake -- warn loudly so it is caught. */
    if (remove(FIRMWARE_PATH) != 0) {
        ESP_LOGW(TAG, "Installed update to %s but could not delete %s (errno %d); it may be re-flashed next wake",
                 target->label, FIRMWARE_PATH, errno);
    }
    ESP_LOGI(TAG, "Update installed to %s; booting it on the next wake (rollback armed until check-in)",
             target->label);
    return true;
}
