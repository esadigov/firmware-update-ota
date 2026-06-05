/*
 * boot_manager — thin wrapper over esp_ota_ops focused on the OTA slot
 * lifecycle the framework cares about: identifying current/inactive slots,
 * setting boot, marking valid/invalid, and detecting the probationary state.
 *
 * Not thread-safe. The orchestrator serializes all calls.
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "esp_partition.h"

/**
 * @brief Return the partition the firmware is currently running from.
 *
 * Wraps esp_ota_get_running_partition. Always non-NULL on a healthy
 * boot; NULL is logged and propagated so the orchestrator can bail out.
 *
 * @return Pointer to the running partition descriptor, or NULL if the
 *         running partition cannot be determined.
 */
const esp_partition_t *boot_mgr_running_slot(void);

/**
 * @brief Return the OTA app partition the next image should be written to.
 *
 * Wraps esp_ota_get_next_update_partition(NULL). With our two-slot A/B
 * layout this is always the slot that is NOT currently running. The
 * identity does NOT hold for partition tables with three or more OTA
 * slots — see boot_manager.c for details.
 *
 * @return Pointer to the inactive partition descriptor, or NULL on error.
 */
const esp_partition_t *boot_mgr_inactive_slot(void);

/**
 * @brief Set the partition the bootloader will boot on the next reset.
 *
 * Updates `otadata` only — does not reboot. The caller is responsible
 * for calling esp_restart() (or letting the watchdog do it) afterwards.
 *
 * @param part  Partition to boot from next; must be an OTA app partition.
 * @return ESP_OK on success;
 *         ESP_ERR_INVALID_ARG if @p part is NULL;
 *         other esp_ota_set_boot_partition errors propagated.
 */
esp_err_t boot_mgr_set_boot(const esp_partition_t *part);

/**
 * @brief Confirm the running image as healthy and cancel any pending rollback.
 *
 * Clears the ESP_OTA_IMG_PENDING_VERIFY state and (under anti-rollback)
 * bumps the stored secure_version so the bootloader will no longer accept
 * older images. Once this returns ESP_OK, the previous slot is no longer
 * a viable rollback target.
 *
 * @return ESP_OK on success; other esp_ota errors propagated (typically
 *         ESP_FAIL if the image was not in PENDING_VERIFY to begin with).
 */
esp_err_t boot_mgr_mark_valid(void);

/**
 * @brief Mark the running image invalid and reboot to the previous slot.
 *
 * Does not return on success. If the underlying ESP-IDF call returns at
 * all (e.g. running image is not in PENDING_VERIFY), this function falls
 * back to an unconditional esp_restart() so the caller can treat the call
 * as terminal — no return path from the orchestrator's rollback branch.
 */
void boot_mgr_mark_invalid_and_reboot(void);

/**
 * @brief Check whether the running image is awaiting probationary confirmation.
 *
 * Used at framework start-up to decide whether to run the application
 * health-check before entering the normal poll loop.
 *
 * @return true if the running image is in ESP_OTA_IMG_PENDING_VERIFY;
 *         false otherwise (including when running from a factory partition
 *         with no OTA state, or when state retrieval fails).
 */
bool boot_mgr_is_pending_verify(void);
