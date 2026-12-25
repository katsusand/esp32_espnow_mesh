/*
 * The mesh screen (cyd_mesh_view.c).
 */
#include "cyd_mesh_view.h"
#include "sim_catalog.h"

static cyd_mesh_view_model_t sample(void)
{
    return (cyd_mesh_view_model_t){
        .running = true, .self = "A1B2C3", .channel = 1, .online_count = 13, .total = 14,
        .nodes = {
            { "3F0C18", true, true, true, -52, 1, 4 },
            { "7E21A0", false, true, true, -78, 1, 37 },
            { "9C44D2", false, true, false, 0, 3, 12 },
            { "B80E5F", false, false, false, 0, 2, 1260 },
        },
        .count = 4, .page_count = 4, .notice_node = "9C44D2",
    };
}

static void build_list(cyd_display_screen_t *screen, unsigned frame)
{
    cyd_mesh_view_model_t m = sample();
    (void)frame;
    cyd_mesh_view_build(screen, &m);
}

static void build_acked(cyd_display_screen_t *screen, unsigned frame)
{
    cyd_mesh_view_model_t m = sample();
    (void)frame;
    m.gateway = true;
    m.nodes[0].gateway = false;
    m.notice = CYD_MESH_NOTICE_ACKED;
    cyd_mesh_view_build(screen, &m);
}

static void build_uplink(cyd_display_screen_t *screen, unsigned frame)
{
    cyd_mesh_view_model_t m = sample();
    (void)frame;
    m.gateway = true;
    m.nodes[0].gateway = false;
    m.uplink = CYD_MESH_UPLINK_CONNECTED;
    m.uplink_rssi = -58;
    cyd_mesh_view_build(screen, &m);
}

static void build_no_modem(cyd_display_screen_t *screen, unsigned frame)
{
    cyd_mesh_view_model_t m = sample();
    (void)frame;
    m.gateway = true;
    m.nodes[0].gateway = false;
    m.uplink = CYD_MESH_UPLINK_NO_MODEM;
    cyd_mesh_view_build(screen, &m);
}

static void build_alone(cyd_display_screen_t *screen, unsigned frame)
{
    const cyd_mesh_view_model_t m = { .running = true, .self = "A1B2C3", .channel = 1, .page_count = 1 };
    (void)frame;
    cyd_mesh_view_build(screen, &m);
}

static void build_stopped(cyd_display_screen_t *screen, unsigned frame)
{
    const cyd_mesh_view_model_t m = { .passphrase_missing = true };
    (void)frame;
    cyd_mesh_view_build(screen, &m);
}

static const cyd_sim_scene_t k_scenes[] = {
    { "mesh_list", "メッシュ: 一覧", NULL, build_list },
    { "mesh_acked", "メッシュ: 親機、テスト送信が届いた", NULL, build_acked },
    { "mesh_uplink", "メッシュ: 親機、モデムが Wi-Fi に接続", NULL, build_uplink },
    { "mesh_no_modem", "メッシュ: 親機、モデムなし", NULL, build_no_modem },
    { "mesh_alone", "メッシュ: ほかの端末がまだいない", NULL, build_alone },
    { "mesh_stopped", "メッシュ: パスフレーズなし", NULL, build_stopped },
};

CYD_SIM_REGISTER_SCENES(mesh, CYD_SIM_ORDER_COMMON + 5, k_scenes);
