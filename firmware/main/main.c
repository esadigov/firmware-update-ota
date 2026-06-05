#include <string.h>
#include <time.h>
#include <sys/time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_app_desc.h"
#include "nvs_flash.h"

#include "driver/gpio.h"
#include "driver/uart.h"

#include "esp_modem_api.h"
#include "esp_modem_config.h"

#include "ota_framework.h"

#define MODEM_UART_NUM       UART_NUM_1
#define MODEM_PWRKEY_PIN     GPIO_NUM_4
#define MODEM_POWER_ON_PIN   GPIO_NUM_25
#define MODEM_RST_PIN        GPIO_NUM_5
#define MODEM_UART_TX_PIN    GPIO_NUM_27
#define MODEM_UART_RX_PIN    GPIO_NUM_26

#define PPP_GOT_IP_BIT       BIT0

static const char *TAG = "sim7600_clock";
static EventGroupHandle_t s_event_group;

extern const char server_root_ca_pem_start[] asm("_binary_server_root_ca_pem_start");

static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id == IP_EVENT_PPP_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "PPP up -- IP: " IPSTR, IP2STR(&event->ip_info.ip));
        xEventGroupSetBits(s_event_group, PPP_GOT_IP_BIT);
    } else if (id == IP_EVENT_PPP_LOST_IP) {
        ESP_LOGW(TAG, "PPP lost IP");
        xEventGroupClearBits(s_event_group, PPP_GOT_IP_BIT);
    }
}

static bool modem_alive_or_power_on(esp_modem_dce_t *dce)
{
    const int probe_bauds[2] = { 115200, CONFIG_EXAMPLE_MODEM_PPP_BAUD };
    int n_probe = (CONFIG_EXAMPLE_MODEM_PPP_BAUD == 115200) ? 1 : 2;

    for (int b = 0; b < n_probe; b++) {
        uart_set_baudrate(MODEM_UART_NUM, probe_bauds[b]);
        if (esp_modem_set_mode(dce, ESP_MODEM_MODE_DETECT) != ESP_OK) continue;
        esp_modem_set_mode(dce, ESP_MODEM_MODE_COMMAND);
        if (esp_modem_sync(dce) == ESP_OK) {
            ESP_LOGI(TAG, "modem already alive at %d baud (warm reboot)", probe_bauds[b]);
            return true;
        }
    }

    ESP_LOGI(TAG, "no running modem; powering on via PWRKEY");
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << MODEM_PWRKEY_PIN) |
                        (1ULL << MODEM_POWER_ON_PIN) |
                        (1ULL << MODEM_RST_PIN),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    gpio_set_level(MODEM_RST_PIN, 1);
    gpio_set_level(MODEM_POWER_ON_PIN, 1);
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level(MODEM_PWRKEY_PIN, 1);
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level(MODEM_PWRKEY_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(1000));
    gpio_set_level(MODEM_PWRKEY_PIN, 1);

    uart_set_baudrate(MODEM_UART_NUM, 115200);
    vTaskDelay(pdMS_TO_TICKS(3000));
    for (int i = 0; i < 30; i++) {
        if (esp_modem_sync(dce) == ESP_OK) return true;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    return false;
}

static void drop_baud_for_data(esp_modem_dce_t *dce)
{
    int target = CONFIG_EXAMPLE_MODEM_PPP_BAUD;
    if (target == 115200) return;
    if (esp_modem_set_baud(dce, target) != ESP_OK) {
        ESP_LOGW(TAG, "AT+IPR=%d failed; staying at 115200", target);
        return;
    }
    uart_set_baudrate(MODEM_UART_NUM, target);
    vTaskDelay(pdMS_TO_TICKS(100));
    for (int i = 0; i < 5 && esp_modem_sync(dce) != ESP_OK; i++) {
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    ESP_LOGI(TAG, "UART now at %d baud", target);
}

static void start_sntp(void)
{
    ESP_LOGI(TAG, "Starting SNTP (%s)", CONFIG_EXAMPLE_NTP_SERVER);
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, CONFIG_EXAMPLE_NTP_SERVER);
    esp_sntp_init();
    setenv("TZ", CONFIG_EXAMPLE_TIMEZONE, 1);
    tzset();
    for (int i = 0; i < 30 && sntp_get_sync_status() != SNTP_SYNC_STATUS_COMPLETED; i++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static esp_err_t ota_health_check_cb(void *ctx)
{
    EventBits_t bits = xEventGroupGetBits(s_event_group);
    if (!(bits & PPP_GOT_IP_BIT)) return ESP_FAIL;
    return (time(NULL) > 1700000000) ? ESP_OK : ESP_FAIL;
}

static void ota_event_cb(ota_event_t evt, const void *data, void *ctx)
{
    if (evt == OTA_EVT_DOWNLOAD_PROGRESS) {
        const ota_progress_t *p = data;
        ESP_LOGI(TAG, "OTA progress: %u/%u", (unsigned)p->bytes_received, (unsigned)p->bytes_total);
    } else if (data) {
        ESP_LOGI(TAG, "OTA event %d: %s", (int)evt, (const char *)data);
    } else {
        ESP_LOGI(TAG, "OTA event %d", (int)evt);
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "boot, fw %s", ota_framework_running_version());

    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    s_event_group = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, &on_ip_event, NULL));

    esp_netif_config_t ppp_netif_cfg = ESP_NETIF_DEFAULT_PPP();
    esp_netif_t *ppp_netif = esp_netif_new(&ppp_netif_cfg);
    assert(ppp_netif);

    esp_modem_dce_config_t dce_config = ESP_MODEM_DCE_DEFAULT_CONFIG(CONFIG_EXAMPLE_MODEM_APN);
    esp_modem_dte_config_t dte_config = ESP_MODEM_DTE_DEFAULT_CONFIG();
    dte_config.uart_config.port_num       = MODEM_UART_NUM;
    dte_config.uart_config.tx_io_num      = MODEM_UART_TX_PIN;
    dte_config.uart_config.rx_io_num      = MODEM_UART_RX_PIN;
    dte_config.uart_config.rx_buffer_size = 8192;
    dte_config.uart_config.tx_buffer_size = 1024;
    dte_config.uart_config.event_queue_size = 30;

    esp_modem_dce_t *dce = esp_modem_new_dev(ESP_MODEM_DCE_SIM7600,
                                             &dte_config, &dce_config, ppp_netif);
    assert(dce);

    if (!modem_alive_or_power_on(dce)) {
        ESP_LOGE(TAG, "modem never answered AT");
        return;
    }

    if (strlen(CONFIG_EXAMPLE_MODEM_PIN) > 0) {
        bool pin_ok = false;
        if (esp_modem_read_pin(dce, &pin_ok) == ESP_OK && !pin_ok) {
            ESP_ERROR_CHECK(esp_modem_set_pin(dce, CONFIG_EXAMPLE_MODEM_PIN));
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    drop_baud_for_data(dce);

    int rssi = 0, ber = 0;
    if (esp_modem_get_signal_quality(dce, &rssi, &ber) == ESP_OK) {
        ESP_LOGI(TAG, "Signal: RSSI=%d BER=%d", rssi, ber);
    }

    ESP_LOGI(TAG, "Entering PPP data mode (APN=%s)", CONFIG_EXAMPLE_MODEM_APN);
    ESP_ERROR_CHECK(esp_modem_set_mode(dce, ESP_MODEM_MODE_DATA));

    EventBits_t bits = xEventGroupWaitBits(s_event_group, PPP_GOT_IP_BIT,
                                           pdFALSE, pdTRUE, pdMS_TO_TICKS(60000));
    if (!(bits & PPP_GOT_IP_BIT)) {
        ESP_LOGE(TAG, "PPP did not come up");
        return;
    }

    start_sntp();

    ota_framework_config_t ota_cfg = {
        .manifest_url       = CONFIG_EXAMPLE_OTA_MANIFEST_URL,
        .device_id          = CONFIG_EXAMPLE_OTA_DEVICE_ID,
        .server_root_ca_pem = server_root_ca_pem_start,
        .check_interval_s   = 60,
        .health_timeout_s   = 0,
        .health_check_cb    = ota_health_check_cb,
        .event_cb           = ota_event_cb,
        .user_ctx           = NULL,
        .netif              = ppp_netif,
    };
    ESP_ERROR_CHECK(ota_framework_init(&ota_cfg));
    ESP_ERROR_CHECK(ota_framework_start());

    char buf[64];
    while (true) {
        time_t now = time(NULL);
        struct tm tm_info;
        localtime_r(&now, &tm_info);
        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S %Z", &tm_info);
        ESP_LOGI(TAG, "TEST APARIRIQ Clock: %s", buf);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}