#include "ota_framework.h"

#include <stdbool.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "boot_manager.h"
#include "downloader.h"
#include "health_monitor.h"
#include "manifest_client.h"
#include "state_store.h"

static const char *TAG = "ota_fw";

#define EVT_BIT_CHECK_NOW (1U << 0)

static bool                    s_initialized;
static bool                    s_started;
static ota_framework_config_t  s_cfg;
static EventGroupHandle_t      s_events;
static TaskHandle_t            s_poll_task;

/* ----------------------------------------------------------------------- */

static void emit(ota_event_t evt, const void *data)
{
    if (s_cfg.event_cb != NULL) {
        s_cfg.event_cb(evt, data, s_cfg.user_ctx);
    }
}

static void progress_bridge(uint32_t received, uint32_t total, void *ctx)
{
    (void)ctx;
    ota_progress_t p = { .bytes_received = received, .bytes_total = total };
    emit(OTA_EVT_DOWNLOAD_PROGRESS, &p);
}

static uint32_t resolved_check_interval(void)
{
    return s_cfg.check_interval_s != 0 ? s_cfg.check_interval_s
                                       : CONFIG_OTA_FW_CHECK_INTERVAL_S;
}

static uint32_t resolved_health_timeout(void)
{
    return s_cfg.health_timeout_s != 0 ? s_cfg.health_timeout_s
                                       : CONFIG_OTA_FW_HEALTH_TIMEOUT_S;
}

/* ----------------------------------------------------------------------- */

static esp_err_t do_install(const manifest_t *mfst)
{
    const esp_partition_t *inactive = boot_mgr_inactive_slot();
    if (inactive == NULL) {
        emit(OTA_EVT_INSTALL_FAILED, "no_inactive_slot");
        return ESP_FAIL;
    }

    esp_ota_handle_t handle = 0;
    esp_err_t err = esp_ota_begin(inactive, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin: %s", esp_err_to_name(err));
        emit(OTA_EVT_INSTALL_FAILED, esp_err_to_name(err));
        return err;
    }

    emit(OTA_EVT_DOWNLOAD_STARTED, NULL);

    err = downloader_run(mfst, s_cfg.server_root_ca_pem, handle,
                         progress_bridge, NULL);
    if (err != ESP_OK) {
        esp_ota_abort(handle);
        if (err == ESP_ERR_INVALID_CRC) {
            emit(OTA_EVT_VERIFY_FAILED, "sha256_mismatch");
        } else {
            emit(OTA_EVT_DOWNLOAD_FAILED, esp_err_to_name(err));
        }
        return err;
    }

    err = esp_ota_end(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end: %s", esp_err_to_name(err));
        emit(OTA_EVT_VERIFY_FAILED, esp_err_to_name(err));
        return err;
    }

    err = boot_mgr_set_boot(inactive);
    if (err != ESP_OK) {
        emit(OTA_EVT_INSTALL_FAILED, esp_err_to_name(err));
        return err;
    }

    ota_fw_state_t state;
    state_store_load(&state);
    state.pending_verify = true;
    strncpy(state.last_installed_version, mfst->version,
            sizeof(state.last_installed_version) - 1);
    state.last_installed_version[sizeof(state.last_installed_version) - 1] = '\0';
    state_store_save(&state);

    emit(OTA_EVT_INSTALL_SUCCESS, NULL);
    ESP_LOGI(TAG, "rebooting to apply %s", mfst->version);
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

/* ----------------------------------------------------------------------- */

static void try_update_cycle(void)
{
    emit(OTA_EVT_CHECK_STARTED, NULL);

    if (!esp_netif_is_netif_up(s_cfg.netif)) {
        ESP_LOGW(TAG, "netif down, skipping check");
        return;
    }

    manifest_t mfst;
    esp_err_t err = manifest_client_fetch(s_cfg.manifest_url,
                                          s_cfg.device_id,
                                          ota_framework_running_version(),
                                          s_cfg.server_root_ca_pem,
                                          &mfst);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "manifest fetch: %s", esp_err_to_name(err));
        return;
    }

    if (strcmp(mfst.version, ota_framework_running_version()) == 0) {
        emit(OTA_EVT_UP_TO_DATE, NULL);
        return;
    }

    /*
     * Loop guard. If this exact version already failed its post-install
     * health check (we rolled back from it), do not reinstall it. We stay
     * on the current image until the server publishes a *different* version.
     *
     * Without this, a bad-but-installable image loops forever: install ->
     * reboot -> health check fails -> roll back -> poll sees the same new
     * version -> reinstall -> ... re-downloading the whole image every poll
     * interval over metered cellular. By design, republishing a fix under
     * the SAME version string is NOT picked up — bump the version.
     */
    ota_fw_state_t guard;
    state_store_load(&guard);
    if (guard.last_failed_version[0] != '\0' &&
        strcmp(mfst.version, guard.last_failed_version) == 0) {
        ESP_LOGW(TAG,
                 "skipping %s: it failed health check before "
                 "(%u failure(s)); holding until a different version is offered",
                 mfst.version, (unsigned)guard.consecutive_failures);
        return;
    }

    if (mfst.is_rollback) {
        emit(OTA_EVT_ROLLBACK_TRIGGERED, mfst.version);
    } else {
        emit(OTA_EVT_UPDATE_AVAILABLE, mfst.version);
    }

    do_install(&mfst);
    /* do_install reboots on success; only returns on failure. */
}

/* ----------------------------------------------------------------------- */

static void poll_task(void *arg)
{
    (void)arg;
    for (;;) {
        TickType_t ticks = pdMS_TO_TICKS(resolved_check_interval() * 1000UL);
        xEventGroupWaitBits(s_events, EVT_BIT_CHECK_NOW,
                            pdTRUE, pdFALSE, ticks);
        try_update_cycle();
    }
}

/* ----------------------------------------------------------------------- */

static void resolve_probationary_state(void)
{
    if (!boot_mgr_is_pending_verify()) {
        return;
    }

    emit(OTA_EVT_PENDING_VERIFY, NULL);

    bool ok = health_monitor_run(s_cfg.health_check_cb, s_cfg.user_ctx,
                                 resolved_health_timeout());
    if (ok) {
        boot_mgr_mark_valid();
        emit(OTA_EVT_MARKED_VALID, NULL);

        ota_fw_state_t state;
        state_store_load(&state);
        state.pending_verify = false;
        state.consecutive_failures = 0;
        state.last_failed_version[0] = '\0';  /* healthy: clear any prior block */
        state_store_save(&state);
    } else {
        /*
         * Record the version that just failed *before* rolling back, so the
         * image we fall back into won't immediately reinstall it (see the
         * loop guard in try_update_cycle). do_install() set
         * last_installed_version to this version before the reboot, and this
         * state lives in the shared ota_nvs partition, so it survives the
         * rollback into the other slot.
         */
        ota_fw_state_t state;
        state_store_load(&state);
        strncpy(state.last_failed_version, state.last_installed_version,
                sizeof(state.last_failed_version) - 1);
        state.last_failed_version[sizeof(state.last_failed_version) - 1] = '\0';
        state.consecutive_failures++;
        state.pending_verify = false;
        state_store_save(&state);

        emit(OTA_EVT_AUTO_ROLLBACK, NULL);
        boot_mgr_mark_invalid_and_reboot();  /* does not return */
    }
}

/* ----------------------------------------------------------------------- */

esp_err_t ota_framework_init(const ota_framework_config_t *cfg)
{
    if (s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (cfg == NULL ||
        cfg->manifest_url == NULL ||
        cfg->device_id == NULL ||
        cfg->server_root_ca_pem == NULL ||
        cfg->health_check_cb == NULL ||
        cfg->netif == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    s_cfg = *cfg;

    esp_err_t err = state_store_init(CONFIG_OTA_FW_NVS_NAMESPACE);
    if (err != ESP_OK) {
        return err;
    }

    s_initialized = true;
    ESP_LOGI(TAG, "init: running %s, manifest %s",
             ota_framework_running_version(), cfg->manifest_url);
    return ESP_OK;
}

esp_err_t ota_framework_start(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_started) {
        return ESP_OK;
    }

    /* Resolve probationary boot synchronously before the poll loop starts. */
    resolve_probationary_state();

    s_events = xEventGroupCreate();
    if (s_events == NULL) {
        return ESP_ERR_NO_MEM;
    }

    BaseType_t ok = xTaskCreate(poll_task, "ota_poll",
                                CONFIG_OTA_FW_TASK_STACK, NULL,
                                CONFIG_OTA_FW_TASK_PRIORITY, &s_poll_task);
    if (ok != pdPASS) {
        vEventGroupDelete(s_events);
        s_events = NULL;
        return ESP_ERR_NO_MEM;
    }

    s_started = true;
    ESP_LOGI(TAG, "started (poll interval %us)",
             (unsigned)resolved_check_interval());
    return ESP_OK;
}

esp_err_t ota_framework_check_now(void)
{
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    xEventGroupSetBits(s_events, EVT_BIT_CHECK_NOW);
    return ESP_OK;
}

const char *ota_framework_running_version(void)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    return desc ? desc->version : "unknown";
}
