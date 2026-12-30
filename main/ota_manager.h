#ifndef OTA_MANAGER_H
#define OTA_MANAGER_H

#include <stdbool.h>

/* SD-card A/B firmware updates (see ota_manager.c). The device
 * keeps a 1700K ota_0 / ota_1 pair; a versioned
 * /sdcard/firmware-<X.Y.Z>.bin (highest version wins) -- or a
 * legacy /sdcard/firmware.bin -- is flashed to the inactive slot
 * and booted on the next wake. The source file is left in place;
 * an image whose embedded version matches the running one is
 * skipped, so it is not re-flashed. The new firmware must check
 * in after a successful data cycle or the bootloader rolls back
 * to the previous slot. */

/* Log the running partition and its OTA state (pending-verify =
 * first boot of a freshly installed firmware). Call once, early
 * in app_main(). Safe before the SD card is mounted. */
void ota_manager_init(void);

/* Whether the running firmware is a freshly installed update
 * that has not yet checked in (ESP_OTA_IMG_PENDING_VERIFY). */
bool ota_manager_is_pending_verify(void);

/* If an SD firmware candidate is present and updates are enabled,
 * flash it to the inactive OTA partition and point the bootloader
 * at it. Returns true only when the boot partition was switched
 * -- the caller should then go straight to deep sleep so the
 * bootloader boots the new slot. The source file is left in
 * place. Skips (leaving the file in place) while
 * wait_for_time_sync or the debug console is active, while a
 * previous update is still pending check-in, when the candidate
 * is the same version as the running firmware, or when the
 * file is missing/invalid. */
bool ota_manager_maybe_update(void);

/* Check-in: if this firmware is pending verify and the current
 * wake wrote a data row, cancel rollback so the bootloader keeps
 * this partition. Call after the SD write attempt. */
void ota_manager_check_in(bool cycle_written);

#endif // OTA_MANAGER_H
