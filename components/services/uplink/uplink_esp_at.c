#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "uplink_esp_at.h"

#define COMMAND_TIMEOUT_MS 3000
#define JOIN_TIMEOUT_MS 30000 /* ESP-AT itself gives up after 15 s */
#define PROBE_GAP_MS 2000
#define BUSY_GAP_MS 1000
#define JOIN_RETRY_FIRST_MS 10000
#define JOIN_RETRY_MAX_MS 300000
#define AP_INTERVAL_MS 30000
#define TIME_RETRY_MS 5000
#define TIME_INTERVAL_MS (60U * 60U * 1000U)
/* The modem counts from 1970 until NTP answered. */
#define TIME_PLAUSIBLE 1704067200LL /* 2024-01-01 */

static void go(uplink_at_t *at, uplink_at_step_t step, uint64_t at_ms)
{
    at->step = step;
    at->in_flight = false;
    at->due_ms = at_ms;
}

static void restart(uplink_at_t *at, uint64_t at_ms)
{
    at->rssi = 0;
    at->link_lost = false;
    go(at, UPLINK_AT_PROBE, at_ms);
}

void uplink_at_init(uplink_at_t *at, const uplink_at_config_t *config, uint64_t now_ms)
{
    memset(at, 0, sizeof(*at));
    at->config = *config;
    at->state = config->ssid[0] == '\0' ? UPLINK_STATE_NOT_CONFIGURED : UPLINK_STATE_NO_MODEM;
    restart(at, now_ms);
}

/* Whatever is due first of the two standing questions. */
static void idle(uplink_at_t *at, uint64_t now_ms)
{
    if (at->link_lost) {
        at->link_lost = false;
        at->rssi = 0;
        at->state = UPLINK_STATE_CONNECTING;
        go(at, UPLINK_AT_JOIN, now_ms + BUSY_GAP_MS);
    } else if (at->time_due_ms <= at->ap_due_ms) {
        go(at, UPLINK_AT_QUERY_TIME, at->time_due_ms);
    } else {
        go(at, UPLINK_AT_QUERY_AP, at->ap_due_ms);
    }
}

static void join_failed(uplink_at_t *at, uint64_t now_ms)
{
    uint64_t wait = JOIN_RETRY_FIRST_MS;
    for (uint8_t i = 0; i < at->join_failures && wait < JOIN_RETRY_MAX_MS; ++i) {
        wait *= 2U;
    }
    if (at->join_failures < UINT8_MAX) {
        at->join_failures++;
    }
    at->state = at->join_error == 2   ? UPLINK_STATE_WRONG_PASSWORD
                : at->join_error == 3 ? UPLINK_STATE_AP_NOT_FOUND
                                      : UPLINK_STATE_JOIN_FAILED;
    go(at, UPLINK_AT_JOIN, now_ms + (wait < JOIN_RETRY_MAX_MS ? wait : JOIN_RETRY_MAX_MS));
}

static void finish(uplink_at_t *at, uint64_t now_ms, bool ok)
{
    switch (at->step) {
    case UPLINK_AT_JOIN:
        if (!ok) {
            join_failed(at, now_ms);
            return;
        }
        at->state = UPLINK_STATE_CONNECTED;
        at->join_failures = 0;
        at->link_lost = false;
        go(at, UPLINK_AT_NTP, now_ms);
        return;
    case UPLINK_AT_NTP: /* without NTP the connection is still of use */
        at->ap_due_ms = now_ms;
        at->time_due_ms = now_ms + TIME_RETRY_MS;
        idle(at, now_ms);
        return;
    case UPLINK_AT_QUERY_AP:
        at->ap_due_ms = now_ms + AP_INTERVAL_MS;
        at->link_lost = at->link_lost || !at->got_answer; /* "No AP", or an error */
        idle(at, now_ms);
        return;
    case UPLINK_AT_QUERY_TIME:
        at->time_due_ms = now_ms + (at->got_answer ? TIME_INTERVAL_MS : TIME_RETRY_MS);
        idle(at, now_ms);
        return;
    default:
        break;
    }
    if (!ok) {
        restart(at, now_ms + PROBE_GAP_MS);
    } else if (at->step == UPLINK_AT_STATION_MODE) {
        at->join_failures = 0;
        go(at, UPLINK_AT_JOIN, now_ms);
    } else {
        if (at->state == UPLINK_STATE_NO_MODEM) {
            at->state = UPLINK_STATE_CONNECTING;
        }
        go(at, (uplink_at_step_t)(at->step + 1), now_ms);
    }
}

static bool starts_with(const char *line, const char *prefix)
{
    return strncmp(line, prefix, strlen(prefix)) == 0;
}

/* +CWJAP:"ssid","bssid",<channel>,<rssi>,... - the SSID may hold commas and quotes. */
static int8_t parse_rssi(const char *line)
{
    const char *p = strrchr(line, '"'); /* the end of the bssid */
    int channel = 0;
    int rssi = 0;
    if (p == NULL || sscanf(p, "\",%d,%d", &channel, &rssi) != 2 || rssi >= 0 || rssi < -127) {
        return 0;
    }
    return (int8_t)rssi;
}

static void handle_line(uplink_at_t *at, uint64_t now_ms, const char *line)
{
    if (strcmp(line, "ready") == 0) {
        /* The modem restarted and forgot everything. */
        if (at->state != UPLINK_STATE_NOT_CONFIGURED) {
            at->state = UPLINK_STATE_CONNECTING;
        }
        restart(at, now_ms);
        return;
    }
    if (strcmp(line, "WIFI DISCONNECT") == 0) {
        if (at->state != UPLINK_STATE_CONNECTED) {
            return; /* part of a failing join, which reports its own end */
        }
        at->link_lost = true;
        if (!at->in_flight) {
            idle(at, now_ms);
        }
        return;
    }
    if (!at->in_flight) {
        return;
    }
    if (strcmp(line, "OK") == 0) {
        finish(at, now_ms, true);
    } else if (strcmp(line, "ERROR") == 0 || strcmp(line, "FAIL") == 0) {
        finish(at, now_ms, false);
    } else if (starts_with(line, "busy p")) {
        go(at, at->step, now_ms + BUSY_GAP_MS); /* it did not take the command */
    } else if (starts_with(line, "+CWJAP:")) {
        if (at->step == UPLINK_AT_JOIN) {
            at->join_error = atoi(line + strlen("+CWJAP:"));
        } else if (at->step == UPLINK_AT_QUERY_AP) {
            at->got_answer = true;
            at->rssi = parse_rssi(line);
        }
    } else if (starts_with(line, "+SYSTIMESTAMP:") && at->step == UPLINK_AT_QUERY_TIME) {
        int64_t value = strtoll(line + strlen("+SYSTIMESTAMP:"), NULL, 10);
        if (value >= TIME_PLAUSIBLE) {
            at->got_answer = true;
            at->unix_time = value;
            at->unix_time_fresh = true;
        }
    }
}

void uplink_at_feed(uplink_at_t *at, uint64_t now_ms, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        char c = (char)data[i];
        if (c == '\r' || c == '\n') {
            if (at->line_len > 0 && !at->line_overflow) {
                at->line[at->line_len] = '\0';
                handle_line(at, now_ms, at->line);
            }
            at->line_len = 0;
            at->line_overflow = false;
        } else if (at->line_len < sizeof(at->line) - 1U) {
            at->line[at->line_len++] = c;
        } else {
            at->line_overflow = true; /* boot noise; nothing we wait for is this long */
        }
    }
}

static size_t append(char *out, size_t at, const char *text)
{
    size_t len = strlen(text);
    if (at + len >= UPLINK_AT_COMMAND_MAX) {
        return UPLINK_AT_COMMAND_MAX; /* sticks: every later append overflows too */
    }
    memcpy(&out[at], text, len + 1U);
    return at + len;
}

static size_t append_quoted(char *out, size_t at, const char *text)
{
    at = append(out, at, "\"");
    for (; *text != '\0'; ++text) {
        char escaped[3] = { '\\', *text, '\0' };
        bool special = *text == ',' || *text == '"' || *text == '\\';
        at = append(out, at, special ? escaped : &escaped[1]);
    }
    return append(out, at, "\"");
}

size_t uplink_at_poll(uplink_at_t *at, uint64_t now_ms, char command[UPLINK_AT_COMMAND_MAX])
{
    size_t len = 0;
    if (at->state == UPLINK_STATE_NOT_CONFIGURED || now_ms < at->due_ms) {
        return 0;
    }
    if (at->in_flight) {
        /* No answer at all: the modem is gone, restarting, or lost our line. */
        at->state = UPLINK_STATE_NO_MODEM;
        restart(at, now_ms + (at->step == UPLINK_AT_PROBE ? PROBE_GAP_MS : 0));
        return 0;
    }

    command[0] = '\0';
    switch (at->step) {
    case UPLINK_AT_PROBE:
        len = append(command, 0, "AT");
        break;
    case UPLINK_AT_ECHO_OFF:
        len = append(command, 0, "ATE0");
        break;
    case UPLINK_AT_NO_STORE: /* keeps the Wi-Fi password out of the modem's flash */
        len = append(command, 0, "AT+SYSSTORE=0");
        break;
    case UPLINK_AT_STATION_MODE:
        len = append(command, 0, "AT+CWMODE=1");
        break;
    case UPLINK_AT_JOIN:
        /* The last 0: the modem must not rejoin by itself while we do. */
        len = append(command, 0, "AT+CWJAP=");
        len = append_quoted(command, len, at->config.ssid);
        len = append(command, len, ",");
        len = append_quoted(command, len, at->config.password);
        len = append(command, len, ",,,0");
        at->join_error = 0;
        break;
    case UPLINK_AT_NTP: /* time zone 0: the timestamp stays UTC */
        len = append(command, 0, "AT+CIPSNTPCFG=1,0,");
        len = append_quoted(command, len, at->config.ntp_server);
        break;
    case UPLINK_AT_QUERY_AP:
        len = append(command, 0, "AT+CWJAP?");
        break;
    case UPLINK_AT_QUERY_TIME:
        len = append(command, 0, "AT+SYSTIMESTAMP?");
        break;
    }
    len = append(command, len, "\r\n");
    if (len >= UPLINK_AT_COMMAND_MAX) {
        at->state = UPLINK_STATE_JOIN_FAILED; /* an SSID or password no AP can have */
        at->due_ms = now_ms + JOIN_RETRY_MAX_MS;
        return 0;
    }
    at->in_flight = true;
    at->got_answer = false;
    at->due_ms = now_ms + (at->step == UPLINK_AT_JOIN ? JOIN_TIMEOUT_MS : COMMAND_TIMEOUT_MS);
    return len;
}

bool uplink_at_take_time(uplink_at_t *at, int64_t *unix_time)
{
    bool fresh = at->unix_time_fresh;
    *unix_time = at->unix_time;
    at->unix_time_fresh = false;
    return fresh;
}
