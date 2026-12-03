// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "hosted_http.h"
#include "hosted_alloc.h"
#include "collections_gc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <ws2tcpip.h>
typedef int SocketCount;
static void socket_init(void) {
    static int ready;
    if (!ready) { WSADATA data; WSAStartup(MAKEWORD(2, 2), &data); ready = 1; }
}
#define socket_close closesocket
#define socket_read(fd, buf, len) recv((fd), (buf), (int)(len), 0)
#define socket_write(fd, buf, len) send((fd), (buf), (int)(len), 0)
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>
#include <unistd.h>
typedef ssize_t SocketCount;
static void socket_init(void) {}
#define socket_close close
#define socket_read read
#define socket_write write
#endif

static void write_all(WindSocket socket, const char *data, size_t size) {
    while (size) {
        SocketCount n = socket_write(socket, data, size);
        if (n <= 0) break;
        data += n;
        size -= (size_t)n;
    }
}

static char *request(const char *method, const char *url, const char *body) {
    socket_init();
    if (!strncmp(url, "http://", 7)) url += 7;
    const char *slash = strchr(url, '/');
    const char *end = slash ? slash : url + strlen(url);
    const char *colon = memchr(url, ':', (size_t)(end - url));
    char host[256], path[1024], port_text[16];
    size_t n = (size_t)((colon ? colon : end) - url);
    if (n >= sizeof host) n = sizeof host - 1;
    memcpy(host, url, n);
    host[n] = 0;
    int port = colon ? atoi(colon + 1) : 80;
    snprintf(path, sizeof path, "%s", slash ? slash : "/");
    snprintf(port_text, sizeof port_text, "%d", port);

    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *result;
    if (getaddrinfo(host, port_text, &hints, &result)) {
        fprintf(stderr, "http: cannot resolve %s\n", host);
        exit(1);
    }
    WindSocket fd = socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (fd == WIND_INVALID_SOCKET || connect(fd, result->ai_addr, result->ai_addrlen)) {
        fprintf(stderr, "http: cannot connect %s:%d\n", host, port);
        exit(1);
    }
    freeaddrinfo(result);

    WindTextBuffer rq = {0}, rs = {0};
    wind_text_append(&rq, method);
    wind_text_char(&rq, ' ');
    wind_text_append(&rq, path);
    wind_text_append(&rq, " HTTP/1.0\r\nHost: ");
    wind_text_append(&rq, host);
    wind_text_append(&rq, "\r\nConnection: close\r\n");
    if (body) {
        char header[96];
        snprintf(header, sizeof header, "Content-Type: application/json\r\nContent-Length: %zu\r\n", strlen(body));
        wind_text_append(&rq, header);
    }
    wind_text_append(&rq, "\r\n");
    if (body) wind_text_append(&rq, body);
    write_all(fd, rq.p, rq.n);

    char buf[4096];
    SocketCount count;
    while ((count = socket_read(fd, buf, sizeof buf)) > 0)
        for (SocketCount i = 0; i < count; i++) wind_text_char(&rs, buf[i]);
    socket_close(fd);
    wind_text_char(&rs, '\0');
    const char *separator = strstr(rs.p, "\r\n\r\n");
    return wstr_dup(separator ? separator + 4 : rs.p);
}

char *_wh_get(const char *url) { return request("GET", url, NULL); }
char *_wh_post(const char *url, const char *body) { return request("POST", url, body); }

WindSocket _wh_listen(int port) {
    socket_init();
    WindSocket server = socket(AF_INET, SOCK_STREAM, 0);
    if (server == WIND_INVALID_SOCKET) { perror("socket"); exit(1); }
    int yes = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, (char *)&yes, sizeof yes);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((unsigned short)port);
    if (bind(server, (struct sockaddr *)&addr, sizeof addr) < 0) {
        fprintf(stderr, "http.serve: cannot bind port %d\n", port);
        exit(1);
    }
    if (listen(server, 16) < 0) { perror("listen"); exit(1); }
    fprintf(stderr, "http.serve: listening on port %d\n", port);
    return server;
}

WindSocket _wh_accept(WindSocket server, char *path, size_t cap) {
    WindSocket client = accept(server, NULL, NULL);
    if (client == WIND_INVALID_SOCKET) return WIND_INVALID_SOCKET;
    char request_line[8192];
    SocketCount n = socket_read(client, request_line, sizeof request_line - 1);
    if (n < 0) n = 0;
    request_line[n] = 0;
    const char *first = strchr(request_line, ' ');
    const char *last = first ? strchr(first + 1, ' ') : NULL;
    size_t len = last ? (size_t)(last - first - 1) : 0;
    if (len >= cap) len = cap - 1;
    if (len) memcpy(path, first + 1, len);
    path[len] = 0;
    return client;
}

void _wh_respond(WindSocket client, const char *body) {
    if (!body) body = "";
    char header[256];
    size_t len = strlen(body);
    int n = snprintf(header, sizeof header, "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                     "Content-Length: %zu\r\nConnection: close\r\n\r\n", len);
    if (socket_write(client, header, (size_t)n) >= 0) write_all(client, body, len);
    socket_close(client);
}
