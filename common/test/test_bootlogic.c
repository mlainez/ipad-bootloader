/* SPDX-License-Identifier: GPL-2.0-only */
/* Host tests of bootlogic.c; the arguments are disable lists to check. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../bootlogic.h"

static int failed;

#define CHECK(x)                                                         \
    do {                                                                 \
        if (!(x)) {                                                      \
            fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #x); \
            failed = 1;                                                  \
        }                                                                \
    } while (0)

static struct config conf(const char *text)
{
    struct config c;
    config_parse(&c, text, strlen(text));
    return c;
}

static struct state state(const char *text)
{
    struct state s;
    state_parse(&s, text, strlen(text));
    return s;
}

static enum request ask(struct state *s, const char *answer) { return request_parse(s, answer, strlen(answer)); }

static void test_config(void)
{
    struct config c = conf("");
    CHECK(!c.enabled && !c.helper[0] && c.window == 5 && c.min_uptime == 180 && c.max_failures == 3);
    c = conf("enabled=yes\nhelper=/usr/libexec/nerves-ipad1-helper\nwindow=30\nmin_uptime=60\nmax_failures=5\n");
    CHECK(c.enabled && !strcmp(c.helper, "/usr/libexec/nerves-ipad1-helper"));
    CHECK(c.window == 30 && c.min_uptime == 60 && c.max_failures == 5);
    /* Blanks, CRLF, comments, garbage, no final newline. */
    c = conf("# comment\r\n  enabled = yes \r\ngarbage line\n=yes\nwindow=abc\nmin_uptime=-5\n"
             "max_failures=0\nunknown=1\nhelper = /bin/true");
    CHECK(c.enabled && !strcmp(c.helper, "/bin/true"));
    CHECK(c.window == 5 && c.min_uptime == 180 && c.max_failures == 3);
    CHECK(!conf("enabled=YES\n").enabled && !conf("enabled=no\n").enabled && !conf("enabled=yes please\n").enabled);
    CHECK(!conf("# enabled=yes\n").enabled);
    CHECK(conf("window=99999\n").window == WINDOW_LIMIT && conf("window=0\n").window == 0);
    CHECK(conf("window=12345678901\n").window == 5);
    CHECK(!conf("helper=relative/path\n").helper[0]);
    CHECK(conf("enabled=no\nenabled=yes\n").enabled);
}

static void test_state(void)
{
    char text[256];
    struct state s = state(""), t;
    CHECK(s.failures == 0 && !s.started && !s.used_token[0]);
    s = state("failures=2\nlast_start=1764590000\nused_token=abc-1.2_X\njunk\nfailures=x\n");
    CHECK(s.failures == 2 && s.started && s.last_start == 1764590000 && !strcmp(s.used_token, "abc-1.2_X"));
    CHECK(!state("used_token=bad token\n").used_token[0] && !state("used_token=a/b\n").used_token[0]);
    CHECK(!state("last_start=\n").started && !state("last_start=-1\n").started);
    /* Round trip. */
    CHECK(state_format(&s, text, sizeof(text)) > 0);
    CHECK(!strcmp(text, "failures=2\nlast_start=1764590000\nused_token=abc-1.2_X\n"));
    t = state(text);
    CHECK(t.failures == s.failures && t.started && t.last_start == s.last_start && !strcmp(t.used_token, s.used_token));
    s = state("");
    CHECK(state_format(&s, text, sizeof(text)) == 11 && !strcmp(text, "failures=0\n"));
    CHECK(state_format(&s, text, 5) == 0);
}

static void test_decimal(void)
{
    char d[24];
    CHECK(name_match("Nerves", "Nerves") == 2 && name_match("nerves", "Nerves") == 1 && name_match("NERVES", "Nerves") == 1);
    CHECK(!name_match("Nerve", "Nerves") && !name_match("Nerves2", "Nerves") && !name_match("", "Nerves") && !name_match("Nerves", ""));
    CHECK(decimal(0, d) == 1 && !strcmp(d, "0"));
    CHECK(decimal(7, d) == 1 && !strcmp(d, "7"));
    CHECK(decimal(10, d) == 2 && !strcmp(d, "10"));
    CHECK(decimal(4294967295ULL, d) == 10 && !strcmp(d, "4294967295"));
    CHECK(decimal(18446744073709551615ULL, d) == 20 && !strcmp(d, "18446744073709551615"));
    for (unsigned long long v = 0; v < 100000; v += 7) {
        char want[24];
        snprintf(want, sizeof(want), "%llu", v);
        decimal(v, d);
        if (strcmp(d, want)) {
            CHECK(!"decimal");
            break;
        }
    }
}

static void test_text_set(void)
{
    char out[256];
    const char *in = "# keep\nenabled=no\nhelper=/x\n  enabled = maybe\nwindow=15";
    CHECK(text_set(in, strlen(in), "enabled", "yes", out, sizeof(out)) > 0);
    CHECK(!strcmp(out, "# keep\nenabled=yes\nhelper=/x\nwindow=15\n"));
    CHECK(text_set(in, strlen(in), "max_failures", "4", out, sizeof(out)) > 0);
    CHECK(!strcmp(out, "# keep\nenabled=no\nhelper=/x\n  enabled = maybe\nwindow=15\nmax_failures=4\n"));
    CHECK(text_set("", 0, "helper", "/h", out, sizeof(out)) == 10 && !strcmp(out, "helper=/h\n"));
    CHECK(text_set("helper=\n", 8, "helper", "/h", out, sizeof(out)) > 0 && !strcmp(out, "helper=/h\n"));
    /* A key that only starts like another stays. */
    CHECK(text_set("enabled_x=1\n", 12, "enabled", "yes", out, sizeof(out)) > 0 &&
          !strcmp(out, "enabled_x=1\nenabled=yes\n"));
    CHECK(text_set(in, strlen(in), "enabled", "yes", out, 10) == 0);
}

static void test_evaluate(void)
{
    struct config c = conf("enabled=yes\nhelper=/h\n");
    struct state s;
    /* No automatic start recorded: nothing changes. */
    s = state("failures=2\n");
    state_evaluate(&s, &c, 1000000);
    CHECK(s.failures == 2 && !s.started);
    /* Back sooner than min_uptime: one more failure, start cleared. */
    s = state("failures=1\nlast_start=1000000\n");
    state_evaluate(&s, &c, 1000000 + 179);
    CHECK(s.failures == 2 && !s.started && s.last_start == 0);
    /* Exactly min_uptime counts as a success. */
    s = state("failures=2\nlast_start=1000000\n");
    state_evaluate(&s, &c, 1000000 + 180);
    CHECK(s.failures == 0 && !s.started);
    s = state("failures=2\nlast_start=1000000\n");
    state_evaluate(&s, &c, 1000000 + 100000);
    CHECK(s.failures == 0);
    /* Same second, and a clock that went back: failures. */
    s = state("last_start=1000000\n");
    state_evaluate(&s, &c, 1000000);
    CHECK(s.failures == 1);
    s = state("last_start=1000000\n");
    state_evaluate(&s, &c, 5);
    CHECK(s.failures == 1);
    /* min_uptime=0: every return is a success. */
    c = conf("enabled=yes\nhelper=/h\nmin_uptime=0\n");
    s = state("failures=1\nlast_start=1000000\n");
    state_evaluate(&s, &c, 1000000);
    CHECK(s.failures == 0);
    /* Evaluated once: a second evaluation changes nothing. */
    c = conf("enabled=yes\nhelper=/h\n");
    s = state("last_start=1000000\n");
    state_evaluate(&s, &c, 1000001);
    state_evaluate(&s, &c, 1000002);
    CHECK(s.failures == 1);
}

static void test_requests(void)
{
    struct state s = state("failures=2\n");
    CHECK(ask(&s, "") == REQUEST_NONE && ask(&s, "\n") == REQUEST_NONE && ask(&s, "  \r\n") == REQUEST_NONE);
    CHECK(s.failures == 2);
    CHECK(ask(&s, "bootloader\n") == REQUEST_BOOTLOADER && !s.used_token[0] && s.failures == 0);
    CHECK(ask(&s, "bootloader") == REQUEST_BOOTLOADER);
    /* With a token: once. */
    s = state("failures=1\n");
    CHECK(ask(&s, "bootloader 1a2b3c\n") == REQUEST_BOOTLOADER && !strcmp(s.used_token, "1a2b3c"));
    CHECK(s.failures == 0);
    s.failures = 1;
    CHECK(ask(&s, "bootloader 1a2b3c\n") == REQUEST_REPLAYED && !strcmp(s.used_token, "1a2b3c") && s.failures == 1);
    CHECK(ask(&s, "bootloader   1a2b3c  \r\nsecond line\n") == REQUEST_REPLAYED);
    CHECK(ask(&s, "bootloader 9z\n") == REQUEST_BOOTLOADER && !strcmp(s.used_token, "9z"));
    /* A token-less request does not forget the used token. */
    CHECK(ask(&s, "bootloader\n") == REQUEST_BOOTLOADER && !strcmp(s.used_token, "9z"));
    /* Unknown: ignored, nothing recorded. */
    s = state("used_token=t1\nfailures=1\n");
    CHECK(ask(&s, "ios\n") == REQUEST_UNKNOWN && ask(&s, "bootloaderx\n") == REQUEST_UNKNOWN);
    CHECK(ask(&s, "bootloader a b\n") == REQUEST_UNKNOWN && ask(&s, "bootloader a/b\n") == REQUEST_UNKNOWN);
    CHECK(ask(&s, "BOOTLOADER\n") == REQUEST_UNKNOWN && ask(&s, "boot\n") == REQUEST_UNKNOWN);
    char long_token[100] = "bootloader ";
    memset(long_token + 11, 'a', 65);
    CHECK(ask(&s, long_token) == REQUEST_UNKNOWN);
    CHECK(!strcmp(s.used_token, "t1") && s.failures == 1);
    /* The second line does not count. */
    CHECK(ask(&s, "\nbootloader\n") == REQUEST_NONE);
    /* Power off: alone or with a token, which is recorded; the failures reset. */
    s = state("failures=2\n");
    CHECK(ask(&s, "poweroff\n") == REQUEST_POWEROFF && s.failures == 0);
    CHECK(ask(&s, "poweroff 7q\n") == REQUEST_POWEROFF && !strcmp(s.used_token, "7q"));
    CHECK(ask(&s, "poweroff 7q\n") == REQUEST_REPLAYED);
    CHECK(ask(&s, "poweroffx\n") == REQUEST_UNKNOWN && ask(&s, "power\n") == REQUEST_UNKNOWN);
    /* A deliberate restart: a quick return to iOS is not a failed start. */
    s = state("failures=2\nlast_start=1000000\n");
    struct config c = conf("enabled=yes\nhelper=/h\n");
    const char *why;
    state_evaluate(&s, &c, 1000100);
    CHECK(s.failures == 3 && ask(&s, "ok\n") == REQUEST_OK && s.failures == 0);
    CHECK(decide(&c, &s, REQUEST_OK, &why) == MODE_WINDOW);
    CHECK(ask(&s, "ok 7r\n") == REQUEST_OK && !strcmp(s.used_token, "7r"));
    s.failures = 3;
    CHECK(ask(&s, "ok 7r\n") == REQUEST_REPLAYED && s.failures == 3);
    CHECK(ask(&s, "okay\n") == REQUEST_UNKNOWN && s.failures == 3);
}

static void test_decide(void)
{
    const char *why;
    struct config on = conf("enabled=yes\nhelper=/h\n"), off = conf("enabled=no\nhelper=/h\n");
    struct state s = state("");
    CHECK(decide(&off, &s, REQUEST_BOOTLOADER, &why) == MODE_DISABLED);
    CHECK(decide(&on, &s, REQUEST_NONE, &why) == MODE_WINDOW);
    CHECK(decide(&on, &s, REQUEST_UNKNOWN, &why) == MODE_WINDOW);
    CHECK(decide(&on, &s, REQUEST_REPLAYED, &why) == MODE_WINDOW);
    CHECK(decide(&on, &s, REQUEST_BOOTLOADER, &why) == MODE_BOOTLOADER && strstr(why, "request"));
    CHECK(decide(&on, &s, REQUEST_POWEROFF, &why) == MODE_POWEROFF && strstr(why, "power off"));
    CHECK(decide(&off, &s, REQUEST_POWEROFF, &why) == MODE_DISABLED);
    s.failures = 2;
    CHECK(decide(&on, &s, REQUEST_NONE, &why) == MODE_WINDOW);
    s.failures = 3;
    CHECK(decide(&on, &s, REQUEST_NONE, &why) == MODE_BOOTLOADER && strstr(why, "failed"));
    s.failures = 1;
    struct config one = conf("enabled=yes\nhelper=/h\nmax_failures=1\n");
    CHECK(decide(&one, &s, REQUEST_NONE, &why) == MODE_BOOTLOADER);
    struct config none = conf("enabled=yes\n");
    s.failures = 0;
    CHECK(decide(&none, &s, REQUEST_NONE, &why) == MODE_BOOTLOADER && strstr(why, "helper"));
}

/* The daemon's sequence over several restarts: a payload that returns at
 * once is tried max_failures times, then iOS stays up. */
static void test_sequence(void)
{
    struct config c = conf("enabled=yes\nhelper=/h\n");
    struct state s = state("");
    const char *why;
    long long now = 2000000;
    int starts = 0;
    for (int boot = 0; boot < 6; boot++, now += 60) {
        state_evaluate(&s, &c, now);
        if (decide(&c, &s, ask(&s, ""), &why) != MODE_WINDOW)
            continue;
        state_started(&s, now + 15);
        ++starts;
    }
    CHECK(starts == 3 && s.failures == 3);
    /* A manual boot that lasts resets the count through a later return. */
    s.failures = 0;
    state_started(&s, now);
    state_evaluate(&s, &c, now + 3600);
    CHECK(s.failures == 0 && decide(&c, &s, REQUEST_NONE, &why) == MODE_WINDOW);
    /* A helper that fails counts. */
    state_started(&s, now);
    state_boot_failed(&s);
    CHECK(s.failures == 1 && !s.started);
}

static void test_guard(void)
{
    const char *never[] = {"com.apple.absinthed.K48", "jb", "com.openssh.sshd", "com.apple.wifid",
                           "com.apple.wifiFirmwareLoader", "com.apple.configd", "com.apple.mobile.lockdown",
                           "com.apple.powerd", "com.apple.notifyd", "com.apple.syslogd", "com.apple.keybagd",
                           "com.apple.mDNSResponder", "COM.APPLE.MDNSRESPONDER", "", "local.ipad-bootloader.console",
                           "com.apple.usbptpd"};
    for (size_t i = 0; i < sizeof(never) / sizeof(never[0]); i++)
        CHECK(label_protected(never[i]));
    CHECK(!label_protected("com.apple.SpringBoard") && !label_protected("com.apple.iapd"));
}

static void test_list_file(const char *path)
{
    /* Independent of label_protected: the services the plan requires. */
    static const char *const forbidden[] = {"absinthe", "jb", "sshd", "wifid", "wifiFirmwareLoader", "configd",
                                            "lockdown", "powerd", "notifyd", "syslogd", "keybagd", "mDNSResponder",
                                            "ptpd"};
    char text[TEXT_MAX], label[TOKEN_MAX + 1];
    size_t n, at = 0, count = 0;
    int springboard = 0, iapd = 0;
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (!f)
        return;
    n = fread(text, 1, sizeof(text), f);
    fclose(f);
    CHECK(n < sizeof(text));
    for (size_t i = 0; i < n; i++) {
        const char *line = text + i;
        size_t end = i;
        while (end < n && text[end] != '\n')
            ++end;
        if (line[0] != '#')
            for (size_t k = 0; k < sizeof(forbidden) / sizeof(forbidden[0]); k++) {
                size_t m = strlen(forbidden[k]);
                for (size_t j = i; j + m <= end; j++)
                    if (!strncasecmp(text + j, forbidden[k], m)) {
                        fprintf(stderr, "%s: '%.*s' names %s\n", path, (int)(end - i), line, forbidden[k]);
                        failed = 1;
                    }
            }
        i = end;
    }
    while (list_next(text, n, &at, label, sizeof(label))) {
        CHECK(label[0]);
        CHECK(!label_protected(label));
        springboard |= !strcmp(label, "com.apple.SpringBoard");
        iapd |= !strcmp(label, "com.apple.iapd");
        ++count;
    }
    CHECK(springboard && iapd && count >= 2);
    printf("disable list %s: %zu jobs, none of them protected\n", path, count);
}

int main(int argc, char **argv)
{
    size_t at = 0;
    char label[TOKEN_MAX + 1];
    const char *list = "# c\n\n  com.apple.a \r\nbad/label\n#x\ncom.apple.b";
    test_config();
    test_state();
    test_decimal();
    test_text_set();
    test_evaluate();
    test_requests();
    test_decide();
    test_sequence();
    test_guard();
    CHECK(list_next(list, strlen(list), &at, label, sizeof(label)) && !strcmp(label, "com.apple.a"));
    CHECK(list_next(list, strlen(list), &at, label, sizeof(label)) && !label[0]);
    CHECK(list_next(list, strlen(list), &at, label, sizeof(label)) && !strcmp(label, "com.apple.b"));
    CHECK(!list_next(list, strlen(list), &at, label, sizeof(label)));
    for (int i = 1; i < argc; i++)
        test_list_file(argv[i]);
    if (failed)
        return 1;
    printf("bootlogic: configuration, state, requests, failure counting and decisions behave as specified\n");
    return 0;
}
