// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef WIND_HOSTED_RUNTIME_H
#define WIND_HOSTED_RUNTIME_H

char *wstr_cat(const char *a, const char *b);
char *wstr_build(const char *fmt, ...);
char *wstr_from_int(long value);
char *wstr_from_frac(double value);
int wstr_to_int(const char *text);
int wfrac_to_int(double value);
double wstr_to_frac(const char *text);
char *wstr_at(const char *text, int index);

int _wtime_now(void);
double _wtime_clock(void);
void _wtime_sleep(double seconds);
#ifdef _WIN32
void _wc_console_init(void);
#endif
void _wc_output(int error, const char *format, ...);
void _wc_flush(void);
void _wc_clear(void);
char *_wc_input(const char *prompt);
char *_wc_read(void);
char *_wf_read(const char *path);
void _wf_write(const char *path, const char *text);
void _wf_append(const char *path, const char *text);
int _wf_exists(const char *path);

#endif
