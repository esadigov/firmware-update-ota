/*
 * downloader — streams a firmware image from HTTPS into an esp_ota_handle,
 * computing SHA-256 on the fly and verifying it against the manifest before
 * returning success.
 *
 * If downloader_run returns ESP_OK, the bytes were written and the hash
 * matched. The caller still needs to call esp_ota_end + esp_ota_set_boot_partition.
 *
 * Not thread-safe.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "esp_ota_ops.h"

#include "manifest_client.h"

/**
 * @brief Progress callback signature.
 *
 * Invoked by the downloader approximately every
 * CONFIG_OTA_FW_PROGRESS_INTERVAL_BYTES received.
 *
 * @param received  Bytes received so far.
 * @param total     Total expected bytes (0 if Content-Length absent).
 * @param ctx       User context pointer.
 */
typedef void (*downloader_progress_cb_t)(uint32_t received, uint32_t total, void *ctx);

/**
 * @brief Stream the manifest's image into an open OTA handle.
 *
 * HTTPS-fetches the image at manifest->url over the system default route,
 * pipes the bytes through esp_ota_write while updating a running SHA-256,
 * and compares the final hash against manifest->sha256. If the function
 * returns ESP_OK, the bytes are written and the hash is verified; the
 * caller must still call esp_ota_end and esp_ota_set_boot_partition to
 * commit the install.
 *
 * @param manifest     Manifest containing URL, expected SHA-256, and size.
 * @param ca_pem       PEM-encoded CA bundle for TLS validation.
 * @param ota_handle   Open esp_ota_handle_t from esp_ota_begin (NOT closed here).
 * @param progress_cb  Optional progress callback (may be NULL).
 * @param cb_ctx       Opaque pointer forwarded to progress_cb.
 *
 * @return ESP_OK on success (bytes written and SHA-256 verified);
 *         ESP_ERR_INVALID_RESPONSE on HTTP / size mismatch;
 *         ESP_ERR_INVALID_CRC on SHA-256 mismatch;
 *         ESP_ERR_TIMEOUT, ESP_FAIL, or other transport/esp_ota_write errors.
 */
esp_err_t downloader_run(const manifest_t          *manifest,
                         const char                *ca_pem,
                         esp_ota_handle_t           ota_handle,
                         downloader_progress_cb_t   progress_cb,
                         void                      *cb_ctx);
