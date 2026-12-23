/* SPDX-License-Identifier: GPL-2.0-only */
#include "bootlogic.h"

static const char *const protected_labels[] = {
    "absinthe", "jb", "sshd", "openssh", "wifid", "wifiFirmwareLoader", "configd", "lockdown", "powerd",
    "notifyd", "syslogd", "keybagd", "mDNSResponder", "launchd", "fairplayd", "fseventsd", "UserEventAgent",
    "ptpd", /* iOS is on USB only with the interface it, or ipad-boot fastboot in its place, provides */
    "ipad-bootloader",
};

static size_t length_of(const char *s)
{
    size_t n = 0;
    while (s[n])
        ++n;
    return n;
}

static int blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

/* key (NUL-terminated) equals the n bytes at s. */
static int same(const char *key, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n; i++)
        if (key[i] != s[i])
            return 0;
    return key[n] == 0;
}

/* A decimal number of at most 10 digits. */
static int number(const char *s, size_t n, unsigned long long *v)
{
    unsigned long long r = 0;
    if (n == 0 || n > 10)
        return 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return 0;
        r = r * 10 + (unsigned)(s[i] - '0');
    }
    *v = r;
    return 1;
}

size_t decimal(unsigned long long v, char *out)
{
    static const unsigned long long powers[] = {
        10000000000000000000ULL, 1000000000000000000ULL, 100000000000000000ULL, 10000000000000000ULL,
        1000000000000000ULL, 100000000000000ULL, 10000000000000ULL, 1000000000000ULL, 100000000000ULL,
        10000000000ULL, 1000000000ULL, 100000000ULL, 10000000ULL, 1000000ULL, 100000ULL, 10000ULL, 1000ULL,
        100ULL, 10ULL, 1ULL,
    };
    size_t n = 0;
    for (size_t i = 0; i < sizeof(powers) / sizeof(powers[0]); i++) {
        char digit = '0';
        while (v >= powers[i]) {
            v -= powers[i];
            ++digit;
        }
        if (n || digit != '0' || powers[i] == 1)
            out[n++] = digit;
    }
    out[n] = 0;
    return n;
}

int token_valid(const char *t, size_t n)
{
    if (n == 0 || n > TOKEN_MAX)
        return 0;
    for (size_t i = 0; i < n; i++) {
        char c = t[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == '-'))
            return 0;
    }
    return 1;
}

/* Calls line() for each "key=value" line, both trimmed. */
static void each_pair(const char *text, size_t n, void (*line)(void *, const char *, size_t, const char *, size_t),
                      void *arg)
{
    size_t at = 0;
    while (at < n) {
        size_t end = at, eq, ks, ke, vs, ve;
        while (end < n && text[end] != '\n')
            ++end;
        for (eq = at; eq < end && text[eq] != '='; eq++)
            ;
        ks = at;
        while (ks < eq && blank(text[ks]))
            ++ks;
        if (eq < end && ks < eq && text[ks] != '#') {
            ke = eq;
            while (ke > ks && blank(text[ke - 1]))
                --ke;
            vs = eq + 1;
            while (vs < end && blank(text[vs]))
                ++vs;
            ve = end;
            while (ve > vs && blank(text[ve - 1]))
                --ve;
            line(arg, text + ks, ke - ks, text + vs, ve - vs);
        }
        at = end + 1;
    }
}

static void config_line(void *arg, const char *k, size_t kn, const char *v, size_t vn)
{
    struct config *c = arg;
    unsigned long long x;
    if (same("enabled", k, kn)) {
        c->enabled = same("yes", v, vn);
    } else if (same("helper", k, kn)) {
        if (vn < HELPER_MAX && (vn == 0 || v[0] == '/')) {
            for (size_t i = 0; i < vn; i++)
                c->helper[i] = v[i];
            c->helper[vn] = 0;
        }
    } else if (same("window", k, kn)) {
        if (number(v, vn, &x))
            c->window = x > WINDOW_LIMIT ? WINDOW_LIMIT : (unsigned)x;
    } else if (same("min_uptime", k, kn)) {
        if (number(v, vn, &x) && x <= 0xffffffffULL)
            c->min_uptime = (unsigned)x;
    } else if (same("max_failures", k, kn)) {
        if (number(v, vn, &x) && x >= 1 && x <= 0xffffffffULL)
            c->max_failures = (unsigned)x;
    }
}

void config_parse(struct config *c, const char *text, size_t n)
{
    c->enabled = 0;
    c->helper[0] = 0;
    c->window = DEFAULT_WINDOW;
    c->min_uptime = DEFAULT_MIN_UPTIME;
    c->max_failures = DEFAULT_MAX_FAILURES;
    each_pair(text, n, config_line, c);
}

static void state_line(void *arg, const char *k, size_t kn, const char *v, size_t vn)
{
    struct state *s = arg;
    unsigned long long x;
    if (same("failures", k, kn)) {
        if (number(v, vn, &x) && x <= 0xffffffffULL)
            s->failures = (unsigned)x;
    } else if (same("last_start", k, kn)) {
        if (number(v, vn, &x)) {
            s->started = 1;
            s->last_start = (long long)x;
        }
    } else if (same("used_token", k, kn)) {
        if (token_valid(v, vn)) {
            for (size_t i = 0; i < vn; i++)
                s->used_token[i] = v[i];
            s->used_token[vn] = 0;
        }
    }
}

void state_parse(struct state *s, const char *text, size_t n)
{
    s->failures = 0;
    s->started = 0;
    s->last_start = 0;
    s->used_token[0] = 0;
    each_pair(text, n, state_line, s);
}

/* Appends s to out at *at; 0 when it does not fit (with the NUL). */
static int append(char *out, size_t size, size_t *at, const char *s)
{
    size_t n = length_of(s);
    if (*at + n >= size)
        return 0;
    for (size_t i = 0; i < n; i++)
        out[*at + i] = s[i];
    *at += n;
    out[*at] = 0;
    return 1;
}

size_t state_format(const struct state *s, char *out, size_t size)
{
    char digits[24];
    size_t at = 0;
    int ok;
    if (size == 0)
        return 0;
    out[0] = 0;
    decimal(s->failures, digits);
    ok = append(out, size, &at, "failures=") && append(out, size, &at, digits) && append(out, size, &at, "\n");
    if (ok && s->started && s->last_start >= 0) {
        decimal((unsigned long long)s->last_start, digits);
        ok = append(out, size, &at, "last_start=") && append(out, size, &at, digits) && append(out, size, &at, "\n");
    }
    if (ok && s->used_token[0])
        ok = append(out, size, &at, "used_token=") && append(out, size, &at, s->used_token) &&
             append(out, size, &at, "\n");
    return ok ? at : 0;
}

size_t text_set(const char *text, size_t n, const char *key, const char *value, char *out, size_t size)
{
    size_t at = 0, kn = length_of(key), line = 0;
    int written = 0;
    if (size == 0)
        return 0;
    out[0] = 0;
    while (line < n) {
        size_t end = line, ks = line, ke;
        while (end < n && text[end] != '\n')
            ++end;
        while (ks < end && blank(text[ks]))
            ++ks;
        ke = ks;
        while (ke < end && text[ke] != '=' && !blank(text[ke]))
            ++ke;
        if (ke - ks == kn && same(key, text + ks, kn) && (ke < end && (text[ke] == '=' || blank(text[ke])))) {
            size_t eq = ke;
            while (eq < end && blank(text[eq]))
                ++eq;
            if (eq < end && text[eq] == '=') {
                if (!written && !(append(out, size, &at, key) && append(out, size, &at, "=") &&
                                  append(out, size, &at, value) && append(out, size, &at, "\n")))
                    return 0;
                written = 1;
                line = end + 1;
                continue;
            }
        }
        if (at + (end - line) + 1 >= size)
            return 0;
        for (size_t i = line; i < end; i++)
            out[at++] = text[i];
        out[at++] = '\n';
        out[at] = 0;
        line = end + 1;
    }
    if (!written && !(append(out, size, &at, key) && append(out, size, &at, "=") && append(out, size, &at, value) &&
                      append(out, size, &at, "\n")))
        return 0;
    return at;
}

void state_evaluate(struct state *s, const struct config *c, long long now)
{
    if (!s->started)
        return;
    if (now < s->last_start || now - s->last_start < (long long)c->min_uptime)
        ++s->failures;
    else
        s->failures = 0;
    s->started = 0;
    s->last_start = 0;
}

enum request request_parse(struct state *s, const char *text, size_t n)
{
    static const struct {
        const char *word;
        size_t w;
        enum request r;
    } words[] = {{"bootloader", 10, REQUEST_BOOTLOADER}, {"poweroff", 8, REQUEST_POWEROFF}, {"ok", 2, REQUEST_OK}};
    size_t end = 0, start = 0, w = 0;
    enum request r = REQUEST_UNKNOWN;
    while (end < n && text[end] != '\n')
        ++end;
    while (start < end && blank(text[start]))
        ++start;
    while (end > start && blank(text[end - 1]))
        --end;
    if (start == end)
        return REQUEST_NONE;
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]) && r == REQUEST_UNKNOWN; i++)
        if (end - start >= words[i].w && same(words[i].word, text + start, words[i].w) &&
            (end - start == words[i].w || blank(text[start + words[i].w])))
            r = words[i].r, w = words[i].w;
    if (r == REQUEST_UNKNOWN)
        return REQUEST_UNKNOWN;
    start += w;
    while (start < end && blank(text[start]))
        ++start;
    if (start == end) {
        s->failures = 0;
        return r;
    }
    if (!token_valid(text + start, end - start))
        return REQUEST_UNKNOWN;
    if (same(s->used_token, text + start, end - start))
        return REQUEST_REPLAYED;
    for (size_t i = 0; i < end - start; i++)
        s->used_token[i] = text[start + i];
    s->used_token[end - start] = 0;
    s->failures = 0;
    return r;
}

enum mode decide(const struct config *c, const struct state *s, enum request r, const char **reason)
{
    *reason = "";
    if (!c->enabled)
        return MODE_DISABLED;
    if (r == REQUEST_POWEROFF) {
        *reason = "power off requested by the one-shot request";
        return MODE_POWEROFF;
    }
    if (r == REQUEST_BOOTLOADER) {
        *reason = "requested by the one-shot request";
        return MODE_BOOTLOADER;
    }
    if (s->failures >= c->max_failures) {
        *reason = "too many failed starts in a row";
        return MODE_BOOTLOADER;
    }
    if (!c->helper[0]) {
        *reason = "no helper configured";
        return MODE_BOOTLOADER;
    }
    return MODE_WINDOW;
}

void state_started(struct state *s, long long now)
{
    s->started = 1;
    s->last_start = now;
}

void state_boot_failed(struct state *s)
{
    ++s->failures;
    s->started = 0;
    s->last_start = 0;
}

int label_protected(const char *label)
{
    size_t n = length_of(label);
    if (n == 0)
        return 1;
    for (size_t p = 0; p < sizeof(protected_labels) / sizeof(protected_labels[0]); p++) {
        const char *needle = protected_labels[p];
        size_t m = length_of(needle);
        for (size_t i = 0; i + m <= n; i++) {
            size_t j = 0;
            while (j < m && lower(label[i + j]) == lower(needle[j]))
                ++j;
            if (j == m)
                return 1;
        }
    }
    return 0;
}

int list_next(const char *text, size_t n, size_t *at, char *label, size_t size)
{
    while (*at < n) {
        size_t start = *at, end = *at;
        while (end < n && text[end] != '\n')
            ++end;
        *at = end + 1;
        while (start < end && blank(text[start]))
            ++start;
        while (end > start && blank(text[end - 1]))
            --end;
        if (start == end || text[start] == '#')
            continue;
        label[0] = 0;
        if (end - start < size && token_valid(text + start, end - start)) {
            for (size_t i = start; i < end; i++)
                label[i - start] = text[i];
            label[end - start] = 0;
        }
        return 1;
    }
    return 0;
}

int name_match(const char *typed, const char *name)
{
    int match = 2;
    for (; *typed && *name; typed++, name++)
        if (*typed != *name) {
            if (lower(*typed) != lower(*name))
                return 0;
            match = 1;
        }
    return *typed || *name ? 0 : match;
}
