#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "app_stack_monitor.h"
#include "uplink.h"
#include "uplink_esp_at.h"

#define TAG "uplink"
#define UPLINK_UART UART_NUM_1
#define UPLINK_RX_BUFFER 1024
#define UPLINK_TASK_STACK 3072
#define UPLINK_TASK_PRIORITY 4 /* below the mesh */
#define UPLINK_READ_WAIT_MS 50
#define UPLINK_WANTED_POLL_MS 1000
#define UPLINK_TIME_TOLERANCE_MS 600 /* half a second, and the UART */

static portMUX_TYPE s_status_lock = portMUX_INITIALIZER_UNLOCKED;
static uplink_status_t s_status;
static bool (*s_wanted)(void);
static void (*s_on_time)(int64_t unix_us, uint32_t tolerance_ms);
static bool s_started;
static uplink_at_t s_at; /* uplink task only */

static uint64_t now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

static void publish(uplink_state_t state, int8_t rssi)
{
    portENTER_CRITICAL(&s_status_lock);
    bool changed = s_status.state != state;
    s_status.state = state;
    s_status.rssi = rssi;
    portEXIT_CRITICAL(&s_status_lock);
    if (changed) {
        ESP_LOGI(TAG, "state %d", (int)state);
    }
}

static esp_err_t open_uart(void)
{
    const uart_config_t config = {
        .baud_rate = CONFIG_UPLINK_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(uart_driver_install(UPLINK_UART, UPLINK_RX_BUFFER, 0, 0, NULL, 0), TAG, "UART install failed");
    esp_err_t err = uart_param_config(UPLINK_UART, &config);
    if (err == ESP_OK) {
        err = uart_set_pin(UPLINK_UART, CONFIG_UPLINK_UART_TX_GPIO, CONFIG_UPLINK_UART_RX_GPIO, UART_PIN_NO_CHANGE,
                           UART_PIN_NO_CHANGE);
    }
    if (err == ESP_OK && CONFIG_UPLINK_UART_RX_GPIO < 34) {
        /* Without a modem the line would float and read as noise. */
        err = gpio_pullup_en(CONFIG_UPLINK_UART_RX_GPIO);
    }
    if (err != ESP_OK) {
        (void)uart_driver_delete(UPLINK_UART);
    }
    return err;
}

static void close_uart(void)
{
    (void)uart_driver_delete(UPLINK_UART);
    (void)gpio_reset_pin(CONFIG_UPLINK_UART_TX_GPIO);
    (void)gpio_reset_pin(CONFIG_UPLINK_UART_RX_GPIO);
}

static void run_modem(void)
{
    static const uplink_at_config_t config = {
        .ssid = CONFIG_UPLINK_WIFI_SSID,
        .password = CONFIG_UPLINK_WIFI_PASSWORD,
        .ntp_server = CONFIG_UPLINK_NTP_SERVER,
    };
    static char command[UPLINK_AT_COMMAND_MAX];
    uint8_t data[64];
    uint64_t check_at = now_ms() + UPLINK_WANTED_POLL_MS;

    uplink_at_init(&s_at, &config, now_ms());
    while (true) {
        APP_STACK_MONITOR_CHECK(TAG, "uplink", 30000);
        if (now_ms() >= check_at) {
            if (!s_wanted()) {
                return;
            }
            check_at = now_ms() + UPLINK_WANTED_POLL_MS;
        }

        size_t len = uplink_at_poll(&s_at, now_ms(), command);
        if (len > 0) {
            (void)uart_write_bytes(UPLINK_UART, command, len);
        }
        int got = uart_read_bytes(UPLINK_UART, data, sizeof(data), pdMS_TO_TICKS(UPLINK_READ_WAIT_MS));
        if (got > 0) {
            uplink_at_feed(&s_at, now_ms(), data, (size_t)got);
        }

        int64_t unix_time = 0;
        if (uplink_at_take_time(&s_at, &unix_time)) {
            /* The modem cuts off the fraction: the middle of the second is the best guess. */
            s_on_time(unix_time * 1000000 + 500000, UPLINK_TIME_TOLERANCE_MS);
        }
        publish(s_at.state, s_at.rssi);
    }
}

static void uplink_task(void *arg)
{
    (void)arg;
    while (true) {
        if (s_wanted()) {
            esp_err_t err = open_uart();
            if (err == ESP_OK) {
                run_modem();
                close_uart();
            } else {
                ESP_LOGE(TAG, "UART: %s", esp_err_to_name(err));
            }
            publish(UPLINK_STATE_OFF, 0);
        }
        vTaskDelay(pdMS_TO_TICKS(UPLINK_WANTED_POLL_MS));
    }
}

esp_err_t uplink_start(bool (*wanted)(void), void (*on_time)(int64_t unix_us, uint32_t tolerance_ms))
{
    ESP_RETURN_ON_FALSE(wanted != NULL && on_time != NULL, ESP_ERR_INVALID_ARG, TAG, "no callback");
    ESP_RETURN_ON_FALSE(!s_started, ESP_ERR_INVALID_STATE, TAG, "already started");
    s_wanted = wanted;
    s_on_time = on_time;
    ESP_RETURN_ON_FALSE(xTaskCreate(uplink_task, "uplink", UPLINK_TASK_STACK, NULL, UPLINK_TASK_PRIORITY, NULL) ==
                            pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task create failed");
    s_started = true;
    return ESP_OK;
}

void uplink_get_status(uplink_status_t *status)
{
    portENTER_CRITICAL(&s_status_lock);
    *status = s_status;
    portEXIT_CRITICAL(&s_status_lock);
}
