/*
 * d3dx9_fxneutral.c - line-preserving FX -> HLSL neutraliser.
 *
 * Shared by the runtime effect compiler paths (D3DXCreateEffect /
 * CompileEffect / CompileShader) and the fxprobe host tool: keep the complete
 * preprocessed translation unit (global variables/uniforms incl. arrays,
 * static const, structs, typedefs, every function), blank FX-only constructs:
 * technique/technique9/technique10 blocks (including annotations between the
 * name and the brace and annotations on passes), sampler_state initialisers,
 * texture/string variables and <...> annotations.
 *
 * The FX parts are found with a small C-like tokenizer, not text patterns:
 * annotations may contain strings with ';', '>' or '{', comments may hold
 * punctuation, and line breaks may appear between name/annotation/brace.
 * Nothing is reordered; only non-newline bytes are replaced by spaces, so
 * diagnostic line numbers stay those of the original effect. Duplicate
 * technique names are preserved (each is a separate effect object).
 *
 * Public HLSL/FX grammar: DirectX 9 Effects (.fx) and HLSL language reference
 * (technique/pass, sampler_state, annotations). No code from a Microsoft DLL.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "d3dx9_fxneutral.h"

enum { TK_IDENT = 1, TK_NUMBER, TK_STRING, TK_PUNCT };

/* Next token, skipping whitespace and both kinds of C-style comments.
 * Strings keep escaped quotes intact so ';' or '>' inside them are never
 * treated as punctuation. */
static int tok_next(const char *b, size_t len, size_t *ip,
                    size_t *s, size_t *e, int *kind) {
    size_t i = *ip;
    for (;;) {
        if (i >= len) return 0;
        if (isspace((unsigned char)b[i])) { i++; continue; }
        if (b[i]=='/' && i+1<len && b[i+1]=='/') {
            i += 2; while (i < len && b[i] != '\n') i++; continue;
        }
        if (b[i]=='/' && i+1<len && b[i+1]=='*') {
            i += 2;
            while (i+1 < len && !(b[i]=='*' && b[i+1]=='/')) i++;
            i = i+1 < len ? i+2 : len; continue;
        }
        break;
    }
    *s = i;
    if (isalpha((unsigned char)b[i]) || b[i]=='_') {
        while (i < len && (isalnum((unsigned char)b[i]) || b[i]=='_')) i++;
        *kind = TK_IDENT;
    } else if (isdigit((unsigned char)b[i])) {
        while (i < len && (isalnum((unsigned char)b[i]) || b[i]=='.')) i++;
        *kind = TK_NUMBER;
    } else if (b[i]=='"' || b[i]=='\'') {
        char q = b[i++];
        while (i < len) {
            if (b[i]=='\\' && i+1 < len) { i += 2; continue; }
            if (b[i]==q) { i++; break; }
            i++;
        }
        *kind = TK_STRING;
    } else {
        /* Punctuation is single-character; two-character operators do not
         * matter for balanced-group matching here. */
        i++; *kind = TK_PUNCT;
    }
    *e = i; *ip = i;
    return 1;
}

/* Token-aware balanced match. Returns the byte just past the close, or len. */
static size_t match_punct(const char *b, size_t len, size_t start, char open, char close) {
    int d = 0; size_t i = start; size_t s, e; int k;
    while (tok_next(b, len, &i, &s, &e, &k)) {
        if (k != TK_PUNCT) continue;
        if (b[s] == open) d++;
        else if (b[s] == close && --d == 0) return e;
    }
    return len;
}

static void blank_range(char *b, size_t a, size_t z) {
    for (; a < z && b[a]; a++) if (b[a] != '\n') b[a] = ' ';
}

static int kw_eq(const char *b, size_t s, size_t e, const char *kw) {
    size_t n = strlen(kw);
    if (e - s != n) return 0;
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)b[s+i]) != tolower((unsigned char)kw[i])) return 0;
    return 1;
}

/* technique, Technique9, TECHNIQUE10: the FX keyword is case-insensitive and
 * the numeric suffix is part of the same identifier. */
static int kw_prefix(const char *b, size_t s, size_t e, const char *kw) {
    size_t n = strlen(kw);
    if (e - s < n) return 0;
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)b[s+i]) != tolower((unsigned char)kw[i])) return 0;
    return 1;
}

/* Find the '{' opening a construct after its name, annotation and parameter
 * list. A ';' inside <...> or (...) does not end the declaration. */
static size_t find_block_open(const char *b, size_t len, size_t from) {
    size_t i = from, s, e; int k;
    while (tok_next(b, len, &i, &s, &e, &k)) {
        if (k != TK_PUNCT) continue;
        if (b[s] == '<' || b[s] == '(') {
            char open = b[s], close = open == '<' ? '>' : ')';
            size_t ce = match_punct(b, len, s, open, close);
            i = ce < len ? ce : len;
            continue;
        }
        if (b[s] == '{') return s;
        if (b[s] == ';') return len;       /* declaration without a body */
    }
    return len;
}

char *d3dx9_fx_neutralize(const char *pp, size_t len) {
    char *buf = (char *)malloc(len + 1);
    if (!buf) return NULL;
    memcpy(buf, pp, len); buf[len] = 0;
    size_t i = 0; int depth = 0;
    while (i < len) {
        size_t s, e, ts, te; int k;
        if (!tok_next(buf, len, &i, &s, &e, &k)) break;
        if (k == TK_PUNCT && buf[s] == '{') { depth++; continue; }
        if (k == TK_PUNCT && buf[s] == '}') { if (depth > 0) depth--; continue; }
        if (depth != 0) continue;           /* HLSL body: keep it verbatim */

        if (k == TK_PUNCT && buf[s] == '#') {   /* #line marker from fxpp */
            size_t le = s; while (le < len && buf[le] != '\n') le++;
            blank_range(buf, s, le); i = le; continue;
        }
        if (k == TK_IDENT && kw_prefix(buf, s, e, "technique")) {
            size_t open = find_block_open(buf, len, i);
            size_t close = open < len ? match_punct(buf, len, open, '{', '}') : len;
            blank_range(buf, s, close < len ? close : len);
            i = close < len ? close : len;
            continue;
        }
        if (k == TK_IDENT && (kw_eq(buf, s, e, "texture") || kw_eq(buf, s, e, "string"))) {
            size_t p = i;
            while (tok_next(buf, len, &p, &ts, &te, &k)) {
                if (k == TK_PUNCT && buf[ts] == ';') { i = te; break; }
            }
            blank_range(buf, s, i);
            continue;
        }
        if (k == TK_IDENT && kw_prefix(buf, s, e, "sampler")) {
            /* Keep "sampler2D Name"; blank its <...> annotation and the
             * "= sampler_state { ... }" initialiser. */
            size_t p = i, eq = len;
            while (tok_next(buf, len, &p, &ts, &te, &k)) {
                if (k == TK_PUNCT && buf[ts] == '<') {
                    size_t close = match_punct(buf, len, ts, '<', '>');
                    blank_range(buf, ts, close < len ? close : len);
                    p = close < len ? close : len;
                } else if (k == TK_PUNCT && buf[ts] == '=' && eq == len) {
                    eq = ts;
                } else if (k == TK_PUNCT && buf[ts] == '{') {
                    size_t close = match_punct(buf, len, ts, '{', '}');
                    if (eq < len) blank_range(buf, eq, close < len ? close : len);
                    p = close < len ? close : len;
                } else if (k == TK_PUNCT && buf[ts] == ';') {
                    i = te; break;
                }
            }
            continue;
        }
        if (k == TK_PUNCT && buf[s] == '<') {
            size_t close = match_punct(buf, len, s, '<', '>');
            blank_range(buf, s, close < len ? close : len);
            i = close < len ? close : len;
            continue;
        }
    }
    return buf;
}


int d3dx9_fx_linemap(const char *pp, size_t len, const char *defname,
                    d3dx9_linemap_t *out, int max) {
    char cur_file[256];
    snprintf(cur_file, sizeof cur_file, "%s", defname ? defname : "effect.fx");
    int cur_line = 1, phys = 1;
    size_t i = 0;
    /* lines[] is indexed 1..max-1; writing at phys == max is one past the end. */
    while (i < len && phys < max) {
        size_t le = i;
        while (le < len && pp[le] != '\n') le++;
        size_t ll = le - i, q = 0;
        while (q < ll && (pp[i+q] == ' ' || pp[i+q] == '\t')) q++;
        int is_marker = 0;
        if (q + 5 <= ll && memcmp(pp + i + q, "#line", 5) == 0) {
            int N = 0; char fn[256] = "";
            if (sscanf(pp + i + q + 5, "%d \"%255[^\"]\"", &N, fn) >= 1) {
                if (N > 0) cur_line = N;
                if (fn[0]) snprintf(cur_file, sizeof cur_file, "%s", fn);
            }
            is_marker = 1;
        }
        snprintf(out[phys].file, sizeof out[phys].file, "%s", cur_file);
        out[phys].line = cur_line;
        if (!is_marker) cur_line++;
        phys++;
        i = le < len ? le + 1 : len;
    }
    return phys - 1;
}

/* Append without ever advancing oi past bytes actually written. snprintf's
 * return value cannot be used for that: it reports the length that WOULD have
 * been written, which is larger than the room left after truncation. */
static void remap_append(char *out, size_t cap, size_t *oi, const char *s, size_t n) {
    if (*oi >= cap - 1u) return;
    size_t room = cap - *oi - 1u;
    if (n > room) n = room;
    memcpy(out + *oi, s, n);
    *oi += n;
}

char *d3dx9_fx_remap_message(const char *msg, const char *source,
                             const d3dx9_linemap_t *map, int n) {
    if (!msg || !source || !map) return msg ? strdup(msg) : NULL;
    size_t sl = strlen(source);
    size_t cap = strlen(msg) * 3 + 256;
    char *out = (char *)malloc(cap);
    if (!out) return strdup(msg);
    size_t oi = 0;
    const char *p = msg;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t linelen = nl ? (size_t)(nl - p) : strlen(p);
        /* Only a leading "<source>:<physical>:" is a compiler location. */
        size_t k = 0;
        if (linelen > sl + 2 && memcmp(p, source, sl) == 0 && p[sl] == ':') {
            char *end = NULL;
            long phys = strtol(p + sl + 1, &end, 10);
            if (end > p + sl + 1 && phys >= 1 && phys <= n && map[phys].file[0]) {
                char num[16];
                int nw = snprintf(num, sizeof num, "%d", map[phys].line);
                remap_append(out, cap, &oi, map[phys].file, strlen(map[phys].file));
                remap_append(out, cap, &oi, ":", 1);
                if (nw > 0) remap_append(out, cap, &oi, num, (size_t)nw);
                k = (size_t)(end - p);
            }
        }
        remap_append(out, cap, &oi, p + k, linelen - k);
        if (nl) remap_append(out, cap, &oi, "\n", 1);
        p = nl ? nl + 1 : p + linelen;
    }
    out[oi] = 0;
    return out;
}
