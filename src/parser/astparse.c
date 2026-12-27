// SPDX-License-Identifier: GPL-3.0-only

#include <stdarg.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include "parser/astparse.h"
#include "common/typebridge.h"

typedef struct {
    const char *source, *decoded;
    int line, col;
} StringPosition;

typedef struct InterpolationOrigin {
    StringPosition start;
    const struct InterpolationOrigin *parent;
} InterpolationOrigin;

typedef struct TokenStream {
    Token *tokens;
    int count;
    struct TokenStream *previous;
} TokenStream;

typedef struct {
    jmp_buf failure;
    void **owned;
    size_t count, capacity;
    TokenStream *streams;
} ParseState;

typedef struct {
    Token  *toks;
    int     count;
    int     pos;
    ParseState *state;
    WindDiagnostics *diags;
    const WindSource *source;
    const InterpolationOrigin *origin;
    WindTargetMode target;
    int constructor;
} P;

static void *own(P *p, void *memory) {
    ParseState *s = p->state;
    if (s->count == s->capacity) {
        s->capacity = s->capacity ? s->capacity * 2 : 64;
        s->owned = realloc(s->owned, s->capacity * sizeof *s->owned);
        if (!s->owned) { perror("realloc"); exit(1); }
    }
    s->owned[s->count++] = memory;
    return memory;
}

static size_t owned_index(const ParseState *s, const void *memory) {
    for (size_t i = s->count; i-- > 0;)
        if (s->owned[i] == memory) return i;
    abort();
}

static void *resize_owned(P *p, void *memory, size_t bytes) {
    size_t index = memory ? owned_index(p->state, memory) : p->state->count;
    void *result = realloc(memory, bytes);
    if (!result) { perror("realloc"); exit(1); }
    if (index == p->state->count) return own(p, result);
    p->state->owned[index] = result;
    return result;
}

static void discard(P *p, void *memory) {
    if (!memory) return;
    ParseState *s = p->state;
    size_t index = owned_index(s, memory);
    s->owned[index] = s->owned[--s->count];
    free(memory);
}

static void pop_stream(ParseState *s) {
    TokenStream *stream = s->streams;
    s->streams = stream->previous;
    wind_tokens_free(stream->tokens, stream->count);
    free(stream);
}

#define node(p, kind, ...) own(p, ast_##kind(__VA_ARGS__))

static char *dup_n(P *p, const char *s, size_t n) {
    char *r = malloc(n + 1);
    if (!r) { perror("malloc"); exit(1); }
    memcpy(r, s, n);
    r[n] = '\0';
    return own(p, r);
}

static char *dup_s(P *p, const char *s) {
    return dup_n(p, s, strlen(s));
}

static Token *tok(P *p)            { return &p->toks[p->pos]; }
static TokenKind cur(P *p)         { return p->toks[p->pos].kind; }
static TokenKind peekk(P *p, int o){
    int i = p->pos + o;
    return (i < p->count) ? p->toks[i].kind : TK_EOF;
}
static const char *peektext(P *p, int o) {
    int i = p->pos + o;
    return (i < p->count) ? p->toks[i].text : NULL;
}

static Token *adv(P *p) {
    Token *t = &p->toks[p->pos];
    if (t->kind != TK_EOF) p->pos++;
    return t;
}

static WindRange token_range(const Token *t) {
    return (WindRange){t->line, t->col, t->end_line, t->end_col};
}

static void advance_string_position(StringPosition *p, const char *to) {
    while (p->decoded < to) {
        int bytes = *p->source == '\\' ? 2 : 1;
        for (int i = 0; i < bytes; i++) {
            if (*p->source++ == '\n') { p->line++; p->col = 1; }
            else p->col++;
        }
        p->decoded++;
    }
}

static void original_position(const InterpolationOrigin *origin, int *line, int *col) {
    for (; origin; origin = origin->parent) {
        StringPosition position = origin->start;
        const char *at = position.decoded;
        for (int n = 1; n < *line; n++) at = strchr(at, '\n') + 1;
        advance_string_position(&position, at + (*col - 1));
        *line = position.line;
        *col = position.col;
    }
}

static WindRange original_range(const P *p, WindRange range) {
    original_position(p->origin, &range.line, &range.col);
    original_position(p->origin, &range.end_line, &range.end_col);
    return range;
}

static _Noreturn void parse_error_detail(P *p, const Token *t, const char *message,
                                        const char *explanation, const char *suggestions) {
    if (t->problem) message = t->problem;
    char nested[280];
    if (p->origin) {
        snprintf(nested, sizeof nested, "in ${…}: %s", message);
        message = nested;
    }
    wind_diag_emit(p->diags, &(WindDiagnostic){
        .code = t->problem && !p->origin ? WD_LEX : WD_PARSE, .source = p->source,
        .primary = original_range(p, token_range(t)), .message = message,
        .explanation = t->problem ? NULL : explanation,
        .suggestions = t->problem ? NULL : suggestions
    });
    longjmp(p->state->failure, 1);
}

static _Noreturn void parse_error(P *p, const Token *t, const char *message) {
    parse_error_detail(p, t, message, NULL, NULL);
}

static _Noreturn void perr(P *p, const char *fmt, ...) {
    char message[256];
    va_list ap; va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    parse_error(p, tok(p), message);
}

static int accept(P *p, TokenKind k) {
    if (cur(p) == k) { adv(p); return 1; }
    return 0;
}
static Token *expect(P *p, TokenKind k, const char *what) {
    if (cur(p) != k)
        perr(p, "expected %s, got %s", what, wind_token_kind_name(cur(p)));
    return adv(p);
}
static void skipnl(P *p)   { while (cur(p) == TK_NEWLINE) adv(p); }

static void expect_eol(P *p) {
    if (cur(p) == TK_NEWLINE) { adv(p); return; }
    if (cur(p) == TK_EOF || cur(p) == TK_RBRACE) return;
    perr(p, "expected end of line or '}', got %s", wind_token_kind_name(cur(p)));
}

static int accept_after_newlines(P *p, TokenKind k) {
    int offset = 0;
    while (peekk(p, offset) == TK_NEWLINE) offset++;
    if (peekk(p, offset) != k) return 0;
    skipnl(p);
    return accept(p, k);
}

static int is_scalar_type(TokenKind k) {
    return k == TK_KW_INT || k == TK_KW_FRAC || k == TK_KW_STR || k == TK_KW_BOOL ||
           k == TK_TYPE_I32 || k == TK_TYPE_U32 || k == TK_TYPE_U8;
}
static TokenKind type_at(P *p) {
    TokenKind k = cur(p);
    if (k == TK_IDENT) {
        TokenKind fixed = wind_fixed_integer_type(tok(p)->text);
        if (fixed != TK_BAD) return fixed;
    }
    return k;
}
static int at_pointer_type(P *p) {
    return p->target == WIND_TARGET_FREESTANDING && cur(p) == TK_IDENT &&
           !strcmp(tok(p)->text, "ptr") && peekk(p, 1) == TK_LBRACKET;
}

static TypeSyntax expect_scalar_type(P *p, const char *what) {
    WindRange range = token_range(tok(p));
    if (at_pointer_type(p)) {
        adv(p); adv(p);
        TokenKind pointer = wind_pointer_type(type_at(p));
        if (pointer == TK_BAD)
            perr(p, "pointer element type must be `i32`, `u32`, or `u8`");
        adv(p);
        const Token *close = expect(p, TK_RBRACKET, "']' after pointer element type");
        range.end_line = close->end_line;
        range.end_col = close->end_col;
        return wind_type_syntax(pointer, original_range(p, range));
    }
    TokenKind k = type_at(p);
    if (!is_scalar_type(k))
        perr(p, "expected type (%s), got %s", what, wind_token_kind_name(cur(p)));
    adv(p);
    return wind_type_syntax(k, original_range(p, range));
}

static WindOwnership ownership_at(P *p) {
    if (p->target == WIND_TARGET_FREESTANDING || cur(p) != TK_IDENT || peekk(p, 1) != TK_LT)
        return WIND_LOCAL;
    const char *name = tok(p)->text;
    if (!strcmp(name, "unique")) return WIND_UNIQUE;
    if (!strcmp(name, "frozen")) return WIND_FROZEN;
    if (!strcmp(name, "borrow")) return WIND_BORROW;
    if (!strcmp(name, "borrow_mut")) return WIND_BORROW_MUT;
    return WIND_LOCAL;
}

static TypeSyntax signature_type(P *p, const char *what, int parameter) {
    if (p->target != WIND_TARGET_FREESTANDING && cur(p) == TK_IDENT && !strcmp(tok(p)->text, "Condvar"))
        return (TypeSyntax){.spelling = "Condvar", .range = token_range(adv(p))};
    if (p->target != WIND_TARGET_FREESTANDING && cur(p) == TK_IDENT && peekk(p, 1) == TK_LT &&
        (!strcmp(tok(p)->text, "Atomic") || !strcmp(tok(p)->text, "Channel") || !strcmp(tok(p)->text, "Mutex"))) {
        Token *name = adv(p);
        adv(p);
        if (peekk(p, 1) == TK_LT && !ownership_at(p)) perr(p, "nested synchronization type");
        TypeSyntax inner = signature_type(p, "shared value type", 0);
        if (inner.shared || inner.ownership == WIND_BORROW || inner.ownership == WIND_BORROW_MUT)
            perr(p, "invalid shared value type");
        expect(p, TK_GT, "'>' after shared value type");
        inner.shared = !strcmp(name->text, "Atomic") ? WT_ATOMIC_INT :
                       !strcmp(name->text, "Mutex") ? WT_MUTEX_INT : WT_CHANNEL_INT;
        inner.payload_ownership = inner.ownership;
        inner.ownership = WIND_LOCAL;
        return inner;
    }
    WindOwnership ownership = ownership_at(p);
    if (ownership) {
        adv(p);
        adv(p);
        if (ownership_at(p)) perr(p, "nested ownership qualifiers are not supported");
        TypeSyntax inner;
        if (accept(p, TK_KW_DICT)) {
            expect(p, TK_LBRACKET, "'[' after dict");
            TypeSyntax key = expect_scalar_type(p, "dictionary key type");
            expect(p, TK_COMMA, "',' between dictionary types");
            inner = expect_scalar_type(p, "dictionary value type");
            expect(p, TK_RBRACKET, "']' after dictionary type");
            inner.dictionary = 1;
            inner.dict_key = wind_builtin_type(key);
        } else inner = signature_type(p, what, 0);
        while (cur(p) == TK_DOT && peekk(p, 1) == TK_KW_LIST) {
            adv(p); adv(p);
            if (++inner.list_depth > 64) perr(p, "list type nesting exceeds 64 levels");
        }
        expect(p, TK_GT, "'>' after ownership type");
        inner.ownership = ownership;
        return inner;
    }
    if (cur(p) != TK_IDENT || is_scalar_type(type_at(p)) || at_pointer_type(p))
        return expect_scalar_type(p, what);
    Token *start = adv(p), *last = start;
    size_t n = strlen(start->text);
    int parts = 0;
    while (peekk(p, parts) == TK_DOT && peekk(p, parts + 1) == TK_IDENT &&
           (!parameter || peekk(p, parts + 2) == TK_DOT)) {
        n += 1 + strlen(peektext(p, parts + 1));
        parts += 2;
    }
    char *name = resize_owned(p, NULL, n + 1);
    char *end = name + strlen(start->text);
    memcpy(name, start->text, (size_t)(end - name));
    for (int i = 0; i < parts; i += 2) {
        adv(p);
        last = adv(p);
        *end++ = '.';
        size_t len = strlen(last->text);
        memcpy(end, last->text, len);
        end += len;
    }
    *end = '\0';
    return (TypeSyntax){.spelling = name, .named = 1,
                        .range = original_range(p, (WindRange){start->line, start->col, last->end_line, last->end_col})};
}

static Expr  *parse_expr(P *p);
static Expr  *parse_postfix(P *p);
static Block  parse_block(P *p);
static Stmt  *parse_stmt(P *p);

static void expr_push(P *p, Expr ***arr, int *n, int *cap, Expr *e) {
    if (*n >= *cap) {
        *cap = *cap ? *cap * 2 : 4;
        *arr = resize_owned(p, *arr, (size_t)*cap * sizeof **arr);
    }
    (*arr)[(*n)++] = e;
}

static void stmt_push(P *p, Block *block, int *cap, Stmt *s) {
    if (block->n >= *cap) {
        *cap = *cap ? *cap * 2 : 4;
        block->items = resize_owned(p, block->items, (size_t)*cap * sizeof *block->items);
    }
    block->items[block->n++] = s;
}

static Expr **parse_args(P *p, int *out_n) {
    expect(p, TK_LPAREN, "(");
    Expr **args = NULL; int n = 0, cap = 0;
    skipnl(p);
    if (cur(p) != TK_RPAREN) {
        do {
            skipnl(p);
            expr_push(p, &args, &n, &cap, parse_expr(p));
            skipnl(p);
        } while (accept(p, TK_COMMA));
    }
    skipnl(p);
    expect(p, TK_RPAREN, ")");
    *out_n = n;
    return args;
}

static Expr *parse_bracket(P *p) {
    Token *lb = tok(p);
    expect(p, TK_LBRACKET, "[");
    skipnl(p);
    if (cur(p) == TK_RBRACKET) { adv(p); return node(p, list, NULL, 0, lb->line, lb->col); }

    Expr *first = parse_expr(p);
    skipnl(p);

    if (cur(p) == TK_COLON) {
        adv(p); skipnl(p);
        Expr **keys = NULL, **vals = NULL;
        int nk = 0, kcap = 0, nv = 0, vcap = 0;
        expr_push(p, &keys, &nk, &kcap, first);
        expr_push(p, &vals, &nv, &vcap, parse_expr(p));
        skipnl(p);
        while (accept(p, TK_COMMA)) {
            skipnl(p);
            Expr *k = parse_expr(p);
            skipnl(p);
            expect(p, TK_COLON, ":");
            skipnl(p);
            Expr *v = parse_expr(p);
            expr_push(p, &keys, &nk, &kcap, k);
            expr_push(p, &vals, &nv, &vcap, v);
            skipnl(p);
        }
        expect(p, TK_RBRACKET, "]");
        return node(p, dict, keys, vals, nk, lb->line, lb->col);
    }

    Expr **items = NULL; int n = 0, cap = 0;
    expr_push(p, &items, &n, &cap, first);
    while (accept(p, TK_COMMA)) {
        skipnl(p);
        if (cur(p) == TK_RBRACKET) break;
        expr_push(p, &items, &n, &cap, parse_expr(p));
        skipnl(p);
    }
    expect(p, TK_RBRACKET, "]");
    return node(p, list, items, n, lb->line, lb->col);
}

static const char *scalar_type_word(TokenKind k) {
    switch (k) { case TK_KW_INT: return "int"; case TK_KW_FRAC: return "frac";
                 case TK_KW_STR: return "str"; case TK_KW_BOOL: return "bool";
                 default: return "?"; }
}

static void strvec_push(P *p, char ***arr, int *n, int *cap, char *s) {
    if (*n >= *cap) {
        *cap = *cap ? *cap * 2 : 4;
        *arr = resize_owned(p, *arr, (size_t)*cap * sizeof **arr);
    }
    (*arr)[(*n)++] = s;
}

static Expr *parse_interp_placeholder(P *p, StringPosition position, const char **close,
                                      WindRange *range) {
    TokenStream *stream = malloc(sizeof *stream);
    if (!stream) { perror("malloc"); exit(1); }
    stream->tokens = wind_lex_interpolation(position.decoded, &stream->count, close);
    stream->previous = p->state->streams;
    p->state->streams = stream;
    InterpolationOrigin origin = {position, p->origin};
    P sub = {.toks = stream->tokens, .count = stream->count, .state = p->state,
             .diags = p->diags, .source = p->source, .origin = &origin, .target = p->target};
    if (!*close) {
        for (int i = 0; i < sub.count; i++)
            if (sub.toks[i].problem) parse_error(&sub, &sub.toks[i], sub.toks[i].problem);
        parse_error(&sub, &sub.toks[sub.count - 1], "missing '}'");
    }
    if (cur(&sub) == TK_EOF) perr(&sub, "empty expression");
    Expr *expr = parse_expr(&sub);
    if (cur(&sub) != TK_EOF)
        perr(&sub, "extra tokens: %s", wind_token_kind_name(cur(&sub)));
    const Token *last = &sub.toks[sub.pos - 1];
    *range = original_range(&sub, (WindRange){sub.toks[0].line, sub.toks[0].col,
                                             last->end_line, last->end_col});
    pop_stream(p->state);
    return expr;
}

static Expr *parse_string_literal(P *p, const Token *literal) {
    const char *raw = literal->text, *opening = strstr(raw, "${");
    int line = literal->line, col = literal->col;
    if (!opening) return node(p, str, dup_s(p, raw), line, col);

    char **lits = NULL;  int nlit = 0, litcap = 0;
    Expr **exprs = NULL; int nexp = 0, expcap = 0;
    WindRange *ranges = NULL;
    StringPosition position = {literal->string_source, raw, line, col + 1};

    const char *part = raw;
    while (opening) {
        strvec_push(p, &lits, &nlit, &litcap, dup_n(p, part, (size_t)(opening - part)));
        advance_string_position(&position, opening + 2);
        const char *close;
        WindRange range;
        Expr *expr = parse_interp_placeholder(p, position, &close, &range);
        int oldcap = expcap;
        expr_push(p, &exprs, &nexp, &expcap, expr);
        if (expcap != oldcap)
            ranges = resize_owned(p, ranges, (size_t)expcap * sizeof *ranges);
        ranges[nexp - 1] = range;
        part = close + 1;
        opening = strstr(part, "${");
    }
    strvec_push(p, &lits, &nlit, &litcap, dup_s(p, part));
    return node(p, interp, lits, exprs, ranges, nexp, line, col);
}

static Expr *parse_primary(P *p) {
    Token *t = tok(p);
    switch (cur(p)) {
        case TK_LBRACE: {
            adv(p);
            Expr *e = own(p, calloc(1, sizeof *e));
            if (!e) { perror("calloc"); exit(1); }
            e->kind = EX_STRUCT; e->line = t->line; e->col = t->col;
            int cap = 0;
            skipnl(p);
            while (cur(p) != TK_RBRACE) {
                Token *field = expect(p, TK_IDENT, "structure field name");
                expect(p, TK_COLON, "':' after field name");
                skipnl(p);
                if (e->as.structure.n == cap) {
                    cap = cap ? cap * 2 : 4;
                    e->as.structure.names = resize_owned(p, e->as.structure.names, (size_t)cap * sizeof(char *));
                    e->as.structure.values = resize_owned(p, e->as.structure.values, (size_t)cap * sizeof(Expr *));
                    e->as.structure.slots = resize_owned(p, e->as.structure.slots, (size_t)cap * sizeof(int));
                }
                int i = e->as.structure.n++;
                e->as.structure.names[i] = dup_s(p, field->text);
                e->as.structure.values[i] = parse_expr(p);
                skipnl(p);
                if (!accept(p, TK_COMMA)) break;
                skipnl(p);
            }
            expect(p, TK_RBRACE, "'}' after structure literal");
            return e;
        }
        case TK_INT_LIT: {
            adv(p);
            Expr *e = node(p, int, t->ival, t->line, t->col);
            e->integer.magnitude = t->magnitude;
            e->integer.overflow = t->magnitude_overflow;
            return e;
        }
        case TK_FRAC_LIT: adv(p); return node(p, frac, t->fval, t->line, t->col);
        case TK_KW_TRUE: case TK_KW_FALSE: {
            adv(p);
            Expr *e = node(p, int, t->kind == TK_KW_TRUE, t->line, t->col);
            e->integer.is_bool = 1;
            return e;
        }
        case TK_STR_LIT:  adv(p); return parse_string_literal(p, t);
        case TK_IDENT: {
            if (at_pointer_type(p) && peekk(p, 3) == TK_RBRACKET && peekk(p, 4) == TK_DOT) {
                TypeSyntax type = expect_scalar_type(p, "pointer type");
                adv(p);
                Token *name = expect(p, TK_IDENT, "name after type.");
                return node(p, typed, type, dup_s(p, name->text), t->line, t->col);
            }
            adv(p);
            return node(p, ident, dup_s(p, t->text), t->line, t->col);
        }
        case TK_LBRACKET: return parse_bracket(p);
        case TK_LPAREN: {
            adv(p);
            skipnl(p);
            Expr *inner = parse_expr(p);
            skipnl(p);
            expect(p, TK_RPAREN, "')'");
            return node(p, group, inner, t->line, t->col);
        }
        case TK_KW_INT: case TK_KW_FRAC: case TK_KW_STR: case TK_KW_BOOL: {
            TokenKind ty = cur(p); adv(p);
            if (cur(p) == TK_LPAREN) {
                int n = 0; Expr **args = parse_args(p, &n);
                Expr *callee = node(p, ident, dup_s(p, scalar_type_word(ty)), t->line, t->col);
                return node(p, call, callee, args, n, t->line, t->col);
            }
            if (accept(p, TK_DOT)) {
                Token *nm = expect(p, TK_IDENT, "name after type.");
                return node(p, typed, wind_type_syntax(ty, original_range(p, token_range(t))),
                            dup_s(p, nm->text), t->line, t->col);
            }
            perr(p, "expected '.' or '(' after type");
        }
        default:
            perr(p, "unexpected token in expression: %s", wind_token_kind_name(cur(p)));
    }
    return NULL;
}

static Expr *parse_postfix(P *p) {
    Expr *e = parse_primary(p);
    for (;;) {
        if (cur(p) == TK_LPAREN) {
            int n = 0; Expr **args = parse_args(p, &n);
            e = node(p, call, e, args, n, e->line, e->col);
        } else if (cur(p) == TK_LBRACKET) {
            Token *lb = tok(p); adv(p);
            Expr *idx = parse_expr(p);
            expect(p, TK_RBRACKET, "]");
            e = node(p, index, e, idx, lb->line, lb->col);
        } else if (cur(p) == TK_DOT) {
            adv(p);
            const char *field;
            if      (cur(p) == TK_KW_INT)  { field = "int";  adv(p); }
            else if (cur(p) == TK_KW_STR)  { field = "str";  adv(p); }
            else if (cur(p) == TK_KW_FRAC) { field = "frac"; adv(p); }
            else if (cur(p) == TK_KW_BOOL) { field = "bool"; adv(p); }
            else if (cur(p) == TK_KW_LIST) { field = "list"; adv(p); }
            else field = expect(p, TK_IDENT, "field name after '.'")->text;
            e = node(p, dot, e, dup_s(p, field), e->line, e->col);
        } else break;
    }
    return e;
}

static Expr *parse_unary(P *p) {
    if (cur(p) == TK_MINUS) {
        Token *t = adv(p);
        Expr *e = parse_unary(p);
        return node(p, unary, TK_MINUS, e, t->line, t->col);
    }
    return parse_postfix(p);
}

static Expr *parse_mul(P *p) {
    Expr *l = parse_unary(p);
    while (cur(p) == TK_STAR || cur(p) == TK_SLASH || cur(p) == TK_MOD) {
        Token *t = adv(p);
        Expr *r = parse_unary(p);
        l = node(p, binary, t->kind, l, r, t->line, t->col);
    }
    return l;
}

static Expr *parse_add(P *p) {
    Expr *l = parse_mul(p);
    while (cur(p) == TK_PLUS || cur(p) == TK_MINUS) {
        Token *t = adv(p);
        Expr *r = parse_mul(p);
        l = node(p, binary, t->kind, l, r, t->line, t->col);
    }
    return l;
}

static Expr *parse_cmp(P *p) {
    Expr *l = parse_add(p);
    while (cur(p) == TK_EQ || cur(p) == TK_NEQ || cur(p) == TK_LT ||
           cur(p) == TK_GT || cur(p) == TK_LE || cur(p) == TK_GE) {
        Token *t = adv(p);
        Expr *r = parse_add(p);
        l = node(p, binary, t->kind, l, r, t->line, t->col);
    }
    return l;
}

static Expr *parse_and(P *p) {
    Expr *l = parse_cmp(p);
    while (cur(p) == TK_AND) {
        Token *t = adv(p);
        Expr *r = parse_cmp(p);
        l = node(p, binary, TK_AND, l, r, t->line, t->col);
    }
    return l;
}

static Expr *parse_expr(P *p) {
    Expr *l = parse_and(p);
    while (cur(p) == TK_OR) {
        Token *t = adv(p);
        Expr *r = parse_and(p);
        l = node(p, binary, TK_OR, l, r, t->line, t->col);
    }
    return l;
}

static Stmt *parse_decl(P *p, int is_global, int line, int col) {
    TokenKind ty = type_at(p);

    if (ty == TK_KW_DICT) {
        adv(p);
        expect(p, TK_LBRACKET, "[");
        TypeSyntax kty = expect_scalar_type(p, "key type");
        expect(p, TK_COMMA, ",");
        TypeSyntax vty = expect_scalar_type(p, "value type");
        expect(p, TK_RBRACKET, "]");
        expect(p, TK_DOT, "'.' between dict[..] and name (dict[str,int].cfg)");
        Token *nm = expect(p, TK_IDENT, "dict name");
        if (cur(p) == TK_LBRACKET) {
            adv(p);
            Expr *idx = parse_expr(p);
            expect(p, TK_RBRACKET, "]");
            expect(p, TK_ASSIGN, "=");
            Expr *val = parse_expr(p);
            expect_eol(p);
            Stmt *a = node(p, stmt, ST_ASSIGN, line, col);
            Expr *base = node(p, ident, dup_s(p, nm->text), line, col);
            a->as.assign.target = node(p, index, base, idx, line, col);
            a->as.assign.op = TK_ASSIGN;
            a->as.assign.value = val;
            return a;
        }
        Stmt *s = node(p, stmt, ST_VAR_DECL, line, col);
        s->as.decl.is_global = is_global;
        s->as.decl.dtype.kind = DT_DICT;
        s->as.decl.dtype.key = kty;
        s->as.decl.dtype.val = vty;
        s->as.decl.name = dup_s(p, nm->text);
        if (accept(p, TK_ASSIGN)) s->as.decl.init = parse_expr(p);
        expect_eol(p);
        return s;
    }

    if (ty == TK_KW_LIST) {
        adv(p);
        expect(p, TK_LBRACKET, "[");
        TypeSyntax ety = expect_scalar_type(p, "list element type");
        expect(p, TK_RBRACKET, "]");
        expect(p, TK_DOT, "'.' between list[..] and name (list[int].nums)");
        Token *nm = expect(p, TK_IDENT, "list name");
        Stmt *s = node(p, stmt, ST_VAR_DECL, line, col);
        s->as.decl.is_global = is_global;
        s->as.decl.dtype.kind = DT_LIST;
        s->as.decl.dtype.list_depth = 1;
        s->as.decl.dtype.base = ety;
        s->as.decl.name = dup_s(p, nm->text);
        if (accept(p, TK_ASSIGN)) s->as.decl.init = parse_expr(p);
        expect_eol(p);
        return s;
    }

    if (ty == TK_KW_ARRAY) {
        adv(p);
        expect(p, TK_LBRACKET, "[");
        TypeSyntax ety = expect_scalar_type(p, "array element type");
        expect(p, TK_COMMA, ",");
        Expr *size = parse_expr(p);
        expect(p, TK_RBRACKET, "]");
        expect(p, TK_DOT, "'.' between array[..] and name (array[int,5].nums)");
        Token *nm = expect(p, TK_IDENT, "array name");
        expect_eol(p);
        Stmt *s = node(p, stmt, ST_VAR_DECL, line, col);
        s->as.decl.is_global = is_global;
        s->as.decl.dtype.kind = DT_ARRAY;
        s->as.decl.dtype.base = ety;
        s->as.decl.dtype.array_size = size;
        s->as.decl.name = dup_s(p, nm->text);
        return s;
    }

    if (!is_scalar_type(ty) && !at_pointer_type(p))
        perr(p, "expected declaration type, got %s", wind_token_kind_name(ty));
    TypeSyntax base_type = expect_scalar_type(p, "declaration type");
    expect(p, TK_DOT, "'.' between type and name (e.g. int.x)");

    unsigned list_depth = 0;
    while (accept(p, TK_KW_LIST)) {
        if (++list_depth > 64) perr(p, "list type nesting exceeds 64 levels");
        expect(p, TK_DOT, "'.' after list (int.list.nums)");
    }

    Token *nm = expect(p, TK_IDENT, "variable name");
    char *name = dup_s(p, nm->text);

    if (cur(p) == TK_LBRACKET) {
        if (list_depth) perr(p, "a list declaration cannot carry an array length or index");
        adv(p);
        Expr *idx = parse_expr(p);
        expect(p, TK_RBRACKET, "]");
        if (accept(p, TK_ASSIGN)) {
            Expr *val = parse_expr(p);
            expect_eol(p);
            Stmt *a = node(p, stmt, ST_ASSIGN, line, col);
            Expr *base = node(p, typed, base_type, name, line, col);
            a->as.assign.target = node(p, index, base, idx, line, col);
            a->as.assign.op = TK_ASSIGN;
            a->as.assign.value = val;
            return a;
        }
        expect_eol(p);
        Stmt *s = node(p, stmt, ST_VAR_DECL, line, col);
        s->as.decl.is_global = is_global;
        s->as.decl.dtype.kind = DT_ARRAY;
        s->as.decl.dtype.base = base_type;
        s->as.decl.dtype.array_size = idx;
        s->as.decl.name = name;
        return s;
    }

    Stmt *s = node(p, stmt, ST_VAR_DECL, line, col);
    s->as.decl.is_global = is_global;
    s->as.decl.dtype.kind = list_depth ? DT_LIST : DT_SCALAR;
    s->as.decl.dtype.list_depth = list_depth;
    s->as.decl.dtype.base = base_type;
    s->as.decl.name = name;
    if (accept(p, TK_ASSIGN)) s->as.decl.init = parse_expr(p);
    expect_eol(p);
    return s;
}

static Stmt *parse_var(P *p, int is_global, int line, int col) {
    expect(p, TK_KW_VAR, "var");
    Token *nm = expect(p, TK_IDENT, "variable name");
    expect(p, TK_ASSIGN, "=");
    Stmt *s = node(p, stmt, ST_VAR_DECL, line, col);
    s->as.decl.is_global = is_global;
    s->as.decl.dtype.kind = DT_INFER;
    s->as.decl.name = dup_s(p, nm->text);
    s->as.decl.init = parse_expr(p);
    expect_eol(p);
    return s;
}

static Stmt *parse_modified_decl(P *p, int is_global, int line, int col) {
    Token *modifier = cur(p) == TK_KW_CONST ? adv(p) : NULL;
    Stmt *s;
    if (cur(p) == TK_IDENT && !is_scalar_type(type_at(p)) && !at_pointer_type(p)) {
        TypeSyntax type = signature_type(p, "declaration type", 1);
        expect(p, TK_DOT, "'.' between type and name");
        unsigned depth = type.shared ? 0 : type.list_depth;
        while (accept(p, TK_KW_LIST)) {
            if (++depth > 64) perr(p, "list type nesting exceeds 64 levels");
            expect(p, TK_DOT, "'.' after list");
        }
        Token *name = expect(p, TK_IDENT, "variable name");
        s = node(p, stmt, ST_VAR_DECL, line, col);
        s->as.decl.is_global = is_global;
        s->as.decl.dtype.base = type;
        s->as.decl.dtype.kind = depth ? DT_LIST : DT_SCALAR;
        if (type.dictionary && !type.shared) {
            s->as.decl.dtype.kind = DT_DICT;
            s->as.decl.dtype.val = type;
            s->as.decl.dtype.key = (TypeSyntax){.spelling = wind_builtin_type_name(type.dict_key)};
        }
        s->as.decl.dtype.list_depth = depth;
        s->as.decl.name = dup_s(p, name->text);
        if (accept(p, TK_ASSIGN)) s->as.decl.init = parse_expr(p);
        expect_eol(p);
    } else s = cur(p) == TK_KW_VAR ? parse_var(p, is_global, line, col) : parse_decl(p, is_global, line, col);
    if (modifier) {
        if (s->kind != ST_VAR_DECL || !s->as.decl.init)
            parse_error(p, modifier, "a const declaration requires an initializer");
        s->as.decl.is_const = 1;
    }
    return s;
}

static void ifclause_push(P *p, IfClause **arr, int *n, int *cap, Expr *cond, Block body) {
    if (*n >= *cap) {
        *cap = *cap ? *cap * 2 : 4;
        *arr = resize_owned(p, *arr, (size_t)*cap * sizeof **arr);
    }
    (*arr)[*n].cond = cond; (*arr)[*n].body = body; (*n)++;
}

static Stmt *parse_if(P *p, int line, int col) {
    expect(p, TK_KW_IF, "if");
    IfClause *clauses = NULL; int n = 0, cap = 0;
    Block else_b = {0}; int has_else = 0;

    Expr *cond = parse_expr(p);
    Block body = parse_block(p);
    ifclause_push(p, &clauses, &n, &cap, cond, body);

    while (accept_after_newlines(p, TK_KW_ELSE)) {
        if (accept(p, TK_KW_IF)) {
            Expr *c2 = parse_expr(p);
            Block b2 = parse_block(p);
            ifclause_push(p, &clauses, &n, &cap, c2, b2);
        } else {
            else_b = parse_block(p);
            has_else = 1;
            break;
        }
    }
    expect_eol(p);
    Stmt *s = node(p, stmt, ST_IF, line, col);
    s->as.iff.clauses = clauses; s->as.iff.nclauses = n;
    s->as.iff.else_b = else_b; s->as.iff.has_else = has_else;
    return s;
}

static Stmt *parse_while(P *p, int line, int col) {
    expect(p, TK_KW_WHILE, "while");
    Expr *cond = parse_expr(p);
    Block body = parse_block(p);
    expect_eol(p);
    Stmt *s = node(p, stmt, ST_WHILE, line, col);
    s->as.whilel.cond = cond; s->as.whilel.body = body;
    return s;
}

static Stmt *parse_repeat(P *p, int line, int col) {
    expect(p, TK_KW_REPEAT, "repeat");
    Expr *count = parse_expr(p);
    Block body = parse_block(p);
    expect_eol(p);
    Stmt *s = node(p, stmt, ST_REPEAT, line, col);
    s->as.repeatl.count = count; s->as.repeatl.body = body;
    return s;
}

static Stmt *parse_loop(P *p, int line, int col) {
    expect(p, TK_KW_LOOP, "loop");
    Token *v = expect(p, TK_IDENT, "loop variable name");
    expect(p, TK_KW_IN, "in");
    Expr *coll = parse_expr(p);
    Block body = parse_block(p);
    expect_eol(p);
    Stmt *s = node(p, stmt, ST_LOOP, line, col);
    s->as.loopl.var = dup_s(p, v->text); s->as.loopl.coll = coll; s->as.loopl.body = body;
    return s;
}

static Stmt *parse_for(P *p, int line, int col) {
    expect(p, TK_KW_FOR, "for");
    Token *v = expect(p, TK_IDENT, "loop variable name");
    expect(p, TK_KW_IN, "in");
    Expr *first = parse_expr(p);
    expect(p, TK_DOTDOT, "'..' between range bounds; use 'loop' to iterate a collection");
    Expr *to = parse_expr(p);
    Block body = parse_block(p);
    expect_eol(p);
    Stmt *s = node(p, stmt, ST_FOR, line, col);
    s->as.forr.var = dup_s(p, v->text);
    s->as.forr.from = first; s->as.forr.to = to; s->as.forr.body = body;
    return s;
}

static Stmt *parse_callable(P *p, int line, int col, WindFuncLinkage linkage, const char *owner, int ctor, int body_optional) {
    Token *start = ctor ? adv(p) : expect(p, TK_KW_FUNC, "func");
    Token *nm = start;
    if (!ctor) {
        expect(p, TK_DOT, "'.' after 'func' (e.g. func.name())");
        nm = expect(p, TK_IDENT, "function name");
    }
    expect(p, TK_LPAREN, "(");
    Param *params = NULL; int nparams = 0, cap = 0;
    skipnl(p);
    if (cur(p) != TK_RPAREN) {
        do {
            skipnl(p);
            WindRange range = token_range(tok(p));
            TypeSyntax pty = signature_type(p, "parameter type", 1);
            expect(p, TK_DOT, "'.' between type and parameter name (int.x)");
            while (accept(p, TK_KW_LIST)) {
                if (++pty.list_depth > 64) perr(p, "list type nesting exceeds 64 levels");
                expect(p, TK_DOT, "'.' after list");
            }
            Token *pn = expect(p, TK_IDENT, "parameter name");
            if (nparams >= cap) {
                cap = cap ? cap * 2 : 4;
                params = resize_owned(p, params, (size_t)cap * sizeof *params);
            }
            params[nparams].type = pty;
            params[nparams].name = dup_s(p, pn->text);
            params[nparams].range = range;
            nparams++;
            skipnl(p);
        } while (accept(p, TK_COMMA));
    }
    skipnl(p);
    expect(p, TK_RPAREN, ")");
    TypeSyntax ret = wind_type_syntax(TK_KW_VOID, token_range(start));
    if (accept(p, TK_ARROW)) {
        if (ctor) perr(p, "constructor cannot declare a result type");
        if (cur(p) == TK_KW_VOID) ret = wind_type_syntax(TK_KW_VOID, token_range(adv(p)));
        else if (is_scalar_type(type_at(p)) || cur(p) == TK_IDENT) ret = signature_type(p, "return type", 0);
        else
            perr(p, "expected return type after '->', got %s", wind_token_kind_name(cur(p)));
        while (cur(p) == TK_DOT && peekk(p, 1) == TK_KW_LIST) {
            adv(p); adv(p);
            if (++ret.list_depth > 64) perr(p, "list type nesting exceeds 64 levels");
        }
    } else if (is_scalar_type(type_at(p)) || at_pointer_type(p) || cur(p) == TK_KW_VOID) {
        perr(p, "return type requires '->' (e.g. func.f() -> str)");
    } else if (linkage == WIND_FUNC_EXTERN) {
        perr(p, "expected an explicit result type for `extern func.name`");
    }
    Block body = {0};
    int look = 0;
    while (peekk(p, look) == TK_NEWLINE) look++;
    int no_body = body_optional && peekk(p, look) != TK_LBRACE;
    if (linkage != WIND_FUNC_EXTERN && !no_body) {
        int outer = p->constructor;
        p->constructor = ctor;
        body = parse_block(p);
        p->constructor = outer;
    }
    if (ctor) {
        Stmt *self = node(p, stmt, ST_VAR_DECL, line, col);
        self->as.decl.name = dup_s(p, "self");
        self->as.decl.dtype.base = (TypeSyntax){.spelling = dup_s(p, owner), .named = 1};
        body.items = resize_owned(p, body.items, (size_t)(body.n + 2) * sizeof *body.items);
        memmove(body.items + 1, body.items, (size_t)body.n * sizeof *body.items);
        body.items[0] = self;
        Stmt *result = node(p, stmt, ST_RETURN, body.range.end_line, body.range.end_col);
        result->as.ret.value = node(p, ident, dup_s(p, "self"), result->line, result->col);
        result->as.ret.constructor_result = 1;
        result->as.ret.range = body.range;
        body.items[++body.n] = result;
        body.n++;
    }
    expect_eol(p);
    Stmt *s = node(p, stmt, ST_FUNC, line, col);
    s->as.func.name = dup_s(p, nm->text);
    s->as.func.params = params; s->as.func.nparams = nparams;
    s->as.func.ret = ret; s->as.func.body = body;
    s->as.func.name_range = token_range(nm);
    s->as.func.linkage = linkage;
    s->as.func.member_owner = owner ? dup_s(p, owner) : NULL;
    s->as.func.constructor = ctor;
    s->as.func.no_body = no_body;
    return s;
}

static Stmt *parse_func(P *p, int line, int col, WindFuncLinkage linkage) {
    return parse_callable(p, line, col, linkage, NULL, 0, 0);
}

static Stmt *parse_return(P *p, int line, int col) {
    Token *keyword = expect(p, TK_KW_RETURN, "return");
    Stmt *s = node(p, stmt, ST_RETURN, line, col);
    s->as.ret.range = token_range(keyword);
    if (cur(p) != TK_NEWLINE && cur(p) != TK_EOF && cur(p) != TK_RBRACE) {
        if (p->constructor) perr(p, "constructor cannot return a value");
        s->as.ret.range = token_range(tok(p));
        s->as.ret.value = parse_expr(p);
        const Token *last = &p->toks[p->pos - 1];
        s->as.ret.range.end_line = last->end_line;
        s->as.ret.range.end_col = last->end_col;
    } else if (p->constructor) {
        s->as.ret.value = node(p, ident, dup_s(p, "self"), line, col);
        s->as.ret.constructor_result = 1;
    }
    expect_eol(p);
    return s;
}

static Stmt *parse_try(P *p, int line, int col) {
    expect(p, TK_KW_TRY, "try");
    Block body = parse_block(p);
    skipnl(p);
    expect(p, TK_KW_CATCH, "catch");
    char *cv = NULL;
    if (cur(p) == TK_IDENT) cv = dup_s(p, adv(p)->text);
    Block catch_b = parse_block(p);
    expect_eol(p);
    Stmt *s = node(p, stmt, ST_TRY, line, col);
    s->as.tryc.body = body; s->as.tryc.catch_var = cv; s->as.tryc.catch_b = catch_b;
    return s;
}

static Stmt *parse_throw(P *p, int line, int col) {
    expect(p, TK_KW_THROW, "throw");
    if (!accept(p, TK_ARROW))
        parse_error_detail(p, tok(p), "expected '->' after 'throw'; use 'throw -> expression'",
                           NULL, "Insert '->' between 'throw' and the exception expression.");
    Expr *v = parse_expr(p);
    expect_eol(p);
    Stmt *s = node(p, stmt, ST_THROW, line, col);
    s->as.throwc.value = v;
    return s;
}

static Stmt *parse_defer(P *p, int line, int col) {
    adv(p);
    int function_scope = cur(p) == TK_DOT;
    if (function_scope) { adv(p); expect(p, TK_KW_FUNC, "func"); }
    int constructor = p->constructor;
    p->constructor = 0;
    Block body = parse_block(p);
    p->constructor = constructor;
    expect_eol(p);
    Stmt *stmt = node(p, stmt, ST_DEFER, line, col);
    stmt->as.defer.body = body;
    stmt->as.defer.function_scope = function_scope;
    return stmt;
}

static Stmt *parse_http_serve(P *p, int line, int col) {
    expect(p, TK_IDENT, "http"); expect(p, TK_DOT, "."); expect(p, TK_IDENT, "serve");
    Expr *port = parse_expr(p);
    skipnl(p);
    expect(p, TK_LBRACE, "'{' to open the HTTP route block");
    Route *routes = NULL; int nroutes = 0, cap = 0;
    skipnl(p);
    while (cur(p) == TK_KW_ON) {
        adv(p);
        Expr *path = parse_expr(p);
        expect(p, TK_ARROW, "->");
        Expr *handler = parse_expr(p);
        expect_eol(p);
        if (nroutes >= cap) {
            cap = cap ? cap * 2 : 4;
            routes = resize_owned(p, routes, (size_t)cap * sizeof *routes);
        }
        routes[nroutes].path = path; routes[nroutes].handler = handler; nroutes++;
        skipnl(p);
    }
    expect(p, TK_RBRACE, "'}' to close the HTTP route block");
    expect_eol(p);
    Stmt *s = node(p, stmt, ST_HTTP_SERVE, line, col);
    s->as.serve.port = port; s->as.serve.routes = routes; s->as.serve.nroutes = nroutes;
    s->as.serve.body.items = NULL; s->as.serve.body.n = 0;
    return s;
}

static Stmt *parse_assign_or_expr(P *p, int line, int col) {
    Expr *lhs = parse_postfix(p);
    TokenKind k = cur(p);
    if (k == TK_ASSIGN || k == TK_PLUS_EQ || k == TK_MINUS_EQ ||
        k == TK_STAR_EQ || k == TK_SLASH_EQ) {
        adv(p);
        Expr *val = parse_expr(p);
        expect_eol(p);
        Stmt *s = node(p, stmt, ST_ASSIGN, line, col);
        s->as.assign.target = lhs; s->as.assign.op = k; s->as.assign.value = val;
        return s;
    }
    expect_eol(p);
    Stmt *s = node(p, stmt, ST_EXPR, line, col);
    s->as.expr.expr = lhs;
    return s;
}

static Block parse_block(P *p) {
    skipnl(p);
    Token *open = expect(p, TK_LBRACE, "'{' to open the block");
    Block b = {.range = token_range(open)};
    int cap = 0;
    skipnl(p);
    while (cur(p) != TK_RBRACE && cur(p) != TK_EOF) {
        Stmt *s = parse_stmt(p);
        if (s) stmt_push(p, &b, &cap, s);
        skipnl(p);
    }
    Token *close = expect(p, TK_RBRACE, "'}' to close the block");
    b.range.end_line = close->end_line;
    b.range.end_col = close->end_col;
    return b;
}

static int at_target_directive(P *p) {
    return cur(p) == TK_IDENT &&
           !strcmp(tok(p)->text, "target") &&
           peekk(p, 1) == TK_IDENT;
}

static _Noreturn void target_error(P *p, const Token *token, const char *message, WindRange previous) {
    wind_diag_emit(p->diags, &(WindDiagnostic){
        .code = WD_TARGET_MODE, .source = p->source,
        .primary = token_range(token), .secondary = previous, .message = message,
        .secondary_label = "first target directive"
    });
    longjmp(p->state->failure, 1);
}

static void parse_target_directive(P *p, Program *out) {
    Token *start = adv(p);
    Token *name = expect(p, TK_IDENT, "target mode");
    WindTargetMode mode;

    if (!strcmp(name->text, "hosted"))
        mode = WIND_TARGET_HOSTED;
    else if (!strcmp(name->text, "freestanding"))
        mode = WIND_TARGET_FREESTANDING;
    else
        target_error(p, name, "expected `hosted` or `freestanding`", (WindRange){0});

    expect_eol(p);

    WindRange range = token_range(start);
    range.end_line = name->end_line;
    range.end_col = name->end_col;

    out->target = (WindTargetDecl){.mode = mode, .range = range};
}

static Stmt *parse_stmt(P *p) {
    skipnl(p);
    Token *t = tok(p);
    int line = t->line, col = t->col;
    switch (cur(p)) {
        case TK_KW_GLOBAL:
            adv(p);
            return parse_modified_decl(p, 1, line, col);
        case TK_KW_CONST:
            return parse_modified_decl(p, 0, line, col);
        case TK_KW_INT: case TK_KW_FRAC: case TK_KW_STR: case TK_KW_BOOL:
        case TK_KW_DICT: case TK_KW_LIST: case TK_KW_ARRAY:
            return parse_decl(p, 0, line, col);
        case TK_KW_VAR:      return parse_var(p, 0, line, col);
        case TK_KW_IF:       return parse_if(p, line, col);
        case TK_KW_WHILE:    return parse_while(p, line, col);
        case TK_KW_REPEAT:   return parse_repeat(p, line, col);
        case TK_KW_LOOP:     return parse_loop(p, line, col);
        case TK_KW_FOR:      return parse_for(p, line, col);
        case TK_KW_FUNC:     return parse_func(p, line, col, WIND_FUNC_INTERNAL);
        case TK_KW_FN:       perr(p, "'fn' declarations are not supported; use 'func.name(...) { ... }'");
        case TK_KW_END:      perr(p, "'end' does not close a block; use '}'");
        case TK_KW_RETURN:   return parse_return(p, line, col);
        case TK_KW_TRY:      return parse_try(p, line, col);
        case TK_KW_THROW:    return parse_throw(p, line, col);
        case TK_KW_BREAK:    adv(p); expect_eol(p); return node(p, stmt, ST_BREAK, line, col);
        case TK_KW_CONTINUE: adv(p); expect_eol(p); return node(p, stmt, ST_CONTINUE, line, col);
        case TK_IDENT: {
            const char *tx = t->text;
            if (p->target != WIND_TARGET_FREESTANDING && !strcmp(tx, "with") && peekk(p, 1) == TK_IDENT) {
                adv(p);
                if (strcmp(adv(p)->text, "lock")) perr(p, "expected lock");
                Stmt *s = node(p, stmt, ST_LOCK, line, col);
                s->as.loopl.coll = parse_expr(p);
                if (strcmp(expect(p, TK_IDENT, "as")->text, "as")) perr(p, "expected as");
                s->as.loopl.var = dup_s(p, expect(p, TK_IDENT, "guarded variable")->text);
                s->as.loopl.body = parse_block(p);
                expect_eol(p);
                return s;
            }
            if (p->target != WIND_TARGET_FREESTANDING && peekk(p, 1) == TK_LT &&
                (!strcmp(tx, "Atomic") || !strcmp(tx, "Channel") || !strcmp(tx, "Mutex")))
                return parse_modified_decl(p, 0, line, col);
            if (ownership_at(p)) return parse_modified_decl(p, 0, line, col);
            if (p->target != WIND_TARGET_FREESTANDING && !strcmp(tx, "worker") && peekk(p, 1) == TK_KW_FUNC) {
                adv(p);
                Stmt *worker = parse_func(p, line, col, WIND_FUNC_INTERNAL);
                worker->as.func.worker = 1;
                return worker;
            }
            if (tx && !strcmp(tx, "defer") && (peekk(p, 1) == TK_LBRACE ||
                (peekk(p, 1) == TK_DOT && peekk(p, 2) == TK_KW_FUNC)))
                return parse_defer(p, line, col);
            if (p->target == WIND_TARGET_FREESTANDING && peekk(p, 1) == TK_KW_FUNC) {
                WindFuncLinkage linkage = !strcmp(tx, "extern") ? WIND_FUNC_EXTERN :
                                          !strcmp(tx, "export") ? WIND_FUNC_EXPORT : WIND_FUNC_INTERNAL;
                if (linkage != WIND_FUNC_INTERNAL) {
                    adv(p);
                    return parse_func(p, line, col, linkage);
                }
            }
            if (at_pointer_type(p) && peekk(p, 3) == TK_RBRACKET && peekk(p, 4) == TK_DOT)
                return parse_decl(p, 0, line, col);
            if (type_at(p) != TK_IDENT && peekk(p, 1) == TK_DOT &&
                (peekk(p, 2) == TK_KW_LIST || (peekk(p, 2) == TK_IDENT &&
                  (peekk(p, 3) == TK_ASSIGN || peekk(p, 3) == TK_LBRACKET ||
                   peekk(p, 3) == TK_NEWLINE || peekk(p, 3) == TK_EOF || peekk(p, 3) == TK_RBRACE))))
                return parse_decl(p, 0, line, col);
            if (at_target_directive(p))
                target_error(p, t, "target directive must be at the start of the entry file", (WindRange){0});
            if (tx && !strcmp(tx, "http") && peekk(p, 1) == TK_DOT &&
                peektext(p, 2) && !strcmp(peektext(p, 2), "serve"))
                return parse_http_serve(p, line, col);
            return parse_assign_or_expr(p, line, col);
        }
        default:
            perr(p, "unexpected statement start: %s", wind_token_kind_name(cur(p)));
    }
    return NULL;
}

static int word_at(P *p, const char *name) {
    return cur(p) == TK_IDENT && !strcmp(tok(p)->text, name);
}

static int nominal_at(P *p) {
    return ((word_at(p, "struct") || cur(p) == TK_KW_CLASS || word_at(p, "interface")) && peekk(p, 1) == TK_DOT) ||
           (word_at(p, "abstract") && peekk(p, 1) == TK_KW_CLASS && peekk(p, 2) == TK_DOT);
}

static void parse_structure(P *p, Program *out, int *body_cap, const char *prefix) {
    int abstract = word_at(p, "abstract");
    if (abstract) adv(p);
    WindNominalKind kind = cur(p) == TK_KW_CLASS ? WIND_NOMINAL_CLASS :
        word_at(p, "interface") ? WIND_NOMINAL_INTERFACE : WIND_NOMINAL_STRUCT;
    adv(p);
    expect(p, TK_DOT, "'.' before type name");
    Token *name = expect(p, TK_IDENT, "type name");
    char full[1024];
    if (snprintf(full, sizeof full, "%s%s", prefix, name->text) >= (int)sizeof full)
        parse_error(p, name, "qualified structure name is too long");
    WindStruct s = {.name = dup_s(p, full), .source = p->source, .range = token_range(name),
                    .kind = kind, .abstract = abstract, .base = WT_UNKNOWN};
    if (kind == WIND_NOMINAL_CLASS && accept(p, TK_COLON)) {
        do {
            s.parents = resize_owned(p, s.parents, (size_t)(s.nparents + 1) * sizeof *s.parents);
            s.parents[s.nparents++] = signature_type(p, "base class or interface", 0);
        } while (accept(p, TK_COMMA));
    }
    int capacity = 0, static_capacity = 0;
    skipnl(p);
    expect(p, TK_LBRACE, "'{' to open structure");
    skipnl(p);
    int start_members = out->body.n;
    Stmt **initializers = NULL;
    int ninitializers = 0;
    while (cur(p) != TK_RBRACE) {
        int access = -1, worker = 0;
        unsigned flags = 0;
        while (kind != WIND_NOMINAL_STRUCT && cur(p) == TK_IDENT) {
            if (p->target != WIND_TARGET_FREESTANDING && word_at(p, "worker") && peekk(p, 1) == TK_KW_FUNC) {
                worker = 1;
                adv(p);
                break;
            }
            int a = word_at(p, "private") ? WIND_PRIVATE : word_at(p, "protected") ? WIND_PROTECTED :
                word_at(p, "public") ? WIND_PUBLIC : -1;
            unsigned flag = word_at(p, "static") ? WIND_STATIC : word_at(p, "virtual") ? WIND_VIRTUAL :
                word_at(p, "override") ? WIND_OVERRIDE : word_at(p, "abstract") ? WIND_ABSTRACT : 0;
            if (a >= 0) {
                if (access >= 0) perr(p, "duplicate member access modifier");
                access = a;
            } else if (flag) {
                if (flags & flag) perr(p, "duplicate member modifier");
                flags |= flag;
            } else break;
            adv(p);
        }
        if (cur(p) == TK_KW_FUNC || word_at(p, "constructor")) {
            int ctor = cur(p) != TK_KW_FUNC;
            if (ctor && (flags || kind == WIND_NOMINAL_INTERFACE)) perr(p, "invalid constructor declaration");
            Stmt *f = parse_callable(p, tok(p)->line, tok(p)->col, WIND_FUNC_INTERNAL, s.name, ctor,
                kind == WIND_NOMINAL_INTERFACE || (flags & WIND_ABSTRACT));
            f->as.func.worker = worker;
            f->as.func.flags = flags;
            f->as.func.access = access < 0 ? WIND_PUBLIC : (WindAccess)access;
            f->source = p->source;
            stmt_push(p, &out->body, body_cap, f);
            skipnl(p);
            continue;
        }
        if (kind == WIND_NOMINAL_INTERFACE || (flags & ~WIND_STATIC)) perr(p, "invalid field declaration");
        TypeSyntax type;
        if (accept(p, TK_KW_DICT)) {
            expect(p, TK_LBRACKET, "'[' after dict");
            TypeSyntax key = expect_scalar_type(p, "dictionary key type");
            expect(p, TK_COMMA, "',' between dictionary types");
            type = expect_scalar_type(p, "dictionary value type");
            type.dictionary = 1;
            type.dict_key = wind_builtin_type(key);
            expect(p, TK_RBRACKET, "']' after dictionary types");
        } else type = signature_type(p, "field type", 1);
        expect(p, TK_DOT, "'.' between type and field name");
        while (accept(p, TK_KW_LIST)) {
            if (type.dictionary) perr(p, "list suffix is not supported on dictionary fields");
            if (++type.list_depth > 64) perr(p, "list type nesting exceeds 64 levels");
            expect(p, TK_DOT, "'.' after list");
        }
        Token *field = expect(p, TK_IDENT, "field name");
        if (flags & WIND_STATIC) {
            char full_field[2048];
            if (snprintf(full_field, sizeof full_field, "$static.%s.%s", full, field->text) >= (int)sizeof full_field)
                perr(p, "static field name is too long");
            Stmt *decl = node(p, stmt, ST_VAR_DECL, field->line, field->col);
            decl->source = p->source;
            decl->as.decl.name = dup_s(p, full_field);
            decl->as.decl.is_global = 1;
            decl->as.decl.dtype = (DeclType){.kind = type.dictionary ? DT_DICT : type.list_depth ? DT_LIST : DT_SCALAR,
                .base = type, .val = type, .list_depth = type.list_depth};
            if (type.dictionary) decl->as.decl.dtype.key = wind_type_syntax(wind_abi_type_token(type.dict_key), type.range);
            if (accept(p, TK_ASSIGN)) decl->as.decl.init = parse_expr(p);
            if (s.nstatic == static_capacity) {
                static_capacity = static_capacity ? static_capacity * 2 : 4;
                s.static_fields = resize_owned(p, s.static_fields, (size_t)static_capacity * sizeof *s.static_fields);
                s.static_access = resize_owned(p, s.static_access, (size_t)static_capacity * sizeof *s.static_access);
            }
            s.static_fields[s.nstatic] = decl;
            s.static_access[s.nstatic++] = access < 0 ? WIND_PRIVATE : (WindAccess)access;
            stmt_push(p, &out->body, body_cap, decl);
            expect_eol(p);
            skipnl(p);
            continue;
        }
        if (kind == WIND_NOMINAL_CLASS && accept(p, TK_ASSIGN)) {
            char helper[1100];
            snprintf(helper, sizeof helper, "%s$field_init_%d_%d", prefix, out->nstructures, s.nfields);
            Stmt *init = node(p, stmt, ST_FUNC, field->line, field->col);
            init->source = p->source;
            init->as.func.name = dup_s(p, helper);
            init->as.func.ret = type;
            if (type.named) init->as.func.ret.spelling = dup_s(p, type.spelling);
            Stmt *ret = node(p, stmt, ST_RETURN, field->line, field->col);
            ret->source = p->source;
            ret->as.ret.value = parse_expr(p);
            init->as.func.body = (Block){.items = resize_owned(p, NULL, sizeof ret), .n = 1};
            init->as.func.body.items[0] = ret;
            initializers = resize_owned(p, initializers, (size_t)(ninitializers + 1) * sizeof *initializers);
            initializers[ninitializers++] = init;
            stmt_push(p, &out->body, body_cap, init);
        }
        expect_eol(p);
        if (s.nfields == capacity) {
            capacity = capacity ? capacity * 2 : 8;
            s.fields = resize_owned(p, s.fields, (size_t)capacity * sizeof *s.fields);
            s.field_access = resize_owned(p, s.field_access, (size_t)capacity * sizeof *s.field_access);
        }
        s.field_access[s.nfields] = access < 0 ? (kind == WIND_NOMINAL_CLASS ? WIND_PRIVATE : WIND_PUBLIC) : (WindAccess)access;
        s.fields[s.nfields++] = (Param){.type = type, .name = dup_s(p, field->text), .range = token_range(field)};
        skipnl(p);
    }
    for (int i = start_members; ninitializers && i < out->body.n; i++) {
        Stmt *ctor = out->body.items[i];
        if (ctor->kind != ST_FUNC || !ctor->as.func.constructor) continue;
        Block *b = &ctor->as.func.body;
        int insertion = 1;
        if (b->n > 2 && b->items[1]->kind == ST_EXPR) {
            const Expr *e = b->items[1]->as.expr.expr;
            if (e->kind == EX_CALL && e->as.call.callee->kind == EX_DOT &&
                !strcmp(e->as.call.callee->as.dot.field, "constructor")) insertion++;
        }
        b->items = resize_owned(p, b->items, (size_t)(b->n + ninitializers) * sizeof *b->items);
        memmove(b->items + insertion + ninitializers, b->items + insertion, (size_t)(b->n - insertion) * sizeof *b->items);
        b->n += ninitializers;
        for (int j = 0; j < ninitializers; j++) {
            const Stmt *init = initializers[j];
            int slot = 0;
            while (s.fields[slot].range.line != init->line || s.fields[slot].range.col != init->col) slot++;
            Stmt *assign = node(p, stmt, ST_ASSIGN, init->line, init->col);
            assign->source = p->source;
            assign->as.assign.op = TK_ASSIGN;
            assign->as.assign.target = node(p, dot, node(p, ident, dup_s(p, "self"), init->line, init->col),
                dup_s(p, s.fields[slot].name), init->line, init->col);
            assign->as.assign.value = node(p, call, node(p, ident, dup_s(p, init->as.func.name), init->line, init->col), NULL, 0, init->line, init->col);
            b->items[insertion + j] = assign;
        }
    }
    discard(p, initializers);
    adv(p);
    expect_eol(p);
    out->structures = resize_owned(p, out->structures, (size_t)(out->nstructures + 1) * sizeof *out->structures);
    out->structures[out->nstructures++] = s;
}

static void parse_namespace(P *p, Program *out, int *cap, const char *parent) {
    adv(p);
    expect(p, TK_DOT, "'.' after 'namespace'");
    Token *name = expect(p, TK_IDENT, "namespace name");
    char prefix[1024];
    if (snprintf(prefix, sizeof prefix, "%s%s.", parent, name->text) >= (int)sizeof prefix)
        parse_error(p, name, "namespace path is too long");
    skipnl(p);
    expect(p, TK_LBRACE, "'{' to open namespace");
    skipnl(p);
    while (cur(p) != TK_RBRACE) {
        if (word_at(p, "namespace")) parse_namespace(p, out, cap, prefix);
        else if (nominal_at(p)) parse_structure(p, out, cap, prefix);
        else {
            if (cur(p) != TK_KW_FUNC) perr(p, "expected a function or namespace declaration");
            Stmt *s = parse_func(p, tok(p)->line, tok(p)->col, WIND_FUNC_INTERNAL);
            char full[1024];
            if (snprintf(full, sizeof full, "%s%s", prefix, s->as.func.name) >= (int)sizeof full)
                perr(p, "qualified name is too long");
            discard(p, s->as.func.name);
            s->as.func.name = dup_s(p, full);
            s->source = p->source;
            stmt_push(p, &out->body, cap, s);
        }
        skipnl(p);
    }
    adv(p);
    expect_eol(p);
}

static void import_push(P *p, Program *out, int *capacity, Import im) {
    if (out->nimports == *capacity) {
        if (*capacity == INT_MAX) perr(p, "import count exceeds representable range");
        int next = *capacity > INT_MAX / 2 ? INT_MAX : *capacity ? *capacity * 2 : 8;
        if ((size_t)next > SIZE_MAX / sizeof *out->imports)
            perr(p, "import table exceeds addressable size");
        out->imports = resize_owned(p, out->imports, (size_t)next * sizeof *out->imports);
        *capacity = next;
    }
    out->imports[out->nimports++] = im;
}

static int parse_program(P *p, Program *out) {
    int body_cap = 0, import_cap = 0;
    unsigned previous = p->diags->count;
    if (setjmp(p->state->failure)) return 0;

    skipnl(p);
    if (at_target_directive(p)) {
        parse_target_directive(p, out);
        p->target = out->target.mode;
        skipnl(p);
    }
    while (cur(p) != TK_EOF) {
        if (at_target_directive(p) && out->target.mode != WIND_TARGET_UNSPECIFIED)
            target_error(p, tok(p), "duplicate target directive", out->target.range);
        if (cur(p) == TK_KW_USE) {
            adv(p);
            Token *m = expect(p, TK_IDENT, "module name after 'use'");
            Import im = {.module = dup_s(p, m->text), .range = token_range(m)};
            if (word_at(p, "as")) {
                adv(p);
                im.alias = dup_s(p, expect(p, TK_IDENT, "module alias")->text);
            }
            import_push(p, out, &import_cap, im);
            expect_eol(p);
            skipnl(p);
            continue;
        }

        if (cur(p) == TK_KW_TAKE) {
            adv(p);

            char **names = NULL;
            int n = 0, cap = 0;

            do {
                Token *nm = expect(p, TK_IDENT, "name after 'take'");
                if (n == cap) {
                    cap = cap ? cap * 2 : 4;
                    names = resize_owned(p, names, (size_t)cap * sizeof *names);
                }
                names[n++] = dup_s(p, nm->text);
            } while (accept(p, TK_COMMA));

            char *alias = NULL;
            if (word_at(p, "as")) {
                if (n != 1) perr(p, "an aliased take requires one name");
                adv(p);
                alias = dup_s(p, expect(p, TK_IDENT, "import alias")->text);
            }
            expect(p, TK_KW_FROM, "'from' after the list of names");
            Token *m = expect(p, TK_IDENT, "module name after 'from'");

            import_push(p, out, &import_cap, (Import){.module = dup_s(p, m->text), .names = names,
                                                     .nnames = n, .range = token_range(m), .alias = alias});
            expect_eol(p);
            skipnl(p);
            continue;
        }

        if (word_at(p, "namespace") && peekk(p, 1) == TK_DOT) {
            parse_namespace(p, out, &body_cap, "");
            skipnl(p);
            continue;
        }
        if (nominal_at(p)) {
            parse_structure(p, out, &body_cap, "");
            skipnl(p);
            continue;
        }
        Stmt *s = parse_stmt(p);
        if (s) {
            s->source = p->source;
            stmt_push(p, &out->body, &body_cap, s);
        }
        skipnl(p);
    }

    return p->diags->count == previous;
}

int wind_parse(Token *toks, int count, Program *out,
               WindDiagnostics *diags, const WindSource *source, WindTargetMode target) {
    ParseState state = {0};
    P p = {.toks = toks, .count = count, .state = &state,
           .diags = diags, .source = source, .target = target};
    *out = (Program){0};
    int ok = parse_program(&p, out);
    while (state.streams) pop_stream(&state);
    if (!ok) {
        for (size_t i = 0; i < state.count; i++) free(state.owned[i]);
        *out = (Program){0};
    }
    free(state.owned);
    return ok;
}
