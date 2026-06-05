#include "downloader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "sdkconfig.h"

static const char *TAG = "ota_fw.dl";

#define HTTP_TIMEOUT_MS     30000
/* Combined budget for (re)connections after a stalled or broken read. On
 * cellular the ESP<->modem UART drops bytes during flash-write cache stalls,
 * which collapses TCP and surfaces as a read timeout (-ESP_ERR_HTTP_EAGAIN).
 * Rather than abort, we tear the connection down and resume from where we
 * left off with an HTTP Range request. */
#define MAX_RESUME_ATTEMPTS 8
#define RESUME_BACKOFF_MS   2000

/*
 * Open an HTTP(S) connection to the image.
 *
 * If resume_from > 0, requests "Range: bytes=<resume_from>-" and REQUIRES a
 * 206 Partial Content response. If the server ignored the Range and replied
 * 200, the body would restart at byte 0 — writing that into the OTA handle at
 * offset resume_from would silently corrupt the image, so we refuse it and
 * return NULL. (We verified the update server + tunnel honour Range/206.)
 *
 * For a fresh start (resume_from == 0) a plain 200 is required.
 *
 * Returns a live client on success (caller must close + cleanup) or NULL.
 */
static esp_http_client_handle_t open_connection(const manifest_t *manifest,
                                                const char       *ca_pem,
                                                size_t            resume_from)
{
    esp_http_client_config_t cfg = {
        .url            = manifest->url,
        .cert_pem       = ca_pem,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .method         = HTTP_METHOD_GET,
        .timeout_ms     = HTTP_TIMEOUT_MS,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        return NULL;
    }

    /* See manifest_client.c — bypass ngrok free-tier interstitial. */
    esp_http_client_set_header(client, "ngrok-skip-browser-warning", "any");
    esp_http_client_set_header(client, "User-Agent", "frmw-ota/1.0");

    if (resume_from > 0) {
        char range[48];
        snprintf(range, sizeof(range), "bytes=%zu-", resume_from);
        esp_http_client_set_header(client, "Range", range);
    }

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return NULL;
    }

    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);

    if (resume_from > 0) {
        if (status != 206) {
            ESP_LOGE(TAG, "resume from %zu: expected HTTP 206, got %d",
                     resume_from, status);
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            return NULL;
        }
    } else if (status != 200) {
        ESP_LOGE(TAG, "HTTP %d", status);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return NULL;
    }

    return client;
}

esp_err_t downloader_run(const manifest_t        *manifest,
                         const char              *ca_pem,
                         esp_ota_handle_t         ota_handle,
                         downloader_progress_cb_t progress_cb,
                         void                    *cb_ctx)
{
    if (manifest == NULL || ca_pem == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t *buf = malloc(CONFIG_OTA_FW_DOWNLOAD_BUF_SIZE);
    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }

    mbedtls_sha256_context sha_ctx;
    mbedtls_sha256_init(&sha_ctx);
    mbedtls_sha256_starts(&sha_ctx, 0);

    /* manifest->size is authoritative when present; otherwise we learn the
     * total from Content-Length on the first (non-range) response. */
    size_t expected      = (manifest->size > 0) ? manifest->size : 0;
    size_t total         = 0;   /* bytes successfully written so far */
    size_t last_progress = 0;
    int    attempt       = 0;
    esp_err_t err        = ESP_FAIL;

    ESP_LOGI(TAG, "downloading %s (%zu bytes)", manifest->url, expected);

    for (;;) {
        /* total > 0 on this connection means "resume": request a byte range. */
        esp_http_client_handle_t client =
            open_connection(manifest, ca_pem, total);
        if (client == NULL) {
            if (attempt++ < MAX_RESUME_ATTEMPTS) {
                ESP_LOGW(TAG, "connect failed, retry %d/%d from %zu bytes",
                         attempt, MAX_RESUME_ATTEMPTS, total);
                vTaskDelay(pdMS_TO_TICKS(RESUME_BACKOFF_MS));
                continue;
            }
            ESP_LOGE(TAG, "could not establish connection after %d attempts",
                     attempt);
            err = ESP_FAIL;
            goto cleanup;
        }

        /* Learn the total size from the first full response if unknown. On a
         * 206 the Content-Length is only the remaining bytes, so we ignore it
         * there and rely on manifest->size. */
        if (expected == 0 && total == 0) {
            int64_t cl = esp_http_client_get_content_length(client);
            if (cl > 0) {
                expected = (size_t)cl;
                ESP_LOGI(TAG, "content-length %zu bytes", expected);
            }
        }

        bool stalled = false;
        for (;;) {
            int n = esp_http_client_read(client, (char *)buf,
                                         CONFIG_OTA_FW_DOWNLOAD_BUF_SIZE);
            if (n < 0) {
                /* Read timeout (-ESP_ERR_HTTP_EAGAIN) or transport error: the
                 * connection stalled. Resume from `total` on a new connection. */
                ESP_LOGW(TAG, "read: %d at %zu bytes", n, total);
                stalled = true;
                break;
            }
            if (n == 0) {
                break;  /* clean end of this response body */
            }

            if (expected > 0 && total + (size_t)n > expected) {
                ESP_LOGE(TAG, "server sent more than manifest.size");
                esp_http_client_close(client);
                esp_http_client_cleanup(client);
                err = ESP_ERR_INVALID_RESPONSE;
                goto cleanup;
            }

            err = esp_ota_write(ota_handle, buf, (size_t)n);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "esp_ota_write: %s", esp_err_to_name(err));
                esp_http_client_close(client);
                esp_http_client_cleanup(client);
                goto cleanup;
            }

            /* Advance the running hash and counter only after the bytes are
             * committed, so a resume always continues exactly where the OTA
             * write offset left off (sequential-write safe). */
            mbedtls_sha256_update(&sha_ctx, buf, (size_t)n);
            total += (size_t)n;

            if (progress_cb != NULL &&
                (total - last_progress) >= CONFIG_OTA_FW_PROGRESS_INTERVAL_BYTES) {
                progress_cb((uint32_t)total, (uint32_t)expected, cb_ctx);
                last_progress = total;
            }
        }

        esp_http_client_close(client);
        esp_http_client_cleanup(client);

        /* A clean EOF that stops short of the expected size is itself a stall
         * (e.g. the edge closed the connection mid-transfer) — resume it. */
        if (!stalled && expected > 0 && total < expected) {
            ESP_LOGW(TAG, "short read: %zu of %zu bytes", total, expected);
            stalled = true;
        }

        if (!stalled) {
            break;  /* download complete */
        }

        if (attempt++ >= MAX_RESUME_ATTEMPTS) {
            ESP_LOGE(TAG, "giving up after %d resume attempts at %zu/%zu bytes",
                     attempt, total, expected);
            err = ESP_FAIL;
            goto cleanup;
        }
        ESP_LOGW(TAG, "resuming %d/%d from %zu bytes",
                 attempt, MAX_RESUME_ATTEMPTS, total);
        vTaskDelay(pdMS_TO_TICKS(RESUME_BACKOFF_MS));
    }

    if (expected > 0 && total != expected) {
        ESP_LOGE(TAG, "incomplete: got %zu of %zu", total, expected);
        err = ESP_ERR_INVALID_RESPONSE;
        goto cleanup;
    }

    uint8_t computed[32];
    mbedtls_sha256_finish(&sha_ctx, computed);
    if (memcmp(computed, manifest->sha256, sizeof(computed)) != 0) {
        ESP_LOGE(TAG, "sha256 mismatch");
        err = ESP_ERR_INVALID_CRC;
        goto cleanup;
    }

    ESP_LOGI(TAG, "downloaded %zu bytes, sha256 ok", total);
    err = ESP_OK;

cleanup:
    mbedtls_sha256_free(&sha_ctx);
    free(buf);
    return err;
}
