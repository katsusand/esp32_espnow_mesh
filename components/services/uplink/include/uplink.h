#ifndef UPLINK_H
#define UPLINK_H

/*
 * Internet access through an external Wi-Fi modem on a UART. See
 * docs/uplink.md.
 *
 * English contract: this header names no modem type and no AT command, so the
 * modem firmware can be replaced without touching callers. The uplink runs on
 * its own task; a slow or missing modem never holds up the mesh.
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UPLINK_STATE_OFF = 0,        /* this unit does not use a modem */
    UPLINK_STATE_NOT_CONFIGURED, /* no SSID */
    UPLINK_STATE_NO_MODEM,       /* nothing answers on the UART */
    UPLINK_STATE_CONNECTING,
    UPLINK_STATE_WRONG_PASSWORD, /* these three: tries again by itself */
    UPLINK_STATE_AP_NOT_FOUND,
    UPLINK_STATE_JOIN_FAILED,
    UPLINK_STATE_CONNECTED,      /* on the Wi-Fi with an IP address; no server was asked */
} uplink_state_t;

typedef struct {
    uplink_state_t state;
    int8_t rssi;       /* valid when connected and not 0 */
} uplink_status_t;

/*
 * Starts the uplink task. `wanted` is asked about once a second, on that task,
 * whether this unit should use a modem now; while it says no, the UART pins
 * are left alone. `on_time` gets the NTP time on the same task about once an
 * hour, right to within +-`tolerance_ms`; the uplink does not set the clock.
 */
esp_err_t uplink_start(bool (*wanted)(void), void (*on_time)(int64_t unix_us, uint32_t tolerance_ms));
void uplink_get_status(uplink_status_t *status);

#ifdef __cplusplus
}
#endif

#endif
