#ifndef ESPNOW_MESH_CORE_H
#define ESPNOW_MESH_CORE_H

/*
 * The mesh protocol without the SDK: frames in, frames out, time as an
 * argument. The driver, the lock and the crypto library live in espnow_mesh.c;
 * test/host/test_espnow_mesh_core.c runs dozens of these against each other.
 *
 * English contract: not thread-safe; the caller serialises. No function
 * blocks, allocates or calls back other than into the crypto and random hooks.
 */

#include "espnow_mesh.h"

#define MESH_FRAME_MAX 250
#define MESH_HEADER_LEN 30
#define MESH_TAG_LEN 8
#define MESH_DATA_HEADER_LEN 5
#define MESH_KEY_LEN 16
#define MESH_NONCE_LEN 13
#define MESH_HOPS_LIMIT 15

#define MESH_OUTBOX_MAX 16
#define MESH_PENDING_MAX 8
#define MESH_RESULTS_MAX 8
#define MESH_WINDOW_BITS 64

typedef struct {
    void *ctx;
    uint32_t (*random)(void *ctx);
    /* The key of one node's one boot, derived from the network key. */
    bool (*derive_key)(void *ctx, const uint8_t *info, size_t info_len, uint8_t key[MESH_KEY_LEN]);
    bool (*seal)(void *ctx, const uint8_t key[MESH_KEY_LEN], const uint8_t nonce[MESH_NONCE_LEN],
                 const uint8_t *aad, size_t aad_len, const uint8_t *plain, size_t len,
                 uint8_t *cipher, uint8_t tag[MESH_TAG_LEN]);
    /* False when the tag does not match. */
    bool (*open)(void *ctx, const uint8_t key[MESH_KEY_LEN], const uint8_t nonce[MESH_NONCE_LEN],
                 const uint8_t *aad, size_t aad_len, const uint8_t *cipher, size_t len,
                 uint8_t *plain, const uint8_t tag[MESH_TAG_LEN]);
} mesh_hooks_t;

typedef struct {
    espnow_mesh_addr_t self;
    uint16_t network_id;
    uint32_t boot_count; /* must grow with every boot: peers order sessions by it */
    uint32_t boot_random;
    bool gateway;
    uint8_t max_hops; /* 1..MESH_HOPS_LIMIT */
    uint32_t hello_interval_ms;
} mesh_config_t;

/* Which of the last MESH_WINDOW_BITS numbers were seen. */
typedef struct {
    bool used;
    uint32_t top;
    uint64_t bits;
} mesh_window_t;

typedef struct {
    uint32_t count;
    uint32_t random;
} mesh_boot_t;

typedef struct {
    bool used;
    bool gateway;
    bool direct_heard;
    int8_t rssi;
    uint8_t hops;
    uint8_t neighbors;
    espnow_mesh_addr_t addr;
    mesh_boot_t boot;
    uint8_t key[MESH_KEY_LEN];
    mesh_window_t frames;   /* by frame counter: relay each frame once, refuse replays */
    mesh_window_t messages; /* by message id: deliver once although retries are new frames */
    uint32_t uptime_s;
    uint64_t last_ms;
    uint64_t direct_ms;
} mesh_node_t;

typedef struct {
    bool used;
    bool relay;
    bool forced; /* never suppressed */
    bool again;  /* sent once, waiting to hear the next unit relay it */
    uint8_t copies;
    uint8_t len;
    uint64_t due_ms;
    uint8_t frame[MESH_FRAME_MAX];
} mesh_outgoing_t;

typedef struct {
    bool used;
    bool reliable;
    uint8_t port;
    uint8_t len;
    uint8_t attempt; /* transmissions so far */
    uint8_t attempts_max;
    espnow_mesh_addr_t dst;
    uint32_t id; /* 0 for SEND_ONCE */
    uint64_t due_ms;
    uint8_t payload[ESPNOW_MESH_PAYLOAD_MAX];
} mesh_pending_t;

typedef struct {
    mesh_config_t config;
    mesh_hooks_t hooks;
    uint8_t key[MESH_KEY_LEN];
    uint32_t next_counter;
    uint32_t next_message_id;
    uint64_t start_ms;
    uint64_t hello_due_ms;
    mesh_node_t nodes[ESPNOW_MESH_NODES_MAX];
    mesh_outgoing_t outbox[MESH_OUTBOX_MAX];
    mesh_pending_t pending[MESH_PENDING_MAX];
    espnow_mesh_result_t results[MESH_RESULTS_MAX];
    size_t result_count;
    espnow_mesh_stats_t stats;
} mesh_core_t;

bool mesh_core_init(mesh_core_t *core, const mesh_config_t *config, const mesh_hooks_t *hooks, uint64_t now_ms);

/*
 * One frame from the radio; `link_src` is the unit that transmitted it, not
 * necessarily its origin. True when `message` was filled for the application.
 */
bool mesh_core_receive(mesh_core_t *core, uint64_t now_ms, const espnow_mesh_addr_t *link_src, int8_t rssi,
                       const uint8_t *frame, size_t len, espnow_mesh_message_t *message);

esp_err_t mesh_core_send(mesh_core_t *core, uint64_t now_ms, espnow_mesh_addr_t dst, uint8_t port,
                         const void *payload, size_t len, espnow_mesh_send_mode_t mode, uint32_t *id);

/*
 * The next frame that is due, to be broadcast. Returns its length, or 0 when
 * nothing is due; then `wait_ms` says when to ask again. Call until it returns 0.
 */
size_t mesh_core_poll(mesh_core_t *core, uint64_t now_ms, uint8_t frame[MESH_FRAME_MAX], uint32_t *wait_ms);

bool mesh_core_take_result(mesh_core_t *core, espnow_mesh_result_t *result);
void mesh_core_set_gateway(mesh_core_t *core, uint64_t now_ms, bool gateway);
size_t mesh_core_get_nodes(const mesh_core_t *core, uint64_t now_ms, espnow_mesh_node_info_t *nodes, size_t capacity);

#endif
