/*
 * d3dx9_fxpp.c - C-style preprocessor for D3DX9 FX/HLSL source.
 *
 * Handles #include (via guest ID3DXInclude or filesystem), #define/#undef
 * (object-like and function-like macros), #if/#ifdef/#ifndef/#elif/#else/#endif
 * with defined(), #line, #pragma, and D3DXMACRO pDefines.
 */
#include "d3dx9_fxpp.h"
#include "win32hle.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PP_MAX_MACROS   512
#define PP_MAX_PARAMS   16
#define PP_MAX_INC      32
#define PP_MAX_COND     64
#define PP_MAX_EXP_DEPTH 16

typedef struct {
    char *p;
    size_t n, cap;
} sbuf_t;

static int sb_add(sbuf_t *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t nc = (b->n + n + 1) * 2 + 256;
        char *np = (char *)realloc(b->p, nc);
        if (!np) return -1;
        b->p = np; b->cap = nc;
    }
    if (n) memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
    return 0;
}
static int sb_str(sbuf_t *b, const char *s) { return sb_add(b, s, strlen(s)); }
static int sb_ch(sbuf_t *b, char c) { return sb_add(b, &c, 1); }

typedef struct {
    char *name;
    char *body;
    int func;
    int nparam;
    char *params[PP_MAX_PARAMS];
    int active;
} macro_t;

typedef struct {
    macro_t macros[PP_MAX_MACROS];
    int nmacros;
    uint32_t include_va;
    const char *base_dir;
    char err[512];
} pp_ctx_t;

static void pp_err(pp_ctx_t *ctx, const char *file, int line, const char *msg) {
    if (!ctx->err[0])
        snprintf(ctx->err, sizeof ctx->err, "%s(%d,1): error: %s", file ? file : "effect.fx", line, msg);
}

static macro_t *find_macro(pp_ctx_t *ctx, const char *name, size_t len) {
    for (int i = ctx->nmacros - 1; i >= 0; i--) {
        macro_t *m = &ctx->macros[i];
        if (m->active && strlen(m->name) == len && memcmp(m->name, name, len) == 0)
            return m;
    }
    return NULL;
}

static void undef_macro(pp_ctx_t *ctx, const char *name, size_t len) {
    for (int i = 0; i < ctx->nmacros; i++) {
        macro_t *m = &ctx->macros[i];
        if (m->active && strlen(m->name) == len && memcmp(m->name, name, len) == 0)
            m->active = 0;
    }
}

static int define_macro(pp_ctx_t *ctx, const char *name, size_t nlen,
                        int func, char **params, int nparam, const char *body) {
    undef_macro(ctx, name, nlen);
    if (ctx->nmacros >= PP_MAX_MACROS) return -1;
    macro_t *m = &ctx->macros[ctx->nmacros++];
    memset(m, 0, sizeof *m);
    m->name = (char *)malloc(nlen + 1);
    if (!m->name) return -1;
    memcpy(m->name, name, nlen); m->name[nlen] = 0;
    m->body = strdup(body ? body : "");
    m->func = func;
    m->nparam = nparam;
    for (int i = 0; i < nparam; i++) m->params[i] = strdup(params[i]);
    m->active = 1;
    return 0;
}

static void free_macros(pp_ctx_t *ctx) {
    for (int i = 0; i < ctx->nmacros; i++) {
        free(ctx->macros[i].name);
        free(ctx->macros[i].body);
        for (int j = 0; j < ctx->macros[i].nparam; j++) free(ctx->macros[i].params[j]);
    }
}

static int is_id_start(char c) { return isalpha((unsigned char)c) || c == '_'; }
static int is_id_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

static int expand_line(pp_ctx_t *ctx, const char *in, sbuf_t *out, int depth) {
    if (depth > PP_MAX_EXP_DEPTH) return sb_str(out, in);
    const char *p = in;
    while (*p) {
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            if (sb_ch(out, q) != 0) return -1;
            while (*p && *p != q) {
                if (*p == '\\' && p[1]) {
                    if (sb_ch(out, *p++) != 0) return -1;
                }
                if (sb_ch(out, *p++) != 0) return -1;
            }
            if (*p == q && sb_ch(out, *p++) != 0) return -1;
            continue;
        }
        if (is_id_start(*p)) {
            const char *s = p;
            while (is_id_char(*p)) p++;
            size_t len = (size_t)(p - s);
            macro_t *m = find_macro(ctx, s, len);
            if (!m) {
                if (sb_add(out, s, len) != 0) return -1;
                continue;
            }
            if (!m->func) {
                if (expand_line(ctx, m->body, out, depth + 1) != 0) return -1;
                continue;
            }
            const char *q = p;
            while (*q == ' ' || *q == '\t') q++;
            if (*q != '(') {
                if (sb_add(out, s, len) != 0) return -1;
                continue;
            }
            q++;
            char *args[PP_MAX_PARAMS];
            int nargs = 0, par = 1;
            const char *as = q;
            while (*q && par > 0) {
                if (*q == '(') par++;
                else if (*q == ')') {
                    par--;
                    if (par == 0) {
                        if (nargs < PP_MAX_PARAMS && (q > as || nargs > 0)) {
                            size_t al = (size_t)(q - as);
                            args[nargs] = (char *)malloc(al + 1);
                            memcpy(args[nargs], as, al); args[nargs][al] = 0;
                            nargs++;
                        }
                        q++;
                        break;
                    }
                } else if (*q == ',' && par == 1) {
                    if (nargs < PP_MAX_PARAMS) {
                        size_t al = (size_t)(q - as);
                        args[nargs] = (char *)malloc(al + 1);
                        memcpy(args[nargs], as, al); args[nargs][al] = 0;
                        nargs++;
                    }
                    as = q + 1;
                }
                q++;
            }
            p = q;
            /* Substitute parameters in m->body */
            sbuf_t sub = {0};
            const char *b = m->body;
            while (*b) {
                if (is_id_start(*b)) {
                    const char *bs = b;
                    while (is_id_char(*b)) b++;
                    size_t bl = (size_t)(b - bs);
                    int matched = -1;
                    for (int k = 0; k < m->nparam; k++) {
                        if (strlen(m->params[k]) == bl && memcmp(m->params[k], bs, bl) == 0) {
                            matched = k; break;
                        }
                    }
                    if (matched >= 0 && matched < nargs) sb_str(&sub, args[matched]);
                    else sb_add(&sub, bs, bl);
                } else {
                    sb_ch(&sub, *b++);
                }
            }
            for (int k = 0; k < nargs; k++) free(args[k]);
            int rc = expand_line(ctx, sub.p ? sub.p : "", out, depth + 1);
            free(sub.p);
            if (rc != 0) return -1;
            continue;
        }
        if (sb_ch(out, *p++) != 0) return -1;
    }
    return 0;
}

/* ---- #if expression evaluator ---- */
typedef struct { pp_ctx_t *ctx; const char *p; } expr_t;
static long eval_or(expr_t *e);
static void skip_ws(expr_t *e) { while (*e->p == ' ' || *e->p == '\t') e->p++; }

static long eval_primary(expr_t *e) {
    skip_ws(e);
    if (*e->p == '(') {
        e->p++;
        long v = eval_or(e);
        skip_ws(e);
        if (*e->p == ')') e->p++;
        return v;
    }
    if (*e->p == '!') { e->p++; return !eval_primary(e); }
    if (*e->p == '-') { e->p++; return -eval_primary(e); }
    if (*e->p == '+') { e->p++; return eval_primary(e); }
    if (strncmp(e->p, "defined", 7) == 0 && !is_id_char(e->p[7])) {
        e->p += 7;
        skip_ws(e);
        int paren = (*e->p == '(');
        if (paren) { e->p++; skip_ws(e); }
        const char *s = e->p;
        while (is_id_char(*e->p)) e->p++;
        size_t len = (size_t)(e->p - s);
        if (paren) { skip_ws(e); if (*e->p == ')') e->p++; }
        return find_macro(e->ctx, s, len) != NULL;
    }
    if (isdigit((unsigned char)*e->p)) {
        char *end = NULL;
        long v = strtol(e->p, &end, 0);
        e->p = end;
        return v;
    }
    if (is_id_start(*e->p)) {
        const char *s = e->p;
        while (is_id_char(*e->p)) e->p++;
        macro_t *m = find_macro(e->ctx, s, (size_t)(e->p - s));
        if (m && !m->func) {
            expr_t sub = { e->ctx, m->body };
            return eval_or(&sub);
        }
        return 0;
    }
    return 0;
}
static long eval_mul(expr_t *e) {
    long v = eval_primary(e);
    for (;;) {
        skip_ws(e);
        if (*e->p == '*') { e->p++; v *= eval_primary(e); }
        else if (*e->p == '/') { e->p++; long r = eval_primary(e); v = r ? v / r : 0; }
        else if (*e->p == '%') { e->p++; long r = eval_primary(e); v = r ? v % r : 0; }
        else break;
    }
    return v;
}
static long eval_add(expr_t *e) {
    long v = eval_mul(e);
    for (;;) {
        skip_ws(e);
        if (*e->p == '+') { e->p++; v += eval_mul(e); }
        else if (*e->p == '-') { e->p++; v -= eval_mul(e); }
        else break;
    }
    return v;
}
static long eval_rel(expr_t *e) {
    long v = eval_add(e);
    for (;;) {
        skip_ws(e);
        if (e->p[0] == '<' && e->p[1] == '=') { e->p += 2; v = v <= eval_add(e); }
        else if (e->p[0] == '>' && e->p[1] == '=') { e->p += 2; v = v >= eval_add(e); }
        else if (e->p[0] == '<') { e->p++; v = v < eval_add(e); }
        else if (e->p[0] == '>') { e->p++; v = v > eval_add(e); }
        else break;
    }
    return v;
}
static long eval_eq(expr_t *e) {
    long v = eval_rel(e);
    for (;;) {
        skip_ws(e);
        if (e->p[0] == '=' && e->p[1] == '=') { e->p += 2; v = v == eval_rel(e); }
        else if (e->p[0] == '!' && e->p[1] == '=') { e->p += 2; v = v != eval_rel(e); }
        else break;
    }
    return v;
}
static long eval_and(expr_t *e) {
    long v = eval_eq(e);
    for (;;) {
        skip_ws(e);
        if (e->p[0] == '&' && e->p[1] == '&') { e->p += 2; long r = eval_eq(e); v = (v && r); }
        else break;
    }
    return v;
}
static long eval_or(expr_t *e) {
    long v = eval_and(e);
    for (;;) {
        skip_ws(e);
        if (e->p[0] == '|' && e->p[1] == '|') { e->p += 2; long r = eval_and(e); v = (v || r); }
        else break;
    }
    return v;
}

static char *read_include(pp_ctx_t *ctx, const char *name, int is_sys,
                          const char *parent_data, size_t *out_len) {
    *out_len = 0;
    if (ctx->include_va) {
        uint32_t vt = MEM32(ctx->include_va);
        uint32_t fn_open = vt ? MEM32(vt + 0u * 4u) : 0u;
        uint32_t fn_close = vt ? MEM32(vt + 1u * 4u) : 0u;
        if (!fn_open) return NULL;
        uint32_t g_fname = hle_guest_strdup(name);
        uint32_t g_ppdata = hle_va(hle_alloc(4));
        uint32_t g_pbytes = hle_va(hle_alloc(4));
        MEM32(g_ppdata) = 0; MEM32(g_pbytes) = 0;
        uint32_t args[6] = { ctx->include_va, is_sys ? 1u : 0u, g_fname, 0u, g_ppdata, g_pbytes };
        (void)parent_data;
        uint32_t hr = hle_call_guest(fn_open, 6, args);
        char *copy = NULL;
        if (hr == 0) {
            uint32_t d_va = MEM32(g_ppdata), b = MEM32(g_pbytes);
            if (d_va && b) {
                copy = (char *)malloc(b + 1);
                if (copy) { memcpy(copy, hle_ptr(d_va), b); copy[b] = 0; *out_len = b; }
            }
            if (fn_close && d_va) { uint32_t ca[2] = { ctx->include_va, d_va }; hle_call_guest(fn_close, 2, ca); }
        }
        hle_free(hle_ptr(g_fname)); hle_free(hle_ptr(g_ppdata)); hle_free(hle_ptr(g_pbytes));
        return copy;
    }
    char path[1024];
    if (ctx->base_dir && ctx->base_dir[0] && name[0] != '/')
        snprintf(path, sizeof path, "%s/%s", ctx->base_dir, name);
    else
        snprintf(path, sizeof path, "%s", name);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = 0;
    *out_len = rd;
    return buf;
}

static int process_file(pp_ctx_t *ctx, const char *src, size_t len,
                        const char *fname, sbuf_t *out, int depth) {
    if (depth > PP_MAX_INC) { pp_err(ctx, fname, 1, "#include nesting too deep"); return -1; }
    typedef struct { int active, seen_true; } cond_t;
    cond_t cond[PP_MAX_COND];
    int ncond = 0;
    int line_no = 1;
    char cur_file[256];
    snprintf(cur_file, sizeof cur_file, "%s", fname ? fname : "effect.fx");

    size_t i = 0;
    int in_blk = 0;
    int pending_mark = 1;   /* emit the file/line mapping before the first line */
    int spliced = 0;        /* extra physical lines joined into the last one */
    while (i < len) {
        if (spliced) { line_no += spliced; spliced = 0; pending_mark = 1; }
        /* Keep the FX parser's line/file counter aligned with the original
         * file, including lines that came from an #include. A marker consumes
         * no source line in the parser (see apply_line_directive). */
        if (pending_mark) {
            char mark[320];
            int ml = snprintf(mark, sizeof mark, "#line %d \"%s\"\n", line_no, cur_file);
            if (ml > 0 && sb_add(out, mark, (size_t)ml) != 0) return -1;
            pending_mark = 0;
        }
        sbuf_t raw = {0};
        for (;;) {
        while (i < len && src[i] != '\n') {
            if (src[i] == '\r') { i++; continue; }
            if (in_blk) {
                if (src[i] == '*' && i + 1 < len && src[i + 1] == '/') { in_blk = 0; i += 2; sb_ch(&raw, ' '); }
                else i++;
            } else if (src[i] == '/' && i + 1 < len && src[i + 1] == '/') {
                while (i < len && src[i] != '\n') i++;
            } else if (src[i] == '/' && i + 1 < len && src[i + 1] == '*') {
                in_blk = 1; i += 2; sb_ch(&raw, ' ');
            } else {
                sb_ch(&raw, src[i++]);
            }
        }
        if (i < len && src[i] == '\n') i++;
        /* C translation phase 2: a line ending in '\' continues on the next
         * one (trailing blanks after the backslash are tolerated). */
        size_t e = raw.n;
        while (e && (raw.p[e - 1] == ' ' || raw.p[e - 1] == '\t')) e--;
        if (e && raw.p[e - 1] == '\\' && i < len) {
            raw.n = e - 1;
            raw.p[raw.n] = 0;
            spliced++;
            continue;
        }
        break;
        }

        const char *lp = raw.p ? raw.p : "";
        while (*lp == ' ' || *lp == '\t') lp++;
        int active = (ncond == 0 || cond[ncond - 1].active);

        if (*lp == '#') {
            lp++;
            while (*lp == ' ' || *lp == '\t') lp++;
            const char *kw = lp;
            while (is_id_char(*lp)) lp++;
            size_t kwl = (size_t)(lp - kw);
            while (*lp == ' ' || *lp == '\t') lp++;

            if (kwl == 2 && memcmp(kw, "if", 2) == 0) {
                if (ncond >= PP_MAX_COND) { free(raw.p); pp_err(ctx, cur_file, line_no, "#if nesting too deep"); return -1; }
                int ok = 0;
                if (active) { expr_t e = { ctx, lp }; ok = (eval_or(&e) != 0); }
                cond[ncond++] = (cond_t){ active && ok, ok };
            } else if (kwl == 5 && memcmp(kw, "ifdef", 5) == 0) {
                if (ncond >= PP_MAX_COND) { free(raw.p); pp_err(ctx, cur_file, line_no, "#ifdef nesting too deep"); return -1; }
                const char *id = lp; while (is_id_char(*lp)) lp++;
                int ok = active && (find_macro(ctx, id, (size_t)(lp - id)) != NULL);
                cond[ncond++] = (cond_t){ ok, ok };
            } else if (kwl == 6 && memcmp(kw, "ifndef", 6) == 0) {
                if (ncond >= PP_MAX_COND) { free(raw.p); pp_err(ctx, cur_file, line_no, "#ifndef nesting too deep"); return -1; }
                const char *id = lp; while (is_id_char(*lp)) lp++;
                int ok = active && (find_macro(ctx, id, (size_t)(lp - id)) == NULL);
                cond[ncond++] = (cond_t){ ok, ok };
            } else if (kwl == 4 && memcmp(kw, "elif", 4) == 0) {
                if (!ncond) { free(raw.p); pp_err(ctx, cur_file, line_no, "unexpected #elif"); return -1; }
                int parent = (ncond < 2 || cond[ncond - 2].active);
                if (parent && !cond[ncond - 1].seen_true) {
                    expr_t e = { ctx, lp };
                    int ok = (eval_or(&e) != 0);
                    cond[ncond - 1].active = ok;
                    cond[ncond - 1].seen_true = ok;
                } else {
                    cond[ncond - 1].active = 0;
                }
            } else if (kwl == 4 && memcmp(kw, "else", 4) == 0) {
                if (!ncond) { free(raw.p); pp_err(ctx, cur_file, line_no, "unexpected #else"); return -1; }
                int parent = (ncond < 2 || cond[ncond - 2].active);
                cond[ncond - 1].active = parent && !cond[ncond - 1].seen_true;
                cond[ncond - 1].seen_true = 1;
            } else if (kwl == 5 && memcmp(kw, "endif", 5) == 0) {
                if (!ncond) { free(raw.p); pp_err(ctx, cur_file, line_no, "unexpected #endif"); return -1; }
                ncond--;
            } else if (active && kwl == 6 && memcmp(kw, "define", 6) == 0) {
                const char *id = lp;
                while (is_id_char(*lp)) lp++;
                size_t idl = (size_t)(lp - id);
                int func = 0, np = 0;
                char *params[PP_MAX_PARAMS];
                if (*lp == '(') {
                    func = 1; lp++;
                    while (*lp && *lp != ')') {
                        while (*lp == ' ' || *lp == '\t' || *lp == ',') lp++;
                        if (*lp == ')') break;
                        const char *ps = lp;
                        while (is_id_char(*lp)) lp++;
                        if (lp > ps && np < PP_MAX_PARAMS) {
                            params[np] = (char *)malloc((size_t)(lp - ps) + 1);
                            memcpy(params[np], ps, (size_t)(lp - ps));
                            params[np][lp - ps] = 0;
                            np++;
                        }
                    }
                    if (*lp == ')') lp++;
                }
                while (*lp == ' ' || *lp == '\t') lp++;
                define_macro(ctx, id, idl, func, params, np, lp);
                for (int k = 0; k < np; k++) free(params[k]);
            } else if (active && kwl == 5 && memcmp(kw, "undef", 5) == 0) {
                const char *id = lp; while (is_id_char(*lp)) lp++;
                undef_macro(ctx, id, (size_t)(lp - id));
            } else if (active && kwl == 7 && memcmp(kw, "include", 7) == 0) {
                char q = *lp;
                if (q == '"' || q == '<') {
                    char endq = (q == '"') ? '"' : '>';
                    lp++;
                    const char *ns = lp;
                    while (*lp && *lp != endq) lp++;
                    char incname[256];
                    size_t il = (size_t)(lp - ns);
                    if (il >= sizeof incname) il = sizeof incname - 1;
                    memcpy(incname, ns, il); incname[il] = 0;
                    size_t ilen = 0;
                    char *idata = read_include(ctx, incname, q == '<', src, &ilen);
                    if (!idata) {
                        free(raw.p);
                        pp_err(ctx, cur_file, line_no, "cannot open include file");
                        return -1;
                    }
                    int rc = process_file(ctx, idata, ilen, incname, out, depth + 1);
                    free(idata);
                    if (rc != 0) { free(raw.p); return -1; }
                    /* Back in the including file, on the line after #include. */
                    char back[320];
                    int bl = snprintf(back, sizeof back, "#line %d \"%s\"\n",
                                      line_no + 1, cur_file);
                    if (bl > 0 && sb_add(out, back, (size_t)bl) != 0) { free(raw.p); return -1; }
                    pending_mark = 0;
                }
            } else if (active && kwl == 4 && memcmp(kw, "line", 4) == 0) {
                char *end = NULL;
                long nl = strtol(lp, &end, 10);
                if (end > lp) { line_no = (int)nl - 1; pending_mark = 1; }
            }
            sb_ch(out, '\n');
        } else if (active) {
            expand_line(ctx, raw.p ? raw.p : "", out, 0);
            sb_ch(out, '\n');
        } else {
            sb_ch(out, '\n');
        }
        free(raw.p);
        line_no++;
    }
    if (ncond) { pp_err(ctx, cur_file, line_no, "unterminated #if"); return -1; }
    return 0;
}

static int pp_run(pp_ctx_t *ctx, const char *src, size_t len, const char *src_name,
                  char **out, size_t *out_len, char *err, size_t err_max) {
    sbuf_t res = {0};
    int rc = process_file(ctx, src, len, src_name ? src_name : "effect.fx", &res, 0);
    free_macros(ctx);
    if (rc != 0) {
        free(res.p);
        if (err && err_max) snprintf(err, err_max, "%s", ctx->err);
        return -1;
    }
    *out = res.p ? res.p : strdup("");
    *out_len = res.n;
    return 0;
}

int d3dx9_fxpp_preprocess(const char *src, size_t len, const char *src_name,
                          uint32_t macros_va, uint32_t include_va,
                          const char *base_dir,
                          char **out, size_t *out_len,
                          char *err, size_t err_max) {
    if (!src || !out || !out_len) return -1;
    pp_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.include_va = include_va;
    ctx.base_dir = base_dir;
    if (macros_va) {
        for (unsigned i = 0; i < 256; i++) {
            uint32_t nva = MEM32(macros_va + i * 8u);
            if (!nva) break;
            uint32_t dva = MEM32(macros_va + i * 8u + 4u);
            const char *nm = (const char *)hle_ptr(nva);
            const char *df = dva ? (const char *)hle_ptr(dva) : "";
            if (nm && *nm) define_macro(&ctx, nm, strlen(nm), 0, NULL, 0, df);
        }
    }
    return pp_run(&ctx, src, len, src_name, out, out_len, err, err_max);
}

/* Host variant for offline tools (e.g. tools/fxprobe): defines are parallel
 * C-string arrays (name[i], value[i]); no guest memory or ID3DXInclude is used,
 * includes are resolved from base_dir on the host filesystem. */
int d3dx9_fxpp_preprocess_host(const char *src, size_t len, const char *src_name,
                               const char *const *names, const char *const *vals,
                               int ndef, const char *base_dir,
                               char **out, size_t *out_len,
                               char *err, size_t err_max) {
    if (!src || !out || !out_len) return -1;
    pp_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.base_dir = base_dir;
    for (int i = 0; i < ndef && names && names[i]; i++)
        define_macro(&ctx, names[i], strlen(names[i]), 0, NULL, 0,
                     (vals && vals[i]) ? vals[i] : "");
    return pp_run(&ctx, src, len, src_name, out, out_len, err, err_max);
}
