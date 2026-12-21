// SPDX-License-Identifier: MIT
#ifndef WIND_ABI_PROBE_H
#define WIND_ABI_PROBE_H
#include <stddef.h>

struct point { int x; double y; };
struct other { int x; double y; };
struct stream;

int scale(int n);
int decode(int x);
double half(double x);
const char *echo_text(const char *s);
const char *null_text(void);
int fill(int *data, int count);
int sum_values(const double *data, size_t count);
int byte_count(const void *a, const unsigned char *b, size_t bytes);
struct point point_make(int x, double y);
double point_sum(struct point p);
int other_read(struct other p);
struct stream *stream_open(int value);
int stream_read(struct stream *s);
int stream_visit(struct stream *s, int (*fn)(int));
int stream_close(struct stream *s);
int apply(int (*fn)(int), int x);
void events_on(int (*fn)(int));
void events_off(void);
int fire(int x);
void fire_thread(void);
int variadic(int x, ...);
#endif
