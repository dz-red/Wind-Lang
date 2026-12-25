// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_NAMEINDEX_H
#define WIND_NAMEINDEX_H

#include <stddef.h>

typedef struct { const char *name; int ordinal; } WindNameEntry;
typedef struct { WindNameEntry *items; int count; } WindNameIndex;
typedef struct { int begin, end; } WindNameRange;

WindNameEntry *wind_name_entries(int count);
void wind_name_sort(WindNameIndex *index);
WindNameRange wind_name_range(const WindNameIndex *index, const char *prefix, size_t length, const char *suffix);

#endif
