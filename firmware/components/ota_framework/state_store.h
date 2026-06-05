/*
 * state_store — NVS-backed persistence for framework state.
 *
 * Stored in the dedicated `ota_nvs` partition, under the namespace passed
 * to state_store_init (typically CONFIG_OTA_FW_NVS_NAMESPACE). Survives
 * unexpected reboots and brown-outs.
 *
 * Not thread-safe. The orchestrator serializes all calls.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define STATE_VERSION_MAX 32

/**
 * Framework state persisted to NVS.
 *
 * Kept small and forward-extensible: each field is stored under its own
 * NVS key, so new fields default to zero on first read after an upgrade.
 */
typedef struct {
    bool     pending_verify;          /**< True between InstallSuccess and MarkedValid. */
    uint8_t  boot_attempt_count;      /**< Bumped each boot until mark_valid clears it. */
    uint32_t consecutive_failures;    /**< Updates that failed download/verify in a row. */
    char     last_installed_version[STATE_VERSION_MAX]; /**< Version string of the most recently installed image. */
    char     last_failed_version[STATE_VERSION_MAX];    /**< Version that failed its post-install health check; not reinstalled until the manifest offers a different version. */
} ota_fw_state_t;

/**
 * @brief Initialize the state store.
 *
 * Mounts the dedicated `ota_nvs` partition (erasing and re-initializing
 * it if NVS reports ESP_ERR_NVS_NO_FREE_PAGES or NEW_VERSION_FOUND), and
 * records the namespace for subsequent load/save/clear calls. Must be
 * called exactly once before any other state_store function.
 *
 * @param namespace_name  NVS namespace; max 15 characters plus null.
 * @return ESP_OK on success;
 *         ESP_ERR_INVALID_ARG if @p namespace_name is NULL or too long;
 *         propagated NVS errors on partition mount failure.
 */
esp_err_t state_store_init(const char *namespace_name);

/**
 * @brief Load persisted state into @p out.
 *
 * Returns a zeroed struct (with ESP_OK) on first boot, when the namespace
 * has not been written yet. Individual missing keys silently default to
 * zero, so this remains forward-compatible if the schema gains fields in
 * a future release.
 *
 * @param out  Destination; zeroed by the function before reading.
 * @return ESP_OK on success or first-boot;
 *         ESP_ERR_INVALID_ARG if @p out is NULL or init has not been called;
 *         propagated NVS errors otherwise.
 */
esp_err_t state_store_load(ota_fw_state_t *out);

/**
 * @brief Persist @p in to NVS.
 *
 * All fields are written through a single NVS handle and committed once.
 * On any per-field write failure the handle is closed without committing,
 * so partial writes never reach flash.
 *
 * @param in  State to save.
 * @return ESP_OK on success;
 *         ESP_ERR_INVALID_ARG if @p in is NULL or init has not been called;
 *         propagated NVS errors otherwise.
 */
esp_err_t state_store_save(const ota_fw_state_t *in);

/**
 * @brief Erase the entire framework state namespace.
 *
 * Intended for factory-reset workflows; the framework itself never calls
 * this. After return, a subsequent load reports first-boot state.
 *
 * @return ESP_OK on success;
 *         ESP_ERR_INVALID_STATE if init has not been called;
 *         propagated NVS errors otherwise.
 */
esp_err_t state_store_clear(void);
