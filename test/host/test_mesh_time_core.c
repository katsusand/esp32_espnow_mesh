/* The shared clock: which source is used, who speaks, and the message. */
#include <stdio.h>
#include <string.h>
#include "mesh_time_core.h"

static int s_failures;

static void check(bool ok, const char *what)
{
    printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
    s_failures += ok ? 0 : 1;
}

/* Lives in espnow_mesh_core.c, which this test does not need. */
bool espnow_mesh_addr_equal(const espnow_mesh_addr_t *a, const espnow_mesh_addr_t *b)
{
    return memcmp(a, b, sizeof(*a)) == 0;
}

#define NONE MESH_TIME_QUALITY_NONE
#define RTC MESH_TIME_QUALITY_KEPT
#define NTP MESH_TIME_QUALITY_REFERENCE
#define MINUTE 60000ULL
#define UNITS 4

static mesh_time_core_t s_units[UNITS]; /* unit 0 has the lowest address */
static bool s_up[UNITS];
static uint64_t s_now;

static espnow_mesh_addr_t addr(int unit)
{
    return (espnow_mesh_addr_t){ { 1, 2, 3, 4, 5, (uint8_t)(unit + 1) } };
}

static void reset(void)
{
    s_now = 1000;
    for (int i = 0; i < UNITS; ++i) {
        espnow_mesh_addr_t self = addr(i);
        mesh_time_core_init(&s_units[i], &self);
        s_up[i] = true;
    }
}

/* Everyone announces every minute. Returns who spoke in the last one, as bits. */
static unsigned minutes(int count)
{
    unsigned spoke = 0;
    for (; count > 0; --count) {
        spoke = 0;
        s_now += MINUTE;
        for (int i = 0; i < UNITS; ++i) {
            mesh_time_quality_t quality = s_up[i] ? mesh_time_core_speaks(&s_units[i], s_now) : NONE;
            espnow_mesh_addr_t src = addr(i);
            if (quality == NONE) {
                continue;
            }
            spoke |= 1U << i;
            for (int k = 0; k < UNITS; ++k) {
                if (k != i && s_up[k]) {
                    (void)mesh_time_core_heard(&s_units[k], s_now, &src, quality);
                }
            }
        }
    }
    return spoke;
}

static bool all_follow(int leader)
{
    espnow_mesh_addr_t want = addr(leader);
    bool ok = true;
    for (int i = 0; i < UNITS; ++i) {
        ok = ok && (i == leader || !s_up[i] ||
                    (s_units[i].followed != NONE && espnow_mesh_addr_equal(&s_units[i].leader, &want)));
    }
    return ok;
}

int main(void)
{
    reset();
    check(minutes(3) == 0, "without a source nobody speaks");
    check(mesh_time_core_report(&s_units[1], s_now, RTC) && minutes(2) == 1U << 1 && all_follow(1),
          "a single source on any unit leads");
    check(mesh_time_core_report(&s_units[3], s_now, NTP) && minutes(2) == 1U << 3 && all_follow(3),
          "a better source takes over, and the old one falls silent");
    check(!mesh_time_core_report(&s_units[1], s_now, RTC) && minutes(1) == 1U << 3,
          "the lesser source's own reports no longer move its clock");
    check(mesh_time_core_report(&s_units[2], s_now, NTP) && minutes(2) == 1U << 2 && all_follow(2),
          "of two equal sources the lower address leads");
    s_up[2] = false;
    check(minutes(4) == 0 && minutes(4) == 1U << 3 && all_follow(3), "when the leader is gone, the next one leads");
    s_up[3] = false;
    check(minutes(8) == 1U << 1 && mesh_time_core_report(&s_units[1], s_now, RTC), "and then the RTC");

    reset();
    (void)mesh_time_core_report(&s_units[0], s_now, NTP);
    (void)mesh_time_core_report(&s_units[2], s_now, RTC);
    check(minutes(23 * 60) == 1U && minutes(2 * 60) == 1U && s_units[2].followed == RTC,
          "an NTP that stopped reporting counts as an RTC after a day, but still leads the site");
    (void)mesh_time_core_report(&s_units[3], s_now, NTP);
    check(minutes(2) == 1U << 3 && all_follow(3), "until a fresh one appears");

    const int64_t t = 1798167600LL * 1000000LL + 123456;
    uint8_t p[MESH_TIME_PAYLOAD_LEN];
    mesh_time_quality_t quality;
    int64_t got;
    mesh_time_encode(NTP, t, p);
    check(mesh_time_decode(p, sizeof(p), 1, &quality, &got) && quality == NTP && got - t < 5000 &&
              mesh_time_decode(p, sizeof(p), 4, &quality, &got) && got - t > 40000 && got - t < 120000,
          "a message arrives with its travel time added");
    check(!mesh_time_decode(p, sizeof(p) - 1U, 1, &quality, &got), "a short message is refused");
    p[1] = 3;
    check(!mesh_time_decode(p, sizeof(p), 1, &quality, &got), "an unknown quality is refused");
    p[1] = 0;
    check(!mesh_time_decode(p, sizeof(p), 1, &quality, &got), "no quality is refused");
    mesh_time_encode(NTP, 5000000, p);
    check(!mesh_time_decode(p, sizeof(p), 1, &quality, &got), "1970 is refused");
    mesh_time_encode(NTP, INT64_MIN, p);
    check(!mesh_time_decode(p, sizeof(p), 1, &quality, &got), "a negative time is refused");
    check(!mesh_time_differs(t, t + 250000, 250) && mesh_time_differs(t + 251000, t, 250),
          "small differences are left alone, both ways");

    printf("%s\n", s_failures == 0 ? "all passed" : "FAILED");
    return s_failures == 0 ? 0 : 1;
}
