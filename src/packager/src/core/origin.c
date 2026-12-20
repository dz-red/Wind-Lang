// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <string.h>

int wpk_https_url(const char *url) {
    if (strncmp(url, "https://", 8) || strlen(url) >= WPK_REMOTE_URL) return 0;
    const char *host = url + 8;
    size_t authority = strcspn(host, "/");
    if (!authority || !strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789[")) return 0;
    for (size_t i = 0; i < authority; ++i)
        if (!strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:[]", host[i])) return 0;
    return host[authority + strspn(host + authority,
        "/abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._~-")] == '\0';
}

int wpk_git_source(const char *source, char url[WPK_REMOTE_URL], char commit[65]) {
    if (strncmp(source, "git:", 4)) return 0;
    const char *hash = strchr(source + 4, '#');
    if (!hash || (size_t)(hash - source - 4) >= WPK_REMOTE_URL) return 0;
    size_t n = strlen(hash + 1);
    if ((n != 40 && n != 64) || strspn(hash + 1, "0123456789abcdef") != n) return 0;
    memcpy(url, source + 4, (size_t)(hash - source - 4));
    url[hash - source - 4] = '\0';
    if (!wpk_https_url(url)) return 0;
    strcpy(commit, hash + 1);
    return 1;
}

int wpk_origin_registry(const char *source, char id[WPK_NAME]) {
    if (strncmp(source, "registry:", 9)) return 0;
    const char *colon = strchr(source + 9, ':');
    if (!colon || (size_t)(colon - source - 9) >= WPK_NAME) return 0;
    memcpy(id, source + 9, (size_t)(colon - source - 9));
    id[colon - source - 9] = '\0';
    return wpk_package_name(id) && !strncmp(colon + 1, "sha256:", 7) && wpk_digest_valid(colon + 8);
}

int wpk_source_valid(const char *source) {
    char url[WPK_REMOTE_URL], commit[65], id[WPK_NAME];
    return !*source || wpk_origin_registry(source, id) || wpk_git_source(source, url, commit);
}

const char *wpk_registry_requirement(const char *range, char id[WPK_NAME]) {
    if (strncmp(range, "registry:", 9)) return NULL;
    const char *colon = strchr(range + 9, ':');
    if (!colon || (size_t)(colon - range - 9) >= WPK_NAME) return NULL;
    memcpy(id, range + 9, (size_t)(colon - range - 9));
    id[colon - range - 9] = '\0';
    return wpk_package_name(id) ? colon + 1 : NULL;
}

int wpk_package_matches(const char *range, const WpkPackage *package) {
    if (!strncmp(range, "git:", 4)) return !strcmp(range, package->source);
    char id[WPK_NAME], actual[WPK_NAME];
    const char *version = wpk_registry_requirement(range, id);
    if (version)
        return wpk_origin_registry(package->source, actual) && !strcmp(id, actual) &&
            (wpk_requirement_matches(version, package->version, package->digest) ||
             (*package->build.source && wpk_requirement_matches(version, package->version, package->build.source)));
    return !*package->source && (wpk_requirement_matches(range, package->version, package->digest) ||
        (*package->build.source && wpk_requirement_matches(range, package->version, package->build.source)));
}
