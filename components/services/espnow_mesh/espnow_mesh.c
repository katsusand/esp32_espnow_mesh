#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_now.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mbedtls/ccm.h"
#include "mbedtls/md.h"
#include "sdkconfig.h"
#include "app_stack_monitor.h"
#include "nvs_schema.h"
#include "espnow_mesh.h"
#include "espnow_mesh_core.h"

#define TAG "espnow_mesh"
#define MESH_PASSPHRASE_MIN 16
#define MESH_RX_QUEUE_LEN 16
#define MESH_HANDLERS_MAX 8
#define MESH_TX_DONE_WAIT_MS 200
#define MESH_NETWORK_KEY_LEN 32

NVS_SCHEMA_DECLARE_NS(NVS_NS, "ftr_mesh");
static const nvs_key_descriptor_t NVS_KEY_BOOT_COUNT = { .ns = NVS_NS, .key = "boot_count" };
static const nvs_key_descriptor_t NVS_KEY_GATEWAY = { .ns = NVS_NS, .key = "gateway" };

/* len 0 only wakes the task: something was queued for sending. */
typedef struct {
    espnow_mesh_addr_t link_src;
    int8_t rssi;
    uint8_t len;
    uint8_t frame[MESH_FRAME_MAX];
} mesh_rx_t;

typedef struct {
    bool used;
    uint8_t port;
    espnow_mesh_handler_t handler;
} mesh_handler_slot_t;

_Static_assert(ESPNOW_MESH_ADDR_LEN == ESP_NOW_ETH_ALEN, "address length");
_Static_assert(MESH_FRAME_MAX <= ESP_NOW_MAX_DATA_LEN, "frame length");

/* Guards s_core, s_handlers and s_start_error. Never held across a driver call
   or a handler, so callers wait microseconds and handlers may send. */
static StaticSemaphore_t s_lock_storage;
static SemaphoreHandle_t s_lock;
static portMUX_TYPE s_init_lock = portMUX_INITIALIZER_UNLOCKED;

static mesh_core_t s_core;
static bool s_core_ready;
static bool s_start_called;
static esp_err_t s_start_error = ESP_ERR_INVALID_STATE;
static mesh_handler_slot_t s_handlers[MESH_HANDLERS_MAX];
static uint8_t s_network_key[MESH_NETWORK_KEY_LEN];
static QueueHandle_t s_rx_queue;
static SemaphoreHandle_t s_tx_done;
static uint32_t s_rx_lost; /* queue full; written by the Wi-Fi task only */

static void mesh_lock(void)
{
    portENTER_CRITICAL(&s_init_lock);
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_storage);
    }
    portEXIT_CRITICAL(&s_init_lock);
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void mesh_unlock(void)
{
    xSemaphoreGive(s_lock);
}

static uint64_t now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

/* ---- crypto ---- */

static bool hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len, uint8_t out[32])
{
    return mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key, key_len, data, len, out) == 0;
}

static uint32_t hook_random(void *ctx)
{
    (void)ctx;
    return esp_random();
}

static bool hook_derive_key(void *ctx, const uint8_t *info, size_t info_len, uint8_t key[MESH_KEY_LEN])
{
    uint8_t out[32];
    (void)ctx;
    if (!hmac_sha256(s_network_key, sizeof(s_network_key), info, info_len, out)) {
        return false;
    }
    memcpy(key, out, MESH_KEY_LEN);
    return true;
}

static bool hook_seal(void *ctx, const uint8_t key[MESH_KEY_LEN], const uint8_t nonce[MESH_NONCE_LEN],
                      const uint8_t *aad, size_t aad_len, const uint8_t *plain, size_t len,
                      uint8_t *cipher, uint8_t tag[MESH_TAG_LEN])
{
    mbedtls_ccm_context ccm;
    (void)ctx;
    mbedtls_ccm_init(&ccm);
    bool ok = mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, key, MESH_KEY_LEN * 8) == 0 &&
              mbedtls_ccm_encrypt_and_tag(&ccm, len, nonce, MESH_NONCE_LEN, aad, aad_len, plain, cipher,
                                          tag, MESH_TAG_LEN) == 0;
    mbedtls_ccm_free(&ccm);
    return ok;
}

static bool hook_open(void *ctx, const uint8_t key[MESH_KEY_LEN], const uint8_t nonce[MESH_NONCE_LEN],
                      const uint8_t *aad, size_t aad_len, const uint8_t *cipher, size_t len,
                      uint8_t *plain, const uint8_t tag[MESH_TAG_LEN])
{
    mbedtls_ccm_context ccm;
    (void)ctx;
    mbedtls_ccm_init(&ccm);
    bool ok = mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, key, MESH_KEY_LEN * 8) == 0 &&
              mbedtls_ccm_auth_decrypt(&ccm, len, nonce, MESH_NONCE_LEN, aad, aad_len, cipher, plain,
                                       tag, MESH_TAG_LEN) == 0;
    mbedtls_ccm_free(&ccm);
    return ok;
}

/* The network key and id, from the passphrase and the site number. */
static esp_err_t derive_network(uint16_t *network_id)
{
    static const char passphrase[] = CONFIG_ESPNOW_MESH_PASSPHRASE;
    uint8_t info[] = "espnow_mesh v1 key ..";
    uint8_t id[32];

    if (sizeof(passphrase) - 1U < MESH_PASSPHRASE_MIN) {
        return ESP_ERR_NOT_FOUND;
    }
    info[sizeof(info) - 3U] = (uint8_t)CONFIG_ESPNOW_MESH_SITE_ID;
    info[sizeof(info) - 2U] = (uint8_t)(CONFIG_ESPNOW_MESH_SITE_ID >> 8);
    /* The id is sent in the clear, so it is derived from the key, one way. */
    if (!hmac_sha256((const uint8_t *)passphrase, sizeof(passphrase) - 1U, info, sizeof(info), s_network_key) ||
        !hmac_sha256(s_network_key, sizeof(s_network_key), (const uint8_t *)"id", 2, id)) {
        return ESP_FAIL;
    }
    *network_id = (uint16_t)(id[0] | id[1] << 8);
    return ESP_OK;
}

/* ---- NVS ---- */

/*
 * Counts this boot. The mesh does not start when the count cannot be stored:
 * peers order boots by it, and would refuse this unit after its next restart.
 */
static esp_err_t load_settings(uint32_t *boot_count, bool *gateway)
{
    nvs_handle_t handle = 0;
    uint8_t role = 0;
    ESP_RETURN_ON_ERROR(nvs_open_descriptor(NVS_NS, NVS_READWRITE, &handle), TAG, "open NVS failed");

    *boot_count = 0;
    esp_err_t err = nvs_get_u32(handle, NVS_KEY_BOOT_COUNT.key, boot_count);
    if (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) {
        *boot_count += 1U;
        err = nvs_set_u32(handle, NVS_KEY_BOOT_COUNT.key, *boot_count);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    if (err == ESP_OK) {
        err = nvs_get_u8(handle, NVS_KEY_GATEWAY.key, &role);
        err = err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
    }
    nvs_close(handle);
    *gateway = role != 0;
    return err;
}

static esp_err_t save_gateway(bool gateway)
{
    nvs_handle_t handle = 0;
    ESP_RETURN_ON_ERROR(nvs_open_descriptor(NVS_NS, NVS_READWRITE, &handle), TAG, "open NVS failed");
    esp_err_t err = nvs_set_u8(handle, NVS_KEY_GATEWAY.key, gateway ? 1 : 0);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

/* ---- radio ---- */

/* Wi-Fi task: copy and leave. */
static void on_radio_receive(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    mesh_rx_t rx;
    if (len <= 0 || len > MESH_FRAME_MAX) {
        return;
    }
    memcpy(rx.link_src.bytes, info->src_addr, ESPNOW_MESH_ADDR_LEN);
    rx.rssi = (int8_t)info->rx_ctrl->rssi;
    rx.len = (uint8_t)len;
    memcpy(rx.frame, data, (size_t)len);
    if (xQueueSend(s_rx_queue, &rx, 0) != pdTRUE) {
        s_rx_lost++;
    }
}

static void on_radio_sent(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    (void)info;
    (void)status; /* a broadcast is never acknowledged at this level */
    xSemaphoreGive(s_tx_done);
}

static esp_err_t start_radio(void)
{
    const wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    esp_now_peer_info_t peer = { .ifidx = WIFI_IF_STA };
    memset(peer.peer_addr, 0xff, sizeof(peer.peer_addr));

    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init_config), TAG, "Wi-Fi init failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "set Wi-Fi storage failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set Wi-Fi mode failed");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Wi-Fi start failed");
    /* A relay must always be listening. */
    ESP_RETURN_ON_ERROR(esp_wifi_set_ps(WIFI_PS_NONE), TAG, "disable power save failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_channel(CONFIG_ESPNOW_MESH_CHANNEL, WIFI_SECOND_CHAN_NONE), TAG,
                        "set channel failed");
    ESP_RETURN_ON_ERROR(esp_now_init(), TAG, "ESP-NOW init failed");
    ESP_RETURN_ON_ERROR(esp_now_register_recv_cb(on_radio_receive), TAG, "register receive failed");
    ESP_RETURN_ON_ERROR(esp_now_register_send_cb(on_radio_sent), TAG, "register send failed");
    return esp_now_add_peer(&peer);
}

/* One frame at a time: the driver's own queue is short and fails when full. */
static void transmit(const uint8_t *frame, size_t len)
{
    static const uint8_t broadcast[ESPNOW_MESH_ADDR_LEN] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

    xSemaphoreTake(s_tx_done, 0); /* a late one from a send that timed out */
    esp_err_t err = esp_now_send(broadcast, frame, len);
    if (err == ESP_OK) {
        err = xSemaphoreTake(s_tx_done, pdMS_TO_TICKS(MESH_TX_DONE_WAIT_MS)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "send failed: %s", esp_err_to_name(err));
        mesh_lock();
        s_core.stats.dropped++;
        mesh_unlock();
    }
}

/* ---- task ---- */

static bool find_handler(uint8_t port, espnow_mesh_handler_t *handler)
{
    bool found = false;
    mesh_lock();
    for (size_t i = 0; i < MESH_HANDLERS_MAX && !found; ++i) {
        if (s_handlers[i].used && s_handlers[i].port == port) {
            *handler = s_handlers[i].handler;
            found = true;
        }
    }
    mesh_unlock();
    return found;
}

static void report_results(void)
{
    espnow_mesh_result_t result;
    espnow_mesh_handler_t handler;
    while (true) {
        mesh_lock();
        bool any = mesh_core_take_result(&s_core, &result);
        mesh_unlock();
        if (!any) {
            return;
        }
        if (find_handler(result.port, &handler) && handler.on_result != NULL) {
            handler.on_result(&result, handler.ctx);
        }
    }
}

static void mesh_task(void *arg)
{
    /* Only this task uses them; static to keep them off its stack. */
    static mesh_rx_t rx;
    static espnow_mesh_message_t message;
    static uint8_t frame[MESH_FRAME_MAX];
    (void)arg;

    while (true) {
        uint32_t wait_ms = 0;
        APP_STACK_MONITOR_CHECK(TAG, "espnow_mesh", 30000);

        mesh_lock();
        size_t len = mesh_core_poll(&s_core, now_ms(), frame, &wait_ms);
        mesh_unlock();
        if (len > 0) {
            transmit(frame, len);
        }
        report_results();

        /* After a transmission look at what arrived meanwhile, but do not wait. */
        TickType_t ticks = len > 0 ? 0 : pdMS_TO_TICKS(wait_ms) + 1U;
        if (xQueueReceive(s_rx_queue, &rx, ticks) != pdTRUE || rx.len == 0) {
            continue;
        }
        mesh_lock();
        bool deliver = mesh_core_receive(&s_core, now_ms(), &rx.link_src, rx.rssi, rx.frame, rx.len, &message);
        mesh_unlock();
        espnow_mesh_handler_t handler;
        if (deliver && find_handler(message.port, &handler) && handler.on_message != NULL) {
            handler.on_message(&message, handler.ctx);
        }
    }
}

/* ---- API ---- */

static esp_err_t start_once(void)
{
    mesh_config_t config = {
        .boot_random = 0,
        .max_hops = CONFIG_ESPNOW_MESH_MAX_HOPS,
        .hello_interval_ms = CONFIG_ESPNOW_MESH_HELLO_INTERVAL_SECONDS * 1000U,
    };
    const mesh_hooks_t hooks = {
        .random = hook_random,
        .derive_key = hook_derive_key,
        .seal = hook_seal,
        .open = hook_open,
    };

    ESP_RETURN_ON_ERROR(derive_network(&config.network_id), TAG, "passphrase missing or shorter than %d characters",
                        MESH_PASSPHRASE_MIN);
    ESP_RETURN_ON_ERROR(load_settings(&config.boot_count, &config.gateway), TAG, "load settings failed");
    ESP_RETURN_ON_ERROR(esp_read_mac(config.self.bytes, ESP_MAC_WIFI_STA), TAG, "read MAC failed");

    s_rx_queue = xQueueCreate(MESH_RX_QUEUE_LEN, sizeof(mesh_rx_t));
    s_tx_done = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_rx_queue != NULL && s_tx_done != NULL, ESP_ERR_NO_MEM, TAG, "queue create failed");
    ESP_RETURN_ON_ERROR(start_radio(), TAG, "radio start failed");

    /* After the radio is on: only then is the hardware random source seeded. */
    config.boot_random = esp_random();
    mesh_lock();
    s_core_ready = mesh_core_init(&s_core, &config, &hooks, now_ms());
    mesh_unlock();
    ESP_RETURN_ON_FALSE(s_core_ready, ESP_FAIL, TAG, "core init failed");
    ESP_RETURN_ON_FALSE(xTaskCreate(mesh_task, "espnow_mesh", CONFIG_ESPNOW_MESH_TASK_STACK_SIZE, NULL,
                                    CONFIG_ESPNOW_MESH_TASK_PRIORITY, NULL) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task create failed");
    ESP_LOGI(TAG, "started: " MACSTR " channel=%d site=%d role=%s boot=%u", MAC2STR(config.self.bytes),
             CONFIG_ESPNOW_MESH_CHANNEL, CONFIG_ESPNOW_MESH_SITE_ID, config.gateway ? "gateway" : "node",
             (unsigned)config.boot_count);
    return ESP_OK;
}

esp_err_t espnow_mesh_start(void)
{
    mesh_lock();
    bool first = !s_start_called;
    s_start_called = true;
    esp_err_t err = s_start_error;
    mesh_unlock();
    if (!first) {
        return err;
    }
    err = start_once();
    mesh_lock();
    s_start_error = err;
    mesh_unlock();
    return err;
}

esp_err_t espnow_mesh_register_handler(uint8_t port, const espnow_mesh_handler_t *handler)
{
    if (handler == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_ERR_NO_MEM;
    mesh_handler_slot_t *slot = NULL;
    mesh_lock();
    for (size_t i = 0; i < MESH_HANDLERS_MAX; ++i) {
        if (s_handlers[i].used && s_handlers[i].port == port) {
            slot = NULL;
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        if (!s_handlers[i].used && slot == NULL) {
            slot = &s_handlers[i];
        }
    }
    if (slot != NULL) {
        *slot = (mesh_handler_slot_t){ .used = true, .port = port, .handler = *handler };
        err = ESP_OK;
    }
    mesh_unlock();
    return err;
}

/* Lets the task act now rather than when its current wait ends. */
static void wake_task(void)
{
    static const mesh_rx_t wake = { .len = 0 };
    (void)xQueueSend(s_rx_queue, &wake, 0); /* full: it is about to run anyway */
}

esp_err_t espnow_mesh_send(espnow_mesh_addr_t dst, uint8_t port, const void *payload, size_t len,
                           espnow_mesh_send_mode_t mode, uint32_t *id)
{
    esp_err_t err = ESP_ERR_INVALID_STATE;
    mesh_lock();
    if (s_start_error == ESP_OK) {
        err = mesh_core_send(&s_core, now_ms(), dst, port, payload, len, mode, id);
    }
    mesh_unlock();
    if (err == ESP_OK) {
        wake_task();
    }
    return err;
}

esp_err_t espnow_mesh_set_gateway(bool gateway)
{
    ESP_RETURN_ON_ERROR(save_gateway(gateway), TAG, "save role failed");
    mesh_lock();
    bool running = s_start_error == ESP_OK;
    if (running) {
        mesh_core_set_gateway(&s_core, now_ms(), gateway);
    }
    mesh_unlock();
    if (running) {
        wake_task();
    }
    return ESP_OK;
}

void espnow_mesh_get_status(espnow_mesh_status_t *status)
{
    *status = (espnow_mesh_status_t){ .channel = CONFIG_ESPNOW_MESH_CHANNEL };
    mesh_lock();
    status->start_error = s_start_error;
    if (s_core_ready) {
        status->self = s_core.config.self;
        status->gateway = s_core.config.gateway;
        status->stats = s_core.stats;
        status->stats.dropped += s_rx_lost;
    }
    mesh_unlock();
}

size_t espnow_mesh_get_nodes(espnow_mesh_node_info_t *nodes, size_t capacity)
{
    size_t count = 0;
    mesh_lock();
    if (s_core_ready) {
        count = mesh_core_get_nodes(&s_core, now_ms(), nodes, capacity);
    }
    mesh_unlock();
    return count;
}
