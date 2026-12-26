// SPDX-License-Identifier: MIT
#include <curl/curl.h>
#include <stdint.h>
#include "qual_curl.h"

struct sink { int (*consume)(int); };

static size_t receive(char *data, size_t size, size_t count, void *context) {
    struct sink *sink = context;
    if (size && count > SIZE_MAX / size) return 0;
    size_t bytes = size * count;
    for (size_t i = 0; i < bytes; i++)
        if (!sink->consume((unsigned char)data[i])) return 0;
    return bytes;
}

int qual_http_get(const char *url, int (*consume)(int)) {
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return -1;
    CURL *request = curl_easy_init();
    if (!request) {
        curl_global_cleanup();
        return -1;
    }
    struct sink sink = {consume};
    long status = 0;
    if (curl_easy_setopt(request, CURLOPT_URL, url) != CURLE_OK ||
        curl_easy_setopt(request, CURLOPT_PROTOCOLS_STR, "http") != CURLE_OK ||
        curl_easy_setopt(request, CURLOPT_PROXY, "") != CURLE_OK ||
        curl_easy_setopt(request, CURLOPT_TIMEOUT_MS, 5000L) != CURLE_OK ||
        curl_easy_setopt(request, CURLOPT_WRITEFUNCTION, receive) != CURLE_OK ||
        curl_easy_setopt(request, CURLOPT_WRITEDATA, &sink) != CURLE_OK ||
        curl_easy_perform(request) != CURLE_OK ||
        curl_easy_getinfo(request, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK)
        status = 0;
    curl_easy_cleanup(request);
    curl_global_cleanup();
    return status >= 100 && status <= 599 ? (int)status : -1;
}
