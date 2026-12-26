// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef WIND_HOSTED_HTTP_H
#define WIND_HOSTED_HTTP_H

#include <stddef.h>
#ifdef _WIN32
#include <stdint.h>
typedef uintptr_t WindSocket;
#define WIND_INVALID_SOCKET ((WindSocket)-1)
#else
typedef int WindSocket;
#define WIND_INVALID_SOCKET (-1)
#endif

char *_wh_get(const char *url);
char *_wh_post(const char *url, const char *body);
WindSocket _wh_listen(int port);
WindSocket _wh_accept(WindSocket server, char *path, size_t cap);
void _wh_respond(WindSocket client, const char *body);
void _wh_close_socket(void *context);

#endif
