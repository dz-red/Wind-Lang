// SPDX-License-Identifier: GPL-3.0-only

#include "lexer/lexer.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct { const char *word; TokenKind kind; } KEYWORDS[] = {
    {"use", TK_KW_USE},
    {"take", TK_KW_TAKE},
    {"from", TK_KW_FROM},
    {"int",      TK_KW_INT},
    {"frac",     TK_KW_FRAC},
    {"str",      TK_KW_STR},
    {"list",     TK_KW_LIST},
    {"array",    TK_KW_ARRAY},
    {"dict",     TK_KW_DICT},
    {"void",     TK_KW_VOID},
    {"bool",     TK_KW_BOOL},
    {"true",     TK_KW_TRUE},
    {"false",    TK_KW_FALSE},

    {"if",       TK_KW_IF},
    {"else",     TK_KW_ELSE},
    {"end",      TK_KW_END},
    {"repeat",   TK_KW_REPEAT},
    {"while",    TK_KW_WHILE},
    {"loop",     TK_KW_LOOP},
    {"for",      TK_KW_FOR},
    {"in",       TK_KW_IN},
    {"break",    TK_KW_BREAK},
    {"continue", TK_KW_CONTINUE},
    {"try",      TK_KW_TRY},
    {"catch",    TK_KW_CATCH},
    {"throw",    TK_KW_THROW},
    {"return",   TK_KW_RETURN},

    {"func",     TK_KW_FUNC},
    {"fn",       TK_KW_FN},
    {"global",   TK_KW_GLOBAL},
    {"var",      TK_KW_VAR},
    {"class",    TK_KW_CLASS},
    {"on",       TK_KW_ON},

    {NULL, TK_EOF}
};

static TokenKind keyword_lookup(const char *word) {
    for (int i = 0; KEYWORDS[i].word; i++) {
        if (strcmp(KEYWORDS[i].word, word) == 0) return KEYWORDS[i].kind;
    }
    return TK_IDENT;
}

typedef struct {
    const char *src;
    int pos;
    int line;
    int col;
    Token *out;
    int out_count;
    int out_cap;
} Lexer;

static char peek(Lexer *l) { return l->src[l->pos]; }
static char peek_at(Lexer *l, int offset) { return l->src[l->pos + offset]; }

static char advance(Lexer *l) {
    char c = l->src[l->pos];
    if (c == '\0') return c;
    l->pos++;
    if (c == '\n') { l->line++; l->col = 1; }
    else { l->col++; }
    return c;
}

static void emit(Lexer *l, Token t) {
    if (l->out_count >= l->out_cap) {
        l->out_cap = l->out_cap ? l->out_cap * 2 : 64;
        l->out = (Token *)realloc(l->out, (size_t)l->out_cap * sizeof(Token));
        if (!l->out) { perror("realloc"); exit(1); }
    }
    l->out[l->out_count++] = t;
}

static Token simple_tok(Lexer *l, TokenKind k, int start_line, int start_col) {
    Token t;
    t.kind = k;
    t.text = NULL;
    t.ival = 0;
    t.magnitude = 0;
    t.magnitude_overflow = 0;
    t.fval = 0.0;
    t.line = start_line;
    t.col = start_col;
    t.end_line = l->line;
    t.end_col = l->col;
    t.problem = NULL;
    t.string_source = NULL;
    return t;
}

static Token lex_ident(Lexer *l) {
    int sl = l->line, sc = l->col;
    int start = l->pos;
    while (peek(l) && (isalnum((unsigned char)peek(l)) || peek(l) == '_')) {
        advance(l);
    }
    int len = l->pos - start;
    char *word = (char *)malloc((size_t)len + 1);
    if (!word) { perror("malloc"); exit(1); }
    memcpy(word, l->src + start, (size_t)len);
    word[len] = '\0';

    TokenKind k = keyword_lookup(word);
    Token t = simple_tok(l, k, sl, sc);
    if (k == TK_IDENT) {
        t.text = word;
    } else {
        free(word);
    }
    return t;
}

static Token lex_number(Lexer *l) {
    int sl = l->line, sc = l->col;
    int start = l->pos;
    while (isdigit((unsigned char)peek(l))) advance(l);
    int is_frac = 0;
    if (peek(l) == '.' && isdigit((unsigned char)peek_at(l, 1))) {
        is_frac = 1;
        advance(l);
        while (isdigit((unsigned char)peek(l))) advance(l);
    }

    if (peek(l) == 'e' || peek(l) == 'E') {
        is_frac = 1;
        advance(l);
        if (peek(l) == '+' || peek(l) == '-') advance(l);
        if (!isdigit((unsigned char)peek(l))) {
            Token bad = simple_tok(l, TK_BAD, sl, sc);
            bad.problem = "expected digits in numeric exponent";
            return bad;
        }
        while (isdigit((unsigned char)peek(l))) advance(l);
    }

    Token t;
    if (is_frac) {
        t = simple_tok(l, TK_FRAC_LIT, sl, sc);
        char *end;
        errno = 0;
        t.fval = strtod(l->src + start, &end);
        if (end != l->src + l->pos) {
            t.kind = TK_BAD;
            t.problem = "invalid fractional literal";
        } else if (!isfinite(t.fval) || (t.fval == 0.0 && errno == ERANGE)) {
            t.kind = TK_BAD;
            t.problem = "fractional literal is out of range";
        }
    } else {
        t = simple_tok(l, TK_INT_LIT, sl, sc);
        t.ival = strtol(l->src + start, NULL, 10);
        for (int i = start; i < l->pos; i++) {
            unsigned digit = (unsigned)(l->src[i] - '0');
            if (t.magnitude > (UINT64_MAX - digit) / 10) {
                t.magnitude_overflow = 1;
                break;
            }
            t.magnitude = t.magnitude * 10 + digit;
        }
    }
    return t;
}

typedef enum {
    SCAN_STRING,
    SCAN_INTERPOLATION,
    SCAN_LEGACY_STRING
} StringScanKind;

typedef struct {
    StringScanKind kind;
    size_t braces;
} StringScanFrame;

static void string_scan_push(StringScanFrame **frames, size_t *count,
                             size_t *cap, StringScanKind kind) {
    if (*count == *cap) {
        if (*cap > SIZE_MAX / 2 / sizeof **frames) {
            fputs("string nesting is too large\n", stderr);
            exit(1);
        }
        size_t next = *cap ? *cap * 2 : 8;
        StringScanFrame *grown = realloc(*frames, next * sizeof **frames);
        if (!grown) { perror("realloc"); exit(1); }
        *frames = grown;
        *cap = next;
    }
    (*frames)[(*count)++] = (StringScanFrame){kind, 0};
}

/* Leave the cursor on the closing quote of the outer string. */
static const char *scan_string_body(Lexer *l, int *has_escape) {
    StringScanFrame *frames = NULL;
    size_t count = 0, cap = 0;
    const char *problem = NULL;
    string_scan_push(&frames, &count, &cap, SCAN_STRING);

    while (peek(l)) {
        StringScanFrame *frame = &frames[count - 1];
        char c = peek(l);

        if (frame->kind == SCAN_STRING) {
            if (c == '\\' && peek_at(l, 1)) {
                *has_escape = 1;
                advance(l); advance(l);
            } else if (c == '"') {
                if (count == 1) goto done;
                advance(l);
                count--;
            } else if (c == '$' && peek_at(l, 1) == '{') {
                advance(l); advance(l);
                string_scan_push(&frames, &count, &cap, SCAN_INTERPOLATION);
            } else {
                advance(l);
            }
            continue;
        }

        if (frame->kind == SCAN_LEGACY_STRING) {
            /* Old spelling: ${f(\"...\")}.  Each escaped pair belongs
             * to the outer string; a decoded backslash escapes the next
             * decoded character in the inner string. */
            if (c == '\\' && peek_at(l, 1)) {
                char escaped = peek_at(l, 1);
                *has_escape = 1;
                advance(l); advance(l);
                if (escaped == '"') {
                    count--;
                } else if (escaped == '\\' && peek(l)) {
                    if (peek(l) == '\\' && peek_at(l, 1)) {
                        advance(l); advance(l);
                    } else {
                        advance(l);
                    }
                }
            } else {
                advance(l);
            }
            continue;
        }

        /* Interpolation expression: braces in strings/comments are inert. */
        if (c == '/' && peek_at(l, 1) == '/') {
            advance(l); advance(l);
            while (peek(l) && peek(l) != '\n') {
                if (peek(l) == '\\') *has_escape = 1;
                advance(l);
            }
        } else if (c == '/' && peek_at(l, 1) == '*') {
            advance(l); advance(l);
            while (peek(l) && !(peek(l) == '*' && peek_at(l, 1) == '/')) {
                if (peek(l) == '\\') *has_escape = 1;
                advance(l);
            }
            if (!peek(l)) {
                problem = "in ${…}: unterminated block comment";
                goto done;
            }
            advance(l); advance(l);
        } else if (c == '"') {
            advance(l);
            string_scan_push(&frames, &count, &cap, SCAN_STRING);
        } else if (c == '\\' && peek_at(l, 1) == '"') {
            *has_escape = 1;
            advance(l); advance(l);
            string_scan_push(&frames, &count, &cap, SCAN_LEGACY_STRING);
        } else if (c == '{') {
            frame->braces++;
            advance(l);
        } else if (c == '}') {
            advance(l);
            if (frame->braces) frame->braces--;
            else count--;
        } else {
            if (c == '\\') *has_escape = 1;
            advance(l);
        }
    }
    if (count == 1) {
        problem = "unterminated string";
    } else if (frames[count - 1].kind == SCAN_LEGACY_STRING) {
        problem = "in ${…}: unterminated string";
    } else if (frames[count - 1].kind == SCAN_STRING) {
        /* An unmatched raw quote may be the outer closing quote of an
         * interpolation whose closing brace is missing. */
        problem = "in ${…}: missing '}' or unterminated string";
    } else {
        problem = "in ${…}: missing '}'";
    }

done:
    free(frames);
    return problem;
}

static Token lex_string(Lexer *l) {
    int sl = l->line, sc = l->col;
    advance(l);
    int start = l->pos;
    int has_escape = 0;
    const char *problem = scan_string_body(l, &has_escape);
    if (problem) {
        Token bad = simple_tok(l, TK_BAD, sl, sc);
        bad.problem = problem;
        return bad;
    }
    int end = l->pos;
    int len = end - start;

    if (peek(l) != '"') {
        Token t = simple_tok(l, TK_BAD, sl, sc);
        t.problem = "unterminated string";
        return t;
    }
    advance(l);
    Token t = simple_tok(l, TK_STR_LIT, sl, sc);
    t.string_source = l->src + start;

    char *text = (char *)malloc((size_t)len + 1);
    if (!text) { perror("malloc"); exit(1); }
    if (!has_escape) {
        memcpy(text, l->src + start, (size_t)len);
        text[len] = '\0';
    } else {
        int j = 0;
        for (int i = 0; i < len; i++) {
            char c = l->src[start + i];
            if (c == '\\' && i + 1 < len) {
                char n = l->src[start + i + 1];
                switch (n) {
                    case 'n':  text[j++] = '\n'; break;
                    case 't':  text[j++] = '\t'; break;
                    case 'r':  text[j++] = '\r'; break;
                    case '"':  text[j++] = '"';  break;
                    case '\\': text[j++] = '\\'; break;
                    default:   text[j++] = n;    break;
                }
                i++;
            } else {
                text[j++] = c;
            }
        }
        text[j] = '\0';
    }
    t.text = text;
    return t;
}

static Token *lex(const char *src, int *out_count, const char **closing) {
    Lexer l;
    l.src = src;
    l.pos = 0;
    l.line = 1;
    l.col = 1;
    l.out = NULL;
    l.out_count = 0;
    l.out_cap = 0;

    int newline_pending = 0;
    int braces = 0;
    int grouping = 0;
    if (closing) *closing = NULL;

    while (peek(&l)) {

        if (peek(&l) == '/' && peek_at(&l, 1) == '/') {
            advance(&l); advance(&l);
            while (peek(&l) && peek(&l) != '\n') advance(&l);
            continue;
        }

        if (peek(&l) == '/' && peek_at(&l, 1) == '*') {
            int sl = l.line, sc = l.col;
            advance(&l); advance(&l);
            while (peek(&l) && !(peek(&l) == '*' && peek_at(&l, 1) == '/')) advance(&l);
            if (peek(&l)) {
                advance(&l); advance(&l);
                if (!closing && !grouping && l.line != sl) newline_pending = 1;
            }
            else {
                Token bad = simple_tok(&l, TK_BAD, sl, sc);
                bad.problem = "unterminated block comment";
                emit(&l, bad);
            }
            continue;
        }
        char c = peek(&l);
        if (c == '\n') {
            advance(&l);
            newline_pending = !closing && !grouping;
            continue;
        }
        if (c == '\r') { advance(&l); continue; }
        if (c == ' ' || c == '\t') {
            advance(&l);
            continue;
        }
        if (closing && c == '}') {
            if (!braces) {
                *closing = l.src + l.pos;
                break;
            }
            braces--;
        } else if (closing && c == '{') {
            braces++;
        }
        if (newline_pending) {
            Token nl = simple_tok(&l, TK_NEWLINE, l.line, l.col);
            emit(&l, nl);
            newline_pending = 0;
        }

        int sl = l.line, sc = l.col;

        if (isalpha((unsigned char)c) || c == '_') {
            Token t = lex_ident(&l);
            if (t.kind == TK_IDENT && !strcmp(t.text, "const")) t.kind = TK_KW_CONST;
            emit(&l, t);
            continue;
        }

        if (isdigit((unsigned char)c)) {
            emit(&l, lex_number(&l));
            continue;
        }

        if (c == '"') {
            emit(&l, lex_string(&l));
            continue;
        }

        if (c == '-' && peek_at(&l, 1) == '>') {
            advance(&l); advance(&l);
            emit(&l, simple_tok(&l, TK_ARROW, sl, sc)); continue;
        }
        if (c == '.' && peek_at(&l, 1) == '.') {
            advance(&l); advance(&l);
            emit(&l, simple_tok(&l, TK_DOTDOT, sl, sc)); continue;
        }
        if (c == '=' && peek_at(&l, 1) == '=') {
            advance(&l); advance(&l);
            emit(&l, simple_tok(&l, TK_EQ, sl, sc)); continue;
        }
        if (c == '!' && peek_at(&l, 1) == '=') {
            advance(&l); advance(&l);
            emit(&l, simple_tok(&l, TK_NEQ, sl, sc)); continue;
        }
        if (c == '<' && peek_at(&l, 1) == '=') {
            advance(&l); advance(&l);
            emit(&l, simple_tok(&l, TK_LE, sl, sc)); continue;
        }
        if (c == '>' && peek_at(&l, 1) == '=') {
            advance(&l); advance(&l);
            emit(&l, simple_tok(&l, TK_GE, sl, sc)); continue;
        }
        if (c == '&' && peek_at(&l, 1) == '&') {
            advance(&l); advance(&l);
            emit(&l, simple_tok(&l, TK_AND, sl, sc)); continue;
        }
        if (c == '|' && peek_at(&l, 1) == '|') {
            advance(&l); advance(&l);
            emit(&l, simple_tok(&l, TK_OR, sl, sc)); continue;
        }
        if (c == '+' && peek_at(&l, 1) == '=') {
            advance(&l); advance(&l);
            emit(&l, simple_tok(&l, TK_PLUS_EQ, sl, sc)); continue;
        }
        if (c == '-' && peek_at(&l, 1) == '=') {
            advance(&l); advance(&l);
            emit(&l, simple_tok(&l, TK_MINUS_EQ, sl, sc)); continue;
        }
        if (c == '*' && peek_at(&l, 1) == '=') {
            advance(&l); advance(&l);
            emit(&l, simple_tok(&l, TK_STAR_EQ, sl, sc)); continue;
        }
        if (c == '/' && peek_at(&l, 1) == '=') {
            advance(&l); advance(&l);
            emit(&l, simple_tok(&l, TK_SLASH_EQ, sl, sc)); continue;
        }

        TokenKind k = TK_BAD;
        switch (c) {
            case '(': k = TK_LPAREN; break;
            case ')': k = TK_RPAREN; break;
            case '[': k = TK_LBRACKET; break;
            case ']': k = TK_RBRACKET; break;
            case '{': k = TK_LBRACE; break;
            case '}': k = TK_RBRACE; break;
            case ',': k = TK_COMMA; break;
            case '.': k = TK_DOT; break;
            case ':': k = TK_COLON; break;
            case '=': k = TK_ASSIGN; break;
            case '+': k = TK_PLUS; break;
            case '-': k = TK_MINUS; break;
            case '*': k = TK_STAR; break;
            case '/': k = TK_SLASH; break;
            case '%': k = TK_MOD; break;
            case '<': k = TK_LT; break;
            case '>': k = TK_GT; break;
        }
        if (k != TK_BAD) {
            if (k == TK_LPAREN || k == TK_LBRACKET) grouping++;
            else if (grouping && (k == TK_RPAREN || k == TK_RBRACKET)) grouping--;
            advance(&l);
            emit(&l, simple_tok(&l, k, sl, sc));
            continue;
        }

        advance(&l);
        Token bad = simple_tok(&l, TK_BAD, sl, sc);
        bad.problem = "unexpected character";
        emit(&l, bad);
    }

    if (newline_pending) {
        emit(&l, simple_tok(&l, TK_NEWLINE, l.line, l.col));
    }

    emit(&l, simple_tok(&l, TK_EOF, l.line, l.col));

    if (out_count) *out_count = l.out_count;
    return l.out;
}

Token *wind_lex(const char *src, int *out_count) {
    return lex(src, out_count, NULL);
}

Token *wind_lex_interpolation(const char *src, int *out_count, const char **closing) {
    return lex(src, out_count, closing);
}

void wind_tokens_free(Token *tokens, int count) {
    if (!tokens) return;
    for (int i = 0; i < count; i++) {
        if (tokens[i].text) free(tokens[i].text);
    }
    free(tokens);
}

const char *wind_token_kind_name(TokenKind kind) {
    switch (kind) {
        case TK_EOF:        return "EOF";
        case TK_NEWLINE:    return "NEWLINE";
        case TK_INT_LIT:    return "INT_LIT";
        case TK_FRAC_LIT:   return "FRAC_LIT";
        case TK_STR_LIT:    return "STR_LIT";
        case TK_IDENT:      return "IDENT";
        case TK_KW_INT:     return "KW_INT";
        case TK_KW_FRAC:    return "KW_FRAC";
        case TK_KW_STR:     return "KW_STR";
        case TK_KW_LIST:    return "KW_LIST";
        case TK_KW_ARRAY:   return "KW_ARRAY";
        case TK_KW_DICT:    return "KW_DICT";
        case TK_KW_VOID:    return "KW_VOID";
        case TK_KW_BOOL:    return "KW_BOOL";
        case TK_KW_TRUE:    return "KW_TRUE";
        case TK_KW_FALSE:   return "KW_FALSE";
        case TK_KW_IF:      return "KW_IF";
        case TK_KW_ELSE:    return "KW_ELSE";
        case TK_KW_END:     return "KW_END";
        case TK_KW_FN:      return "KW_FN";
        case TK_KW_CONST:   return "KW_CONST";
        case TK_KW_REPEAT:  return "KW_REPEAT";
        case TK_KW_WHILE:   return "KW_WHILE";
        case TK_KW_LOOP:    return "KW_LOOP";
        case TK_KW_FOR:     return "KW_FOR";
        case TK_KW_IN:      return "KW_IN";
        case TK_KW_BREAK:   return "KW_BREAK";
        case TK_KW_CONTINUE:return "KW_CONTINUE";
        case TK_KW_TRY:     return "KW_TRY";
        case TK_KW_CATCH:   return "KW_CATCH";
        case TK_KW_THROW:   return "KW_THROW";
        case TK_KW_RETURN:  return "KW_RETURN";
        case TK_KW_FUNC:    return "KW_FUNC";
        case TK_KW_GLOBAL:  return "KW_GLOBAL";
        case TK_KW_VAR:     return "KW_VAR";
        case TK_KW_CLASS:   return "KW_CLASS";
        case TK_KW_ON:      return "KW_ON";
        case TK_LPAREN:     return "LPAREN";
        case TK_RPAREN:     return "RPAREN";
        case TK_LBRACKET:   return "LBRACKET";
        case TK_RBRACKET:   return "RBRACKET";
        case TK_LBRACE:     return "LBRACE";
        case TK_RBRACE:     return "RBRACE";
        case TK_COMMA:      return "COMMA";
        case TK_DOT:        return "DOT";
        case TK_DOTDOT:     return "DOTDOT";
        case TK_COLON:      return "COLON";
        case TK_ASSIGN:     return "ASSIGN";
        case TK_PLUS_EQ:    return "PLUS_EQ";
        case TK_MINUS_EQ:   return "MINUS_EQ";
        case TK_STAR_EQ:    return "STAR_EQ";
        case TK_SLASH_EQ:   return "SLASH_EQ";
        case TK_PLUS:       return "PLUS";
        case TK_MINUS:      return "MINUS";
        case TK_STAR:       return "STAR";
        case TK_SLASH:      return "SLASH";
        case TK_MOD:        return "MOD";
        case TK_EQ:         return "EQ";
        case TK_NEQ:        return "NEQ";
        case TK_LT:         return "LT";
        case TK_GT:         return "GT";
        case TK_LE:         return "LE";
        case TK_GE:         return "GE";
        case TK_AND:        return "AND";
        case TK_OR:         return "OR";
        case TK_ARROW:      return "ARROW";
        case TK_BAD:        return "BAD";
        case TK_KW_USE: return "KW_USE";
        case TK_KW_TAKE: return "KW_TAKE";
        case TK_KW_FROM: return "KW_FROM";
        case TK_C_INT_BUFFER: return "INT_BUFFER";
        case TK_C_CONST_INT_BUFFER: return "CONST_INT_BUFFER";
        case TK_C_FRAC_BUFFER: return "FRAC_BUFFER";
        case TK_C_CONST_FRAC_BUFFER: return "CONST_FRAC_BUFFER";
        case TK_C_VOID_BUFFER: return "VOID_BUFFER";
        case TK_C_CONST_VOID_BUFFER: return "CONST_VOID_BUFFER";
        case TK_C_UCHAR_BUFFER: return "UCHAR_BUFFER";
        case TK_C_CONST_UCHAR_BUFFER: return "CONST_UCHAR_BUFFER";
        case TK_C_SIZE: return "C_SIZE";
        case TK_C_CALLBACK: return "C_CALLBACK";
        case TK_C_RECORD: return "C_RECORD";
        case TK_C_RESOURCE: return "C_RESOURCE";
        case TK_C_MUT_CSTR: return "C_MUT_CSTR";
        case TK_C_RESOURCE_OUT: return "C_RESOURCE_OUT";
        case TK_C_NULL_CSTR_OUT: return "C_NULL_CSTR_OUT";
        case TK_TYPE_I32: return "i32";
        case TK_TYPE_U32: return "u32";
        case TK_TYPE_U8: return "u8";
        case TK_TYPE_PTR_I32: return "ptr[i32]";
        case TK_TYPE_PTR_U32: return "ptr[u32]";
        case TK_TYPE_PTR_U8: return "ptr[u8]";
    }
    return "?";
}

TokenKind wind_fixed_integer_type(const char *name) {
    if (!strcmp(name, "i32")) return TK_TYPE_I32;
    if (!strcmp(name, "u32")) return TK_TYPE_U32;
    if (!strcmp(name, "u8")) return TK_TYPE_U8;
    return TK_BAD;
}

TokenKind wind_pointer_type(TokenKind pointee) {
    switch (pointee) {
        case TK_TYPE_I32: return TK_TYPE_PTR_I32;
        case TK_TYPE_U32: return TK_TYPE_PTR_U32;
        case TK_TYPE_U8: return TK_TYPE_PTR_U8;
        default: return TK_BAD;
    }
}

TokenKind wind_pointer_pointee(TokenKind type) {
    switch (type) {
        case TK_TYPE_PTR_I32: return TK_TYPE_I32;
        case TK_TYPE_PTR_U32: return TK_TYPE_U32;
        case TK_TYPE_PTR_U8: return TK_TYPE_U8;
        default: return TK_BAD;
    }
}
