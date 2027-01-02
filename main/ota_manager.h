#ifndef OTA_MANAGER_H
#define OTA_MANAGER_H

#include <stdbool.h>

/* Firmware updates from the SD card. The device keeps two
 * 1700K slots (ota_0 / ota_1) and flashes a firmware file from
 * the card root into the inactive one. The file is left in place,
 * and an image matching the running version is skipped. The new
 * firmware must check in by writing a data row, or the bootloader
 * rolls back to the previous slot. */

/* Log the running partition and its OTA state (pending-verify =
 * first boot of a freshly installed firmware). Call once, early
 * in app_main(). Safe before the SD card is mounted. */
void ota_manager_init(void);

/* Whether the running firmware is a freshly installed update
 * that has not yet checked in (ESP_OTA_IMG_PENDING_VERIFY). */
bool ota_manager_is_pending_verify(void);

/* Flash a firmware file from the card, if one is present and
 * updates are enabled. Returns true when the boot partition was
 * switched -- the caller should then sleep so the new slot
 * boots. Skips when the time-set prompt or debug console is
 * active, when an update is still pending check-in, or when the
 * file is the running version or invalid. */
bool ota_manager_maybe_update(void);

/* If this firmware is pending verification and this wake wrote
 * a data row, cancel rollback. Call after the SD write attempt.
 * Returns true when check-in actually marked the app valid. */
bool ota_manager_check_in(bool cycle_written);

#endif // OTA_MANAGER_H
