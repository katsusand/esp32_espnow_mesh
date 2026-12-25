/* The mesh screen: every notice and list state, measured with the real fonts. */
#include <stdio.h>
#include <string.h>
#include "cyd_mesh_view.h"
#include "ui_test_support.h"

static cyd_display_screen_t s_screen;

static const cyd_display_widget_t *find_action(uint16_t action_id)
{
    for (size_t i = 0; i < s_screen.widget_count; ++i) {
        if (s_screen.widgets[i].type == CYD_DISPLAY_WIDGET_BUTTON && s_screen.widgets[i].action_id == action_id) {
            return &s_screen.widgets[i];
        }
    }
    return NULL;
}

int main(void)
{
    /* -99 dBm is below what the radio can receive. "D" is the widest hexadecimal digit in this proportional face. */
    cyd_mesh_view_model_t m = {
        .running = true, .self = "DDDDDD", .gateway = true, .channel = 13, .online_count = 49, .total = 64,
        .nodes = {
            { "DDDDDD", true, true, true, -99, 1, 59 },
            { "DDDDDD", true, true, false, 0, 15, 3599 },
            { "DDDDDD", true, false, false, 0, 3, 99 * 3600 },
            { "DDDDDD", false, false, false, 0, 3, 49U * 86400U },
        },
        .count = 4, .page_index = 1, .page_count = 16, .notice_node = "DDDDDD",
    };
    char name[32];

    ui_test_set_all_text_immutable(false);
    for (int notice = CYD_MESH_NOTICE_NONE; notice <= CYD_MESH_NOTICE_RECEIVED; ++notice) {
        m.notice = (cyd_mesh_notice_t)notice;
        snprintf(name, sizeof(name), "full page, notice %d", notice);
        cyd_mesh_view_build(&s_screen, &m);
        ui_test_check_screen(name, &s_screen);
        for (size_t i = 0; i < s_screen.widget_count; ++i) {
            /* The screen keeps 40 bytes; 39 or more may be a cut character. */
            if (strlen(s_screen.widgets[i].text) >= CYD_DISPLAY_TEXT_MAX_LEN - 1 &&
                strcmp(s_screen.widgets[i].text, "DDDDDD から応答がありません") != 0) {
                ui_test_check(false, s_screen.widgets[i].text);
            }
        }
    }
    m.notice = CYD_MESH_NOTICE_NONE;
    m.uplink_rssi = -99;
    for (int uplink = CYD_MESH_UPLINK_NOT_CONFIGURED; uplink <= CYD_MESH_UPLINK_CONNECTED; ++uplink) {
        m.uplink = (cyd_mesh_uplink_t)uplink;
        snprintf(name, sizeof(name), "modem state %d", uplink);
        cyd_mesh_view_build(&s_screen, &m);
        ui_test_check_screen(name, &s_screen);
    }
    ui_test_check(find_action(CYD_MESH_ACTION_NODE_BASE + 3) != NULL && find_action(CYD_MESH_ACTION_PREV)->enabled &&
                      find_action(CYD_MESH_ACTION_NEXT)->enabled,
                  "every row can be tapped and a middle page goes both ways");

    m = (cyd_mesh_view_model_t){ .running = true, .self = "DDDDDD", .channel = 1, .page_count = 1 };
    cyd_mesh_view_build(&s_screen, &m);
    ui_test_check_screen("alone", &s_screen);
    ui_test_check(!find_action(CYD_MESH_ACTION_TEST_ALL)->enabled, "nobody to send a test to");

    m = (cyd_mesh_view_model_t){ .passphrase_missing = true };
    cyd_mesh_view_build(&s_screen, &m);
    ui_test_check_screen("no passphrase", &s_screen);
    m = (cyd_mesh_view_model_t){ .error = "ESP_ERR_NVS_NOT_ENOUGH_SPACE" };
    cyd_mesh_view_build(&s_screen, &m);
    ui_test_check_screen("start error", &s_screen);
    return ui_test_finish();
}
