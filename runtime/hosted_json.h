// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef WIND_HOSTED_JSON_H
#define WIND_HOSTED_JSON_H

#include "collections_gc.h"

typedef struct _wj _wj;
_wj *_wj_parse(const char *text);
_wj *_wj_get(_wj *json, const char *key);
_wj *_wj_at(_wj *json, int index);
int _wj_has(_wj *json, const char *key);
long _wj_int(_wj *json);
double _wj_frac(_wj *json);
int _wj_bool(_wj *json);
int _wj_len(_wj *json);
char *_wj_type(_wj *json);
char *_wj_encode(_wj *json);
char *_wj_str(_wj *json);
char *_wj_enc_dict_str(_wd *dict);
char *_wj_enc_dict_int(_wd *dict);
char *_wj_enc_dict_frac(_wd *dict);
char *_wj_enc_list_str(_wl *list);
char *_wj_enc_list_int(_wl *list);
char *_wj_enc_list_frac(_wl *list);
#ifndef WIND_USE_BOEHM
void _wj_trace_slots(const volatile void *slot, size_t count, WindGcVisit visit, void *context);
#endif

#endif
