// SPDX-License-Identifier: MIT
#ifndef WIND_ABI_PROBE_H
#define WIND_ABI_PROBE_H
#include <stddef.h>
#include <stdint.h>

struct point { int x; double y; };
struct other { int x; double y; };
struct stream;
typedef struct stream StreamBase;
typedef StreamBase StreamAlias;
typedef struct other OtherAlias;
typedef uint32_t FlagBits;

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
int stream_open_out(int mode, const char *text, int len, StreamAlias **out, const char **tail);
int stream_close_out(StreamAlias *s);
int text_visit(const char *s, int (*fn)(int));
FlagBits flag_bits(FlagBits bits);
unsigned char octet(unsigned char value);
int stream_inspect(const StreamAlias *s);
#define stream_inspect(s) (-1000)
int stream_inspect_visit(const StreamAlias *s, int (*fn)(int));
int stream_const_close(const StreamAlias *s);
const StreamAlias *stream_current(void);
int apply(int (*fn)(int), int x);
void events_on(int (*fn)(int));
void events_off(void);
int fire(int x);
void fire_thread(void);
int variadic(int x, ...);
#endif
