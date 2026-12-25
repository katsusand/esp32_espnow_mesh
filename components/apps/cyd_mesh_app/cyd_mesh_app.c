#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "app_registry.h"
#include "cyd_display.h"
#include "cyd_input.h"
#include "cyd_mesh_app.h"
#include "cyd_mesh_view.h"
#include "cyd_ui.h"
#include "espnow_mesh.h"
#include "uplink.h"

#define TAG "cyd_mesh_app"
#define INPUT_POLL_MS 50
#define REFRESH_MS 1000
#define NOTICE_MS 8000

/* What the mesh task reports; the shell task picks it up on its next step. */
typedef struct {
    bool received;
    espnow_mesh_addr_t received_from;
    bool finished;
    espnow_mesh_result_t result;
} mesh_events_t;

static portMUX_TYPE s_events_lock = portMUX_INITIALIZER_UNLOCKED;
static mesh_events_t s_events;

/* Shell task only from here on. */
static const cyd_ui_screen_owner_t s_screen_owner = { .name = "mesh" };
static const app_shell_app_t *s_return_app;
static espnow_mesh_node_info_t s_nodes[ESPNOW_MESH_NODES_MAX];
static espnow_mesh_addr_t s_page_nodes[CYD_MESH_VIEW_NODES_PER_PAGE]; /* as drawn */
static size_t s_page;
static size_t s_page_count = 1;
static cyd_mesh_notice_t s_notice;
static char s_notice_node[8];
static int64_t s_notice_until_ms;
static int64_t s_refresh_at_ms;
static uint32_t s_test_id; /* 0: not waiting */
static espnow_mesh_addr_t s_test_dst;
static bool s_touch_pending;
static uint16_t s_touch_action;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void node_name(const espnow_mesh_addr_t *addr, char out[8])
{
    snprintf(out, 8, "%02X%02X%02X", addr->bytes[3], addr->bytes[4], addr->bytes[5]);
}

static void set_notice(cyd_mesh_notice_t notice, const espnow_mesh_addr_t *node)
{
    s_notice = notice;
    s_notice_until_ms = now_ms() + NOTICE_MS;
    s_notice_node[0] = '\0';
    if (node != NULL) {
        node_name(node, s_notice_node);
    }
}

/* ---- mesh task ---- */

static void on_test_message(const espnow_mesh_message_t *message, void *ctx)
{
    (void)ctx;
    ESP_LOGI(TAG, "test from %02X%02X%02X, %u hop(s)%s", message->src.bytes[3], message->src.bytes[4],
             message->src.bytes[5], (unsigned)message->hops, message->to_all ? ", to all" : "");
    portENTER_CRITICAL(&s_events_lock);
    s_events.received = true;
    s_events.received_from = message->src;
    portEXIT_CRITICAL(&s_events_lock);
}

static void on_test_result(const espnow_mesh_result_t *result, void *ctx)
{
    (void)ctx;
    portENTER_CRITICAL(&s_events_lock);
    s_events.finished = true;
    s_events.result = *result;
    portEXIT_CRITICAL(&s_events_lock);
}

/* ---- shell task ---- */

static cyd_mesh_uplink_t view_uplink(uplink_state_t state)
{
    switch (state) {
    case UPLINK_STATE_NOT_CONFIGURED: return CYD_MESH_UPLINK_NOT_CONFIGURED;
    case UPLINK_STATE_NO_MODEM: return CYD_MESH_UPLINK_NO_MODEM;
    case UPLINK_STATE_CONNECTING: return CYD_MESH_UPLINK_CONNECTING;
    case UPLINK_STATE_WRONG_PASSWORD: return CYD_MESH_UPLINK_WRONG_PASSWORD;
    case UPLINK_STATE_AP_NOT_FOUND: return CYD_MESH_UPLINK_AP_NOT_FOUND;
    case UPLINK_STATE_JOIN_FAILED: return CYD_MESH_UPLINK_FAILED;
    case UPLINK_STATE_CONNECTED: return CYD_MESH_UPLINK_CONNECTED;
    default: return CYD_MESH_UPLINK_NONE;
    }
}

static esp_err_t show(void)
{
    espnow_mesh_status_t status;
    cyd_mesh_view_model_t model = { 0 };

    espnow_mesh_get_status(&status);
    size_t total = espnow_mesh_get_nodes(s_nodes, ESPNOW_MESH_NODES_MAX);
    s_page_count = total == 0 ? 1 : (total + CYD_MESH_VIEW_NODES_PER_PAGE - 1U) / CYD_MESH_VIEW_NODES_PER_PAGE;
    if (s_page >= s_page_count) {
        s_page = s_page_count - 1U;
    }
    if (s_notice != CYD_MESH_NOTICE_NONE && now_ms() >= s_notice_until_ms) {
        s_notice = CYD_MESH_NOTICE_NONE;
    }

    model.running = status.start_error == ESP_OK;
    model.passphrase_missing = status.start_error == ESP_ERR_NOT_FOUND;
    model.error = esp_err_to_name(status.start_error);
    node_name(&status.self, model.self);
    model.gateway = status.gateway;
    model.channel = status.channel;
    model.total = total;
    model.page_index = s_page;
    model.page_count = s_page_count;
    model.notice = s_notice;
    memcpy(model.notice_node, s_notice_node, sizeof(model.notice_node));
    for (size_t i = 0; i < total; ++i) {
        model.online_count += s_nodes[i].online ? 1U : 0U;
    }
    size_t first = s_page * CYD_MESH_VIEW_NODES_PER_PAGE;
    for (; model.count < CYD_MESH_VIEW_NODES_PER_PAGE && first + model.count < total; ++model.count) {
        const espnow_mesh_node_info_t *node = &s_nodes[first + model.count];
        cyd_mesh_view_node_t *row = &model.nodes[model.count];
        s_page_nodes[model.count] = node->addr;
        node_name(&node->addr, row->name);
        row->gateway = node->gateway;
        row->online = node->online;
        row->direct = node->direct;
        row->rssi = node->rssi;
        row->hops = node->hops;
        row->age_s = node->age_ms / 1000U;
    }

    uplink_status_t uplink;
    uplink_get_status(&uplink);
    model.uplink = view_uplink(uplink.state);
    model.uplink_rssi = uplink.rssi;

    s_refresh_at_ms = now_ms() + REFRESH_MS;
    cyd_mesh_view_build(cyd_ui_screen_borrow(&s_screen_owner), &model);
    return cyd_ui_submit(cyd_ui_screen_of(&s_screen_owner));
}

static bool take_events(void)
{
    portENTER_CRITICAL(&s_events_lock);
    mesh_events_t events = s_events;
    s_events = (mesh_events_t){ 0 };
    portEXIT_CRITICAL(&s_events_lock);

    if (events.received) {
        set_notice(CYD_MESH_NOTICE_RECEIVED, &events.received_from);
    }
    if (events.finished && s_test_id != 0 && events.result.id == s_test_id) {
        s_test_id = 0;
        set_notice(events.result.acked ? CYD_MESH_NOTICE_ACKED : CYD_MESH_NOTICE_NO_ANSWER, &s_test_dst);
    }
    return events.received || events.finished;
}

static void send_test(espnow_mesh_addr_t dst, bool to_all)
{
    if (s_test_id != 0) {
        set_notice(CYD_MESH_NOTICE_BUSY, NULL);
        return;
    }
    s_test_dst = dst;
    if (espnow_mesh_send(dst, ESPNOW_MESH_PORT_TEST, NULL, 0, ESPNOW_MESH_SEND_RELIABLE, &s_test_id) != ESP_OK) {
        set_notice(CYD_MESH_NOTICE_BUSY, NULL);
    } else if (to_all) {
        set_notice(CYD_MESH_NOTICE_SENT_ALL, NULL);
    } else {
        set_notice(CYD_MESH_NOTICE_SENDING, &dst);
        s_notice_until_ms = INT64_MAX; /* until the result, which always comes */
    }
}

static void change_role(void)
{
    if (s_notice != CYD_MESH_NOTICE_CONFIRM_ROLE || now_ms() >= s_notice_until_ms) {
        set_notice(CYD_MESH_NOTICE_CONFIRM_ROLE, NULL);
        return;
    }
    espnow_mesh_status_t status;
    espnow_mesh_get_status(&status);
    esp_err_t err = espnow_mesh_set_gateway(!status.gateway);
    set_notice(err == ESP_OK ? CYD_MESH_NOTICE_NONE : CYD_MESH_NOTICE_ROLE_FAILED, NULL);
}

static bool touch_action(const cyd_input_event_t *event, uint16_t *action_id)
{
    const cyd_display_screen_t *screen = cyd_ui_screen_of(&s_screen_owner);
    uint16_t released = 0;
    if (event->type != CYD_INPUT_EVENT_TOUCH) {
        return false;
    }
    if (event->data.touch.action == CYD_INPUT_TOUCH_ACTION_PRESS) {
        s_touch_pending = cyd_display_screen_hit_test(screen, event->data.touch.x, event->data.touch.y,
                                                      &s_touch_action);
        return false;
    }
    if (event->data.touch.action != CYD_INPUT_TOUCH_ACTION_RELEASE || !s_touch_pending) {
        return false;
    }
    s_touch_pending = false;
    *action_id = s_touch_action;
    return cyd_display_screen_hit_test(screen, event->data.touch.x, event->data.touch.y, &released) &&
           released == s_touch_action;
}

static esp_err_t mesh_app_enter(void *ctx, const app_shell_app_t *from_app)
{
    (void)ctx;
    if (from_app != NULL) {
        s_return_app = from_app;
    }
    s_touch_pending = false;
    if (s_notice == CYD_MESH_NOTICE_CONFIRM_ROLE) {
        s_notice = CYD_MESH_NOTICE_NONE;
    }
    (void)take_events(); /* a test received while another app was in front shows now */
    return show();
}

static esp_err_t mesh_app_step(void *ctx)
{
    cyd_input_event_t event = { 0 };
    uint16_t action = 0;
    (void)ctx;

    bool got_event = cyd_input_read_event(&event, pdMS_TO_TICKS(INPUT_POLL_MS)) == ESP_OK;
    if (!got_event || !touch_action(&event, &action)) {
        bool changed = take_events();
        /* Not while a finger is down: the rows under it must not move. */
        if (!s_touch_pending && (changed || now_ms() >= s_refresh_at_ms)) {
            return show();
        }
        return ESP_OK;
    }

    if (action == CYD_MESH_ACTION_BACK) {
        return app_shell_return_to(s_return_app);
    }
    if (action == CYD_MESH_ACTION_PREV && s_page > 0) {
        s_page--;
    } else if (action == CYD_MESH_ACTION_NEXT && s_page + 1U < s_page_count) {
        s_page++;
    } else if (action == CYD_MESH_ACTION_ROLE) {
        change_role();
    } else if (action == CYD_MESH_ACTION_TEST_ALL) {
        send_test(ESPNOW_MESH_ADDR_ALL, true);
    } else if (action >= CYD_MESH_ACTION_NODE_BASE &&
               action < CYD_MESH_ACTION_NODE_BASE + CYD_MESH_VIEW_NODES_PER_PAGE) {
        send_test(s_page_nodes[action - CYD_MESH_ACTION_NODE_BASE], false);
    }
    return show();
}

static const app_shell_app_t s_mesh_shell_app = {
    .id = "mesh",
    .enter = mesh_app_enter,
    .step = mesh_app_step,
};

const app_shell_app_t *cyd_mesh_app_get_app(void)
{
    return &s_mesh_shell_app;
}

esp_err_t cyd_mesh_app_register(void)
{
    static const app_registry_entry_t entry = {
        .id = "mesh",
        .title = "メッシュ",
        .app = &s_mesh_shell_app,
    };
    static const espnow_mesh_handler_t handler = {
        .on_message = on_test_message,
        .on_result = on_test_result,
    };
    ESP_RETURN_ON_ERROR(espnow_mesh_register_handler(ESPNOW_MESH_PORT_TEST, &handler), TAG,
                        "register test port failed");
    return app_registry_register(&entry);
}
