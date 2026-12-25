#ifndef ESPNOW_MESH_H
#define ESPNOW_MESH_H

/*
 * A mesh of ESP-NOW nodes inside one site. See docs/espnow_mesh.md.
 *
 * Every node relays (controlled flooding), so there are no routes to build or
 * repair. Only built with APP_ESPNOW_MESH=1, which excludes Wi-Fi STA: the
 * mesh owns the radio and its channel for the whole uptime.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Application bytes in one message. Longer data must be split by the caller. */
#define ESPNOW_MESH_PAYLOAD_MAX 200
#define ESPNOW_MESH_ADDR_LEN 6
/* Nodes one unit can keep track of, itself not counted. */
#define ESPNOW_MESH_NODES_MAX 64
/* Ports 0-249 belong to applications; 250-255 are reserved for the platform. */
#define ESPNOW_MESH_PORT_TEST 250

typedef struct {
    uint8_t bytes[ESPNOW_MESH_ADDR_LEN]; /* the node's Wi-Fi STA MAC address */
} espnow_mesh_addr_t;

/* Every node, and any node whose role is gateway. */
#define ESPNOW_MESH_ADDR_ALL ((espnow_mesh_addr_t){ { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff } })
#define ESPNOW_MESH_ADDR_GATEWAY ((espnow_mesh_addr_t){ { 0, 0, 0, 0, 0, 0 } })

typedef enum {
    /* One transmission, no confirmation. For values the next one replaces. */
    ESPNOW_MESH_SEND_ONCE = 0,
    /*
     * To one node or the gateway: repeated until acknowledged, then on_result
     * says how it ended. To ADDR_ALL: sent three times and not acknowledged
     * (no on_result), because nobody knows who should have answered.
     */
    ESPNOW_MESH_SEND_RELIABLE,
} espnow_mesh_send_mode_t;

typedef struct {
    espnow_mesh_addr_t src;
    bool to_all;
    uint8_t port;
    uint8_t hops; /* 1 = heard directly */
    uint8_t len;
    uint8_t payload[ESPNOW_MESH_PAYLOAD_MAX];
} espnow_mesh_message_t;

typedef struct {
    uint32_t id; /* from espnow_mesh_send() */
    uint8_t port;
    bool acked;
    espnow_mesh_addr_t by; /* who acknowledged; valid when acked */
} espnow_mesh_result_t;

typedef struct {
    espnow_mesh_addr_t addr;
    bool gateway;
    bool online;       /* heard within the offline timeout */
    bool direct;       /* in radio range of this unit */
    int8_t rssi;       /* last value heard directly; valid when direct */
    uint8_t hops;      /* 1 = heard directly */
    uint8_t neighbors; /* nodes in radio range of that node */
    uint32_t age_ms;   /* since it was last heard */
    uint32_t uptime_s; /* as of its last hello */
} espnow_mesh_node_info_t;

typedef struct {
    uint32_t received;    /* new, authentic frames */
    uint32_t duplicates;
    uint32_t rejected;    /* our network id, but wrong key, malformed or replayed */
    uint32_t transmitted;
    uint32_t relayed;
    uint32_t suppressed;  /* relays skipped: enough neighbours had relayed already */
    uint32_t dropped;     /* a queue or the node table was full, or the driver refused */
} espnow_mesh_stats_t;

typedef struct {
    esp_err_t start_error; /* ESP_OK while running; ESP_ERR_INVALID_STATE before start */
    espnow_mesh_addr_t self;
    bool gateway;
    uint8_t channel;
    espnow_mesh_stats_t stats;
} espnow_mesh_status_t;

/*
 * Receiver of one port's messages.
 *
 * English contract: both callbacks run on the mesh task. They must not block
 * (hand the data to your own queue) but may call espnow_mesh_send(). A
 * RELIABLE message is delivered once per boot of the receiver; if the receiver
 * restarts between delivering and acknowledging, it is delivered again, so a
 * command must be safe to run twice.
 */
typedef struct {
    void (*on_message)(const espnow_mesh_message_t *message, void *ctx); /* may be NULL */
    void (*on_result)(const espnow_mesh_result_t *result, void *ctx);    /* may be NULL */
    void *ctx;
} espnow_mesh_handler_t;

/*
 * Brings up the radio and the mesh task. NVS must be ready.
 * ESP_ERR_NOT_FOUND: CONFIG_ESPNOW_MESH_PASSPHRASE is not set, or is shorter
 * than 16 characters.
 */
esp_err_t espnow_mesh_start(void);

/* One handler per port. Safe before and after start; replacing is refused. */
esp_err_t espnow_mesh_register_handler(uint8_t port, const espnow_mesh_handler_t *handler);

/*
 * Queues a message and returns at once. Safe from any task except an ISR.
 * `id` (may be NULL) receives the id on_result will carry, or 0 when there
 * will be no result.
 *
 * ESP_ERR_NO_MEM: too many messages in flight, try again later.
 * ESP_ERR_INVALID_ARG: the destination is this unit itself (a gateway sending
 * to ADDR_GATEWAY included), or the payload is too long.
 */
esp_err_t espnow_mesh_send(espnow_mesh_addr_t dst,
                           uint8_t port,
                           const void *payload,
                           size_t len,
                           espnow_mesh_send_mode_t mode,
                           uint32_t *id);

/* The role, kept in NVS. Normally one unit per site is the gateway. */
esp_err_t espnow_mesh_set_gateway(bool gateway);

void espnow_mesh_get_status(espnow_mesh_status_t *status);
/* Copies up to `capacity` nodes, gateways first, then by address. Returns how many. */
size_t espnow_mesh_get_nodes(espnow_mesh_node_info_t *nodes, size_t capacity);

bool espnow_mesh_addr_equal(const espnow_mesh_addr_t *a, const espnow_mesh_addr_t *b);

#ifdef __cplusplus
}
#endif

#endif
