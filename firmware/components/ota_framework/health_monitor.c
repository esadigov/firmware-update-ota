#include "health_monitor.h"

#include <stdlib.h>

#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "ota_fw.health";

/*
 * 8 KB stack: the application's cb may perform a TLS-bearing heartbeat,
 * which needs ~6 KB during handshake. Bumping this is cheap if the cb
 * grows.
 */
#define HC_TASK_STACK 8192
#define HC_TASK_PRIORITY 4

typedef struct {
    ota_health_cb_t   cb;
    void             *ctx;
    esp_err_t         result;
    SemaphoreHandle_t done;
} hc_ctx_t;

static void hc_task(void *arg)
{
    hc_ctx_t *h = (hc_ctx_t *)arg;
    h->result = h->cb(h->ctx);
    xSemaphoreGive(h->done);
    vTaskDelete(NULL);
}

bool health_monitor_run(ota_health_cb_t cb, void *ctx, uint32_t timeout_s)
{
    if (cb == NULL || timeout_s == 0) {
        return false;
    }

    hc_ctx_t *h = calloc(1, sizeof(*h));
    if (h == NULL) {
        return false;
    }
    h->cb   = cb;
    h->ctx  = ctx;
    h->done = xSemaphoreCreateBinary();
    if (h->done == NULL) {
        free(h);
        return false;
    }

    TaskHandle_t task = NULL;
    BaseType_t ok = xTaskCreate(hc_task, "ota_health", HC_TASK_STACK,
                                h, HC_TASK_PRIORITY, &task);
    if (ok != pdPASS) {
        vSemaphoreDelete(h->done);
        free(h);
        return false;
    }

    ESP_LOGI(TAG, "running health check (timeout %us)", (unsigned)timeout_s);
    BaseType_t got = xSemaphoreTake(h->done, pdMS_TO_TICKS(timeout_s * 1000UL));

    bool valid;
    if (got == pdTRUE) {
        valid = (h->result == ESP_OK);
        ESP_LOGI(TAG, "health check returned %s",
                 valid ? "OK" : esp_err_to_name(h->result));
    } else {
        /*
         * Timeout. The cb is still running; force-delete its task.
         */
        ESP_LOGE(TAG, "health check timed out after %us — force-killing task",
                 (unsigned)timeout_s);
        vTaskDelete(task);
        valid = false;
    }

    vSemaphoreDelete(h->done);
    free(h);
    return valid;
}
