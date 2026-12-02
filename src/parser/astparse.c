// SPDX-License-Identifier: GPL-3.0-only

#include <stdarg.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "parser/astparse.h"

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
    if (cur(p) == TK_EOF) return;
    perr(p, "expected end of line, got %s", wind_token_kind_name(cur(p)));
}
static void consume_end(P *p, TokenKind opener, const char *name) {
    expect(p, TK_KW_END, "end");
    if (cur(p) != TK_NEWLINE && cur(p) != TK_EOF) {
        if (opener == TK_IDENT) {
            if (cur(p) != TK_IDENT || strcmp(tok(p)->text, "http") != 0)
                perr(p, "expected 'end' or 'end %s'", name);
            adv(p);
            expect(p, TK_DOT, "'.' in 'end http.serve'");
            if (cur(p) != TK_IDENT || strcmp(tok(p)->text, "serve") != 0)
                perr(p, "expected 'serve' in 'end http.serve'");
            adv(p);
        } else if (!accept(p, opener)) {
            perr(p, "expected 'end' or 'end %s'", name);
        }
    }
    expect_eol(p);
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

static TokenKind expect_scalar_type(P *p, const char *what) {
    if (at_pointer_type(p)) {
        adv(p); adv(p);
        TokenKind pointer = wind_pointer_type(type_at(p));
        if (pointer == TK_BAD)
            perr(p, "pointer element type must be `i32`, `u32`, or `u8`");
        adv(p);
        expect(p, TK_RBRACKET, "']' after pointer element type");
        return pointer;
    }
    TokenKind k = type_at(p);
    if (!is_scalar_type(k))
        perr(p, "expected type (%s), got %s", what, wind_token_kind_name(cur(p)));
    adv(p);
    return k;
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

    if (cur(p) == TK_COMMA) {
        Expr **items = NULL; int n = 0, cap = 0;
        expr_push(p, &items, &n, &cap, first);
        while (accept(p, TK_COMMA)) {
            skipnl(p);
            expr_push(p, &items, &n, &cap, parse_expr(p));
            skipnl(p);
        }
        expect(p, TK_RBRACKET, "]");
        return node(p, list, items, n, lb->line, lb->col);
    }
    expect(p, TK_RBRACKET, "]");
    return node(p, group, first, lb->line, lb->col);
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
                TokenKind type = expect_scalar_type(p, "pointer type");
                adv(p);
                Token *name = expect(p, TK_IDENT, "name after type.");
                return node(p, typed, type, dup_s(p, name->text), t->line, t->col);
            }
            TokenKind type = type_at(p);
            adv(p);
            if (p->target == WIND_TARGET_FREESTANDING && type != TK_IDENT && accept(p, TK_DOT)) {
                Token *name = expect(p, TK_IDENT, "name after type.");
                return node(p, typed, type, dup_s(p, name->text), t->line, t->col);
            }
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
                return node(p, typed, ty, dup_s(p, nm->text), t->line, t->col);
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
        TokenKind kty = expect_scalar_type(p, "key type");
        expect(p, TK_COMMA, ",");
        TokenKind vty = expect_scalar_type(p, "value type");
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
        TokenKind ety = expect_scalar_type(p, "list element type");
        expect(p, TK_RBRACKET, "]");
        expect(p, TK_DOT, "'.' between list[..] and name (list[int].nums)");
        Token *nm = expect(p, TK_IDENT, "list name");
        Stmt *s = node(p, stmt, ST_VAR_DECL, line, col);
        s->as.decl.is_global = is_global;
        s->as.decl.dtype.kind = DT_LIST;
        s->as.decl.dtype.base = ety;
        s->as.decl.name = dup_s(p, nm->text);
        if (accept(p, TK_ASSIGN)) s->as.decl.init = parse_expr(p);
        expect_eol(p);
        return s;
    }

    if (ty == TK_KW_ARRAY) {
        adv(p);
        expect(p, TK_LBRACKET, "[");
        TokenKind ety = expect_scalar_type(p, "array element type");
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
    ty = expect_scalar_type(p, "declaration type");
    expect(p, TK_DOT, "'.' between type and name (e.g. int.x)");

    int is_list = 0;
    if (cur(p) == TK_KW_LIST) { adv(p); expect(p, TK_DOT, "'.' after list (int.list.nums)"); is_list = 1; }

    Token *nm = expect(p, TK_IDENT, "variable name");
    char *name = dup_s(p, nm->text);

    if (cur(p) == TK_LBRACKET) {
        adv(p);
        Expr *idx = parse_expr(p);
        expect(p, TK_RBRACKET, "]");
        if (accept(p, TK_ASSIGN)) {
            Expr *val = parse_expr(p);
            expect_eol(p);
            Stmt *a = node(p, stmt, ST_ASSIGN, line, col);
            Expr *base = p->target == WIND_TARGET_FREESTANDING ?
                node(p, typed, ty, name, line, col) : node(p, ident, name, line, col);
            a->as.assign.target = node(p, index, base, idx, line, col);
            a->as.assign.op = TK_ASSIGN;
            a->as.assign.value = val;
            return a;
        }
        expect_eol(p);
        Stmt *s = node(p, stmt, ST_VAR_DECL, line, col);
        s->as.decl.is_global = is_global;
        s->as.decl.dtype.kind = DT_ARRAY;
        s->as.decl.dtype.base = ty;
        s->as.decl.dtype.array_size = idx;
        s->as.decl.name = name;
        return s;
    }

    Stmt *s = node(p, stmt, ST_VAR_DECL, line, col);
    s->as.decl.is_global = is_global;
    s->as.decl.dtype.kind = is_list ? DT_LIST : DT_SCALAR;
    s->as.decl.dtype.base = ty;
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

    Expr *cond = parse_expr(p); expect_eol(p);
    Block body = parse_block(p);
    ifclause_push(p, &clauses, &n, &cap, cond, body);

    while (cur(p) == TK_KW_ELSE) {
        adv(p);
        if (cur(p) == TK_KW_IF) {
            adv(p);
            Expr *c2 = parse_expr(p); expect_eol(p);
            Block b2 = parse_block(p);
            ifclause_push(p, &clauses, &n, &cap, c2, b2);
        } else {
            expect_eol(p);
            else_b = parse_block(p);
            has_else = 1;
            break;
        }
    }
    consume_end(p, TK_KW_IF, "if");
    Stmt *s = node(p, stmt, ST_IF, line, col);
    s->as.iff.clauses = clauses; s->as.iff.nclauses = n;
    s->as.iff.else_b = else_b; s->as.iff.has_else = has_else;
    return s;
}

static Stmt *parse_while(P *p, int line, int col) {
    expect(p, TK_KW_WHILE, "while");
    Expr *cond = parse_expr(p); expect_eol(p);
    Block body = parse_block(p);
    consume_end(p, TK_KW_WHILE, "while");
    Stmt *s = node(p, stmt, ST_WHILE, line, col);
    s->as.whilel.cond = cond; s->as.whilel.body = body;
    return s;
}

static Stmt *parse_repeat(P *p, int line, int col) {
    expect(p, TK_KW_REPEAT, "repeat");
    Expr *count = parse_expr(p); expect_eol(p);
    Block body = parse_block(p);
    consume_end(p, TK_KW_REPEAT, "repeat");
    Stmt *s = node(p, stmt, ST_REPEAT, line, col);
    s->as.repeatl.count = count; s->as.repeatl.body = body;
    return s;
}

static Stmt *parse_loop(P *p, int line, int col) {
    expect(p, TK_KW_LOOP, "loop");
    Token *v = expect(p, TK_IDENT, "loop variable name");
    expect(p, TK_KW_IN, "in");
    Expr *coll = parse_expr(p); expect_eol(p);
    Block body = parse_block(p);
    consume_end(p, TK_KW_LOOP, "loop");
    Stmt *s = node(p, stmt, ST_LOOP, line, col);
    s->as.loopl.var = dup_s(p, v->text); s->as.loopl.coll = coll; s->as.loopl.body = body;
    return s;
}

static Stmt *parse_for(P *p, int line, int col) {
    expect(p, TK_KW_FOR, "for");
    Token *v = expect(p, TK_IDENT, "loop variable name");
    expect(p, TK_KW_IN, "in");
    Expr *first = parse_expr(p);
    if (accept(p, TK_DOTDOT)) {
        Expr *to = parse_expr(p); expect_eol(p);
        Block body = parse_block(p);
        consume_end(p, TK_KW_FOR, "for");
        Stmt *s = node(p, stmt, ST_FOR, line, col);
        s->as.forr.var = dup_s(p, v->text);
        s->as.forr.from = first; s->as.forr.to = to; s->as.forr.body = body;
        return s;
    }
    expect_eol(p);
    Block body = parse_block(p);
    consume_end(p, TK_KW_FOR, "for");
    Stmt *s = node(p, stmt, ST_LOOP, line, col);
    s->as.loopl.var = dup_s(p, v->text); s->as.loopl.coll = first; s->as.loopl.body = body;
    return s;
}

static Stmt *parse_func(P *p, int line, int col, WindFuncLinkage linkage) {
    Token *start = expect(p, TK_KW_FUNC, "func");
    Token *nm = expect(p, TK_IDENT, "function name");
    expect(p, TK_LPAREN, "(");
    Param *params = NULL; int nparams = 0, cap = 0;
    skipnl(p);
    if (cur(p) != TK_RPAREN) {
        do {
            skipnl(p);
            WindRange range = token_range(tok(p));
            TokenKind pty = expect_scalar_type(p, "parameter type");
            expect(p, TK_DOT, "'.' between type and parameter name (int.x)");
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
    WindRange type_range = token_range(start);
    TokenKind ret = TK_KW_VOID;
    if (accept(p, TK_ARROW)) {
        Token *type = tok(p);
        if (cur(p) == TK_KW_VOID) adv(p);
        else if (is_scalar_type(type_at(p)) || at_pointer_type(p)) ret = expect_scalar_type(p, "return type");
        else
            perr(p, "expected return type after '->', got %s", wind_token_kind_name(cur(p)));
        type_range = token_range(type);
    } else if (is_scalar_type(type_at(p)) || at_pointer_type(p) || cur(p) == TK_KW_VOID) {
        perr(p, "return type requires '->' (e.g. func f() -> str)");
    } else if (linkage == WIND_FUNC_EXTERN) {
        perr(p, "expected an explicit result type for `extern func`");
    }
    expect_eol(p);
    Block body = {0};
    if (linkage != WIND_FUNC_EXTERN) {
        body = parse_block(p);
        consume_end(p, TK_KW_FUNC, "func");
    }
    Stmt *s = node(p, stmt, ST_FUNC, line, col);
    s->as.func.name = dup_s(p, nm->text);
    s->as.func.params = params; s->as.func.nparams = nparams;
    s->as.func.ret = ret; s->as.func.body = body;
    s->as.func.type_range = type_range;
    s->as.func.name_range = token_range(nm);
    s->as.func.linkage = linkage;
    return s;
}

static Stmt *parse_return(P *p, int line, int col) {
    Token *keyword = expect(p, TK_KW_RETURN, "return");
    Stmt *s = node(p, stmt, ST_RETURN, line, col);
    s->as.ret.range = token_range(keyword);
    if (cur(p) != TK_NEWLINE && cur(p) != TK_EOF) {
        s->as.ret.range = token_range(tok(p));
        s->as.ret.value = parse_expr(p);
        const Token *last = &p->toks[p->pos - 1];
        s->as.ret.range.end_line = last->end_line;
        s->as.ret.range.end_col = last->end_col;
    }
    expect_eol(p);
    return s;
}

static Stmt *parse_try(P *p, int line, int col) {
    expect(p, TK_KW_TRY, "try");
    expect_eol(p);
    Block body = parse_block(p);
    expect(p, TK_KW_CATCH, "catch");
    char *cv = NULL;
    if (cur(p) == TK_IDENT) cv = dup_s(p, adv(p)->text);
    expect_eol(p);
    Block catch_b = parse_block(p);
    consume_end(p, TK_KW_TRY, "try");
    Stmt *s = node(p, stmt, ST_TRY, line, col);
    s->as.tryc.body = body; s->as.tryc.catch_var = cv; s->as.tryc.catch_b = catch_b;
    return s;
}

static Stmt *parse_throw(P *p, int line, int col) {
    expect(p, TK_KW_THROW, "throw");
    Expr *v = parse_expr(p);
    expect_eol(p);
    Stmt *s = node(p, stmt, ST_THROW, line, col);
    s->as.throwc.value = v;
    return s;
}

static Stmt *parse_output(P *p, int line, int col) {
    Token *obj = expect(p, TK_IDENT, "terminal");
    expect(p, TK_DOT, ".");
    Token *field = expect(p, TK_IDENT, "paste");
    if (strcmp(field->text, "paste")) {
        char message[256];
        snprintf(message, sizeof message, "unknown terminal method `%.160s`", field->text);
        wind_diag_emit(p->diags, &(WindDiagnostic){
            .code = WD_TERMINAL, .source = p->source, .primary = token_range(field),
            .message = message,
            .suggestions = "Use `terminal.paste` to display a value:\n    terminal.paste -> \"Hello\""
        });
    }
    if (!accept(p, TK_ARROW)) {
        Token at = *tok(p);
        if (at.problem) parse_error(p, &at, at.problem);
        if (at.kind == TK_NEWLINE || at.kind == TK_EOF) {
            at.line = field->end_line;
            at.col = field->end_col;
        }
        at.end_line = at.line;
        at.end_col = at.col;
        char example[256];
        const char *suggestion = "Write `terminal.paste -> expression`, for example:\n"
                                 "    terminal.paste -> \"Hello\"";
        if (at.kind == TK_IDENT && (peekk(p, 1) == TK_NEWLINE || peekk(p, 1) == TK_EOF)) {
            snprintf(example, sizeof example, "Use `terminal.paste -> %.160s`.", at.text);
            suggestion = example;
        }
        parse_error_detail(p, &at, "expected `->` after `terminal.paste`",
                           "`terminal.paste` requires `->` before the expression to display.",
                           suggestion);
    }
    Expr *val = parse_expr(p);
    expect_eol(p);
    Stmt *s = node(p, stmt, ST_OUTPUT, line, col);
    Expr *receiver = node(p, ident, dup_s(p, obj->text), line, col);
    s->as.output.target = node(p, dot, receiver, dup_s(p, field->text), line, col);
    s->as.output.value = val;
    return s;
}

static Stmt *parse_http_serve(P *p, int line, int col) {
    expect(p, TK_IDENT, "http"); expect(p, TK_DOT, "."); expect(p, TK_IDENT, "serve");
    Expr *port = parse_expr(p);
    expect_eol(p);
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
    consume_end(p, TK_IDENT, "http.serve");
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

static int at_block_end(P *p) {
    TokenKind k = cur(p);
    return k == TK_KW_END || k == TK_KW_ELSE || k == TK_KW_CATCH || k == TK_EOF;
}

static Block parse_block(P *p) {
    Block b; b.items = NULL; b.n = 0;
    int cap = 0;
    skipnl(p);
    while (!at_block_end(p)) {
        Stmt *s = parse_stmt(p);
        if (s) stmt_push(p, &b, &cap, s);
        skipnl(p);
    }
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

static int at_c_import(P *p) {
    return cur(p) == TK_IDENT && !strcmp(tok(p)->text, "c") &&
           peekk(p, 1) == TK_DOT && peekk(p, 2) == TK_IDENT &&
           !strcmp(peektext(p, 2), "import");
}

static void parse_c_import(P *p, Program *out) {
    adv(p); adv(p); adv(p);
    expect(p, TK_LT, "'<' after 'c.import'");
    Token *name = expect(p, TK_IDENT, "C binding name");
    expect(p, TK_GT, "'>' after C binding name");
    expect_eol(p);

    int before = out->nc_imports;
    if (!ast_add_c_import(out, name->text, p->source, token_range(name)))
        parse_error(p, name, "too many C imports");
    if (out->nc_imports != before) own(p, out->c_imports[before].name);
}

static Stmt *parse_stmt(P *p) {
    skipnl(p);
    Token *t = tok(p);
    int line = t->line, col = t->col;
    switch (cur(p)) {
        case TK_KW_GLOBAL:
            adv(p);
            return cur(p) == TK_KW_VAR ? parse_var(p, 1, line, col) : parse_decl(p, 1, line, col);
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
        case TK_KW_RETURN:   return parse_return(p, line, col);
        case TK_KW_TRY:      return parse_try(p, line, col);
        case TK_KW_THROW:    return parse_throw(p, line, col);
        case TK_KW_BREAK:    adv(p); expect_eol(p); return node(p, stmt, ST_BREAK, line, col);
        case TK_KW_CONTINUE: adv(p); expect_eol(p); return node(p, stmt, ST_CONTINUE, line, col);
        case TK_IDENT: {
            const char *tx = t->text;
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
                (p->target == WIND_TARGET_FREESTANDING ||
                 (peekk(p, 2) == TK_IDENT &&
                  (peekk(p, 3) == TK_ASSIGN || peekk(p, 3) == TK_LBRACKET ||
                   peekk(p, 3) == TK_NEWLINE || peekk(p, 3) == TK_EOF))))
                return parse_decl(p, 0, line, col);
            if (at_target_directive(p))
                target_error(p, t, "target directive must be at the start of the entry file", (WindRange){0});
            if (at_c_import(p)) perr(p, "`c.import` is only allowed at the top level");
            if (tx && !strcmp(tx, "terminal") && peekk(p, 1) == TK_DOT && peekk(p, 2) == TK_IDENT &&
                (!strcmp(peektext(p, 2), "paste") || peekk(p, 3) == TK_ARROW))
                return parse_output(p, line, col);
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

static int parse_program(P *p, Program *out) {
    int body_cap = 0;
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
        if (at_c_import(p)) {
            parse_c_import(p, out);
            skipnl(p);
            continue;
        }
        if (cur(p) == TK_KW_LINK) {
            Token *keyword = adv(p);
            if (cur(p) != TK_STR_LIT) {
                perr(p, "expected library name string after 'link', got %s",
                     wind_token_kind_name(cur(p)));
            }
            Token *t_str = tok(p);
            if (!out->nlinks) out->first_link_range = token_range(keyword);
            if (out->nlinks < WIND_MAX_LINKS) {
                out->links[out->nlinks++] = dup_s(p, t_str->text);
            }
            adv(p);
            expect_eol(p);
            skipnl(p);
            continue;
        }
        if (cur(p) == TK_KW_USE) {
            adv(p);
            Token *m = expect(p, TK_IDENT, "module name after 'use'");
            if (out->nimports < 32) {
                out->imports[out->nimports++] = (Import){dup_s(p, m->text), NULL, 0, token_range(m)};
            }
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

            expect(p, TK_KW_FROM, "'from' after the list of names");
            Token *m = expect(p, TK_IDENT, "module name after 'from'");

            if (out->nimports < 32) {
                out->imports[out->nimports++] = (Import){dup_s(p, m->text), names, n, token_range(m)};
            } else {
                for (int i = 0; i < n; i++) discard(p, names[i]);
                discard(p, names);
            }
            expect_eol(p);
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
