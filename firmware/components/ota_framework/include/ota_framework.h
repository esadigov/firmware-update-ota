/**
 * @file ota_framework.h
 * @brief frmw-ota framework — public API.
 *
 * Reusable ESP-IDF component for cellular OTA firmware updates on the
 * LILYGO T-SIM7600 (and similar ESP32 + modem boards). See SRS.md and
 * DESIGN.md for the full specification.
 *
 * Usage outline (application side):
 *   1. Bring up the modem in PPP mode via esp_modem; obtain an esp_netif_t*.
 *   2. Set system time (modem AT+CCLK? or SNTP) so TLS validation works.
 *   3. Initialize NVS.
 *   4. Populate an ota_framework_config_t with manifest URL, CA bundle,
 *      device id, callbacks, and the esp_netif handle.
 *   5. Call ota_framework_init() and ota_framework_start().
 *
 * The framework owns its own FreeRTOS tasks for polling and downloading.
 * The application's event_cb is invoked from those tasks; do not block.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Events emitted by the framework.
 *
 * The `data` pointer in the event callback carries different content per event:
 *   - UPDATE_AVAILABLE, ROLLBACK_TRIGGERED:
 *       `const char *version` (manifest version string)
 *   - DOWNLOAD_PROGRESS:
 *       `const ota_progress_t *progress`
 *   - DOWNLOAD_FAILED, VERIFY_FAILED, INSTALL_FAILED:
 *       `const char *reason` (short human-readable error tag)
 *   - All other events: `data` is NULL.
 */
typedef enum {
    OTA_EVT_CHECK_STARTED = 0,    /**< Manifest check beginning. */
    OTA_EVT_UP_TO_DATE,           /**< Manifest matched the running version. */
    OTA_EVT_UPDATE_AVAILABLE,     /**< Forward update detected; install starting. */
    OTA_EVT_ROLLBACK_TRIGGERED,   /**< is_rollback manifest detected; install starting. */
    OTA_EVT_DOWNLOAD_STARTED,     /**< Firmware download begun. */
    OTA_EVT_DOWNLOAD_PROGRESS,    /**< Periodic progress update. */
    OTA_EVT_DOWNLOAD_FAILED,      /**< Network or transport failure during download. */
    OTA_EVT_VERIFY_FAILED,        /**< SHA-256 mismatch or image header invalid. */
    OTA_EVT_INSTALL_FAILED,       /**< esp_ota_end or set_boot_partition error. */
    OTA_EVT_INSTALL_SUCCESS,      /**< New image written and committed; reboot imminent. */
    OTA_EVT_PENDING_VERIFY,       /**< Booted into probationary state; running health check. */
    OTA_EVT_MARKED_VALID,         /**< Health check passed; image confirmed. */
    OTA_EVT_AUTO_ROLLBACK,        /**< Health check failed; reverting to previous image. */
} ota_event_t;

/**
 * @brief Download progress payload (event data for OTA_EVT_DOWNLOAD_PROGRESS).
 *
 * `bytes_total` is 0 if the server did not provide a Content-Length header.
 */
typedef struct {
    uint32_t bytes_received;
    uint32_t bytes_total;
} ota_progress_t;

/**
 * @brief Health-check callback signature.
 *
 * Invoked once after a probationary boot. Return ESP_OK within the configured
 * timeout to confirm the new image; any other return value (or a timeout)
 * triggers automatic rollback to the previous slot.
 *
 * @param ctx  User context pointer registered in ota_framework_config_t.
 * @return     ESP_OK to confirm, anything else to roll back.
 */
typedef esp_err_t (*ota_health_cb_t)(void *ctx);

/**
 * @brief Event callback signature.
 *
 * Invoked from a framework task. MUST NOT block — post to an application
 * queue if long work is needed.
 *
 * @param evt   Event identifier.
 * @param data  Event-specific payload (see ota_event_t for per-event meaning).
 * @param ctx   User context pointer registered in ota_framework_config_t.
 */
typedef void (*ota_event_cb_t)(ota_event_t evt, const void *data, void *ctx);

/**
 * @brief Framework configuration.
 *
 * All `const char *` fields must remain valid for the lifetime of the framework;
 * they are not copied.
 */
typedef struct {
    /** Full URL of the manifest endpoint, e.g. "https://updates.example.com/manifest". */
    const char *manifest_url;

    /** Stable per-device identifier sent with manifest queries (≤ 64 chars). */
    const char *device_id;

    /** PEM-encoded server CA bundle for TLS validation. Pinned; not optional. */
    const char *server_root_ca_pem;

    /** Manifest poll cadence in seconds. 0 → use CONFIG_OTA_FW_CHECK_INTERVAL_S. */
    uint32_t check_interval_s;

    /** Probationary boot health-check timeout in seconds. 0 → CONFIG_OTA_FW_HEALTH_TIMEOUT_S. */
    uint32_t health_timeout_s;

    /** Required: application-supplied health check. */
    ota_health_cb_t health_check_cb;

    /** Optional: event sink. May be NULL if the application doesn't care. */
    ota_event_cb_t event_cb;

    /** Opaque pointer passed back to both callbacks. */
    void *user_ctx;

    /** Required: the active network interface — typically PPP from esp_modem. */
    esp_netif_t *netif;
} ota_framework_config_t;

/**
 * @brief Initialize the framework. Must be called exactly once.
 *
 * @param cfg  Configuration (not copied; must remain valid).
 * @return     ESP_OK on success;
 *             ESP_ERR_INVALID_ARG if required fields are missing;
 *             ESP_ERR_INVALID_STATE if already initialized;
 *             other errors propagated from NVS or esp_partition.
 */
esp_err_t ota_framework_init(const ota_framework_config_t *cfg);

/**
 * @brief Start the polling + worker tasks.
 *
 * Also resolves the probationary boot state: if the running image is pending
 * verification, the health-check is invoked inside a dedicated task before
 * the poll loop begins. Returns once tasks are running; actual work happens
 * asynchronously.
 *
 * @return ESP_OK; ESP_ERR_INVALID_STATE if init has not been called.
 */
esp_err_t ota_framework_start(void);

/**
 * @brief Trigger an immediate manifest check.
 *
 * Returns once the check has been scheduled. Progress is reported via the
 * event callback. Calling this while a check is already in flight is a no-op.
 *
 * @return ESP_OK; ESP_ERR_INVALID_STATE if start has not been called.
 */
esp_err_t ota_framework_check_now(void);

/**
 * @brief Get the version string of the running image.
 *
 * Reads ESP-IDF's running app description. Never returns NULL.
 *
 * @return Pointer to a static-lifetime version string.
 */
const char *ota_framework_running_version(void);

#ifdef __cplusplus
}
#endif
