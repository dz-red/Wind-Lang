// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <string.h>

typedef struct { const char *start; size_t size; int numeric; } Part;

static int digit(char c) { return c >= '0' && c <= '9'; }
static int alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

static Part take(const char **text, int identifiers) {
    const char *p = *text;
    Part part = {p, 0, 1};
    while (digit(*p) || (identifiers && (alpha(*p) || *p == '-'))) {
        part.numeric &= digit(*p);
        ++p;
    }
    part.size = (size_t)(p - *text);
    *text = p;
    return part;
}

static int valid_part(Part p, int leading_zero) {
    return p.size && (leading_zero || !p.numeric || p.size == 1 || p.start[0] != '0');
}

static int identifiers(const char **text, int leading_zero) {
    do {
        if (!valid_part(take(text, 1), leading_zero)) return 0;
        if (**text != '.') return 1;
        ++*text;
    } while (1);
}

int wpk_semver_valid(const char *text) {
    if (!text || strlen(text) >= WPK_VERSION) return 0;
    for (int i = 0; i < 3; ++i) {
        if (!valid_part(take(&text, 0), 0)) return 0;
        if (i != 2 && *text++ != '.') return 0;
    }
    if (*text == '-' && (++text, !identifiers(&text, 0))) return 0;
    if (*text == '+' && (++text, !identifiers(&text, 1))) return 0;
    return !*text;
}

static int compare(Part a, Part b) {
    if (a.numeric != b.numeric) return a.numeric ? -1 : 1;
    if (a.numeric && a.size != b.size) return a.size < b.size ? -1 : 1;
    size_t common = a.size < b.size ? a.size : b.size;
    int order = memcmp(a.start, b.start, common);
    if (order) return order < 0 ? -1 : 1;
    return (a.size > b.size) - (a.size < b.size);
}

int wpk_semver_compare(const char *a, const char *b) {
    for (int i = 0; i < 3; ++i) {
        int order = compare(take(&a, 0), take(&b, 0));
        if (order) return order;
        if (i != 2) { ++a; ++b; }
    }
    if (*a != '-' || *b != '-') return (*b == '-') - (*a == '-');
    do {
        ++a; ++b;
        int order = compare(take(&a, 1), take(&b, 1));
        if (order) return order;
        if (*a != '.' || *b != '.') return (*a == '.') - (*b == '.');
    } while (1);
}

int wpk_digest_valid(const char *digest) {
    return strlen(digest) == WPK_SHA256 - 1 && strspn(digest, "0123456789abcdef") == WPK_SHA256 - 1;
}

static int prerelease(const char *version) {
    const char *pre = strchr(version, '-'), *build = strchr(version, '+');
    return pre && (!build || pre < build);
}

static int prefix_match(const char *base, const char *version, char op) {
    for (unsigned i = 0; i < 3; ++i) {
        Part x = take(&base, 0), y = take(&version, 0);
        if (compare(x, y)) return 0;
        if (op == '~' ? i == 1 : i == 2 || x.size != 1 || *x.start != '0') return 1;
        ++base;
        ++version;
    }
    return 0;
}

static int requirement(const char *text, const char *version, const char *digest) {
    if (!text || !*text || strlen(text) >= WPK_RANGE) return 0;
    if (!strncmp(text, "sha256:", 7))
        return wpk_digest_valid(text + 7) && (!version || (digest && !strcmp(text + 7, digest)));
    if (!strcmp(text, "latest")) return !version || (*version && !prerelease(version));
    if (*text == '^' || *text == '~') {
        return wpk_semver_valid(text + 1) && !prerelease(text + 1) &&
            (!version || (*version && !prerelease(version) &&
              wpk_semver_compare(version, text + 1) >= 0 && prefix_match(text + 1, version, *text)));
    }
    if (wpk_semver_valid(text)) return !version || !strcmp(text, version);
    int matches = 1, first = 1;
    while (*text) {
        char op = *text++;
        if (op != '<' && op != '>' && op != '=') return 0;
        int equal = op == '=' || *text == '=';
        if (op != '=' && equal) ++text;
        size_t n = strcspn(text, " ");
        char bound[WPK_VERSION];
        if (!n || n >= sizeof bound) return 0;
        memcpy(bound, text, n);
        bound[n] = '\0';
        if (!wpk_semver_valid(bound)) return 0;
        text += n;
        if (prerelease(bound) && (!first || op != '=' || *text)) return 0;
        if (version) {
            if (!*version) matches = 0;
            else if (op == '=') matches &= !strcmp(version, bound);
            else if (prerelease(version)) matches = 0;
            else {
                int order = wpk_semver_compare(version, bound);
                matches &= (!order && equal) || (op == '<' ? order < 0 : order > 0);
            }
        }
        if (*text) {
            while (*text == ' ') ++text;
            if (!*text) return 0;
        }
        first = 0;
    }
    return matches;
}

int wpk_requirement_valid(const char *range) {
    if (!range || strlen(range) >= WPK_RANGE) return 0;
    char id[WPK_NAME], url[WPK_REMOTE_URL], commit[65];
    const char *version = wpk_registry_requirement(range, id);
    return version ? requirement(version, NULL, NULL) :
        wpk_git_source(range, url, commit) || requirement(range, NULL, NULL);
}

int wpk_requirement_matches(const char *range, const char *version, const char *digest) {
    return version && (!*version || wpk_semver_valid(version)) && requirement(range, version, digest);
}
