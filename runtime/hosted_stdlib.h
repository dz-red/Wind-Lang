// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.
#ifndef WIND_HOSTED_STDLIB_H
#define WIND_HOSTED_STDLIB_H

int _wstd_random_int(int limit);
int _wstd_size(const char *text);
int _wstd_contains(const char *text, const char *part);
char *_wstd_slice(const char *text, int start, int count);
int _wstd_byte(const char *text, int index);
char *_wstd_hex(const char *text);
char *_wstd_basename(const char *path);
char *_wstd_join(const char *dir, const char *name);
int _wstd_is_dir(const char *path);
int _wstd_exists(const char *path);
int _wstd_mkdir(const char *path);
int _wstd_remove_file(const char *path);
char *_wstd_cwd(void);
char *_wstd_platform(void);
int _wstd_is_tty(void);
int _wstd_cpus(void);
void _wstd_yield(void);

#endif
