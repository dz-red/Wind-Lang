// SPDX-License-Identifier: MIT
#include "probe.h"
#include <stdio.h>
#include <pthread.h>

struct stream { int value; };
static struct stream slot;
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
