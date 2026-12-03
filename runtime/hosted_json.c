// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#include "hosted_json.h"
#include "hosted_alloc.h"
#include "hosted.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { WJ_NUL, WJ_BOO, WJ_INT, WJ_FRC, WJ_STR, WJ_ARR, WJ_OBJ } JsonKind;
struct _wj { JsonKind t; long i; double f; char *s; _wj **el; char **ky; int n; };

#ifndef WIND_USE_BOEHM
static void trace_json(const void *data, WindGcVisit visit, void *context) {
    const _wj *j = data;
    visit(context, j->s); visit(context, j->el); visit(context, j->ky);
    for (int i = 0; i < j->n; i++) {
        visit(context, j->el[i]);
        if (j->ky) visit(context, j->ky[i]);
    }
}

void _wj_trace_slots(const volatile void *data, size_t n, WindGcVisit visit, void *context) {
    _wj *const volatile *slots = data;
    for (size_t i = 0; i < n; i++) visit(context, slots[i]);
}
#endif

static _wj *make_json(JsonKind kind) {
    _wj *json = wind_str_alloc_traced(sizeof *json, trace_json);
    *json = (_wj){.t = kind};
    return json;
}

static void skip_ws(const char **p) { while (**p && strchr(" \t\n\r", **p)) (*p)++; }

static char *parse_string(const char **p) {
    (*p)++;
    WindTextBuffer b = {0};
    while (**p && **p != '"') {
        char ch = *(*p)++;
        if (ch == '\\') {
            if (!**p) break;
            ch = *(*p)++;
            if (ch == 'n') ch = '\n';
            else if (ch == 't') ch = '\t';
            else if (ch == 'r') ch = '\r';
        }
        wind_text_char(&b, ch);
    }
    if (**p == '"') (*p)++;
    wind_text_char(&b, 0);
    return b.p;
}

static _wj *parse_value(const char **p);

static _wj *parse_children(const char **p, int object) {
    char close = object ? '}' : ']';
    (*p)++;
    _wj *json = make_json(object ? WJ_OBJ : WJ_ARR);
    skip_ws(p);
    if (**p == close) { (*p)++; return json; }
    int cap = 4;
    if (object) json->ky = wind_str_alloc((size_t)cap * sizeof *json->ky);
    json->el = wind_str_alloc((size_t)cap * sizeof *json->el);
    for (;;) {
        char *key = NULL;
        if (object) {
            skip_ws(p);
            if (!**p) break;
            key = parse_string(p);
            skip_ws(p);
            if (**p == ':') (*p)++;
        }
        _wj *value = parse_value(p);
        if (json->n == cap) {
            cap *= 2;
            if (object) json->ky = wind_str_grow(json->ky, (size_t)json->n * sizeof *json->ky,
                                                (size_t)cap * sizeof *json->ky);
            json->el = wind_str_grow(json->el, (size_t)json->n * sizeof *json->el,
                                    (size_t)cap * sizeof *json->el);
        }
        if (object) json->ky[json->n] = key;
        json->el[json->n++] = value;
        skip_ws(p);
        if (**p != ',') break;
        (*p)++;
    }
    if (**p == close) (*p)++;
    return json;
}

static _wj *parse_value(const char **p) {
    skip_ws(p);
    if (**p == '"') { _wj *j = make_json(WJ_STR); j->s = parse_string(p); return j; }
    if (**p == '{' || **p == '[') return parse_children(p, **p == '{');
    if (!strncmp(*p, "true", 4)) { *p += 4; _wj *j = make_json(WJ_BOO); j->i = 1; return j; }
    if (!strncmp(*p, "false", 5)) { *p += 5; return make_json(WJ_BOO); }
    if (!strncmp(*p, "null", 4)) { *p += 4; return make_json(WJ_NUL); }
    char *end;
    double value = strtod(*p, &end);
    JsonKind kind = WJ_INT;
    for (const char *q = *p; q < end; q++) if (*q == '.' || *q == 'e' || *q == 'E') kind = WJ_FRC;
    _wj *json = make_json(kind);
    if (kind == WJ_FRC) json->f = value;
    else json->i = (long)value;
    *p = end;
    return json;
}

_wj *_wj_parse(const char *text) { return parse_value(&text); }

static _wj null_json;
static int find_key(_wj *j, const char *key) {
    if (j && j->t == WJ_OBJ)
        for (int i = 0; i < j->n; i++) if (!strcmp(j->ky[i], key)) return i;
    return -1;
}
_wj *_wj_get(_wj *j, const char *key) { int i = find_key(j, key); return i < 0 ? &null_json : j->el[i]; }
_wj *_wj_at(_wj *j, int i) { return j && j->t == WJ_ARR && i >= 0 && i < j->n ? j->el[i] : &null_json; }
int _wj_has(_wj *j, const char *key) { return find_key(j, key) >= 0; }
long _wj_int(_wj *j) {
    if (!j) return 0;
    switch (j->t) {
        case WJ_INT: case WJ_BOO: return j->i;
        case WJ_FRC: return (long)j->f;
        case WJ_STR: return strtol(j->s, NULL, 10);
        default: return 0;
    }
}
double _wj_frac(_wj *j) {
    if (!j) return 0;
    switch (j->t) {
        case WJ_FRC: return j->f;
        case WJ_INT: case WJ_BOO: return (double)j->i;
        case WJ_STR: return strtod(j->s, NULL);
        default: return 0;
    }
}
int _wj_bool(_wj *j) { return j && j->t != WJ_NUL && (j->t != WJ_BOO && j->t != WJ_INT ? 1 : j->i != 0); }
int _wj_len(_wj *j) { return !j ? 0 : j->t == WJ_ARR || j->t == WJ_OBJ ? j->n : j->t == WJ_STR ? (int)strlen(j->s) : 0; }
char *_wj_type(_wj *j) {
    static char *names[] = {"null", "bool", "int", "frac", "str", "array", "object"};
    return names[j ? j->t : WJ_NUL];
}

static void quote(WindTextBuffer *b, const char *text) {
    wind_text_char(b, '"');
    for (; *text; text++) {
        switch (*text) {
            case '"': wind_text_append(b, "\\\""); break;
            case '\\': wind_text_append(b, "\\\\"); break;
            case '\n': wind_text_append(b, "\\n"); break;
            case '\t': wind_text_append(b, "\\t"); break;
            case '\r': wind_text_append(b, "\\r"); break;
            default: wind_text_char(b, *text); break;
        }
    }
    wind_text_char(b, '"');
}

static void encode(WindTextBuffer *b, _wj *j) {
    char tmp[64];
    switch (j ? j->t : WJ_NUL) {
        case WJ_NUL: wind_text_append(b, "null"); break;
        case WJ_BOO: wind_text_append(b, j->i ? "true" : "false"); break;
        case WJ_INT: snprintf(tmp, sizeof tmp, "%ld", j->i); wind_text_append(b, tmp); break;
        case WJ_FRC: snprintf(tmp, sizeof tmp, "%g", j->f); wind_text_append(b, tmp); break;
        case WJ_STR: quote(b, j->s); break;
        case WJ_ARR: case WJ_OBJ: {
            int object = j->t == WJ_OBJ;
            wind_text_char(b, object ? '{' : '[');
            for (int i = 0; i < j->n; i++) {
                if (i) wind_text_char(b, ',');
                if (object) { quote(b, j->ky[i]); wind_text_char(b, ':'); }
                encode(b, j->el[i]);
            }
            wind_text_char(b, object ? '}' : ']');
            break;
        }
    }
}

char *_wj_encode(_wj *j) { WindTextBuffer b = {0}; encode(&b, j); wind_text_char(&b, 0); return b.p; }
char *_wj_str(_wj *j) {
    if (!j) return wstr_dup("");
    switch (j->t) {
        case WJ_STR: return j->s;
        case WJ_INT: return wstr_from_int(j->i);
        case WJ_BOO: return wstr_dup(j->i ? "true" : "false");
        case WJ_FRC: return wstr_from_frac(j->f);
        case WJ_NUL: return wstr_dup("null");
        default: return _wj_encode(j);
    }
}

static char *encode_collection(_wl *list, _wd *dict, JsonKind kind) {
    WindTextBuffer b = {0};
    wind_text_char(&b, list ? '[' : '{');
    int pos = 0, bucket = 0;
    _wde *entry = dict ? _wd_next(dict, &bucket, NULL) : NULL;
    while (list ? pos < list->len : entry != NULL) {
        if (pos) wind_text_char(&b, ',');
        if (dict) { quote(&b, (const char *)(uintptr_t)entry->key); wind_text_char(&b, ':'); }
        char tmp[64];
        if (kind == WJ_STR) quote(&b, list ? _wl_get_str(list, pos) : (const char *)(uintptr_t)entry->val);
        else {
            if (kind == WJ_INT) snprintf(tmp, sizeof tmp, "%d", list ? _wl_get_int(list, pos) : (int)entry->val);
            else snprintf(tmp, sizeof tmp, "%g", list ? _wl_get_frac(list, pos) : _wd_unpackf(entry->val));
            wind_text_append(&b, tmp);
        }
        pos++;
        if (dict) entry = _wd_next(dict, &bucket, entry);
    }
    wind_text_char(&b, list ? ']' : '}'); wind_text_char(&b, 0);
    return b.p;
}

char *_wj_enc_list_str(_wl *list) { return encode_collection(list, NULL, WJ_STR); }
char *_wj_enc_list_int(_wl *list) { return encode_collection(list, NULL, WJ_INT); }
char *_wj_enc_list_frac(_wl *list) { return encode_collection(list, NULL, WJ_FRC); }
char *_wj_enc_dict_str(_wd *dict) { return encode_collection(NULL, dict, WJ_STR); }
char *_wj_enc_dict_int(_wd *dict) { return encode_collection(NULL, dict, WJ_INT); }
char *_wj_enc_dict_frac(_wd *dict) { return encode_collection(NULL, dict, WJ_FRC); }
