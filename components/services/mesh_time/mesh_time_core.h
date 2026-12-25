#ifndef MESH_TIME_CORE_H
#define MESH_TIME_CORE_H

/*
 * Who sets the clock, and what goes over the air. SDK-free; the caller
 * serialises. test/host/test_mesh_time_core.c.
 *
 * English invariant: sources are ordered by quality, then by lower address.
 * Every unit applies the same order, so units that hear each other settle on
 * one source, and the others stay silent.
 */

#include <stddef.h>
#include "mesh_time.h"

#define MESH_TIME_ANNOUNCE_MS 60000U
#define MESH_TIME_FOLLOW_MS (5U * MESH_TIME_ANNOUNCE_MS) /* silent for longer: the source is gone */
#define MESH_TIME_REFERENCE_MS (24ULL * 60ULL * 60ULL * 1000ULL)
/* Relay delays vary by about this much; a smaller difference is not the clock's. */
#define MESH_TIME_JITTER_MS 250U
#define MESH_TIME_PAYLOAD_LEN 10

typedef struct {
    espnow_mesh_addr_t self;
    mesh_time_quality_t own; /* as reported on this unit */
    uint64_t own_ms;
    mesh_time_quality_t followed; /* NONE: following nobody */
    espnow_mesh_addr_t leader;
    uint64_t heard_ms;
} mesh_time_core_t;

void mesh_time_core_init(mesh_time_core_t *core, const espnow_mesh_addr_t *self);
/* This unit's own source spoke. True when its time is the one to use. */
bool mesh_time_core_report(mesh_time_core_t *core, uint64_t now_ms, mesh_time_quality_t quality);
/* Another unit announced. True when its time is the one to use. */
bool mesh_time_core_heard(mesh_time_core_t *core, uint64_t now_ms, const espnow_mesh_addr_t *src,
                          mesh_time_quality_t quality);
/* What to announce the system clock as; NONE: stay silent. */
mesh_time_quality_t mesh_time_core_speaks(mesh_time_core_t *core, uint64_t now_ms);

bool mesh_time_plausible(int64_t unix_us);
bool mesh_time_differs(int64_t a_us, int64_t b_us, uint32_t tolerance_ms);
void mesh_time_encode(mesh_time_quality_t quality, int64_t unix_us, uint8_t payload[MESH_TIME_PAYLOAD_LEN]);
/* `unix_us` is the time now: the usual delay of `hops` hops is added. */
bool mesh_time_decode(const uint8_t *payload, size_t len, uint8_t hops, mesh_time_quality_t *quality,
                      int64_t *unix_us);

#endif
