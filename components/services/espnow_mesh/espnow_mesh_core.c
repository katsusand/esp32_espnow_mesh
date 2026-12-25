#include <string.h>
#include "espnow_mesh_core.h"

/*
 * Frame layout (little endian). Everything up to CIPHER is authenticated but
 * readable; TTL is the one byte relays change, so it is authenticated as 0.
 *
 *   0  magic            1  version << 4 | type     2  network id (2)
 *   4  ttl              5  flags << 4 | first ttl  6  origin (6)
 *   12 destination (6)  18 boot count (4)          22 boot random (4)
 *   26 counter (4)      30 ciphertext              +n tag (8)
 *
 * The nonce is the counter. The key is derived per origin and boot (boot
 * random included), so a nonce never repeats under one key even when an NVS
 * erase resets the boot count.
 */
#define MAGIC 0xe5
#define VERSION 1
enum { TYPE_HELLO = 1, TYPE_DATA = 2, TYPE_ACK = 3 };
#define FLAG_FORCED 0x1   /* a retry: no suppression, and each relay makes sure it moved on */
#define FLAG_WANT_ACK 0x2

#define OFF_TTL 4
#define OFF_FLAGS 5
#define OFF_SRC 6
#define OFF_DST 12
#define OFF_BOOT 18
#define OFF_COUNTER 26

#define HELLO_LEN 6
#define ACK_LEN 4

/* Relays wait a random time so that neighbours do not all answer at once, and
   give up when this many copies were already on the air. */
#define RELAY_DELAY_MIN_MS 4
#define RELAY_DELAY_SPAN_MS 56
#define RELAY_ENOUGH_COPIES 3
/* A unit in range of so few others may be reachable only through us. */
#define FRAGILE_NEIGHBORS 2
/* How long a forced relay listens for the next unit to pass the frame on
   before it transmits a second time. Longer than the longest relay delay. */
#define RELAY_AGAIN_MS 80

#define ACK_ATTEMPTS 5
#define ACK_WAIT_MS 700 /* times the attempt number: 0.7, 1.4, 2.1, ... */
#define ACK_WAIT_SPAN_MS 300
#define BROADCAST_ATTEMPTS 3
#define BROADCAST_GAP_MS 250

#define FIRST_HELLO_SPAN_MS 3000
/* Missing hellos before a node counts as offline: 3 lost in a row, plus slack. */
#define OFFLINE_HELLOS_X2 7
/*
 * A node silent for this long may come back with a lower boot count. Until
 * then a lower count is a replay; afterwards it is a unit whose NVS was erased.
 */
#define SESSION_FORGET_MS (10ULL * 60ULL * 1000ULL)

typedef struct {
    uint8_t type;
    uint8_t flags;
    uint8_t ttl;
    uint8_t first_ttl;
    espnow_mesh_addr_t src;
    espnow_mesh_addr_t dst;
    mesh_boot_t boot;
    uint32_t counter;
} mesh_header_t;

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool espnow_mesh_addr_equal(const espnow_mesh_addr_t *a, const espnow_mesh_addr_t *b)
{
    return memcmp(a->bytes, b->bytes, sizeof(a->bytes)) == 0;
}

static bool addr_is_all(const espnow_mesh_addr_t *addr)
{
    const espnow_mesh_addr_t all = ESPNOW_MESH_ADDR_ALL;
    return espnow_mesh_addr_equal(addr, &all);
}

static bool addr_is_gateway(const espnow_mesh_addr_t *addr)
{
    const espnow_mesh_addr_t gateway = ESPNOW_MESH_ADDR_GATEWAY;
    return espnow_mesh_addr_equal(addr, &gateway);
}

static uint32_t random_below(mesh_core_t *core, uint32_t span)
{
    return core->hooks.random(core->hooks.ctx) % span;
}

static uint64_t offline_ms(const mesh_core_t *core)
{
    return (uint64_t)core->config.hello_interval_ms * OFFLINE_HELLOS_X2 / 2U;
}

/* ---- window ---- */

static bool window_seen(const mesh_window_t *w, uint32_t value)
{
    if (!w->used || value > w->top) {
        return false;
    }
    uint32_t back = w->top - value;
    return back >= MESH_WINDOW_BITS || ((w->bits >> back) & 1U) != 0;
}

static void window_mark(mesh_window_t *w, uint32_t value)
{
    if (!w->used) {
        *w = (mesh_window_t){ .used = true, .top = value, .bits = 1 };
    } else if (value > w->top) {
        uint32_t shift = value - w->top;
        w->bits = shift >= MESH_WINDOW_BITS ? 0 : w->bits << shift;
        w->bits |= 1U;
        w->top = value;
    } else if (w->top - value < MESH_WINDOW_BITS) {
        w->bits |= 1ULL << (w->top - value);
    }
}

/* ---- frames ---- */

static bool derive_session_key(mesh_core_t *core, const espnow_mesh_addr_t *src, const mesh_boot_t *boot,
                               uint8_t key[MESH_KEY_LEN])
{
    uint8_t info[ESPNOW_MESH_ADDR_LEN + 8];
    memcpy(info, src->bytes, ESPNOW_MESH_ADDR_LEN);
    put_u32(&info[ESPNOW_MESH_ADDR_LEN], boot->count);
    put_u32(&info[ESPNOW_MESH_ADDR_LEN + 4], boot->random);
    return core->hooks.derive_key(core->hooks.ctx, info, sizeof(info), key);
}

static void make_nonce(uint32_t counter, uint8_t nonce[MESH_NONCE_LEN])
{
    memset(nonce, 0, MESH_NONCE_LEN);
    put_u32(nonce, counter);
}

static size_t build_frame(mesh_core_t *core, uint8_t type, uint8_t flags, const espnow_mesh_addr_t *dst,
                          const uint8_t *plain, size_t len, uint8_t out[MESH_FRAME_MAX])
{
    uint8_t nonce[MESH_NONCE_LEN];
    uint32_t counter = core->next_counter++;

    out[0] = MAGIC;
    out[1] = (uint8_t)(VERSION << 4 | type);
    out[2] = (uint8_t)core->config.network_id;
    out[3] = (uint8_t)(core->config.network_id >> 8);
    out[OFF_TTL] = 0;
    out[OFF_FLAGS] = (uint8_t)(flags << 4 | core->config.max_hops);
    memcpy(&out[OFF_SRC], core->config.self.bytes, ESPNOW_MESH_ADDR_LEN);
    memcpy(&out[OFF_DST], dst->bytes, ESPNOW_MESH_ADDR_LEN);
    put_u32(&out[OFF_BOOT], core->config.boot_count);
    put_u32(&out[OFF_BOOT + 4], core->config.boot_random);
    put_u32(&out[OFF_COUNTER], counter);
    make_nonce(counter, nonce);
    if (!core->hooks.seal(core->hooks.ctx, core->key, nonce, out, MESH_HEADER_LEN, plain, len,
                          &out[MESH_HEADER_LEN], &out[MESH_HEADER_LEN + len])) {
        core->stats.dropped++;
        return 0;
    }
    out[OFF_TTL] = core->config.max_hops;
    core->stats.transmitted++;
    return MESH_HEADER_LEN + len + MESH_TAG_LEN;
}

static bool parse_header(const uint8_t *f, size_t len, uint16_t network_id, mesh_header_t *h)
{
    if (len < MESH_HEADER_LEN + MESH_TAG_LEN || len > MESH_FRAME_MAX || f[0] != MAGIC || (f[1] >> 4) != VERSION ||
        f[2] != (uint8_t)network_id || f[3] != (uint8_t)(network_id >> 8)) {
        return false;
    }
    h->type = f[1] & 0x0f;
    h->ttl = f[OFF_TTL];
    h->flags = f[OFF_FLAGS] >> 4;
    h->first_ttl = f[OFF_FLAGS] & 0x0f;
    memcpy(h->src.bytes, &f[OFF_SRC], ESPNOW_MESH_ADDR_LEN);
    memcpy(h->dst.bytes, &f[OFF_DST], ESPNOW_MESH_ADDR_LEN);
    h->boot.count = get_u32(&f[OFF_BOOT]);
    h->boot.random = get_u32(&f[OFF_BOOT + 4]);
    h->counter = get_u32(&f[OFF_COUNTER]);
    return true;
}

/* ---- nodes ---- */

static mesh_node_t *find_node(mesh_core_t *core, const espnow_mesh_addr_t *addr)
{
    for (size_t i = 0; i < ESPNOW_MESH_NODES_MAX; ++i) {
        if (core->nodes[i].used && espnow_mesh_addr_equal(&core->nodes[i].addr, addr)) {
            return &core->nodes[i];
        }
    }
    return NULL;
}

/* A free slot, or the one silent for longest if it is offline. */
static mesh_node_t *claim_node(mesh_core_t *core, uint64_t now_ms)
{
    mesh_node_t *oldest = NULL;
    for (size_t i = 0; i < ESPNOW_MESH_NODES_MAX; ++i) {
        mesh_node_t *node = &core->nodes[i];
        if (!node->used) {
            return node;
        }
        if (oldest == NULL || node->last_ms < oldest->last_ms) {
            oldest = node;
        }
    }
    return now_ms - oldest->last_ms > offline_ms(core) ? oldest : NULL;
}

static bool node_is_direct(const mesh_core_t *core, const mesh_node_t *node, uint64_t now_ms)
{
    return node->direct_heard && now_ms - node->direct_ms <= offline_ms(core);
}

static uint8_t count_neighbors(const mesh_core_t *core, uint64_t now_ms)
{
    uint8_t count = 0;
    for (size_t i = 0; i < ESPNOW_MESH_NODES_MAX; ++i) {
        if (core->nodes[i].used && node_is_direct(core, &core->nodes[i], now_ms)) {
            count++;
        }
    }
    return count;
}

/* ---- queues ---- */

static mesh_outgoing_t *claim_outgoing(mesh_core_t *core)
{
    for (size_t i = 0; i < MESH_OUTBOX_MAX; ++i) {
        if (!core->outbox[i].used) {
            return &core->outbox[i];
        }
    }
    core->stats.dropped++;
    return NULL;
}

/*
 * Whether some direct neighbour hears almost nobody else. Suppression assumes
 * that whoever hears us also heard one of the other copies; for such a unit
 * that is false, and it would lose frames for as long as the site stays so.
 * The first hello after a boot counts too few neighbours, so it is not used.
 */
static bool has_fragile_neighbor(const mesh_core_t *core, uint64_t now_ms)
{
    for (size_t i = 0; i < ESPNOW_MESH_NODES_MAX; ++i) {
        const mesh_node_t *node = &core->nodes[i];
        if (node->used && node->neighbors <= FRAGILE_NEIGHBORS &&
            node->uptime_s >= core->config.hello_interval_ms / 2000U && node_is_direct(core, node, now_ms)) {
            return true;
        }
    }
    return false;
}

static void queue_relay(mesh_core_t *core, uint64_t now_ms, const mesh_header_t *h, const uint8_t *frame, size_t len)
{
    mesh_outgoing_t *out = claim_outgoing(core);
    if (out == NULL) {
        return;
    }
    out->used = true;
    out->relay = true;
    out->forced = (h->flags & FLAG_FORCED) != 0 || has_fragile_neighbor(core, now_ms);
    out->again = false;
    out->copies = 1;
    out->len = (uint8_t)len;
    out->due_ms = now_ms + RELAY_DELAY_MIN_MS + random_below(core, RELAY_DELAY_SPAN_MS);
    memcpy(out->frame, frame, len);
    out->frame[OFF_TTL] = (uint8_t)(h->ttl - 1U);
}

/* Another copy of a frame we already have: maybe our own relay is not needed. */
static void count_copy(mesh_core_t *core, const uint8_t *frame)
{
    for (size_t i = 0; i < MESH_OUTBOX_MAX; ++i) {
        mesh_outgoing_t *out = &core->outbox[i];
        /* Origin through counter names the frame. */
        if (out->used && out->relay &&
            memcmp(&out->frame[OFF_SRC], &frame[OFF_SRC], MESH_HEADER_LEN - OFF_SRC) == 0) {
            if (out->copies < UINT8_MAX) {
                out->copies++;
            }
            if (out->again) {
                /* A lower ttl than ours: somebody took it from us and passed it on. */
                out->used = frame[OFF_TTL] >= out->frame[OFF_TTL];
            } else if (!out->forced && out->copies >= RELAY_ENOUGH_COPIES) {
                out->used = false;
                core->stats.suppressed++;
            }
            return;
        }
    }
}

static void queue_ack(mesh_core_t *core, uint64_t now_ms, const mesh_header_t *h, uint32_t message_id)
{
    uint8_t plain[ACK_LEN];
    mesh_outgoing_t *out = claim_outgoing(core);
    if (out == NULL) {
        return;
    }
    put_u32(plain, message_id);
    size_t len = build_frame(core, TYPE_ACK, h->flags & FLAG_FORCED, &h->src, plain, sizeof(plain), out->frame);
    if (len == 0) {
        return;
    }
    out->used = true;
    out->relay = false;
    out->len = (uint8_t)len;
    out->due_ms = now_ms;
}

static void push_result(mesh_core_t *core, const mesh_pending_t *p, const espnow_mesh_addr_t *by)
{
    if (core->result_count == MESH_RESULTS_MAX) {
        core->stats.dropped++;
        return;
    }
    espnow_mesh_result_t *r = &core->results[core->result_count++];
    *r = (espnow_mesh_result_t){ .id = p->id, .port = p->port, .acked = by != NULL };
    if (by != NULL) {
        r->by = *by;
    }
}

static void handle_ack(mesh_core_t *core, const espnow_mesh_addr_t *from, uint32_t message_id)
{
    for (size_t i = 0; i < MESH_PENDING_MAX; ++i) {
        mesh_pending_t *p = &core->pending[i];
        if (p->used && p->reliable && p->id == message_id &&
            (addr_is_gateway(&p->dst) || espnow_mesh_addr_equal(&p->dst, from))) {
            push_result(core, p, from);
            p->used = false;
            return;
        }
    }
}

/* ---- API ---- */

bool mesh_core_init(mesh_core_t *core, const mesh_config_t *config, const mesh_hooks_t *hooks, uint64_t now_ms)
{
    if (config->max_hops == 0 || config->max_hops > MESH_HOPS_LIMIT || config->hello_interval_ms == 0) {
        return false;
    }
    memset(core, 0, sizeof(*core));
    core->config = *config;
    core->hooks = *hooks;
    core->next_counter = 1;
    core->next_message_id = 1;
    core->start_ms = now_ms;
    core->hello_due_ms = now_ms + random_below(core, FIRST_HELLO_SPAN_MS);
    mesh_boot_t boot = { config->boot_count, config->boot_random };
    return derive_session_key(core, &config->self, &boot, core->key);
}

bool mesh_core_receive(mesh_core_t *core, uint64_t now_ms, const espnow_mesh_addr_t *link_src, int8_t rssi,
                       const uint8_t *frame, size_t len, espnow_mesh_message_t *message)
{
    mesh_header_t h;
    if (!parse_header(frame, len, core->config.network_id, &h)) {
        return false; /* another network or another use of ESP-NOW: not an error */
    }
    if (h.ttl == 0 || h.ttl > h.first_ttl) {
        core->stats.rejected++;
        return false;
    }
    if (espnow_mesh_addr_equal(&h.src, &core->config.self)) {
        return false; /* our own frame, relayed back */
    }

    mesh_node_t *node = find_node(core, &h.src);
    bool same_session = node != NULL && node->boot.count == h.boot.count && node->boot.random == h.boot.random;
    if (same_session && window_seen(&node->frames, h.counter)) {
        core->stats.duplicates++;
        count_copy(core, frame);
        return false;
    }
    if (node != NULL && !same_session && h.boot.count <= node->boot.count &&
        now_ms - node->last_ms <= SESSION_FORGET_MS) {
        core->stats.rejected++; /* an earlier boot: a replay */
        return false;
    }

    /* Authenticate before anything is remembered or relayed, so a forged frame
       neither spreads nor makes the real one look like a duplicate. */
    uint8_t key[MESH_KEY_LEN];
    uint8_t nonce[MESH_NONCE_LEN];
    uint8_t header[MESH_HEADER_LEN];
    uint8_t plain[MESH_FRAME_MAX];
    size_t plain_len = len - MESH_HEADER_LEN - MESH_TAG_LEN;
    if (same_session) {
        memcpy(key, node->key, sizeof(key));
    } else if (!derive_session_key(core, &h.src, &h.boot, key)) {
        core->stats.dropped++;
        return false;
    }
    memcpy(header, frame, sizeof(header));
    header[OFF_TTL] = 0;
    make_nonce(h.counter, nonce);
    if (!core->hooks.open(core->hooks.ctx, key, nonce, header, sizeof(header), &frame[MESH_HEADER_LEN], plain_len,
                          plain, &frame[len - MESH_TAG_LEN])) {
        core->stats.rejected++;
        return false;
    }

    if (node == NULL) {
        node = claim_node(core, now_ms);
        if (node == NULL) {
            core->stats.dropped++;
            return false;
        }
        *node = (mesh_node_t){ .used = true, .addr = h.src };
    }
    if (!same_session) {
        node->boot = h.boot;
        memcpy(node->key, key, sizeof(key));
        node->frames = (mesh_window_t){ 0 };
        node->messages = (mesh_window_t){ 0 };
    }
    window_mark(&node->frames, h.counter);
    core->stats.received++;
    node->last_ms = now_ms;
    node->hops = (uint8_t)(h.first_ttl - h.ttl + 1U);

    mesh_node_t *neighbor = find_node(core, link_src);
    if (neighbor != NULL) {
        neighbor->direct_heard = true;
        neighbor->direct_ms = now_ms;
        neighbor->rssi = rssi;
    }

    const bool to_all = addr_is_all(&h.dst);
    const bool for_me = espnow_mesh_addr_equal(&h.dst, &core->config.self) ||
                        (addr_is_gateway(&h.dst) && core->config.gateway);
    if (!for_me && h.ttl > 1) {
        queue_relay(core, now_ms, &h, frame, len);
    }

    if (h.type == TYPE_HELLO && plain_len >= HELLO_LEN) {
        node->uptime_s = get_u32(plain);
        node->gateway = (plain[4] & 1U) != 0;
        node->neighbors = plain[5];
        return false;
    }
    if (h.type == TYPE_ACK && for_me && plain_len >= ACK_LEN) {
        handle_ack(core, &h.src, get_u32(plain));
        return false;
    }
    if (h.type != TYPE_DATA || (!for_me && !to_all) || plain_len < MESH_DATA_HEADER_LEN ||
        plain_len - MESH_DATA_HEADER_LEN > ESPNOW_MESH_PAYLOAD_MAX) {
        return false;
    }

    uint32_t id = get_u32(plain);
    if (for_me && (h.flags & FLAG_WANT_ACK) != 0) {
        queue_ack(core, now_ms, &h, id); /* also for a repeat: our last ACK was lost */
    }
    if (id != 0) {
        if (window_seen(&node->messages, id)) {
            return false;
        }
        window_mark(&node->messages, id);
    }
    message->src = h.src;
    message->to_all = to_all;
    message->port = plain[4];
    message->hops = node->hops;
    message->len = (uint8_t)(plain_len - MESH_DATA_HEADER_LEN);
    memcpy(message->payload, &plain[MESH_DATA_HEADER_LEN], message->len);
    return true;
}

esp_err_t mesh_core_send(mesh_core_t *core, uint64_t now_ms, espnow_mesh_addr_t dst, uint8_t port,
                         const void *payload, size_t len, espnow_mesh_send_mode_t mode, uint32_t *id)
{
    if (id != NULL) {
        *id = 0;
    }
    if (len > ESPNOW_MESH_PAYLOAD_MAX || (payload == NULL && len > 0) ||
        espnow_mesh_addr_equal(&dst, &core->config.self) || (addr_is_gateway(&dst) && core->config.gateway)) {
        return ESP_ERR_INVALID_ARG;
    }

    const bool numbered = mode == ESPNOW_MESH_SEND_RELIABLE;
    mesh_pending_t *slot = NULL;
    for (size_t i = 0; i < MESH_PENDING_MAX; ++i) {
        const mesh_pending_t *p = &core->pending[i];
        if (!p->used) {
            slot = slot != NULL ? slot : &core->pending[i];
        } else if (numbered && p->id != 0 && core->next_message_id - p->id >= MESH_WINDOW_BITS) {
            /* The receiver could no longer tell the old message from a repeat. */
            return ESP_ERR_NO_MEM;
        }
    }
    if (slot == NULL) {
        return ESP_ERR_NO_MEM;
    }

    const bool to_all = addr_is_all(&dst);
    *slot = (mesh_pending_t){
        .used = true,
        .reliable = numbered && !to_all,
        .port = port,
        .len = (uint8_t)len,
        .attempts_max = !numbered ? 1 : to_all ? BROADCAST_ATTEMPTS : ACK_ATTEMPTS,
        .dst = dst,
        .id = numbered ? core->next_message_id++ : 0,
        .due_ms = now_ms,
    };
    if (len > 0) {
        memcpy(slot->payload, payload, len);
    }
    if (id != NULL && slot->reliable) {
        *id = slot->id;
    }
    return ESP_OK;
}

static size_t poll_outbox(mesh_core_t *core, uint64_t now_ms, uint8_t frame[MESH_FRAME_MAX])
{
    mesh_outgoing_t *next = NULL;
    for (size_t i = 0; i < MESH_OUTBOX_MAX; ++i) {
        mesh_outgoing_t *out = &core->outbox[i];
        if (out->used && out->due_ms <= now_ms && (next == NULL || out->due_ms < next->due_ms)) {
            next = out;
        }
    }
    if (next == NULL) {
        return 0;
    }
    size_t len = next->len;
    memcpy(frame, next->frame, len);
    if (next->relay && next->forced && !next->again) {
        next->again = true;
        next->due_ms = now_ms + RELAY_AGAIN_MS + random_below(core, RELAY_DELAY_SPAN_MS);
    } else {
        next->used = false;
    }
    if (next->relay) {
        core->stats.relayed++;
    }
    return len;
}

static size_t poll_pending(mesh_core_t *core, uint64_t now_ms, uint8_t frame[MESH_FRAME_MAX])
{
    for (size_t i = 0; i < MESH_PENDING_MAX; ++i) {
        mesh_pending_t *p = &core->pending[i];
        if (!p->used || p->due_ms > now_ms) {
            continue;
        }
        if (p->attempt == p->attempts_max) {
            push_result(core, p, NULL); /* only a reliable one waits after its last attempt */
            p->used = false;
            continue;
        }

        uint8_t plain[MESH_DATA_HEADER_LEN + ESPNOW_MESH_PAYLOAD_MAX];
        uint8_t flags = (uint8_t)((p->attempt > 0 ? FLAG_FORCED : 0) | (p->reliable ? FLAG_WANT_ACK : 0));
        put_u32(plain, p->id);
        plain[4] = p->port;
        memcpy(&plain[MESH_DATA_HEADER_LEN], p->payload, p->len);
        p->attempt++;
        if (p->reliable) {
            p->due_ms = now_ms + (uint64_t)ACK_WAIT_MS * p->attempt + random_below(core, ACK_WAIT_SPAN_MS);
        } else if (p->attempt < p->attempts_max) {
            p->due_ms = now_ms + BROADCAST_GAP_MS + random_below(core, BROADCAST_GAP_MS);
        } else {
            p->used = false;
        }
        size_t len = build_frame(core, TYPE_DATA, flags, &p->dst, plain, MESH_DATA_HEADER_LEN + p->len, frame);
        if (len > 0) {
            return len;
        }
    }
    return 0;
}

static size_t poll_hello(mesh_core_t *core, uint64_t now_ms, uint8_t frame[MESH_FRAME_MAX])
{
    if (core->hello_due_ms > now_ms) {
        return 0;
    }
    /* +-1/8 so that units powered on together drift apart. */
    uint32_t interval = core->config.hello_interval_ms;
    core->hello_due_ms = now_ms + interval - interval / 8U + random_below(core, interval / 4U + 1U);

    const espnow_mesh_addr_t all = ESPNOW_MESH_ADDR_ALL;
    uint8_t plain[HELLO_LEN];
    put_u32(plain, (uint32_t)((now_ms - core->start_ms) / 1000U));
    plain[4] = core->config.gateway ? 1 : 0;
    plain[5] = count_neighbors(core, now_ms);
    return build_frame(core, TYPE_HELLO, 0, &all, plain, sizeof(plain), frame);
}

size_t mesh_core_poll(mesh_core_t *core, uint64_t now_ms, uint8_t frame[MESH_FRAME_MAX], uint32_t *wait_ms)
{
    size_t len = poll_outbox(core, now_ms, frame);
    if (len == 0) {
        len = poll_pending(core, now_ms, frame);
    }
    if (len == 0) {
        len = poll_hello(core, now_ms, frame);
    }

    uint64_t next = core->hello_due_ms;
    for (size_t i = 0; i < MESH_OUTBOX_MAX; ++i) {
        if (core->outbox[i].used && core->outbox[i].due_ms < next) {
            next = core->outbox[i].due_ms;
        }
    }
    for (size_t i = 0; i < MESH_PENDING_MAX; ++i) {
        if (core->pending[i].used && core->pending[i].due_ms < next) {
            next = core->pending[i].due_ms;
        }
    }
    *wait_ms = len > 0 || next <= now_ms ? 0 : (uint32_t)(next - now_ms);
    return len;
}

bool mesh_core_take_result(mesh_core_t *core, espnow_mesh_result_t *result)
{
    if (core->result_count == 0) {
        return false;
    }
    *result = core->results[0];
    core->result_count--;
    memmove(&core->results[0], &core->results[1], core->result_count * sizeof(core->results[0]));
    return true;
}

void mesh_core_set_gateway(mesh_core_t *core, uint64_t now_ms, bool gateway)
{
    if (core->config.gateway != gateway) {
        core->config.gateway = gateway;
        core->hello_due_ms = now_ms; /* tell the others now */
    }
}

static bool node_before(const espnow_mesh_node_info_t *a, const espnow_mesh_node_info_t *b)
{
    if (a->gateway != b->gateway) {
        return a->gateway;
    }
    return memcmp(a->addr.bytes, b->addr.bytes, ESPNOW_MESH_ADDR_LEN) < 0;
}

size_t mesh_core_get_nodes(const mesh_core_t *core, uint64_t now_ms, espnow_mesh_node_info_t *nodes, size_t capacity)
{
    size_t count = 0;
    for (size_t i = 0; i < ESPNOW_MESH_NODES_MAX; ++i) {
        const mesh_node_t *node = &core->nodes[i];
        if (!node->used) {
            continue;
        }
        uint64_t age = now_ms - node->last_ms;
        const espnow_mesh_node_info_t info = {
            .addr = node->addr,
            .gateway = node->gateway,
            .online = age <= offline_ms(core),
            .direct = node_is_direct(core, node, now_ms),
            .rssi = node->rssi,
            .hops = node->hops,
            .neighbors = node->neighbors,
            .age_ms = age > UINT32_MAX ? UINT32_MAX : (uint32_t)age,
            .uptime_s = node->uptime_s,
        };
        /* Insertion sort; what does not fit falls off the end. */
        size_t at = count;
        while (at > 0 && node_before(&info, &nodes[at - 1U])) {
            at--;
        }
        if (at >= capacity) {
            continue;
        }
        size_t tail = (count < capacity ? count : capacity - 1U) - at;
        memmove(&nodes[at + 1U], &nodes[at], tail * sizeof(nodes[0]));
        nodes[at] = info;
        count = count < capacity ? count + 1U : count;
    }
    return count;
}
