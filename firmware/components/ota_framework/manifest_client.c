#include "manifest_client.h"

#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_client.h"
#include "esp_log.h"

static const char *TAG = "ota_fw.manifest";

#define MANIFEST_BODY_MAX  4096
#define HTTP_TIMEOUT_MS    30000

static int hex_decode(const char *hex, uint8_t *out, size_t out_len)
{
    if (strlen(hex) != out_len * 2) {
        return -1;
    }
    for (size_t i = 0; i < out_len; i++) {
        int hi, lo;
        char ch = hex[2 * i];
        if      (ch >= '0' && ch <= '9') hi = ch - '0';
        else if (ch >= 'a' && ch <= 'f') hi = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'F') hi = ch - 'A' + 10;
        else return -1;

        ch = hex[2 * i + 1];
        if      (ch >= '0' && ch <= '9') lo = ch - '0';
        else if (ch >= 'a' && ch <= 'f') lo = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'F') lo = ch - 'A' + 10;
        else return -1;

        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

static esp_err_t fetch_body(const char *url, const char *ca_pem,
                            char **out_buf, size_t *out_len)
{
    esp_http_client_config_t cfg = {
        .url            = url,
        .cert_pem       = ca_pem,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .method         = HTTP_METHOD_GET,
        .timeout_ms     = HTTP_TIMEOUT_MS,
        .buffer_size    = 4096,   /* default 512 — some servers send large header blocks */
        .buffer_size_tx = 1024,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        return ESP_ERR_NO_MEM;
    }

    /*
     * ngrok free-tier serves a JS "click to visit" interstitial to anything
     * it thinks is a browser. This header bypasses it. Harmless if the
     * server isn't ngrok.
     */
    esp_http_client_set_header(client, "ngrok-skip-browser-warning", "any");
    esp_http_client_set_header(client, "User-Agent", "frmw-ota/1.0");

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return err;
    }

    int64_t content_length = esp_http_client_fetch_headers(client);
    if (content_length < 0) {
        ESP_LOGE(TAG, "fetch_headers failed: %lld (likely TLS read error or malformed response)",
                 (long long)content_length);
        err = ESP_FAIL;
        goto cleanup;
    }
    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        ESP_LOGE(TAG, "HTTP %d", status);
        err = ESP_ERR_INVALID_RESPONSE;
        goto cleanup;
    }

    size_t cap = (content_length > 0 && content_length < MANIFEST_BODY_MAX)
               ? (size_t)content_length
               : MANIFEST_BODY_MAX;

    char *buf = malloc(cap + 1);
    if (buf == NULL) {
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    size_t total = 0;
    while (total < cap) {
        int n = esp_http_client_read(client, buf + total, cap - total);
        if (n < 0) {
            ESP_LOGE(TAG, "read: %d", n);
            free(buf);
            err = ESP_FAIL;
            goto cleanup;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }
    buf[total] = '\0';

    *out_buf = buf;
    *out_len = total;
    err = ESP_OK;

cleanup:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return err;
}

static esp_err_t parse_manifest(const char *body, manifest_t *out)
{
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        ESP_LOGE(TAG, "JSON parse failed near: %s", cJSON_GetErrorPtr());
        return ESP_ERR_INVALID_RESPONSE;
    }

    esp_err_t err = ESP_OK;

    const cJSON *j_version  = cJSON_GetObjectItem(root, "version");
    const cJSON *j_url      = cJSON_GetObjectItem(root, "url");
    const cJSON *j_sha      = cJSON_GetObjectItem(root, "sha256");
    const cJSON *j_size     = cJSON_GetObjectItem(root, "size");
    const cJSON *j_rollback = cJSON_GetObjectItem(root, "is_rollback");
    const cJSON *j_orig     = cJSON_GetObjectItem(root, "original_version");

    if (!cJSON_IsString(j_version) || j_version->valuestring == NULL ||
        !cJSON_IsString(j_url)     || j_url->valuestring     == NULL ||
        !cJSON_IsString(j_sha)     || j_sha->valuestring     == NULL) {
        ESP_LOGE(TAG, "manifest missing required field(s)");
        err = ESP_ERR_INVALID_RESPONSE;
        goto out;
    }

    if (strlen(j_version->valuestring) >= sizeof(out->version) ||
        strlen(j_url->valuestring)     >= sizeof(out->url)) {
        ESP_LOGE(TAG, "manifest field too long");
        err = ESP_ERR_INVALID_RESPONSE;
        goto out;
    }

    memset(out, 0, sizeof(*out));
    strncpy(out->version, j_version->valuestring, sizeof(out->version) - 1);
    strncpy(out->url,     j_url->valuestring,     sizeof(out->url) - 1);

    if (hex_decode(j_sha->valuestring, out->sha256, sizeof(out->sha256)) != 0) {
        ESP_LOGE(TAG, "sha256 not 64 hex chars");
        err = ESP_ERR_INVALID_RESPONSE;
        goto out;
    }

    if (cJSON_IsNumber(j_size)) {
        out->size = (size_t)j_size->valuedouble;
    }
    if (cJSON_IsBool(j_rollback)) {
        out->is_rollback = cJSON_IsTrue(j_rollback);
    }
    if (cJSON_IsString(j_orig) && j_orig->valuestring != NULL &&
        strlen(j_orig->valuestring) < sizeof(out->original_version)) {
        strncpy(out->original_version, j_orig->valuestring,
                sizeof(out->original_version) - 1);
    }

out:
    cJSON_Delete(root);
    return err;
}

esp_err_t manifest_client_fetch(const char *manifest_url,
                                const char *device_id,
                                const char *current_version,
                                const char *ca_pem,
                                manifest_t *out)
{
    if (manifest_url == NULL || device_id == NULL ||
        current_version == NULL || ca_pem == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    char url[MANIFEST_URL_MAX];
    int n = snprintf(url, sizeof(url), "%s?device_id=%s&current_version=%s",
                     manifest_url, device_id, current_version);
    if (n < 0 || n >= (int)sizeof(url)) {
        ESP_LOGE(TAG, "manifest URL too long");
        return ESP_ERR_INVALID_ARG;
    }

    ESP_LOGI(TAG, "fetching %s", manifest_url);

    char  *body = NULL;
    size_t body_len = 0;
    esp_err_t err = fetch_body(url, ca_pem, &body, &body_len);
    if (err != ESP_OK) {
        return err;
    }

    err = parse_manifest(body, out);
    free(body);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "manifest version=%s%s size=%zu",
                 out->version,
                 out->is_rollback ? " (rollback)" : "",
                 out->size);
    }
    return err;
}
