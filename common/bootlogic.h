/* SPDX-License-Identifier: GPL-2.0-only */
/* The decisions of ipad-boot, free of system calls so that the host tests
 * run them: the configuration and state files, the evaluation of the
 * previous automatic start, the one-shot request and the boot decision.
 *
 * Nothing here divides: the A4 has no divide instruction and no helper is
 * linked into the iOS program. */
#ifndef BOOTLOGIC_H
#define BOOTLOGIC_H

typedef __SIZE_TYPE__ size_t;

#define HELPER_MAX 256
#define TOKEN_MAX 64
#define DEFAULT_WINDOW 5
#define DEFAULT_MIN_UPTIME 180
#define DEFAULT_MAX_FAILURES 3
#define WINDOW_LIMIT 3600
/* Large enough for every file this logic reads or writes. */
#define TEXT_MAX 4096

struct config {
    int enabled;               /* "enabled=yes"; anything else is no */
    char helper[HELPER_MAX];   /* empty when not set */
    unsigned window;           /* seconds, at most WINDOW_LIMIT */
    unsigned min_uptime;       /* seconds */
    unsigned max_failures;     /* at least 1 */
};

struct state {
    unsigned failures;
    int started;               /* last_start is set */
    long long last_start;      /* epoch seconds */
    char used_token[TOKEN_MAX + 1];
};

enum request {
    REQUEST_NONE,              /* empty output */
    REQUEST_BOOTLOADER,        /* stay in bootloader mode once */
    REQUEST_POWEROFF,          /* power the iPad off, once */
    REQUEST_OK,                /* Linux ran and restarted on purpose; start it again */
    REQUEST_REPLAYED,          /* a token that was already used */
    REQUEST_UNKNOWN,           /* anything else; ignored */
};

enum mode {
    MODE_DISABLED,             /* enabled is not yes: do nothing */
    MODE_BOOTLOADER,           /* stay in iOS */
    MODE_WINDOW,               /* open the escape window, then boot */
    MODE_POWEROFF,             /* shut iOS down and power off */
};

/* Missing keys take their defaults; unknown keys, comments (#) and lines
 * without '=' are ignored, as are values that do not parse. */
void config_parse(struct config *c, const char *text, size_t n);
void state_parse(struct state *s, const char *text, size_t n);

/* The state file's text, NUL-terminated; its length, or 0 when it does not
 * fit. */
size_t state_format(const struct state *s, char *out, size_t size);

/* text with the line "key=value" replacing every line that sets key, or
 * appended when none does. Returns the length written, or 0 when it does
 * not fit. */
size_t text_set(const char *text, size_t n, const char *key, const char *value, char *out, size_t size);

/* Counts the previous automatic start as failed when iOS came back sooner
 * than min_uptime after it (or before it: the clock went back), and clears
 * it. */
void state_evaluate(struct state *s, const struct config *c, long long now);

/* The first line of the helper's "request" output: "bootloader",
 * "poweroff" or "ok", alone or followed by a token. A token that differs from
 * used_token is recorded there. A request comes from a Linux that ran, so it
 * also resets the failure count. */
enum request request_parse(struct state *s, const char *text, size_t n);

/* What the daemon does before the escape window; *reason explains a
 * bootloader mode. */
enum mode decide(const struct config *c, const struct state *s, enum request r, const char **reason);

/* Records an automatic start at now. */
void state_started(struct state *s, long long now);

/* The helper's "boot" returned an error: Linux did not start. */
void state_boot_failed(struct state *s);

/* A token is 1 to TOKEN_MAX characters of [A-Za-z0-9._-]. */
int token_valid(const char *t, size_t n);

/* Labels of launchd jobs that the bootloader must never disable: the
 * untether, the services that keep iOS reachable, and launchd's own. */
int label_protected(const char *label);

/* The next label of a list file (one per line; blank lines and # comments
 * skipped) into label, NUL-terminated: 1, or 0 at the end. A line that is
 * not a valid label (too long, or other than [A-Za-z0-9._-]) gives an empty
 * label. */
int list_next(const char *text, size_t n, size_t *at, char *label, size_t size);

/* Decimal text of v, NUL-terminated, into out (at least 21 bytes); its
 * length. */
size_t decimal(unsigned long long v, char *out);

/* A name typed by hand against one of a list's: 2 when equal, 1 when only the case of ASCII
 * letters differs, else 0. The list's user takes a 2, else a 1 that is the only one. */
int name_match(const char *typed, const char *name);

#endif
