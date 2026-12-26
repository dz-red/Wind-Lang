// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "hosted_http.h"
#include "hosted_alloc.h"
#include "memcheck.h"
#include "collections_gc.h"
#include <stdio.h>
#include <limits.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <ws2tcpip.h>
_Static_assert(__builtin_types_compatible_p(WindSocket, SOCKET), "Unexpected Winsock socket type");
_Static_assert(WIND_INVALID_SOCKET == INVALID_SOCKET, "Unexpected Winsock invalid socket value");
typedef int SocketCount;
static void socket_init(void) {
    static int ready;
    if (!ready) {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) _wt_throw("http: cannot initialize Winsock");
        if (data.wVersion != MAKEWORD(2, 2)) {
            WSACleanup();
            _wt_throw("http: Winsock 2.2 is unavailable");
        }
        ready = 1;
    }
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

void _wh_close_socket(void *context) {
    WindSocket *socket = context;
    if (*socket != WIND_INVALID_SOCKET) {
        WIND_MC_CLOSE("socket", *socket);
        socket_close(*socket);
        *socket = WIND_INVALID_SOCKET;
    }
}

static void release_address(void *context) { WIND_MC_CLOSE("address-info", context); freeaddrinfo(context); }

static int write_all(WindSocket socket, const char *data, size_t size) {
    while (size) {
        size_t chunk = size > INT_MAX ? INT_MAX : size;
        SocketCount n = socket_write(socket, data, chunk);
#ifdef _WIN32
        if (n < 0 && WSAGetLastError() == WSAEINTR) continue;
#else
        if (n < 0 && errno == EINTR) continue;
#endif
        if (n <= 0) return 0;
        data += n;
        size -= (size_t)n;
    }
    return 1;
}

static WindSocket connect_socket(const char *host, const char *port) {
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *result;
    if (getaddrinfo(host, port, &hints, &result)) _wt_throw("http: cannot resolve host");
    WIND_MC_OPEN("address-info", result);
    WIND_CLEANUP(address_guard, release_address, result);
    WindSocket fd = socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (fd == WIND_INVALID_SOCKET) _wt_throw("http: cannot open socket");
    WIND_MC_OPEN("socket", fd);
    WIND_CLEANUP(socket_guard, _wh_close_socket, &fd);
    if (connect(fd, result->ai_addr, result->ai_addrlen)) _wt_throw("http: cannot connect");
    wind_cleanup_disarm(&socket_guard);
    return fd;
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

    WindSocket fd = connect_socket(host, port_text);
    WIND_CLEANUP(socket_guard, _wh_close_socket, &fd);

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
    wind_cleanup_leave(&socket_guard);
    wind_text_char(&rs, '\0');
    const char *separator = strstr(rs.p, "\r\n\r\n");
    return wstr_dup(separator ? separator + 4 : rs.p);
}

char *_wh_get(const char *url) { return request("GET", url, NULL); }
char *_wh_post(const char *url, const char *body) { return request("POST", url, body); }

WindSocket _wh_listen(int port) {
    socket_init();
    WindSocket server = socket(AF_INET, SOCK_STREAM, 0);
    if (server == WIND_INVALID_SOCKET) _wt_throw("http.serve: cannot open socket");
    WIND_MC_OPEN("socket", server);
    WIND_CLEANUP(server_guard, _wh_close_socket, &server);
    int yes = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, (char *)&yes, sizeof yes);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((unsigned short)port);
    if (bind(server, (struct sockaddr *)&addr, sizeof addr) < 0) _wt_throw("http.serve: cannot bind port");
    if (listen(server, 16) < 0) _wt_throw("http.serve: cannot listen");
    fprintf(stderr, "http.serve: listening on port %d\n", port);
    wind_cleanup_disarm(&server_guard);
    return server;
}

WindSocket _wh_accept(WindSocket server, char *path, size_t cap) {
    WindSocket client = accept(server, NULL, NULL);
    if (client == WIND_INVALID_SOCKET) return WIND_INVALID_SOCKET;
    WIND_MC_OPEN("socket", client);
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
    if (n > 0 && (size_t)n < sizeof header && write_all(client, header, (size_t)n)) write_all(client, body, len);
}
