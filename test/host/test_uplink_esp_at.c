/*
 * The ESP-AT dialogue against a scripted modem: bring-up, escaping, failures,
 * a lost link, a modem that restarts or was never there.
 */
#include <stdio.h>
#include <string.h>
#include "uplink_esp_at.h"

static int s_failures;
static uplink_at_t s_at;
static uint64_t s_now;
static char s_command[UPLINK_AT_COMMAND_MAX];

static void check(bool ok, const char *what)
{
    printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
    s_failures += ok ? 0 : 1;
}

static void say(const char *text)
{
    uplink_at_feed(&s_at, s_now, (const uint8_t *)text, strlen(text));
}

/* Lets time pass until a command comes out, at most `limit_ms`. */
static const char *next(uint64_t limit_ms)
{
    for (uint64_t end = s_now + limit_ms; s_now <= end; s_now += 50) {
        size_t len = uplink_at_poll(&s_at, s_now, s_command);
        if (len > 0) {
            if (len != strlen(s_command) || strcmp(&s_command[len - 2], "\r\n") != 0) {
                return "malformed";
            }
            s_command[len - 2] = '\0';
            return s_command;
        }
    }
    return "";
}

static bool expect(const char *command, uint64_t limit_ms, const char *answer)
{
    bool ok = strcmp(next(limit_ms), command) == 0;
    if (!ok) {
        printf("       wanted %s, got %s\n", command, s_command);
    }
    say(answer);
    return ok;
}

static void start(const char *ssid, const char *password)
{
    const uplink_at_config_t config = { ssid, password, "ntp.nict.jp" };
    s_now = 1000;
    uplink_at_init(&s_at, &config, s_now);
}

#define JOIN "AT+CWJAP=\"office\",\"secret\",,,0"

static bool bring_up(void)
{
    return expect("AT", 3000, "AT\r\r\n\r\nOK\r\n") && expect("ATE0", 0, "ATE0\r\r\n\r\nOK\r\n") &&
           expect("AT+SYSSTORE=0", 0, "\r\nOK\r\n") && expect("AT+CWMODE=1", 0, "\r\nOK\r\n");
}

static bool connect_up(void)
{
    return bring_up() && expect(JOIN, 0, "WIFI CONNECTED\r\nWIFI GOT IP\r\n\r\nOK\r\n") &&
           expect("AT+CIPSNTPCFG=1,0,\"ntp.nict.jp\"", 0, "\r\nOK\r\n") &&
           expect("AT+CWJAP?", 0, "+CWJAP:\"office\",\"ca:d7:19:d8:a6:44\",6,-58,0,0,3,0,1\r\n\r\nOK\r\n");
}

int main(void)
{
    int64_t t = 0;

    start("office", "secret");
    check(connect_up() && s_at.state == UPLINK_STATE_CONNECTED && s_at.rssi == -58, "bring-up, with the echo still on");
    check(expect("AT+SYSTIMESTAMP?", 6000, "+SYSTIMESTAMP:12\r\n\r\nOK\r\n") && !uplink_at_take_time(&s_at, &t),
          "a clock that NTP has not set yet is not used");
    check(expect("AT+SYSTIMESTAMP?", 6000, "+SYSTIMESTAMP:1798167600\r\n\r\nOK\r\n") &&
              uplink_at_take_time(&s_at, &t) && t == 1798167600 && !uplink_at_take_time(&s_at, &t),
          "asked again soon, and reported once");
    check(expect("AT+CWJAP?", 31000, "+CWJAP:\"a\",\"b\",9,9\",\"ca:d7:19:d8:a6:44\",6,-71,0\r\nOK\r\n") &&
              s_at.rssi == -71 && s_at.state == UPLINK_STATE_CONNECTED,
          "the signal is read past an SSID with quotes and commas");

    say("WIFI DISCONNECT\r\n");
    check(s_at.state == UPLINK_STATE_CONNECTING && expect(JOIN, 2000, "OK\r\n") &&
              s_at.state == UPLINK_STATE_CONNECTED,
          "a lost link is joined again");
    (void)expect("AT+CIPSNTPCFG=1,0,\"ntp.nict.jp\"", 0, "OK\r\n");
    check(expect("AT+CWJAP?", 0, "No AP\r\n\r\nOK\r\n") && expect(JOIN, 2000, "") , "\"No AP\" counts as a lost link");

    say("\r\nready\r\n");
    check(connect_up(), "a modem that restarts, even in the middle of a join, is set up again");
    check(strcmp(next(6000), "AT+SYSTIMESTAMP?") == 0 && strcmp(next(6000), "AT") == 0 &&
              s_at.state == UPLINK_STATE_NO_MODEM,
          "a modem that falls silent is looked for");

    start("office", "secret");
    int probes = 0;
    while (s_now < 60000 && strcmp(next(6000), "AT") == 0) {
        probes++;
    }
    check(probes >= 10 && s_at.state == UPLINK_STATE_NO_MODEM, "with no modem, only the probe repeats");
    for (int i = 0; i < 100; ++i) {
        say("\xff\x80garbage that never ends ");
    }
    say("\r\n");
    s_now += 6000;
    check(connect_up(), "noise before the modem is there does no harm");

    start("office", "secret");
    (void)bring_up();
    check(expect(JOIN, 0, "WIFI DISCONNECT\r\n+CWJAP:2\r\n\r\nERROR\r\n") && s_at.state == UPLINK_STATE_WRONG_PASSWORD,
          "a wrong password is reported as such");
    check(strcmp(next(9000), "") == 0 && expect(JOIN, 2000, "+CWJAP:3\r\nERROR\r\n") &&
              s_at.state == UPLINK_STATE_AP_NOT_FOUND && strcmp(next(19000), "") == 0 &&
              expect(JOIN, 2000, "busy p...\r\n") && expect(JOIN, 2000, "+CWJAP:1\r\nERROR\r\n") &&
              s_at.state == UPLINK_STATE_JOIN_FAILED,
          "joins are retried, less and less often; a busy modem is asked again");
    for (int i = 0; i < 300; ++i) {
        (void)expect(JOIN, 310000, "ERROR\r\n");
    }
    check(expect(JOIN, 301000, "OK\r\n"), "but never less than every five minutes");

    start("a,b\"c\\d", "p\\w");
    (void)bring_up();
    check(strcmp(next(0), "AT+CWJAP=\"a\\,b\\\"c\\\\d\",\"p\\\\w\",,,0") == 0, "special characters are escaped");

    char ssid[33], password[65];
    memset(ssid, ',', 32);
    memset(password, '"', 64);
    ssid[32] = password[64] = '\0';
    start(ssid, password);
    (void)bring_up();
    check(strlen(next(0)) == 9 + 66 + 1 + 130 + 4, "the longest SSID and password fit");

    start("", "");
    check(strcmp(next(60000), "") == 0 && s_at.state == UPLINK_STATE_NOT_CONFIGURED, "without an SSID nothing is sent");

    printf("%s\n", s_failures == 0 ? "all passed" : "FAILED");
    return s_failures == 0 ? 0 : 1;
}
