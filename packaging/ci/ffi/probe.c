// SPDX-License-Identifier: MIT
#include "probe.h"
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

struct stream { int value; };
static struct stream slot;
static struct stream *last_out;
static int (*handler)(int);

int scale(int n) { return 2 * n; }
extern int finish_decode(int x);
int decode(int x) { return finish_decode(scale(x)); }
double half(double x) { return x / 2; }
const char *echo_text(const char *s) {
    static char text[64];
    snprintf(text, sizeof text, "%s", s);
    return text;
}
const char *null_text(void) { return NULL; }
int fill(int *data, int count) {
    for (int i = 0; i < count; i++) data[i] = 10 + i;
    return count;
}
int sum_values(const double *data, size_t count) {
    double sum = 0;
    for (size_t i = 0; i < count; i++) sum += data[i];
    return (int)sum;
}
int byte_count(const void *a, const unsigned char *b, size_t bytes) {
    return a && b ? (int)bytes : -1;
}
struct point point_make(int x, double y) { return (struct point){x, y}; }
double point_sum(struct point p) { return p.x + p.y; }
int other_read(struct other p) { return p.x; }
struct stream *stream_open(int value) {
    slot.value = value;
    return value < 0 ? NULL : &slot;
}
int stream_read(struct stream *s) { return s->value; }
int stream_visit(struct stream *s, int (*fn)(int)) { return fn(s->value); }
int stream_close(struct stream *s) { s->value = 0; return 7; }
int stream_open_out(int mode, const char *text, int len, StreamAlias **out, const char **tail) {
    if (*out || tail || len < 0 || (size_t)len != strlen(text)) return 21;
    if (mode == 2) return 19;
    if (mode == 3) return 0;
    if (mode == 4) {
        *out = last_out;
        return 20;
    }
    StreamAlias *s = malloc(sizeof *s);
    if (!s) return 22;
    s->value = mode == 1 ? -1 : len;
    *out = last_out = s;
    return mode == 1 ? 17 : 0;
}
int stream_close_out(StreamAlias *s) {
    if (s->value < 0) puts("closed partial");
    if (last_out == s) last_out = NULL;
    free(s);
    return 7;
}
int text_visit(const char *s, int (*fn)(int)) {
    int result = fn((int)strlen(s));
    return !strcmp(s, "Wind 42") ? result : -1;
}
FlagBits flag_bits(FlagBits bits) { return bits; }
unsigned char octet(unsigned char value) { return value; }
int (stream_inspect)(const StreamAlias *s) { return s->value; }
int stream_inspect_visit(const StreamAlias *s, int (*fn)(int)) { return fn(s->value); }
int stream_const_close(const StreamAlias *s) { return s->value; }
const StreamAlias *stream_current(void) { return &slot; }
int apply(int (*fn)(int), int x) { return fn(x); }
void events_on(int (*fn)(int)) { handler = fn; }
void events_off(void) { handler = NULL; }
int fire(int x) { return handler ? handler(x) : -1; }
static void *worker(void *unused) {
    handler(42);
    return unused;
}
void fire_thread(void) {
    pthread_t thread;
    if (!pthread_create(&thread, NULL, worker, NULL)) pthread_join(thread, NULL);
}
