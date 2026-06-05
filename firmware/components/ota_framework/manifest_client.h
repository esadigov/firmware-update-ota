/*
 * manifest_client — HTTPS GET of the JSON manifest, with pinned-CA TLS.
 *
 * Returns a parsed manifest struct or an error. Does NOT compare version
 * with the running image — that's the orchestrator's job.
 *
 * Not thread-safe. The orchestrator serializes all calls.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define MANIFEST_VERSION_MAX 32
#define MANIFEST_URL_MAX     256

/**
 * Parsed manifest returned by the server.
 *
 * Hex-decoded SHA-256 is stored as raw 32 bytes.
 */
typedef struct {
    char     version[MANIFEST_VERSION_MAX];          /**< Required. */
    char     url[MANIFEST_URL_MAX];                  /**< Required: image URL (HTTPS). */
    uint8_t  sha256[32];                             /**< Required: hex-decoded. */
    size_t   size;                                   /**< Optional; 0 if absent. */
    bool     is_rollback;                            /**< Optional; default false. */
    char     original_version[MANIFEST_VERSION_MAX]; /**< Set when is_rollback is true. */
} manifest_t;

/**
 * @brief Fetch and parse a manifest from the update server.
 *
 * Performs a single HTTPS GET against @p manifest_url with @p device_id
 * and @p current_version appended as query parameters, validates the
 * server certificate against @p ca_pem, parses the JSON body, and fills
 * @p out with the decoded fields. Uses the system's default network
 * route (typically PPP from esp_modem); the caller is responsible for
 * verifying the link is up before calling.
 *
 * @param manifest_url        Full URL.
 * @param device_id           Sent as ?device_id=.
 * @param current_version     Sent as &current_version=.
 * @param ca_pem              PEM-encoded CA bundle for TLS validation.
 * @param out                 Receives the parsed manifest on success.
 *
 * @return ESP_OK on success;
 *         ESP_ERR_INVALID_RESPONSE on HTTP / JSON / schema errors;
 *         ESP_ERR_TIMEOUT, ESP_FAIL, or other esp_http_client errors.
 */
esp_err_t manifest_client_fetch(const char  *manifest_url,
                                const char  *device_id,
                                const char  *current_version,
                                const char  *ca_pem,
                                manifest_t  *out);
