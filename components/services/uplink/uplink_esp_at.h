#ifndef UPLINK_ESP_AT_H
#define UPLINK_ESP_AT_H

/*
 * The ESP-AT dialogue without the SDK: bytes in, command lines out, time as an
 * argument. The UART and the task live in uplink.c.
 *
 * English contract: not thread-safe. One command is in flight at a time, as
 * ESP-AT requires.
 */

#include <stddef.h>
#include "uplink.h"

/* AT+CWJAP with every character of a 32-byte SSID and a 64-byte password escaped. */
#define UPLINK_AT_COMMAND_MAX 256
#define UPLINK_AT_LINE_MAX 160

typedef struct {
    const char *ssid; /* the strings must outlive the core */
    const char *password;
    const char *ntp_server;
} uplink_at_config_t;

typedef enum {
    UPLINK_AT_PROBE = 0,
    UPLINK_AT_ECHO_OFF,
    UPLINK_AT_NO_STORE,
    UPLINK_AT_STATION_MODE,
    UPLINK_AT_JOIN,
    UPLINK_AT_NTP,
    UPLINK_AT_QUERY_AP,
    UPLINK_AT_QUERY_TIME,
} uplink_at_step_t;

typedef struct {
    uplink_at_config_t config;
    uplink_state_t state;
    uplink_at_step_t step;
    bool in_flight;
    bool link_lost;      /* told so while another command was running */
    bool got_answer;     /* the running query's own line arrived */
    int join_error;
    uint8_t join_failures;
    int8_t rssi;
    uint64_t due_ms;     /* in flight: the deadline; otherwise when to send */
    uint64_t ap_due_ms;
    uint64_t time_due_ms;
    int64_t unix_time;
    bool unix_time_fresh;
    size_t line_len;
    bool line_overflow;
    char line[UPLINK_AT_LINE_MAX];
} uplink_at_t;

void uplink_at_init(uplink_at_t *at, const uplink_at_config_t *config, uint64_t now_ms);
void uplink_at_feed(uplink_at_t *at, uint64_t now_ms, const uint8_t *data, size_t len);
/* The command to write now, "\r\n" included, or 0. Holds the password: never log it. */
size_t uplink_at_poll(uplink_at_t *at, uint64_t now_ms, char command[UPLINK_AT_COMMAND_MAX]);
/* True once per answer with a plausible time. */
bool uplink_at_take_time(uplink_at_t *at, int64_t *unix_time);

#endif
