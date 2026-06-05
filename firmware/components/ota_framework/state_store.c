#include "state_store.h"

#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "ota_fw.state";
static const char *PARTITION = "ota_nvs";

#define KEY_PENDING    "pending"
#define KEY_BOOT_CNT   "boot_count"
#define KEY_FAIL_CNT   "fail_count"
#define KEY_VERSION    "version"
#define KEY_FAILED_VER "failed_ver"

static char s_ns[16];

esp_err_t state_store_init(const char *namespace_name)
{
    if (namespace_name == NULL || strlen(namespace_name) >= sizeof(s_ns)) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = nvs_flash_init_partition(PARTITION);
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "erasing %s: %s", PARTITION, esp_err_to_name(err));
        err = nvs_flash_erase_partition(PARTITION);
        if (err != ESP_OK) {
            return err;
        }
        err = nvs_flash_init_partition(PARTITION);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init_partition(%s): %s", PARTITION, esp_err_to_name(err));
        return err;
    }

    strncpy(s_ns, namespace_name, sizeof(s_ns) - 1);
    s_ns[sizeof(s_ns) - 1] = '\0';
    ESP_LOGI(TAG, "ready (%s/%s)", PARTITION, s_ns);
    return ESP_OK;
}

esp_err_t state_store_load(ota_fw_state_t *out)
{
    if (out == NULL || s_ns[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    memset(out, 0, sizeof(*out));

    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(PARTITION, s_ns, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        // First boot — return zeroed state.
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open: %s", esp_err_to_name(err));
        return err;
    }

    uint8_t u8 = 0;
    if (nvs_get_u8(h, KEY_PENDING, &u8) == ESP_OK) {
        out->pending_verify = (u8 != 0);
    }
    nvs_get_u8(h, KEY_BOOT_CNT, &out->boot_attempt_count);
    nvs_get_u32(h, KEY_FAIL_CNT, &out->consecutive_failures);

    size_t len = sizeof(out->last_installed_version);
    nvs_get_str(h, KEY_VERSION, out->last_installed_version, &len);

    len = sizeof(out->last_failed_version);
    nvs_get_str(h, KEY_FAILED_VER, out->last_failed_version, &len);

    nvs_close(h);
    return ESP_OK;
}

esp_err_t state_store_save(const ota_fw_state_t *in)
{
    if (in == NULL || s_ns[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(PARTITION, s_ns, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open rw: %s", esp_err_to_name(err));
        return err;
    }

    err = nvs_set_u8(h, KEY_PENDING, in->pending_verify ? 1 : 0);
    if (err != ESP_OK) goto out;
    err = nvs_set_u8(h, KEY_BOOT_CNT, in->boot_attempt_count);
    if (err != ESP_OK) goto out;
    err = nvs_set_u32(h, KEY_FAIL_CNT, in->consecutive_failures);
    if (err != ESP_OK) goto out;
    err = nvs_set_str(h, KEY_VERSION, in->last_installed_version);
    if (err != ESP_OK) goto out;
    err = nvs_set_str(h, KEY_FAILED_VER, in->last_failed_version);
    if (err != ESP_OK) goto out;

    err = nvs_commit(h);

out:
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "save: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t state_store_clear(void)
{
    if (s_ns[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(PARTITION, s_ns, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_erase_all(h);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}
