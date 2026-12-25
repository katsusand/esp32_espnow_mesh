#include <stdio.h>
#include "cyd_mesh_view.h"
#include "cyd_ui.h"

/*
 * Layout on the 8px grid:
 *
 *   0-3    [戻る]                          メッシュ
 *   4-6    この端末 A1B2C3 親機        12/14台 ch1
 *   7-9    what happened last
 *   10-25  four units, 32px each; a tap sends that unit a test
 *   26-29  [子機にする] [全台テスト]  [前へ] [次へ]
 */
#define VIEW_LIST_ROW 10
#define VIEW_NODE_ROWS 4
#define VIEW_CONTROL_ROW 26
#define VIEW_CONTROL_ROWS 4

/* False when this unit has no modem to speak of. */
static bool view_uplink(const cyd_mesh_view_model_t *m, char *text, size_t size, uint16_t *color)
{
    const char *fixed = NULL;
    *color = CYD_UI_THEME_DANGER_SOFT;
    switch (m->uplink) {
    case CYD_MESH_UPLINK_NOT_CONFIGURED: fixed = "Wi-Fi が未設定です"; break;
    case CYD_MESH_UPLINK_NO_MODEM: fixed = "モデムが見つかりません"; break;
    case CYD_MESH_UPLINK_WRONG_PASSWORD: fixed = "Wi-Fi: パスワードが違います"; break;
    case CYD_MESH_UPLINK_AP_NOT_FOUND: fixed = "Wi-Fi: 見つかりません"; break;
    case CYD_MESH_UPLINK_FAILED: fixed = "Wi-Fi: 接続に失敗しました"; break;
    case CYD_MESH_UPLINK_CONNECTING:
        fixed = "Wi-Fi に接続中…";
        *color = CYD_UI_THEME_INFO;
        break;
    case CYD_MESH_UPLINK_CONNECTED:
        *color = CYD_UI_THEME_SUCCESS_SOFT;
        if (m->uplink_rssi != 0) {
            snprintf(text, size, "Wi-Fi 接続中 %ddBm", (int)m->uplink_rssi);
            return true;
        }
        fixed = "Wi-Fi 接続中";
        break;
    default: return false;
    }
    snprintf(text, size, "%s", fixed);
    return true;
}

static void view_notice(cyd_display_screen_t *screen, const cyd_mesh_view_model_t *m)
{
    char text[CYD_DISPLAY_TEXT_MAX_LEN + 1];
    const char *format = NULL;
    uint16_t color = CYD_UI_THEME_SUBTEXT;

    switch (m->notice) {
    case CYD_MESH_NOTICE_CONFIRM_ROLE:
        format = "もう一度押すと切り替え";
        color = CYD_UI_THEME_WARNING;
        break;
    case CYD_MESH_NOTICE_ROLE_FAILED:
        format = "保存できませんでした";
        color = CYD_UI_THEME_DANGER_SOFT;
        break;
    case CYD_MESH_NOTICE_SENDING:
        format = "%s へ送信中…";
        color = CYD_UI_THEME_INFO;
        break;
    case CYD_MESH_NOTICE_SENT_ALL:
        format = "全台へ送信しました";
        color = CYD_UI_THEME_INFO;
        break;
    case CYD_MESH_NOTICE_ACKED:
        format = "%s に届きました";
        color = CYD_UI_THEME_SUCCESS_SOFT;
        break;
    case CYD_MESH_NOTICE_NO_ANSWER:
        format = "%s から応答がありません";
        color = CYD_UI_THEME_DANGER_SOFT;
        break;
    case CYD_MESH_NOTICE_BUSY:
        format = "少し待って押してください";
        color = CYD_UI_THEME_WARNING;
        break;
    case CYD_MESH_NOTICE_RECEIVED:
        format = "%s からテスト受信";
        color = CYD_UI_THEME_SUCCESS_SOFT;
        break;
    default:
        format = m->total > 0 ? "端末を押すとテスト送信" : "";
        break;
    }
    if (m->notice != CYD_MESH_NOTICE_NONE || !view_uplink(m, text, sizeof(text), &color)) {
        /* At most one %s, and only in the formats above. Keep each within
           CYD_DISPLAY_TEXT_MAX_LEN bytes, 13 Japanese characters: the rest is cut. */
        snprintf(text, sizeof(text), format, m->notice_node);
    }
    cyd_ui_add_label(screen, text, 1, 7, 38, 3, CYD_DISPLAY_ALIGN_LEFT, CYD_DISPLAY_FONT_BODY_BOLD, color);
}

static void view_node(cyd_display_screen_t *screen, const cyd_mesh_view_node_t *node, size_t index)
{
    char text[24];
    uint8_t row = (uint8_t)(VIEW_LIST_ROW + index * VIEW_NODE_ROWS);
    uint16_t name_color = node->online ? CYD_UI_THEME_TEXT : CYD_UI_THEME_SUBTEXT;

    /* The button is the hit area; the labels on top read like a list row. */
    cyd_ui_add_styled_button(screen, "", 0, row, CYD_DISPLAY_GRID_COLS, VIEW_NODE_ROWS, CYD_DISPLAY_FONT_BODY_BOLD,
                             CYD_UI_THEME_TEXT, CYD_UI_THEME_SURFACE, CYD_UI_THEME_LINE, 1,
                             (uint16_t)(CYD_MESH_ACTION_NODE_BASE + index), true);
    cyd_ui_add_label(screen, node->name, 1, row, 11, VIEW_NODE_ROWS, CYD_DISPLAY_ALIGN_LEFT,
                     CYD_DISPLAY_FONT_BODY_BOLD, name_color);
    if (node->gateway) {
        cyd_ui_add_label(screen, "親機", 11, row, 4, VIEW_NODE_ROWS, CYD_DISPLAY_ALIGN_LEFT,
                         CYD_DISPLAY_FONT_BODY_BOLD, CYD_UI_THEME_INFO);
    }
    if (!node->online) {
        cyd_ui_add_label(screen, "応答なし", 16, row, 14, VIEW_NODE_ROWS, CYD_DISPLAY_ALIGN_LEFT,
                         CYD_DISPLAY_FONT_BODY, CYD_UI_THEME_DANGER_SOFT);
    } else if (node->direct) {
        snprintf(text, sizeof(text), "直接 %ddBm", (int)node->rssi);
        cyd_ui_add_label(screen, text, 16, row, 14, VIEW_NODE_ROWS, CYD_DISPLAY_ALIGN_LEFT,
                         CYD_DISPLAY_FONT_BODY, CYD_UI_THEME_TEXT);
    } else {
        snprintf(text, sizeof(text), "中継 %u回", (unsigned)(node->hops > 0 ? node->hops - 1U : 0U));
        cyd_ui_add_label(screen, text, 16, row, 14, VIEW_NODE_ROWS, CYD_DISPLAY_ALIGN_LEFT,
                         CYD_DISPLAY_FONT_BODY, CYD_UI_THEME_TEXT);
    }
    if (node->age_s < 60U) {
        snprintf(text, sizeof(text), "%u秒前", (unsigned)node->age_s);
    } else if (node->age_s < 3600U) {
        snprintf(text, sizeof(text), "%u分前", (unsigned)(node->age_s / 60U));
    } else if (node->age_s < 100U * 3600U) {
        snprintf(text, sizeof(text), "%u時間前", (unsigned)(node->age_s / 3600U));
    } else {
        snprintf(text, sizeof(text), "%u日前", (unsigned)(node->age_s / 86400U));
    }
    cyd_ui_add_label(screen, text, 30, row, 9, VIEW_NODE_ROWS, CYD_DISPLAY_ALIGN_RIGHT, CYD_DISPLAY_FONT_BODY,
                     CYD_UI_THEME_SUBTEXT);
}

static void view_control(cyd_display_screen_t *screen, const char *text, uint8_t col, uint8_t cols,
                         uint16_t action_id, bool enabled)
{
    cyd_ui_add_styled_button(screen, text, col, VIEW_CONTROL_ROW, cols, VIEW_CONTROL_ROWS,
                             CYD_DISPLAY_FONT_BODY_BOLD, CYD_UI_THEME_PRIMARY_SOFT, CYD_UI_THEME_SURFACE,
                             CYD_UI_THEME_PRIMARY, CYD_UI_THEME_BORDER_PX, action_id, enabled);
}

void cyd_mesh_view_build(cyd_display_screen_t *screen, const cyd_mesh_view_model_t *m)
{
    char text[CYD_DISPLAY_TEXT_MAX_LEN + 1];
    if (screen == NULL || m == NULL) {
        return;
    }

    cyd_ui_screen_clear(screen);
    cyd_ui_add_panel(screen, 0, 0, CYD_DISPLAY_GRID_COLS, CYD_DISPLAY_GRID_ROWS, CYD_UI_THEME_BG, 0, 0, 0);
    cyd_ui_add_settings_title(screen, "メッシュ");
    cyd_ui_add_settings_back(screen, CYD_MESH_ACTION_BACK);

    if (!m->running) {
        cyd_ui_add_label(screen, "メッシュは動いていません", 1, 10, 38, 3, CYD_DISPLAY_ALIGN_CENTER,
                         CYD_DISPLAY_FONT_BODY_BOLD, CYD_UI_THEME_DANGER_SOFT);
        cyd_ui_add_label(screen, m->passphrase_missing ? "パスフレーズが未設定です" : m->error, 1, 14, 38, 3,
                         CYD_DISPLAY_ALIGN_CENTER, CYD_DISPLAY_FONT_BODY, CYD_UI_THEME_TEXT);
        return;
    }

    snprintf(text, sizeof(text), "この端末 %s %s", m->self, m->gateway ? "親機" : "子機");
    cyd_ui_add_label(screen, text, 1, 4, 24, 3, CYD_DISPLAY_ALIGN_LEFT, CYD_DISPLAY_FONT_BODY_BOLD, CYD_UI_THEME_TEXT);
    snprintf(text, sizeof(text), "%u/%u台 ch%u", (unsigned)m->online_count, (unsigned)m->total, (unsigned)m->channel);
    cyd_ui_add_label(screen, text, 24, 4, 15, 3, CYD_DISPLAY_ALIGN_RIGHT, CYD_DISPLAY_FONT_BODY, CYD_UI_THEME_SUBTEXT);
    view_notice(screen, m);

    if (m->total == 0) {
        cyd_ui_add_label(screen, "ほかの端末を待っています…", 1, 15, 38, 3, CYD_DISPLAY_ALIGN_CENTER,
                         CYD_DISPLAY_FONT_BODY, CYD_UI_THEME_SUBTEXT);
    }
    for (size_t i = 0; i < m->count && i < CYD_MESH_VIEW_NODES_PER_PAGE; ++i) {
        view_node(screen, &m->nodes[i], i);
    }

    view_control(screen, m->gateway ? "子機にする" : "親機にする", 0, 12, CYD_MESH_ACTION_ROLE, true);
    view_control(screen, "全台テスト", 13, 12, CYD_MESH_ACTION_TEST_ALL, m->total > 0);
    view_control(screen, "前へ", 26, 7, CYD_MESH_ACTION_PREV, m->page_index > 0);
    view_control(screen, "次へ", 33, 7, CYD_MESH_ACTION_NEXT, m->page_index + 1U < m->page_count);
}
