#include "boot_manager.h"

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"

static const char *TAG = "ota_fw.boot";

const esp_partition_t *boot_mgr_running_slot(void)
{
    const esp_partition_t *p = esp_ota_get_running_partition();
    if (p == NULL) {
        ESP_LOGE(TAG, "no running partition");
    }
    return p;
}

const esp_partition_t *boot_mgr_inactive_slot(void)
{
    // when called with NULL returns next partition after the running one.
    const esp_partition_t *p = esp_ota_get_next_update_partition(NULL);
    if (p == NULL) {
        ESP_LOGE(TAG, "no inactive OTA partition");
    }
    return p;
}

esp_err_t boot_mgr_set_boot(const esp_partition_t *part)
{
    if (part == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = esp_ota_set_boot_partition(part);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "next boot partition: %s", part->label);
    } else {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s",
                 esp_err_to_name(err));
    }
    return err;
}

esp_err_t boot_mgr_mark_valid(void)
{
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "running image marked valid");
    } else {
        ESP_LOGE(TAG, "mark_app_valid failed: %s", esp_err_to_name(err));
    }
    return err;
}

void boot_mgr_mark_invalid_and_reboot(void)
{
    ESP_LOGW(TAG, "marking running image invalid and rebooting to previous slot");
    /*
     * On success this call does not return — the device reboots into the
     * previous OTA slot. If it returns at all, something went wrong (e.g.
     * called outside ESP_OTA_IMG_PENDING_VERIFY); force a restart anyway
     * so the caller's invariant ("we never run on past this point") holds.
     */
    esp_err_t err = esp_ota_mark_app_invalid_rollback_and_reboot();
    ESP_LOGE(TAG, "mark_invalid_rollback returned unexpectedly: %s — restarting", esp_err_to_name(err));
    esp_restart();
}

bool boot_mgr_is_pending_verify(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (running == NULL) {
        return false;
    }
    esp_ota_img_states_t state;
    esp_err_t err = esp_ota_get_state_partition(running, &state);
    if (err != ESP_OK) {
        /*
         * Running from factory (no ota state) or otherwise un-stateful —
         * not in probation.
         */
        return false;
    }
    return state == ESP_OTA_IMG_PENDING_VERIFY;
}
