#ifndef CYD_MESH_VIEW_H
#define CYD_MESH_VIEW_H

/*
 * The mesh screen, built from a model only (see "Writing Simulator-Friendly
 * Apps" in docs/cyd_sim.md). It names no mesh type, so the simulator builds it
 * without the mesh.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cyd_display.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CYD_MESH_ACTION_BACK 0x2600
#define CYD_MESH_ACTION_PREV 0x2601
#define CYD_MESH_ACTION_NEXT 0x2602
#define CYD_MESH_ACTION_ROLE 0x2603
#define CYD_MESH_ACTION_TEST_ALL 0x2604
/* + index on the current page */
#define CYD_MESH_ACTION_NODE_BASE 0x2610

#define CYD_MESH_VIEW_NODES_PER_PAGE 4

/* The line under this unit's own: the last thing that happened. */
typedef enum {
    CYD_MESH_NOTICE_NONE = 0,
    CYD_MESH_NOTICE_CONFIRM_ROLE, /* a second tap changes the role */
    CYD_MESH_NOTICE_ROLE_FAILED,
    CYD_MESH_NOTICE_SENDING,
    CYD_MESH_NOTICE_SENT_ALL,
    CYD_MESH_NOTICE_ACKED,
    CYD_MESH_NOTICE_NO_ANSWER,
    CYD_MESH_NOTICE_BUSY,
    CYD_MESH_NOTICE_RECEIVED,
} cyd_mesh_notice_t;

/* The gateway's Wi-Fi modem, shown while there is no notice. */
typedef enum {
    CYD_MESH_UPLINK_NONE = 0,
    CYD_MESH_UPLINK_NOT_CONFIGURED,
    CYD_MESH_UPLINK_NO_MODEM,
    CYD_MESH_UPLINK_CONNECTING,
    CYD_MESH_UPLINK_WRONG_PASSWORD,
    CYD_MESH_UPLINK_AP_NOT_FOUND,
    CYD_MESH_UPLINK_FAILED,
    CYD_MESH_UPLINK_CONNECTED,
} cyd_mesh_uplink_t;

typedef struct {
    char name[8]; /* last three bytes of the MAC address, "A1B2C3" */
    bool gateway;
    bool online;
    bool direct;
    int8_t rssi;
    uint8_t hops;
    uint32_t age_s;
} cyd_mesh_view_node_t;

typedef struct {
    bool running;
    bool passphrase_missing; /* why it is not running */
    const char *error;       /* otherwise, the error's name */
    char self[8];
    bool gateway;
    uint8_t channel;
    size_t online_count;
    size_t total;            /* known units, this one not counted */
    cyd_mesh_view_node_t nodes[CYD_MESH_VIEW_NODES_PER_PAGE]; /* this page only */
    size_t count;
    size_t page_index;
    size_t page_count;
    cyd_mesh_notice_t notice;
    char notice_node[8];
    cyd_mesh_uplink_t uplink;
    int8_t uplink_rssi; /* 0: unknown */
} cyd_mesh_view_model_t;

void cyd_mesh_view_build(cyd_display_screen_t *screen, const cyd_mesh_view_model_t *model);

#ifdef __cplusplus
}
#endif

#endif
