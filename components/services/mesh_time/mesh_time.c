#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "error_log_store.h"
#include "mesh_time.h"
#include "mesh_time_core.h"
#include "time_sync.h"

#define TAG "mesh_time"
#define MESH_TIME_PORT 251 /* 250-255 are the platform's */

/* Guards the state below and the clock itself: two settings never interleave.
   Held for microseconds, so the mesh task may take it. */
static StaticSemaphore_t s_lock_storage;
static SemaphoreHandle_t s_lock;
static mesh_time_core_t s_core;
static mesh_time_status_t s_status;

static uint64_t now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

static int64_t clock_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000000 + tv.tv_usec;
}

/* Lock held. True when the clock was moved. */
static bool set_clock(int64_t unix_us, uint32_t tolerance_ms, mesh_time_quality_t quality,
                      const espnow_mesh_addr_t *source)
{
    bool step = !s_status.synced || mesh_time_differs(clock_us(), unix_us, tolerance_ms);
    if (step) {
        const struct timeval tv = { .tv_sec = (time_t)(unix_us / 1000000), .tv_usec = (suseconds_t)(unix_us % 1000000) };
        settimeofday(&tv, NULL);
    }
    s_status.synced = true;
    s_status.quality = quality;
    s_status.from_mesh = source != NULL;
    if (source != NULL) {
        s_status.source = *source;
    }
    s_status.last_sync_at = (time_t)(unix_us / 1000000);
    return step;
}

/* Lock not held: tells the rest of the firmware that the clock is right. */
static void clock_is_right(bool stepped, int64_t unix_us)
{
    if (stepped) {
        ESP_LOGI(TAG, "clock set");
    }
    time_sync_note_success((time_t)(unix_us / 1000000));
    error_log_store_notify_time_decided(ERROR_LOG_TIME_SYNCED);
}

static void announce(void *arg)
{
    uint8_t payload[MESH_TIME_PAYLOAD_LEN];
    (void)arg;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    mesh_time_quality_t quality = mesh_time_core_speaks(&s_core, now_ms());
    mesh_time_encode(quality, clock_us(), payload);
    xSemaphoreGive(s_lock);
    if (quality != MESH_TIME_QUALITY_NONE) {
        /* ONCE: a repetition would carry a time that has passed. */
        (void)espnow_mesh_send(ESPNOW_MESH_ADDR_ALL, MESH_TIME_PORT, payload, sizeof(payload), ESPNOW_MESH_SEND_ONCE,
                               NULL);
    }
}

/* Mesh task. */
static void on_message(const espnow_mesh_message_t *message, void *ctx)
{
    mesh_time_quality_t quality;
    int64_t unix_us;
    bool stepped = false;
    (void)ctx;

    if (!mesh_time_decode(message->payload, message->len, message->hops, &quality, &unix_us)) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool use = mesh_time_core_heard(&s_core, now_ms(), &message->src, quality);
    if (use) {
        stepped = set_clock(unix_us, MESH_TIME_JITTER_MS, quality, &message->src);
    }
    xSemaphoreGive(s_lock);
    if (use) {
        clock_is_right(stepped, unix_us);
    }
}

esp_err_t mesh_time_start(void)
{
    static const espnow_mesh_handler_t handler = { .on_message = on_message };
    const esp_timer_create_args_t args = { .callback = announce, .name = "mesh_time" };
    esp_timer_handle_t timer = NULL;
    espnow_mesh_status_t mesh;

    ESP_RETURN_ON_FALSE(s_lock == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");
    espnow_mesh_get_status(&mesh);
    mesh_time_core_init(&s_core, &mesh.self);
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_storage);
    ESP_RETURN_ON_ERROR(espnow_mesh_register_handler(MESH_TIME_PORT, &handler), TAG, "register port failed");
    ESP_RETURN_ON_ERROR(esp_timer_create(&args, &timer), TAG, "timer create failed");
    return esp_timer_start_periodic(timer, MESH_TIME_ANNOUNCE_MS * 1000ULL);
}

esp_err_t mesh_time_report(mesh_time_quality_t quality, int64_t unix_us, uint32_t tolerance_ms)
{
    bool stepped = false;

    if ((quality != MESH_TIME_QUALITY_KEPT && quality != MESH_TIME_QUALITY_REFERENCE) ||
        !mesh_time_plausible(unix_us)) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not started");

    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool use = mesh_time_core_report(&s_core, now_ms(), quality);
    if (use) {
        stepped = set_clock(unix_us, tolerance_ms, quality, NULL);
    }
    xSemaphoreGive(s_lock);
    if (use) {
        clock_is_right(stepped, unix_us);
    }
    if (stepped) {
        announce(NULL); /* the others should not wait for the next minute */
    }
    return ESP_OK;
}

void mesh_time_get_status(mesh_time_status_t *status)
{
    *status = (mesh_time_status_t){ 0 };
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        *status = s_status;
        xSemaphoreGive(s_lock);
    }
}
