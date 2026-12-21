// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#include "hosted_json.h"
#include "hosted_alloc.h"
#include "hosted.h"
#include "hosted_control.h"
#include "hosted_numeric.h"
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { WJ_NUL, WJ_BOO, WJ_INT, WJ_FRC, WJ_STR, WJ_ARR, WJ_OBJ } JsonKind;
typedef struct { char *p; size_t len; } JsonText;
struct _wj { JsonKind t; int boolean; JsonText text; _wj **el; JsonText *ky; int n; };
enum { JSON_DEPTH_LIMIT = 128 };

#ifndef WIND_USE_BOEHM
static void trace_json(const void *data, WindGcVisit visit, void *context) {
    const _wj *j = data;
    visit(context, j->text.p); visit(context, j->el); visit(context, j->ky);
    for (int i = 0; i < j->n; i++) {
        visit(context, j->el[i]);
        if (j->ky) visit(context, j->ky[i].p);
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

static _Noreturn void invalid_json(void) { _wt_throw("invalid JSON"); }

static unsigned hex4(const char **p) {
    unsigned value = 0;
    for (int i = 0; i < 4; i++) {
        unsigned char c = **p;
        if (c >= '0' && c <= '9') value = value * 16 + c - '0';
        else if (c >= 'a' && c <= 'f') value = value * 16 + c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') value = value * 16 + c - 'A' + 10;
        else invalid_json();
        ++*p;
    }
    return value;
}

static void utf8(WindTextBuffer *b, unsigned value) {
    if (value < 0x80) wind_text_char(b, (char)value);
    else {
        if (value >= 0x10000) {
            wind_text_char(b, (char)(0xf0 | value >> 18));
            wind_text_char(b, (char)(0x80 | (value >> 12 & 0x3f)));
        } else if (value >= 0x800) wind_text_char(b, (char)(0xe0 | value >> 12));
        else wind_text_char(b, (char)(0xc0 | value >> 6));
        if (value >= 0x800) wind_text_char(b, (char)(0x80 | (value >> 6 & 0x3f)));
        wind_text_char(b, (char)(0x80 | (value & 0x3f)));
    }
}

static JsonText parse_string(const char **p) {
    if (**p != '"') invalid_json();
    (*p)++;
    WindTextBuffer b = {0};
    while (**p != '"') {
        unsigned char ch = **p;
        if (ch < 0x20) invalid_json();
        ++*p;
        if (ch == '\\') {
            ch = **p;
            if (!ch) invalid_json();
            ++*p;
            switch (ch) {
                case '"': case '\\': case '/': break;
                case 'b': ch = '\b'; break;
                case 'f': ch = '\f'; break;
                case 'n': ch = '\n'; break;
                case 't': ch = '\t'; break;
                case 'r': ch = '\r'; break;
                case 'u': {
                    unsigned value = hex4(p);
                    if (value >= 0xd800 && value <= 0xdbff) {
                        if ((*p)[0] != '\\' || (*p)[1] != 'u') invalid_json();
                        *p += 2;
                        unsigned low = hex4(p);
                        if (low < 0xdc00 || low > 0xdfff) invalid_json();
                        value = 0x10000 + ((value - 0xd800) << 10) + low - 0xdc00;
                    } else if (value >= 0xdc00 && value <= 0xdfff) invalid_json();
                    utf8(&b, value);
                    continue;
                }
                default: invalid_json();
            }
        } else if (ch >= 0x80) {
            unsigned n = ch >= 0xc2 && ch <= 0xdf ? 1 : ch >= 0xe0 && ch <= 0xef ? 2 :
                         ch >= 0xf0 && ch <= 0xf4 ? 3 : 0;
            if (!n) invalid_json();
            unsigned value = ch & (0x7f >> (n + 1));
            unsigned min = n == 1 ? 0x80 : n == 2 ? 0x800 : 0x10000;
            for (unsigned i = 0; i < n; i++) {
                unsigned char next = **p;
                if ((next & 0xc0) != 0x80) invalid_json();
                ++*p;
                value = (value << 6) | (next & 0x3f);
            }
            if (value < min || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) invalid_json();
            utf8(&b, value);
            continue;
        }
        wind_text_char(&b, (char)ch);
    }
    ++*p;
    wind_text_char(&b, 0);
    return (JsonText){b.p, b.n - 1};
}

static _wj *parse_value(const char **p, unsigned depth);

static _wj *parse_children(const char **p, int object, unsigned depth) {
    if (depth == JSON_DEPTH_LIMIT) _wt_throw("JSON nesting exceeds 128 containers");
    char close = object ? '}' : ']';
    (*p)++;
    _wj *json = make_json(object ? WJ_OBJ : WJ_ARR);
    skip_ws(p);
    if (**p == close) { (*p)++; return json; }
    size_t cap = 0;
    for (;;) {
        JsonText key = {0};
        if (object) {
            skip_ws(p);
            key = parse_string(p);
            skip_ws(p);
            if (**p != ':') invalid_json();
            ++*p;
        }
        _wj *value = parse_value(p, depth + 1);
        if ((size_t)json->n == cap) {
            size_t max = SIZE_MAX / (object ? sizeof *json->ky : sizeof *json->el);
            if (max > INT_MAX) max = INT_MAX;
            if (cap == max) _wt_fatal("JSON collection is too large");
            cap = !cap ? 4 : cap > max / 2 ? max : cap * 2;
            if (object) json->ky = wind_str_grow(json->ky, (size_t)json->n * sizeof *json->ky,
                                                (size_t)cap * sizeof *json->ky);
            json->el = wind_str_grow(json->el, (size_t)json->n * sizeof *json->el,
                                    (size_t)cap * sizeof *json->el);
        }
        if (object) json->ky[json->n] = key;
        json->el[json->n++] = value;
        skip_ws(p);
        if (**p == close) { ++*p; return json; }
        if (**p != ',') invalid_json();
        ++*p;
    }
}

static int digit(char c) { return c >= '0' && c <= '9'; }

static JsonKind scan_number(const char **p) {
    const char *q = *p;
    if (*q == '-') ++q;
    if (!digit(*q)) invalid_json();
    if (*q == '0') ++q;
    else do { ++q; } while (digit(*q));
    JsonKind kind = WJ_INT;
    if (*q == '.') {
        kind = WJ_FRC;
        if (!digit(*++q)) invalid_json();
        do { ++q; } while (digit(*q));
    }
    if (*q == 'e' || *q == 'E') {
        kind = WJ_FRC;
        ++q;
        if (*q == '+' || *q == '-') ++q;
        if (!digit(*q)) invalid_json();
        do { ++q; } while (digit(*q));
    }
    *p = q;
    return kind;
}

static _wj *parse_value(const char **p, unsigned depth) {
    skip_ws(p);
    if (**p == '"') { _wj *j = make_json(WJ_STR); j->text = parse_string(p); return j; }
    if (**p == '{' || **p == '[') return parse_children(p, **p == '{', depth);
    if (!strncmp(*p, "true", 4)) { *p += 4; _wj *j = make_json(WJ_BOO); j->boolean = 1; return j; }
    if (!strncmp(*p, "false", 5)) { *p += 5; return make_json(WJ_BOO); }
    if (!strncmp(*p, "null", 4)) { *p += 4; return make_json(WJ_NUL); }
    const char *start = *p;
    JsonKind kind = scan_number(p);
    _wj *json = make_json(kind);
    size_t len = (size_t)(*p - start);
    char *number = wind_str_alloc(len + 1);
    memcpy(number, start, len);
    number[len] = '\0';
    json->text = (JsonText){number, len};
    return json;
}

_wj *_wj_parse(const char *text) {
    if (!text) invalid_json();
    _wj *json = parse_value(&text, 0);
    skip_ws(&text);
    if (*text) invalid_json();
    return json;
}

static _wj null_json;
static int find_key(_wj *j, const char *key) {
    if (j && j->t == WJ_OBJ) {
        size_t len = strlen(key);
        for (int i = 0; i < j->n; i++)
            if (j->ky[i].len == len && !memcmp(j->ky[i].p, key, len)) return i;
    }
    return -1;
}
_wj *_wj_get(_wj *j, const char *key) { int i = find_key(j, key); return i < 0 ? &null_json : j->el[i]; }
_wj *_wj_at(_wj *j, int i) { return j && j->t == WJ_ARR && i >= 0 && i < j->n ? j->el[i] : &null_json; }
int _wj_has(_wj *j, const char *key) { return find_key(j, key) >= 0; }
static int number_int(const char *p, int32_t *out) {
    int negative = *p == '-';
    p += negative;
    size_t fraction = 0, significant = 0, trailing = 0;
    uint64_t value = 0;
    for (int after_dot = 0; digit(*p) || *p == '.'; ++p) {
        if (*p == '.') { after_dot = 1; continue; }
        fraction += after_dot;
        if (*p == '0') {
            if (significant) ++trailing;
        } else {
            if (trailing >= 10 - significant) return 0;
            while (trailing) { value *= 10; ++significant; --trailing; }
            value = value * 10 + (unsigned)(*p - '0');
            ++significant;
        }
    }
    if (!significant) { *out = 0; return 1; }
    size_t exponent = 0;
    int negative_exponent = 0;
    if (*p) {
        ++p;
        negative_exponent = *p == '-';
        if (*p == '+' || *p == '-') ++p;
        for (; *p; ++p) {
            unsigned d = (unsigned)(*p - '0');
            if (exponent > (SIZE_MAX - d) / 10) return 0;
            exponent = exponent * 10 + d;
        }
    }
    /* Конечные нули компенсируют отрицательную степень без округления. */
    size_t shift;
    if (negative_exponent) {
        if (trailing < fraction || trailing - fraction < exponent) return 0;
        shift = trailing - fraction - exponent;
    } else if (trailing < fraction) {
        if (exponent < fraction - trailing) return 0;
        shift = exponent - (fraction - trailing);
    } else {
        if (exponent > 10 || trailing - fraction > 10) return 0;
        shift = exponent + (trailing - fraction);
    }
    if (shift > 10 - significant) return 0;
    for (size_t i = 0; i < shift; ++i) value *= 10;
    if (value > (uint64_t)INT32_MAX + (unsigned)negative) return 0;
    *out = negative ? (int32_t)-(int64_t)value : (int32_t)value;
    return 1;
}

int _wj_int(_wj *j) {
    int32_t result;
    if (j) switch (j->t) {
        case WJ_BOO: return j->boolean;
        case WJ_INT: case WJ_FRC:
            if (number_int(j->text.p, &result)) return result;
            break;
        case WJ_STR:
            if (!memchr(j->text.p, 0, j->text.len) && wind_parse_int32(j->text.p, &result)) return result;
            break;
        default: break;
    }
    _wt_throw("JSON value cannot be converted to int");
}

double _wj_frac(_wj *j) {
    if (!j) _wt_throw("JSON value cannot be converted to frac");
    if (j->t == WJ_BOO) return j->boolean;
    if (j->t != WJ_INT && j->t != WJ_FRC && j->t != WJ_STR)
        _wt_throw("JSON value cannot be converted to frac");
    double value;
    if (memchr(j->text.p, 0, j->text.len) || !wind_parse_frac64(j->text.p, &value) || !isfinite(value))
        _wt_throw("JSON value cannot be converted to frac");
    return value;
}

int _wj_bool(_wj *j) {
    if (!j || j->t == WJ_NUL) return 0;
    if (j->t == WJ_BOO) return j->boolean;
    if (j->t != WJ_INT) return 1;
    const char *p = j->text.p;
    return strcmp(p + (*p == '-'), "0") != 0;
}

int _wj_len(_wj *j) {
    if (!j) return 0;
    if (j->t == WJ_ARR || j->t == WJ_OBJ) return j->n;
    if (j->t != WJ_STR) return 0;
    if (j->text.len > INT_MAX) _wt_throw("JSON string length does not fit in int");
    return (int)j->text.len;
}
char *_wj_type(_wj *j) {
    static char *names[] = {"null", "bool", "int", "frac", "str", "array", "object"};
    return names[j ? j->t : WJ_NUL];
}

static void quote_n(WindTextBuffer *b, const char *text, size_t len) {
    const char *hex = "0123456789abcdef";
    wind_text_char(b, '"');
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = text[i];
        switch (ch) {
            case '"': wind_text_append(b, "\\\""); break;
            case '\\': wind_text_append(b, "\\\\"); break;
            case '\n': wind_text_append(b, "\\n"); break;
            case '\t': wind_text_append(b, "\\t"); break;
            case '\r': wind_text_append(b, "\\r"); break;
            default:
                if (ch < 0x20) {
                    wind_text_append(b, "\\u00");
                    wind_text_char(b, hex[ch >> 4]);
                    wind_text_char(b, hex[ch & 15]);
                } else wind_text_char(b, (char)ch);
                break;
        }
    }
    wind_text_char(b, '"');
}

static void quote(WindTextBuffer *b, const char *text) { quote_n(b, text, strlen(text)); }

static void encode(WindTextBuffer *b, _wj *j, unsigned depth) {
    switch (j ? j->t : WJ_NUL) {
        case WJ_NUL: wind_text_append(b, "null"); break;
        case WJ_BOO: wind_text_append(b, j->boolean ? "true" : "false"); break;
        case WJ_INT: case WJ_FRC: wind_text_append(b, j->text.p); break;
        case WJ_STR: quote_n(b, j->text.p, j->text.len); break;
        case WJ_ARR: case WJ_OBJ: {
            if (depth == JSON_DEPTH_LIMIT) _wt_throw("JSON nesting exceeds 128 containers");
            int object = j->t == WJ_OBJ;
            wind_text_char(b, object ? '{' : '[');
            for (int i = 0; i < j->n; i++) {
                if (i) wind_text_char(b, ',');
                if (object) { quote_n(b, j->ky[i].p, j->ky[i].len); wind_text_char(b, ':'); }
                encode(b, j->el[i], depth + 1);
            }
            wind_text_char(b, object ? '}' : ']');
            break;
        }
    }
}

char *_wj_encode(_wj *j) { WindTextBuffer b = {0}; encode(&b, j, 0); wind_text_char(&b, 0); return b.p; }
char *_wj_str(_wj *j) {
    if (!j) return wstr_dup("");
    switch (j->t) {
        case WJ_STR:
            if (memchr(j->text.p, 0, j->text.len)) _wt_throw("JSON string contains a NUL character");
            return j->text.p;
        case WJ_INT: case WJ_FRC: return j->text.p;
        case WJ_BOO: return wstr_dup(j->boolean ? "true" : "false");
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
            else {
                double value = list ? _wl_get_frac(list, pos) : _wd_unpackf(entry->val);
                if (!isfinite(value)) _wt_throw("non-finite frac cannot be encoded as JSON");
                snprintf(tmp, sizeof tmp, "%g", value);
            }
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
