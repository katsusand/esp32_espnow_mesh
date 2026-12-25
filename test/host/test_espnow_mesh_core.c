/*
 * The mesh protocol: single-node rules (replay, forgery, retries), and whole
 * meshes of up to 50 units in simulated air - lossy links, frames that collide
 * when two units in range transmit at once, hidden terminals included.
 *
 * The cipher here is a keyed checksum: it tells a right key from a wrong one,
 * which is all the protocol needs. The real AES-CCM lives in espnow_mesh.c.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "espnow_mesh_core.h"

static int s_failures;

static void check(bool ok, const char *what)
{
    printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
    s_failures += ok ? 0 : 1;
}

/* ---- hooks ---- */

static uint32_t s_rng = 1;

static uint32_t rng(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

static uint32_t hook_random(void *ctx)
{
    (void)ctx;
    return rng();
}

static uint64_t mix(uint64_t h, const uint8_t *p, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        h = (h ^ p[i]) * 0x100000001b3ULL;
    }
    return h ^ (h >> 29);
}

static bool hook_derive(void *ctx, const uint8_t *info, size_t len, uint8_t key[MESH_KEY_LEN])
{
    uint64_t h = mix((uint64_t)(uintptr_t)ctx + 7U, info, len);
    memcpy(key, &h, 8);
    h = mix(h, info, len);
    memcpy(&key[8], &h, 8);
    return true;
}

static void make_tag(const uint8_t *key, const uint8_t *nonce, const uint8_t *aad, size_t aad_len,
                     const uint8_t *cipher, size_t len, uint8_t *tag)
{
    uint64_t h = mix(mix(mix(mix(99, key, MESH_KEY_LEN), nonce, MESH_NONCE_LEN), aad, aad_len), cipher, len);
    memcpy(tag, &h, MESH_TAG_LEN);
}

static bool hook_seal(void *ctx, const uint8_t *key, const uint8_t *nonce, const uint8_t *aad, size_t aad_len,
                      const uint8_t *plain, size_t len, uint8_t *cipher, uint8_t *tag)
{
    (void)ctx;
    for (size_t i = 0; i < len; ++i) {
        cipher[i] = plain[i] ^ key[i % MESH_KEY_LEN];
    }
    make_tag(key, nonce, aad, aad_len, cipher, len, tag);
    return true;
}

static bool hook_open(void *ctx, const uint8_t *key, const uint8_t *nonce, const uint8_t *aad, size_t aad_len,
                      const uint8_t *cipher, size_t len, uint8_t *plain, const uint8_t *tag)
{
    uint8_t want[MESH_TAG_LEN];
    (void)ctx;
    make_tag(key, nonce, aad, aad_len, cipher, len, want);
    for (size_t i = 0; i < len; ++i) {
        plain[i] = cipher[i] ^ key[i % MESH_KEY_LEN];
    }
    return memcmp(want, tag, MESH_TAG_LEN) == 0;
}

/* `network` stands for the passphrase. */
static void start_core(mesh_core_t *core, uint8_t index, uint32_t boot, bool gateway, uintptr_t network, uint64_t now)
{
    const mesh_config_t config = {
        .self = { { 0x24, 0x6f, 0x28, 0, 0, index } },
        .network_id = 0x1234,
        .boot_count = boot,
        .boot_random = rng(),
        .gateway = gateway,
        .max_hops = 8,
        .hello_interval_ms = 60000,
    };
    const mesh_hooks_t hooks = { (void *)network, hook_random, hook_derive, hook_seal, hook_open };
    if (!mesh_core_init(core, &config, &hooks, now)) {
        abort();
    }
}

/* ---- one or two units ---- */

static mesh_core_t s_a, s_b;
static espnow_mesh_message_t s_msg;

/* The first DATA or ACK frame, skipping hellos. */
static size_t next_frame(mesh_core_t *core, uint64_t now, uint8_t *frame, int type)
{
    uint32_t wait;
    size_t len;
    while ((len = mesh_core_poll(core, now, frame, &wait)) > 0) {
        if ((frame[1] & 0x0f) == type) {
            return len;
        }
    }
    return 0;
}

static void test_single(void)
{
    uint8_t f[MESH_FRAME_MAX], g[MESH_FRAME_MAX], old[MESH_FRAME_MAX];
    espnow_mesh_result_t result;
    uint8_t big[ESPNOW_MESH_PAYLOAD_MAX + 1] = { 0 };
    uint32_t id = 0;
    uint64_t t = 1000;

    printf("two units\n");
    start_core(&s_a, 1, 5, false, 1, t);
    start_core(&s_b, 2, 9, true, 1, t);
    const espnow_mesh_addr_t a = s_a.config.self, b = s_b.config.self;

    check(mesh_core_send(&s_a, t, b, 1, big, sizeof(big), ESPNOW_MESH_SEND_ONCE, NULL) == ESP_ERR_INVALID_ARG &&
              mesh_core_send(&s_a, t, a, 1, "x", 1, ESPNOW_MESH_SEND_ONCE, NULL) == ESP_ERR_INVALID_ARG &&
              mesh_core_send(&s_b, t, ESPNOW_MESH_ADDR_GATEWAY, 1, "x", 1, ESPNOW_MESH_SEND_ONCE, NULL) ==
                  ESP_ERR_INVALID_ARG,
          "too long, to oneself, and gateway to gateway are refused");

    for (size_t i = 0; i < ESPNOW_MESH_PAYLOAD_MAX; ++i) {
        big[i] = (uint8_t)(i * 7U);
    }
    mesh_core_send(&s_a, t, ESPNOW_MESH_ADDR_GATEWAY, 3, big, ESPNOW_MESH_PAYLOAD_MAX, ESPNOW_MESH_SEND_RELIABLE, &id);
    size_t len = next_frame(&s_a, t, f, 2);
    memcpy(old, f, len);
    size_t old_len = len;
    check(len > 0 && len <= MESH_FRAME_MAX, "the longest payload fits an ESP-NOW frame");

    f[40] ^= 1;
    check(!mesh_core_receive(&s_b, t, &a, -50, f, len, &s_msg) && s_b.stats.rejected == 1, "a changed byte is rejected");
    f[40] ^= 1;
    f[12] ^= 1;
    check(!mesh_core_receive(&s_b, t, &a, -50, f, len, &s_msg) && s_b.stats.rejected == 2,
          "a changed destination is rejected");
    f[12] ^= 1;
    check(mesh_core_receive(&s_b, t, &a, -50, f, len, &s_msg) && s_msg.port == 3 && !s_msg.to_all && s_msg.hops == 1 &&
              s_msg.len == ESPNOW_MESH_PAYLOAD_MAX && memcmp(s_msg.payload, big, s_msg.len) == 0,
          "after the forgeries the real frame is delivered intact");
    check(!mesh_core_receive(&s_b, t, &a, -50, f, len, &s_msg) && s_b.stats.duplicates == 1,
          "the same frame again is a duplicate");

    check(next_frame(&s_b, t, g, 3) > 0, "the receiver acknowledges"); /* and this ACK is lost */
    t += 2000;
    len = next_frame(&s_a, t, f, 2);
    check(len > 0 && !mesh_core_receive(&s_b, t, &a, -50, f, len, &s_msg), "a retry is not delivered twice");
    len = next_frame(&s_b, t, g, 3);
    check(len > 0, "but is acknowledged again");
    mesh_core_receive(&s_a, t, &b, -40, g, len, &s_msg);
    check(mesh_core_take_result(&s_a, &result) && result.acked && result.id == id && result.port == 3 &&
              espnow_mesh_addr_equal(&result.by, &b) && !mesh_core_take_result(&s_a, &result),
          "the sender reports one success");

    mesh_core_send(&s_a, t, b, 3, NULL, 0, ESPNOW_MESH_SEND_RELIABLE, &id);
    int frames = 0;
    for (uint64_t end = t + 20000; t < end; t += 50) {
        frames += next_frame(&s_a, t, f, 2) > 0 ? 1 : 0;
    }
    check(mesh_core_take_result(&s_a, &result) && !result.acked && result.id == id && frames == 5,
          "without an answer: five attempts, then a failure");

    int accepted = 0;
    while (mesh_core_send(&s_a, t, b, 3, NULL, 0, ESPNOW_MESH_SEND_RELIABLE, NULL) == ESP_OK) {
        accepted++;
    }
    check(accepted == MESH_PENDING_MAX, "a full queue says so");

    /* Sender restarts. */
    start_core(&s_a, 1, 6, false, 1, t);
    mesh_core_send(&s_a, t, b, 3, "n", 1, ESPNOW_MESH_SEND_RELIABLE, &id);
    len = next_frame(&s_a, t, f, 2);
    check(mesh_core_receive(&s_b, t, &a, -50, f, len, &s_msg) && s_msg.payload[0] == 'n',
          "after a restart message ids start over and are delivered");
    check(!mesh_core_receive(&s_b, t, &a, -50, old, old_len, &s_msg), "a frame of the previous boot is refused");

    /* Sender's NVS erased: the boot count falls back. */
    start_core(&s_a, 1, 1, false, 1, t);
    mesh_core_send(&s_a, t, b, 3, "e", 1, ESPNOW_MESH_SEND_ONCE, NULL);
    len = next_frame(&s_a, t, f, 2);
    check(!mesh_core_receive(&s_b, t, &a, -50, f, len, &s_msg), "a lower boot count is refused at first");
    check(mesh_core_receive(&s_b, t + 11 * 60000, &a, -50, f, len, &s_msg), "and accepted after ten silent minutes");

    start_core(&s_a, 3, 1, false, 2, t);
    mesh_core_send(&s_a, t, b, 3, "e", 1, ESPNOW_MESH_SEND_ONCE, NULL);
    len = next_frame(&s_a, t, f, 2);
    check(!mesh_core_receive(&s_b, t, &s_a.config.self, -50, f, len, &s_msg), "another passphrase is rejected");

    /* Nothing arriving over the air may read or write out of bounds. */
    for (int i = 0; i < 200000; ++i) {
        size_t n = rng() % (MESH_FRAME_MAX + 1U);
        memcpy(f, old, n);
        for (int k = 0; k < 3 && n > 0; ++k) {
            f[rng() % n] = (uint8_t)rng();
        }
        (void)mesh_core_receive(&s_b, t, &a, -50, f, n, &s_msg);
    }
    check(true, "random damage does no harm");
}

/* ---- whole meshes ---- */

#define UNITS_MAX 50
#define AIR_MAX 64

typedef struct {
    int from;
    uint64_t start, end; /* us */
    size_t len;
    uint8_t frame[MESH_FRAME_MAX];
} air_t;

static mesh_core_t s_units[UNITS_MAX];
static bool s_up[UNITS_MAX];
static bool s_link[UNITS_MAX][UNITS_MAX];
static int s_count;
static int s_loss_percent;
static air_t s_air[AIR_MAX];
static air_t s_past[AIR_MAX]; /* what may have collided with a frame ending now */
static size_t s_past_next;
static uint8_t s_waiting[UNITS_MAX][MESH_FRAME_MAX];
static size_t s_waiting_len[UNITS_MAX];
static uint64_t s_backoff[UNITS_MAX];
static uint64_t s_now_us;
static uint64_t s_airtime_us, s_collisions;
static int s_got[UNITS_MAX];

static bool overlaps(const air_t *x, const air_t *y)
{
    return y->len > 0 && !(x->from == y->from && x->start == y->start) && x->start < y->end && y->start < x->end;
}

static bool collided(const air_t *a, int at)
{
    for (int i = 0; i < AIR_MAX; ++i) {
        const air_t *others[] = { &s_air[i], &s_past[i] };
        for (int k = 0; k < 2; ++k) {
            const air_t *o = others[k];
            if (overlaps(a, o) && (o->from == at || s_link[o->from][at])) {
                return true;
            }
        }
    }
    return false;
}

static void finish(air_t *a)
{
    for (int i = 0; i < s_count; ++i) {
        if (!s_up[i] || !s_link[a->from][i]) {
            continue;
        }
        if (collided(a, i)) {
            s_collisions++;
            continue;
        }
        if ((int)(rng() % 100U) < s_loss_percent) {
            continue;
        }
        if (mesh_core_receive(&s_units[i], s_now_us / 1000U, &s_units[a->from].config.self, -60, a->frame, a->len,
                              &s_msg) &&
            s_msg.port == 1) {
            s_got[i]++;
        }
    }
    s_past[s_past_next] = *a;
    s_past_next = (s_past_next + 1U) % AIR_MAX;
    a->len = 0;
}

static void transmit(int unit)
{
    bool busy = false;
    int free_slot = -1;
    for (int k = 0; k < AIR_MAX; ++k) {
        if (s_air[k].len == 0) {
            free_slot = k;
        } else if (s_air[k].start < s_now_us && (s_air[k].from == unit || s_link[s_air[k].from][unit])) {
            busy = true;
        }
    }
    if (busy || free_slot < 0) {
        s_backoff[unit] = s_now_us + 100U + rng() % 16U * 50U;
        return;
    }
    /* 1 Mbps, long preamble, about 43 bytes of ESP-NOW and 802.11 framing */
    uint64_t us = 192U + (s_waiting_len[unit] + 43U) * 8U;
    air_t *a = &s_air[free_slot];
    a->from = unit;
    a->start = s_now_us;
    a->end = s_now_us + us;
    a->len = s_waiting_len[unit];
    memcpy(a->frame, s_waiting[unit], a->len);
    s_waiting_len[unit] = 0;
    s_airtime_us += us;
}

static void run(uint64_t ms)
{
    for (uint64_t end = s_now_us + ms * 1000U; s_now_us < end; s_now_us += 50) {
        for (int k = 0; k < AIR_MAX; ++k) {
            if (s_air[k].len > 0 && s_air[k].end <= s_now_us) {
                finish(&s_air[k]);
            }
        }
        for (int i = 0; i < s_count; ++i) {
            uint32_t wait;
            if (!s_up[i]) {
                continue;
            }
            /* The driver sends one frame at a time. */
            if (s_waiting_len[i] == 0 && s_now_us % 1000U == 0) {
                s_waiting_len[i] = mesh_core_poll(&s_units[i], s_now_us / 1000U, s_waiting[i], &wait);
                s_backoff[i] = s_now_us + rng() % 16U * 50U;
            }
            if (s_waiting_len[i] > 0 && s_backoff[i] <= s_now_us) {
                transmit(i);
            }
        }
    }
}

static void reset_mesh(int count, int loss)
{
    s_count = count;
    s_loss_percent = loss;
    s_now_us = 0;
    memset(s_link, 0, sizeof(s_link));
    memset(s_air, 0, sizeof(s_air));
    memset(s_past, 0, sizeof(s_past));
    memset(s_waiting_len, 0, sizeof(s_waiting_len));
    memset(s_got, 0, sizeof(s_got));
    s_airtime_us = s_collisions = 0;
    for (int i = 0; i < count; ++i) {
        s_up[i] = true;
        start_core(&s_units[i], (uint8_t)(i + 1), 1, i == 0, 1, 0);
    }
}

static void link_units(int a, int b)
{
    s_link[a][b] = s_link[b][a] = true;
}

static int online_seen_by(int unit)
{
    espnow_mesh_node_info_t nodes[ESPNOW_MESH_NODES_MAX];
    size_t n = mesh_core_get_nodes(&s_units[unit], s_now_us / 1000U, nodes, ESPNOW_MESH_NODES_MAX);
    int online = 0;
    for (size_t i = 0; i < n; ++i) {
        online += nodes[i].online ? 1 : 0;
    }
    return online;
}

/* Every unit but the gateway sends one reliable report, spread over `spread_ms`. */
static int collect(uint64_t spread_ms)
{
    int acked = 0;
    espnow_mesh_result_t r;
    for (int i = 1; i < s_count; ++i) {
        mesh_core_send(&s_units[i], s_now_us / 1000U, ESPNOW_MESH_ADDR_GATEWAY, 1, "0123456789012345678901234567890", 32,
                       ESPNOW_MESH_SEND_RELIABLE, NULL);
        run(spread_ms / (uint64_t)s_count);
    }
    run(13000);
    for (int i = 1; i < s_count; ++i) {
        while (mesh_core_take_result(&s_units[i], &r)) {
            acked += r.acked ? 1 : 0;
        }
    }
    return acked;
}

static int broadcast_from(int unit)
{
    int reached = 0;
    memset(s_got, 0, sizeof(s_got));
    mesh_core_send(&s_units[unit], s_now_us / 1000U, ESPNOW_MESH_ADDR_ALL, 1, "cmd", 3, ESPNOW_MESH_SEND_RELIABLE, NULL);
    run(3000);
    for (int i = 0; i < s_count; ++i) {
        reached += s_got[i] == 1 ? 1 : 0;
    }
    return reached;
}

static void report_air(const char *what)
{
    printf("       [%s] air %.1f%% of all time summed over the site, %llu collided receptions\n", what,
           100.0 * (double)s_airtime_us / (double)(s_now_us ? s_now_us : 1), (unsigned long long)s_collisions);
}

static void test_meshes(void)
{
    char what[96];

    printf("a chain of 8 units, 10%% loss per link\n");
    reset_mesh(8, 10);
    for (int i = 1; i < 8; ++i) {
        link_units(i - 1, i);
    }
    run(300000);
    check(online_seen_by(0) == 7 && online_seen_by(7) == 7, "both ends know every unit");
    int acked = 0;
    for (int i = 0; i < 30; ++i) {
        acked += collect(7000);
    }
    snprintf(what, sizeof(what), "reports confirmed by the gateway: %d of 210", acked);
    check(acked >= 208, what);
    report_air("chain");

    printf("50 units on a 10 x 5 grid, neighbours up to 2 cells away, 10%% loss\n");
    reset_mesh(50, 10);
    for (int a = 0; a < 50; ++a) {
        for (int b = 0; b < a; ++b) {
            int dx = a % 10 - b % 10, dy = a / 10 - b / 10;
            if (dx * dx + dy * dy <= 4) {
                link_units(a, b);
            }
        }
    }
    run(300000);
    snprintf(what, sizeof(what), "units the gateway sees online after 5 minutes: %d of 49", online_seen_by(0));
    check(online_seen_by(0) == 49, what);
    report_air("hellos only");
    acked = 0;
    for (int i = 0; i < 10; ++i) {
        acked += collect(10000);
    }
    snprintf(what, sizeof(what), "reports confirmed, all 49 within 10 s, 10 times: %d of 490", acked);
    check(acked >= 489, what);
    int total = 0;
    for (int i = 0; i < 20; ++i) {
        total += broadcast_from(0);
    }
    snprintf(what, sizeof(what), "commands to all, 20 times: %d of 980 received, none twice", total);
    check(total >= 975, what);
    acked = collect(0);
    printf("       all 49 at the same instant: %d confirmed\n", acked);
    check(acked >= 40, "a burst degrades but does not collapse");

    printf("the same grid loses units in the middle\n");
    s_up[23] = s_up[24] = s_up[25] = false;
    total = broadcast_from(0);
    snprintf(what, sizeof(what), "a command reaches %d of 46 at once, with nothing to repair", total);
    check(total >= 45, what);
    run(240000);
    check(online_seen_by(0) == 46, "and the lost units show as offline");

    printf("50 units all in range of each other, 5%% loss\n");
    reset_mesh(50, 5);
    for (int a = 0; a < 50; ++a) {
        for (int b = 0; b < a; ++b) {
            link_units(a, b);
        }
    }
    run(300000);
    check(online_seen_by(0) == 49, "every unit is online");
    report_air("hellos only");
    acked = collect(10000);
    snprintf(what, sizeof(what), "reports confirmed, all 49 within 10 s: %d", acked);
    check(acked == 49, what);

    printf("20 units in one room, one more reachable only through one of them\n");
    reset_mesh(21, 10);
    for (int a = 0; a < 20; ++a) {
        for (int b = 0; b < a; ++b) {
            link_units(a, b);
        }
    }
    link_units(10, 20);
    run(300000);
    check(online_seen_by(20) == 20, "the far unit keeps seeing the room");
    int far_got = 0;
    for (int i = 0; i < 50; ++i) {
        (void)broadcast_from(0);
        far_got += s_got[20] == 1 ? 1 : 0;
    }
    snprintf(what, sizeof(what), "commands that reach the far unit: %d of 50", far_got);
    check(far_got >= 48, what);
}

int main(void)
{
    test_single();
    test_meshes();
    printf("%s\n", s_failures == 0 ? "all passed" : "FAILED");
    return s_failures == 0 ? 0 : 1;
}
