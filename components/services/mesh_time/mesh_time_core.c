#include <string.h>
#include "mesh_time_core.h"

#define PAYLOAD_VERSION 1
/*
 * One transmission with its processing, and the wait before a relay. The wait is
 * random, 4-60 ms: about 32 on average in a chain, but where many units relay the
 * quickest one wins, about 10. In between, 7 hops are off by 0.1 s on average.
 */
#define HOP_US 3000
#define RELAY_WAIT_US 22000
#define PLAUSIBLE_FROM_US (1704067200LL * 1000000LL)  /* 2024-01-01 */
#define PLAUSIBLE_UNTIL_US (4102444800LL * 1000000LL) /* 2100-01-01 */

void mesh_time_core_init(mesh_time_core_t *core, const espnow_mesh_addr_t *self)
{
    *core = (mesh_time_core_t){ .self = *self };
}

static bool outranks(mesh_time_quality_t a_quality, const espnow_mesh_addr_t *a, mesh_time_quality_t b_quality,
                     const espnow_mesh_addr_t *b)
{
    return a_quality != b_quality ? a_quality > b_quality : memcmp(a->bytes, b->bytes, sizeof(a->bytes)) < 0;
}

/* Applies the passing of time. */
static void refresh(mesh_time_core_t *core, uint64_t now_ms)
{
    if (core->own == MESH_TIME_QUALITY_REFERENCE && now_ms - core->own_ms > MESH_TIME_REFERENCE_MS) {
        core->own = MESH_TIME_QUALITY_KEPT;
    }
    if (core->followed != MESH_TIME_QUALITY_NONE && now_ms - core->heard_ms > MESH_TIME_FOLLOW_MS) {
        core->followed = MESH_TIME_QUALITY_NONE;
    }
    if (core->followed != MESH_TIME_QUALITY_NONE &&
        !outranks(core->followed, &core->leader, core->own, &core->self)) {
        core->followed = MESH_TIME_QUALITY_NONE;
    }
}

bool mesh_time_core_report(mesh_time_core_t *core, uint64_t now_ms, mesh_time_quality_t quality)
{
    core->own = quality;
    core->own_ms = now_ms;
    refresh(core, now_ms);
    return core->followed == MESH_TIME_QUALITY_NONE;
}

bool mesh_time_core_heard(mesh_time_core_t *core, uint64_t now_ms, const espnow_mesh_addr_t *src,
                          mesh_time_quality_t quality)
{
    refresh(core, now_ms);
    bool same = core->followed != MESH_TIME_QUALITY_NONE && espnow_mesh_addr_equal(src, &core->leader);
    if (!outranks(quality, src, core->own, &core->self) ||
        (!same && core->followed != MESH_TIME_QUALITY_NONE &&
         !outranks(quality, src, core->followed, &core->leader))) {
        return false;
    }
    core->followed = quality;
    core->leader = *src;
    core->heard_ms = now_ms;
    return true;
}

mesh_time_quality_t mesh_time_core_speaks(mesh_time_core_t *core, uint64_t now_ms)
{
    refresh(core, now_ms);
    return core->followed == MESH_TIME_QUALITY_NONE ? core->own : MESH_TIME_QUALITY_NONE;
}

bool mesh_time_plausible(int64_t unix_us)
{
    return unix_us >= PLAUSIBLE_FROM_US && unix_us < PLAUSIBLE_UNTIL_US;
}

bool mesh_time_differs(int64_t a_us, int64_t b_us, uint32_t tolerance_ms)
{
    int64_t diff = a_us > b_us ? a_us - b_us : b_us - a_us;
    return diff > (int64_t)tolerance_ms * 1000;
}

void mesh_time_encode(mesh_time_quality_t quality, int64_t unix_us, uint8_t payload[MESH_TIME_PAYLOAD_LEN])
{
    payload[0] = PAYLOAD_VERSION;
    payload[1] = (uint8_t)quality;
    for (int i = 0; i < 8; ++i) {
        payload[2 + i] = (uint8_t)((uint64_t)unix_us >> (8 * i));
    }
}

bool mesh_time_decode(const uint8_t *payload, size_t len, uint8_t hops, mesh_time_quality_t *quality,
                      int64_t *unix_us)
{
    uint64_t value = 0;
    if (len != MESH_TIME_PAYLOAD_LEN || payload[0] != PAYLOAD_VERSION || payload[1] < MESH_TIME_QUALITY_KEPT ||
        payload[1] > MESH_TIME_QUALITY_REFERENCE) {
        return false;
    }
    for (int i = 0; i < 8; ++i) {
        value |= (uint64_t)payload[2 + i] << (8 * i);
    }
    if (!mesh_time_plausible((int64_t)value)) {
        return false;
    }
    *quality = (mesh_time_quality_t)payload[1];
    *unix_us = (int64_t)value + (int64_t)hops * HOP_US + (hops > 1 ? (int64_t)(hops - 1) * RELAY_WAIT_US : 0);
    return true;
}
