#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "d3dx9_fxtext.h"

#define MAXTOK 16384

typedef enum { T_EOF, T_IDENT, T_NUMBER, T_STRING, T_PUNCT } toktype_t;

typedef struct { toktype_t type; char text[512]; char file[D3DX9_FXTEXT_MAX_FILE];
                 int line, col, off; } tok_t;

typedef struct {
    tok_t *toks;                 /* heap: ~4 MB on the stack is not acceptable */
    int ntok;
    int pos;
    const char *source;          /* for slicing exact HLSL function text */
    d3dx9_fx_effect *out;
} parser_t;

static void seterr(parser_t *p, int line, const char *msg) {
    if (p->out) {
        snprintf(p->out->error, D3DX9_FXTEXT_MAX_ERR, "%s", msg);
        p->out->error_line = line;
        p->out->error_col = 0;
        p->out->error_lexer = 0;
        p->out->error_token[0] = 0;
    }
}

/* Report an error at a specific token: line, column and the token text are
 * recorded so the caller can print a native "file(line,col): error Xnnnn"
 * message that points at the exact cause. */
static void seterr_tok(parser_t *p, const tok_t *t, const char *msg) {
    if (p->out) {
        snprintf(p->out->error, D3DX9_FXTEXT_MAX_ERR, "%s", msg);
        snprintf(p->out->error_file, D3DX9_FXTEXT_MAX_FILE, "%s", t->file);
        p->out->error_line = t->line;
        p->out->error_col = t->col;
        p->out->error_lexer = 0;
        snprintf(p->out->error_token, D3DX9_FXTEXT_MAX_NAME, "%s", t->text);
    }
}

/* Lexer (tokenizer) error: record line/column/token and mark the stage. */
static void seterr_lex(d3dx9_fx_effect *out, int line, int col, const char *tok,
                       const char *msg, const char *file) {
    snprintf(out->error, D3DX9_FXTEXT_MAX_ERR, "%s", msg);
    snprintf(out->error_file, D3DX9_FXTEXT_MAX_FILE, "%s", file ? file : "effect.fx");
    out->error_line = line;
    out->error_col = col;
    out->error_lexer = 1;
    snprintf(out->error_token, D3DX9_FXTEXT_MAX_NAME, "%s", tok ? tok : "");
}

/* D3DX matches effect identifiers case-insensitively. */
int d3dx9_fx_strieq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

/* D3DX spells technique/technique9/technique10 case-insensitively. */
static int is_technique_kw(const char *s) {
    static const char kw[] = "technique";
    if (!s) return 0;
    for (size_t i = 0; i < sizeof kw - 1; i++)
        if (!s[i] || tolower((unsigned char)s[i]) != kw[i]) return 0;
    return 1;
}

/* Public D3D9 sampler_state names (canonical spelling returned in *canon).
 * State names are case-insensitive in D3DX; store the canonical spelling so
 * downstream serialisation does not need to compare case again. */
static int sampler_key_known(const char *k, const char **canon) {
    static const char *names[] = {
        "Texture", "AddressU", "AddressV", "AddressW", "BorderColor",
        "MinFilter", "MagFilter", "MipFilter", "MaxAnisotropy", "MaxMipLevel",
        "MipMapLodBias", "SRGBTexture", "ElementIndex", "DMAPOffset",
        "Texture1D", "Texture2D", "Texture3D", "TextureCUBE"
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (d3dx9_fx_strieq(k, names[i])) { if (canon) *canon = names[i]; return 1; }
    return 0;
}

/* ---- tokenizer ---- */

/* The preprocessor inserts `#line N "file"` before every source line so
 * errors in an #included file are reported against that file, not against the
 * concatenated translation unit. Consume those directives here and keep the
 * mapped file on each token for diagnostics. */
static void apply_line_directive(const char *s, int len, int *line, char *file, size_t filesz) {
    const char *p = s;
    while (p < s + len && isspace((unsigned char)*p)) p++;
    if (p >= s + len || *p != '#') return;
    p++;
    while (p < s + len && isspace((unsigned char)*p)) p++;
    if (p + 4 > s + len || memcmp(p, "line", 4)) return;
    p += 4;
    char *end = NULL;
    long nl = strtol(p, &end, 10);
    if (end == p) return;
    *line = (int)nl;
    while (end < s + len && isspace((unsigned char)*end)) end++;
    if (end < s + len && *end == '"') {
        char name[D3DX9_FXTEXT_MAX_FILE]; int k = 0;
        end++;
        while (end < s + len && *end != '"' && k < (int)filesz - 1)
            name[k++] = *end++;
        name[k] = 0;
        snprintf(file, filesz, "%s", name);
    }
}

static int tokenize(const char *src, tok_t *toks, int *ntok, d3dx9_fx_effect *out) {
    int i = 0, line = 1, n = 0, linestart = 0;
    char file[D3DX9_FXTEXT_MAX_FILE]; snprintf(file, sizeof file, "%s", "effect.fx");
    int len = (int)strlen(src);
    while (i < len) {
        char c = src[i];
        if (i == linestart && c == '#') {
            apply_line_directive(src + i, len - i, &line, file, sizeof file);
            while (i < len && src[i] != '\n') i++;
            if (i < len) { i++; linestart = i; }
            continue;
        }
        if (c == '\n') { line++; i++; linestart = i; continue; }
        if (isspace((unsigned char)c)) { i++; continue; }
        if (c == '/' && i + 1 < len && src[i+1] == '/') {
            i += 2; while (i < len && src[i] != '\n') i++; continue;
        }
        if (c == '/' && i + 1 < len && src[i+1] == '*') {
            i += 2;
            while (i + 1 < len && !(src[i] == '*' && src[i+1] == '/')) { if (src[i]=='\n') { line++; linestart = i + 1; } i++; }
            if (i + 1 >= len) { seterr_lex(out, line, i - linestart + 1, "", "unterminated comment", file); return -1; }
            i += 2; continue;
        }
        if (n >= MAXTOK) { seterr_lex(out, line, i - linestart + 1, "", "too many tokens", file); return -1; }
        int col = i - linestart + 1;
        if (c == '"') {
            int j = i + 1; char buf[512]; int bi = 0;
            while (j < len && src[j] != '"') { if (src[j]=='\n') { line++; linestart = j + 1; } if (bi < 511) buf[bi++] = src[j]; j++; }
            if (j >= len) { buf[bi < 511 ? bi : 511] = 0; seterr_lex(out, line, col, buf, "unterminated string", file); return -1; }
            buf[bi] = 0;
            toks[n].type = T_STRING; toks[n].line = line; toks[n].col = col; toks[n].off = i;
            snprintf(toks[n].file, sizeof toks[n].file, "%s", file);
            snprintf(toks[n].text, sizeof toks[n].text, "\"%s\"", buf);
            n++; i = j + 1; continue;
        }
        if (strchr("{}()[];,:=<>*+-/%?!&|~^", c)) {
            char two[3] = { c, 0, 0 };
            if (i + 1 < len) {
                char c2 = src[i+1];
                if ((c=='='&&c2=='=')||(c=='!'&&c2=='=')||(c=='<'&&c2=='=')||(c=='>'&&c2=='=')||(c=='<'&&c2=='<')||(c=='>'&&c2=='>')||(c=='&'&&c2=='&')||(c=='|'&&c2=='|')) {
                    two[1]=c2;
                    toks[n].type=T_PUNCT; toks[n].line=line; toks[n].col=col; toks[n].off=i;
                    snprintf(toks[n].file, sizeof toks[n].file, "%s", file);
                    snprintf(toks[n].text, sizeof toks[n].text, "%s", two);
                    n++; i+=2; continue;
                }
            }
            toks[n].type=T_PUNCT; toks[n].line=line; toks[n].col=col; toks[n].off=i;
            snprintf(toks[n].file, sizeof toks[n].file, "%s", file);
            toks[n].text[0]=c; toks[n].text[1]=0;
            n++; i++; continue;
        }
        if (isalnum((unsigned char)c) || c == '_' || c == '.') {
            int j = i; char buf[512]; int bi = 0;
            while (j < len && (isalnum((unsigned char)src[j]) || src[j]=='_' || src[j]=='.')) {
                if (bi < 511) buf[bi++]=src[j]; j++;
            }
            buf[bi]=0;
            toks[n].type = (isdigit((unsigned char)buf[0]) || buf[0]=='.') ? T_NUMBER : T_IDENT;
            toks[n].line = line; toks[n].col = col; toks[n].off = i;
            snprintf(toks[n].file, sizeof toks[n].file, "%s", file);
            snprintf(toks[n].text, sizeof toks[n].text, "%s", buf);
            n++; i = j; continue;
        }
        char tok[2] = { c, 0 };
        char emsg[64]; snprintf(emsg, sizeof emsg, "unexpected character '%c'", c);
        seterr_lex(out, line, col, tok, emsg, file);
        return -1;
    }
    toks[n].type = T_EOF; toks[n].line = line; toks[n].col = i - linestart + 1; toks[n].off = i;
    snprintf(toks[n].file, sizeof toks[n].file, "%s", file);
    toks[n].text[0]=0; n++;
    *ntok = n; return 0;
}

/* ---- parser helpers ---- */
static tok_t *cur(parser_t *p) { return &p->toks[p->pos]; }
static tok_t *peek(parser_t *p, int k) {
    int idx = p->pos + k;
    if (idx >= p->ntok) idx = p->ntok - 1;
    return &p->toks[idx];
}
static int accept(parser_t *p, const char *text) {
    if (strcmp(cur(p)->text, text) == 0) { p->pos++; return 1; }
    return 0;
}
static int expect(parser_t *p, const char *text) {
    if (accept(p, text)) return 0;
    char msg[128]; snprintf(msg, sizeof msg, "expected '%s' got '%s'", text, cur(p)->text);
    seterr_tok(p, cur(p), msg); return -1;
}

static void ensure_param_cap(d3dx9_fx_effect *e) {
    if (e->param_count >= e->param_cap) {
        e->param_cap = e->param_cap ? e->param_cap*2 : 16;
        e->params = realloc(e->params, e->param_cap * sizeof *e->params);
    }
}
static void ensure_tech_cap(d3dx9_fx_effect *e) {
    if (e->tech_count >= e->tech_cap) {
        e->tech_cap = e->tech_cap ? e->tech_cap*2 : 8;
        e->techniques = realloc(e->techniques, e->tech_cap * sizeof *e->techniques);
    }
}
static void ensure_pass_cap(d3dx9_fx_technique *t) {
    if (t->pass_count >= t->pass_cap) {
        t->pass_cap = t->pass_cap ? t->pass_cap*2 : 8;
        t->passes = realloc(t->passes, t->pass_cap * sizeof *t->passes);
    }
}
static void ensure_state_cap(d3dx9_fx_pass *pass) {
    if (pass->state_count >= pass->state_cap) {
        pass->state_cap = pass->state_cap ? pass->state_cap*2 : 16;
        pass->states = realloc(pass->states, pass->state_cap * sizeof *pass->states);
    }
}

/* capture tokens until terminator at depth 0 */
static int capture_until(parser_t *p, const char *term, char *buf, int bufsize) {
    buf[0] = 0; int bi = 0; int depth = 0;
    while (cur(p)->type != T_EOF) {
        if (depth == 0 && strcmp(cur(p)->text, term) == 0) break;
        if (strcmp(cur(p)->text, "{")==0 || strcmp(cur(p)->text, "(")==0 || strcmp(cur(p)->text, "[")==0) depth++;
        else if (strcmp(cur(p)->text, "}")==0 || strcmp(cur(p)->text, ")")==0 || strcmp(cur(p)->text, "]")==0) {
            if (depth > 0) depth--; else break;
        }
        int tlen = (int)strlen(cur(p)->text);
        if (bi + tlen + 2 < bufsize) {
            if (bi > 0) buf[bi++] = ' ';
            memcpy(buf + bi, cur(p)->text, tlen); bi += tlen; buf[bi] = 0;
        }
        p->pos++;
    }
    return 0;
}

/* Parse an optional annotation block < ... > (balanced angle brackets) and
 * store its inner text (space-joined) in out. Consumes nothing if the current
 * token is not '<'. Returns 0 on success, -1 on error. */
static int parse_annotation(parser_t *p, char *out, size_t outsz) {
    if (!(cur(p)->type == T_PUNCT && strcmp(cur(p)->text, "<") == 0)) return 0;
    int bi = (int)strlen(out);
    accept(p, "<");
    int depth = 0;
    while (cur(p)->type != T_EOF) {
        if (depth == 0 && strcmp(cur(p)->text, ">") == 0) break;
        if (strcmp(cur(p)->text, "<") == 0) depth++;
        else if (strcmp(cur(p)->text, ">") == 0) { if (depth > 0) depth--; else break; }
        int tlen = (int)strlen(cur(p)->text);
        if (bi + tlen + 2 < (int)outsz) {
            if (bi > 0 && out[bi-1] != ' ') out[bi++] = ' ';
            memcpy(out + bi, cur(p)->text, (size_t)tlen); bi += tlen; out[bi] = 0;
        }
        p->pos++;
    }
    if (!accept(p, ">")) { seterr_tok(p, cur(p), "expected '>' in annotation"); return -1; }
    return 0;
}

/* ---- parse param ---- */
static int is_type_qualifier(const char *s) {
    static const char *q[] = { "static","const","shared","uniform","extern",
        "volatile","in","out","inout","row_major","column_major","inline", NULL };
    for (int i = 0; q[i]; i++) if (strcmp(s, q[i]) == 0) return 1;
    return 0;
}
static int parse_param(parser_t *p) {
    if (cur(p)->type != T_IDENT) return -1;
    char type[64]; snprintf(type, sizeof type, "%s", cur(p)->text);
    if (is_technique_kw(type) || d3dx9_fx_strieq(type,"pass") ||
        strcmp(type,"sampler")==0 || strcmp(type,"sampler_state")==0 ||
        strcmp(type,"vertexshader")==0 || strcmp(type,"pixelshader")==0)
        return -2; /* not a param */

    /* Leading storage/type qualifiers (static const float ...) belong to the
     * type so the exact declaration can be reconstructed for the shader unit.
     * The first token is already in `type` and cur() still points at it. */
    while (cur(p)->type == T_IDENT && is_type_qualifier(cur(p)->text)) {
        p->pos++;
        if (cur(p)->type != T_IDENT) { seterr_tok(p, cur(p),"expected type after qualifier"); return -1; }
        snprintf(type, sizeof type, "%s %s", type, cur(p)->text);
    }

    p->pos++;
    if (cur(p)->type != T_IDENT) { seterr_tok(p, cur(p),"expected parameter name"); return -1; }
    char name[64]; snprintf(name, sizeof name, "%s", cur(p)->text);
    p->pos++;

    /* optional array, any number of dimensions: name[3][4] */
    while (accept(p, "[")) {
        while (cur(p)->type != T_EOF && !accept(p, "]")) p->pos++;
    }

    char semantic[64] = "";
    if (accept(p, ":")) {
        if (cur(p)->type == T_IDENT) { snprintf(semantic, sizeof semantic, "%s", cur(p)->text); p->pos++; }
        else { seterr_tok(p, cur(p),"expected semantic"); return -1; }
    }

    char defaultv[D3DX9_FXTEXT_MAX_VALUE] = "";
    char annotation[D3DX9_FXTEXT_MAX_VALUE] = "";
    /* annotation and default may appear in either order */
    int progressed = 1;
    while (progressed) {
        progressed = 0;
        if (cur(p)->type == T_PUNCT && strcmp(cur(p)->text, "<") == 0) {
            accept(p, "<");
            int bi = (int)strlen(annotation);
            int depth = 0;
            while (cur(p)->type != T_EOF) {
                if (depth == 0 && strcmp(cur(p)->text, ">") == 0) break;
                if (strcmp(cur(p)->text, "<")==0) depth++;
                else if (strcmp(cur(p)->text, ">")==0) { if (depth>0) depth--; else break; }
                int tlen = (int)strlen(cur(p)->text);
                if (bi + tlen + 2 < D3DX9_FXTEXT_MAX_VALUE) {
                    if (bi > 0 && annotation[bi-1] != ' ') annotation[bi++] = ' ';
                    memcpy(annotation + bi, cur(p)->text, tlen); bi += tlen; annotation[bi] = 0;
                }
                p->pos++;
            }
            if (!accept(p, ">")) { seterr_tok(p, cur(p),"expected '>' in annotation"); return -1; }
            progressed = 1;
        } else if (cur(p)->type == T_PUNCT && strcmp(cur(p)->text, "=") == 0) {
            accept(p, "=");
            int bi = (int)strlen(defaultv);
            int depth = 0;
            while (cur(p)->type != T_EOF) {
                if (depth == 0 && (strcmp(cur(p)->text, ";") == 0 || strcmp(cur(p)->text, "<") == 0)) break;
                if (strcmp(cur(p)->text, "{")==0 || strcmp(cur(p)->text, "(")==0 || strcmp(cur(p)->text, "[")==0) depth++;
                else if (strcmp(cur(p)->text, "}")==0 || strcmp(cur(p)->text, ")")==0 || strcmp(cur(p)->text, "]")==0) { if (depth>0) depth--; else break; }
                int tlen = (int)strlen(cur(p)->text);
                if (bi + tlen + 2 < D3DX9_FXTEXT_MAX_VALUE) {
                    if (bi > 0) defaultv[bi++] = ' ';
                    memcpy(defaultv + bi, cur(p)->text, tlen); bi += tlen; defaultv[bi] = 0;
                }
                p->pos++;
            }
            progressed = 1;
        } else {
            break;
        }
    }

    if (!accept(p, ";")) { seterr_tok(p, cur(p),"expected ';' after parameter"); return -1; }

    ensure_param_cap(p->out);
    d3dx9_fx_param *param = &p->out->params[p->out->param_count++];
    memset(param, 0, sizeof *param);
    snprintf(param->type, sizeof param->type, "%s", type);
    snprintf(param->name, sizeof param->name, "%s", name);
    snprintf(param->semantic, sizeof param->semantic, "%s", semantic);
    snprintf(param->default_value, sizeof param->default_value, "%s", defaultv);
    snprintf(param->annotation, sizeof param->annotation, "%s", annotation);
    return 0;
}

static int parse_stage_suffix(parser_t *p);

/* ---- parse sampler ---- */
static int parse_sampler(parser_t *p) {
    if (strncmp(cur(p)->text, "sampler", 7) != 0) return -2;
    char type[64]; snprintf(type, sizeof type, "%s", cur(p)->text);
    char ann[D3DX9_FXTEXT_MAX_VALUE] = "";
    p->pos++;
    if (cur(p)->type != T_IDENT) { seterr_tok(p, cur(p),"expected sampler name"); return -1; }
    char name[64]; snprintf(name, sizeof name, "%s", cur(p)->text);
    p->pos++;
    /* D3DX allows an annotation before and/or after a sampler's name. */
    if (parse_annotation(p, ann, sizeof ann) != 0) return -1;
    if (cur(p)->type == T_IDENT) {
        snprintf(name, sizeof name, "%s", cur(p)->text);
        p->pos++;
        if (parse_annotation(p, ann, sizeof ann) != 0) return -1;
    }

    if (accept(p, "=")) {
        if (cur(p)->type == T_IDENT && strcmp(cur(p)->text, "sampler_state") == 0) p->pos++;
        else { seterr_tok(p, cur(p),"expected sampler_state"); return -1; }
    }
    if (!accept(p, "{")) { seterr_tok(p, cur(p),"expected '{' in sampler_state"); return -1; }
    /* Structured sampler_state: key = value ; pairs, not an opaque string. */
    d3dx9_fx_state states[64];
    int nstates = 0;
    while (cur(p)->type != T_EOF && strcmp(cur(p)->text, "}") != 0) {
        if (cur(p)->type != T_IDENT) { seterr_tok(p, cur(p),"expected sampler state name"); return -1; }
        tok_t keytok = *cur(p);
        int line = cur(p)->line;
        char key[D3DX9_FXTEXT_MAX_NAME];
        snprintf(key, sizeof key, "%s", cur(p)->text);
        p->pos++;
        int stage = parse_stage_suffix(p);
        if (stage == -2) return -1;
        const char *canon = NULL;
        if (!sampler_key_known(key, &canon)) { seterr_tok(p, &keytok, "unknown sampler state"); return -1; }
        if (!accept(p, "=")) { seterr_tok(p, cur(p),"expected '=' in sampler_state"); return -1; }
        char value[D3DX9_FXTEXT_MAX_VALUE] = "";
        int bi = 0, depth = 0;
        while (cur(p)->type != T_EOF) {
            if (depth == 0 && strcmp(cur(p)->text, ";") == 0) break;
            if (strcmp(cur(p)->text, "(")==0 || strcmp(cur(p)->text, "{")==0 || strcmp(cur(p)->text, "[")==0) depth++;
            else if (strcmp(cur(p)->text, ")")==0 || strcmp(cur(p)->text, "}")==0 || strcmp(cur(p)->text, "]")==0) {
                if (depth > 0) depth--; else break;
            }
            int tlen = (int)strlen(cur(p)->text);
            if (bi + tlen + 2 < (int)sizeof value) {
                if (bi > 0) value[bi++] = ' ';
                memcpy(value + bi, cur(p)->text, (size_t)tlen);
                bi += tlen; value[bi] = 0;
            }
            p->pos++;
        }
        if (!accept(p, ";")) { seterr_tok(p, cur(p),"expected ';' in sampler_state"); return -1; }
        if (nstates >= (int)(sizeof states / sizeof states[0])) {
            seterr(p, line, "too many sampler states"); return -1;
        }
        d3dx9_fx_state *st = &states[nstates++];
        memset(st, 0, sizeof *st);
        snprintf(st->key, sizeof st->key, "%s", canon);
        snprintf(st->value, sizeof st->value, "%s", value);
        snprintf(st->file, sizeof st->file, "%s", keytok.file);
        st->line = line;
        st->stage = stage;
    }
    if (!accept(p, "}")) { seterr_tok(p, cur(p),"expected '}' in sampler_state"); return -1; }
    ensure_param_cap(p->out);
    d3dx9_fx_param *param = &p->out->params[p->out->param_count++];
    memset(param, 0, sizeof *param);
    snprintf(param->type, sizeof param->type, "%s", type);
    snprintf(param->name, sizeof param->name, "%s", name);
    snprintf(param->annotation, sizeof param->annotation, "%s", ann);
    if (nstates) {
        param->sampler_states = malloc((size_t)nstates * sizeof *param->sampler_states);
        if (!param->sampler_states) { seterr_tok(p, cur(p),"out of memory"); return -1; }
        memcpy(param->sampler_states, states, (size_t)nstates * sizeof *states);
        param->sampler_state_count = nstates;
    }
    accept(p, ";");
    return 0;
}

/* D3DX state names may carry an explicit stage: Texture[0], ColorOp[1].
 * Consume "[n]" after the identifier and return -1 for no suffix, >=0 for the
 * stage, or -2 on a malformed suffix (with a token-precise error). */
static int parse_stage_suffix(parser_t *p) {
    if (cur(p)->type != T_PUNCT || strcmp(cur(p)->text, "[") != 0) return -1;
    p->pos++;
    if (cur(p)->type != T_NUMBER) {
        seterr_tok(p, cur(p), "expected integer state index");
        return -2;
    }
    int stage = atoi(cur(p)->text);
    if (stage < 0 || stage > 31) {
        seterr_tok(p, cur(p), "state index out of range");
        return -2;
    }
    p->pos++;
    if (!accept(p, "]")) {
        seterr_tok(p, cur(p), "expected ']' after state index");
        return -2;
    }
    return stage;
}

/* ---- parse pass ---- */
static int parse_pass(parser_t *p, d3dx9_fx_pass *pass) {
    memset(pass, 0, sizeof *pass);
    if (cur(p)->type == T_IDENT && strcmp(cur(p)->text, "pass") == 0) p->pos++;
    if (parse_annotation(p, pass->annotation, sizeof pass->annotation) != 0) return -1;
    if (cur(p)->type == T_IDENT) {
        snprintf(pass->name, sizeof pass->name, "%s", cur(p)->text);
        p->pos++;
    }
    if (parse_annotation(p, pass->annotation, sizeof pass->annotation) != 0) return -1;
    if (!accept(p, "{")) { seterr_tok(p, cur(p),"expected '{' in pass"); return -1; }
    while (cur(p)->type != T_EOF && strcmp(cur(p)->text, "}") != 0) {
        if (cur(p)->type != T_IDENT) { seterr_tok(p, cur(p),"expected state name in pass"); return -1; }
        char base[64]; snprintf(base, sizeof base, "%s", cur(p)->text);
        int state_line = cur(p)->line;
        char state_file[D3DX9_FXTEXT_MAX_FILE]; snprintf(state_file, sizeof state_file, "%s", cur(p)->file);
        p->pos++;
        int stage = parse_stage_suffix(p);
        if (stage == -2) return -1;
        char lhs[80];
        if (stage >= 0) snprintf(lhs, sizeof lhs, "%s[%d]", base, stage);
        else snprintf(lhs, sizeof lhs, "%s", base);
        if (!accept(p, "=")) { seterr_tok(p, cur(p),"expected '=' in pass state"); return -1; }

        if (d3dx9_fx_strieq(lhs, "VertexShader") || d3dx9_fx_strieq(lhs, "PixelShader")) {
            int is_vs = d3dx9_fx_strieq(lhs, "VertexShader");
            if (cur(p)->type == T_IDENT && strcmp(cur(p)->text, "NULL") == 0) {
                p->pos++;
                if (!accept(p, ";")) { seterr_tok(p, cur(p),"expected ';' after NULL shader"); return -1; }
                ensure_state_cap(pass);
                d3dx9_fx_state *st = &pass->states[pass->state_count++];
                memset(st, 0, sizeof *st);
                snprintf(st->key, sizeof st->key, "%s", lhs);
                snprintf(st->value, sizeof st->value, "NULL");
                snprintf(st->file, sizeof st->file, "%s", state_file);
                st->line = state_line;
                st->stage = stage;
                continue;                       /* no shader attached */
            }
            if (cur(p)->type == T_IDENT && strcmp(cur(p)->text, "asm") == 0) {
                /* Inline assembly (public FX syntax): `= asm { ps.1.1 ... };`.
                 * Keep the body text verbatim; lines matter to the assembler. */
                p->pos++;
                if (strcmp(cur(p)->text, "{") != 0) { seterr_tok(p, cur(p),"expected '{' after asm"); return -1; }
                int body_off = cur(p)->off + 1, depth = 0;
                while (cur(p)->type != T_EOF) {
                    if (strcmp(cur(p)->text, "{") == 0) depth++;
                    else if (strcmp(cur(p)->text, "}") == 0 && --depth == 0) break;
                    p->pos++;
                }
                if (cur(p)->type == T_EOF) { seterr_tok(p, cur(p),"unterminated asm block"); return -1; }
                int body_end = cur(p)->off;
                p->pos++;                                   /* '}' */
                if (!accept(p, ";")) { seterr_tok(p, cur(p),"expected ';' after asm block"); return -1; }
                d3dx9_fx_shader_ref *ref = is_vs ? &pass->vs : &pass->ps;
                if (is_vs) pass->has_vs = 1; else pass->has_ps = 1;
                free(ref->asm_src);
                size_t n = body_end > body_off ? (size_t)(body_end - body_off) : 0;
                ref->asm_src = malloc(n + 1);
                if (!ref->asm_src) { seterr_tok(p, cur(p),"out of memory"); return -1; }
                memcpy(ref->asm_src, p->source + body_off, n);
                ref->asm_src[n] = 0;
                snprintf(ref->profile, sizeof ref->profile, "asm");
                snprintf(ref->name, sizeof ref->name, "asm");
                continue;
            }
            if (!accept(p, "compile")) {
                seterr_tok(p, cur(p),"expected 'compile' before shader profile");
                return -1;
            }
            if (cur(p)->type != T_IDENT) { seterr_tok(p, cur(p),"expected shader profile"); return -1; }
            char profile[64]; snprintf(profile, sizeof profile, "%s", cur(p)->text);
            p->pos++;
            if (cur(p)->type != T_IDENT) { seterr_tok(p, cur(p),"expected shader entry"); return -1; }
            char entry[64]; snprintf(entry, sizeof entry, "%s", cur(p)->text);
            p->pos++;
            char args[D3DX9_FXTEXT_MAX_VALUE] = "";
            if (accept(p, "(")) {
                int bi = 0, depth = 1;
                while (cur(p)->type != T_EOF && depth > 0) {
                    if (strcmp(cur(p)->text, "(") == 0) depth++;
                    else if (strcmp(cur(p)->text, ")") == 0) {
                        depth--;
                        if (depth == 0) { p->pos++; break; }
                    }
                    int tlen = (int)strlen(cur(p)->text);
                    if (bi + tlen + 2 < D3DX9_FXTEXT_MAX_VALUE) {
                        if (bi > 0) args[bi++] = ' ';
                        memcpy(args + bi, cur(p)->text, tlen); bi += tlen; args[bi] = 0;
                    }
                    p->pos++;
                }
            }
            if (!accept(p, ";")) { seterr_tok(p, cur(p),"expected ';' after shader"); return -1; }
            d3dx9_fx_shader_ref *ref = is_vs ? &pass->vs : &pass->ps;
            if (is_vs) pass->has_vs = 1; else pass->has_ps = 1;
            snprintf(ref->profile, sizeof ref->profile, "%s", profile);
            snprintf(ref->entry, sizeof ref->entry, "%s", entry);
            snprintf(ref->args, sizeof ref->args, "%s", args);
            snprintf(ref->name, sizeof ref->name, "%s", entry);
        } else {
            /* generic state: capture RHS until ; */
            char value[D3DX9_FXTEXT_MAX_VALUE] = "";
            int bi = 0, depth = 0;
            while (cur(p)->type != T_EOF) {
                if (depth == 0 && strcmp(cur(p)->text, ";") == 0) break;
                if (strcmp(cur(p)->text, "{")==0 || strcmp(cur(p)->text, "(")==0 || strcmp(cur(p)->text, "[")==0) depth++;
                else if (strcmp(cur(p)->text, "}")==0 || strcmp(cur(p)->text, ")")==0 || strcmp(cur(p)->text, "]")==0) { if (depth>0) depth--; else break; }
                int tlen = (int)strlen(cur(p)->text);
                if (bi + tlen + 2 < D3DX9_FXTEXT_MAX_VALUE) {
                    if (bi > 0) value[bi++] = ' ';
                    memcpy(value + bi, cur(p)->text, tlen); bi += tlen; value[bi] = 0;
                }
                p->pos++;
            }
            if (!accept(p, ";")) { seterr_tok(p, cur(p),"expected ';' in pass state"); return -1; }
            ensure_state_cap(pass);
            d3dx9_fx_state *st = &pass->states[pass->state_count++];
            memset(st, 0, sizeof *st);
            snprintf(st->key, sizeof st->key, "%s", lhs);
            snprintf(st->value, sizeof st->value, "%s", value);
            snprintf(st->file, sizeof st->file, "%s", state_file);
            st->line = state_line;
            st->stage = stage;
        }
    }
    if (!accept(p, "}")) { seterr_tok(p, cur(p),"expected '}' to close pass"); return -1; }
    return 0;
}

/* ---- parse technique ---- */
static int parse_technique(parser_t *p) {
    if (cur(p)->type != T_IDENT || !is_technique_kw(cur(p)->text)) return -2;
    p->pos++;
    ensure_tech_cap(p->out);
    d3dx9_fx_technique *tech = &p->out->techniques[p->out->tech_count++];
    memset(tech, 0, sizeof *tech);

    if (parse_annotation(p, tech->annotation, sizeof tech->annotation) != 0) return -1;
    if (cur(p)->type == T_IDENT) {
        snprintf(tech->name, sizeof tech->name, "%s", cur(p)->text);
        p->pos++;
    } else {
        snprintf(tech->name, sizeof tech->name, "technique");
    }
    /* optional params in parens */
    if (accept(p, "(")) {
        while (cur(p)->type != T_EOF && !accept(p, ")")) p->pos++;
    }
    if (parse_annotation(p, tech->annotation, sizeof tech->annotation) != 0) return -1;
    if (!accept(p, "{")) { seterr_tok(p, cur(p),"expected '{' in technique"); return -1; }
    while (cur(p)->type != T_EOF && strcmp(cur(p)->text, "}") != 0) {
        if (cur(p)->type == T_IDENT && d3dx9_fx_strieq(cur(p)->text, "pass")) {
            ensure_pass_cap(tech);
            d3dx9_fx_pass *pass = &tech->passes[tech->pass_count++];
            memset(pass, 0, sizeof *pass);
            if (parse_pass(p, pass) != 0) return -1;
        } else {
            /* skip unknown statement until ; */
            while (cur(p)->type != T_EOF && strcmp(cur(p)->text, ";") != 0) p->pos++;
            accept(p, ";");
        }
    }
    if (!accept(p, "}")) { seterr_tok(p, cur(p),"expected '}' to close technique"); return -1; }
    return 0;
}

/* ---- top level ---- */
/* Error recovery: skip tokens until a ';' at depth 0 (consumed) or a closing
 * bracket at depth 0 (consumed), so one bad top-level construct does not abort
 * the whole parse ("bis Semikolon/Klammerende weiterlesen"). */
static void sync_top(parser_t *p) {
    int depth = 0;
    while (cur(p)->type != T_EOF) {
        const char *t = cur(p)->text;
        if (depth == 0 && strcmp(t, ";") == 0) { p->pos++; return; }
        if (strcmp(t,"{")==0 || strcmp(t,"(")==0 || strcmp(t,"[")==0) depth++;
        else if (strcmp(t,"}")==0 || strcmp(t,")")==0 || strcmp(t,"]")==0) {
            if (depth > 0) depth--;
            else { p->pos++; return; }
        }
        p->pos++;
    }
}

int d3dx9_fxtext_parse(const char *source, d3dx9_fx_effect *out) {
    if (!source || !out) return -1;
    memset(out, 0, sizeof *out);
    size_t srclen = strlen(source);
    if (srclen > D3DX9_FXTEXT_MAX_SRC) {
        snprintf(out->error, sizeof out->error, "source exceeds %u bytes", D3DX9_FXTEXT_MAX_SRC);
        out->error_line = 1;
        return -1;
    }
    parser_t p; memset(&p, 0, sizeof p);
    p.out = out;
    p.source = source;
    p.toks = (tok_t *)calloc(MAXTOK, sizeof(tok_t));
    if (!p.toks) { snprintf(out->error, sizeof out->error, "out of memory"); return -1; }
    if (tokenize(source, p.toks, &p.ntok, out) != 0) { free(p.toks); return -1; }
    int had_error = 0;
    char err0[D3DX9_FXTEXT_MAX_ERR] = ""; int el0 = 0, ec0 = 0;
    while (cur(&p)->type != T_EOF) {
        if (cur(&p)->type == T_IDENT && strcmp(cur(&p)->text, "struct") == 0) {
            /* Top-level struct definition: capture its exact text so a shader
             * translation unit can prepend it before the entry function. */
            int start = cur(&p)->off;
            p.pos++;                              /* 'struct' */
            char sname[D3DX9_FXTEXT_MAX_NAME] = "";
            if (cur(&p)->type == T_IDENT) { snprintf(sname, sizeof sname, "%s", cur(&p)->text); p.pos++; }
            int end = (int)strlen(p.source);
            if (accept(&p, "{")) {
                int depth = 1;
                while (cur(&p)->type != T_EOF && depth > 0) {
                    if (strcmp(cur(&p)->text, "{") == 0) depth++;
                    else if (strcmp(cur(&p)->text, "}") == 0) depth--;
                    if (depth > 0) p.pos++;
                    else { end = cur(&p)->off + (int)strlen(cur(&p)->text); p.pos++; break; }
                }
            }
            accept(&p, ";");                  /* optional trailing ';' */
            {
                d3dx9_fx_effect *e = p.out;
                if (e->struct_count >= e->struct_cap) {
                    e->struct_cap = e->struct_cap ? e->struct_cap * 2 : 8;
                    e->structs = realloc(e->structs, e->struct_cap * sizeof *e->structs);
                    if (!e->structs) { snprintf(e->error, sizeof e->error, "out of memory"); goto fail; }
                }
                d3dx9_fx_struct *sd = &e->structs[e->struct_count++];
                memset(sd, 0, sizeof *sd);
                snprintf(sd->name, sizeof sd->name, "%s", sname);
                size_t n = (size_t)(end - start);
                if (n >= sizeof sd->source) n = sizeof sd->source - 1;
                memcpy(sd->source, p.source + start, n);
                sd->source[n] = 0;
            }
        } else if (cur(&p)->type == T_IDENT && is_technique_kw(cur(&p)->text)) {
            if (parse_technique(&p) != 0) {
                if (!had_error) { snprintf(err0, sizeof err0, "%s", out->error); el0 = out->error_line; ec0 = out->error_col; }
                had_error = 1; sync_top(&p);
            }
        } else if (cur(&p)->type == T_IDENT && strncmp(cur(&p)->text, "sampler", 7) == 0) {
            if (parse_sampler(&p) != 0) {
                if (!had_error) { snprintf(err0, sizeof err0, "%s", out->error); el0 = out->error_line; ec0 = out->error_col; }
                had_error = 1; sync_top(&p);
            }
        } else if (cur(&p)->type == T_IDENT && peek(&p, 1)->type == T_IDENT &&
                   strcmp(peek(&p, 2)->text, "(") == 0) {
            /* Function definition: keep the exact HLSL text so a caller can
             * compile it later, instead of discarding the body. */
            int start = cur(&p)->off, line = cur(&p)->line, end = (int)strlen(p.source);
            char rettype[64], name[64], args[D3DX9_FXTEXT_MAX_VALUE] = "";
            snprintf(rettype, sizeof rettype, "%s", cur(&p)->text);
            snprintf(name, sizeof name, "%s", peek(&p, 1)->text);
            p.pos += 2;
            if (accept(&p, "(")) {
                int depth = 1;
                while (cur(&p)->type != T_EOF && depth > 0) {
                    if (strcmp(cur(&p)->text, "(") == 0) depth++;
                    else if (strcmp(cur(&p)->text, ")") == 0) depth--;
                    if (depth > 0) {
                        int tlen = (int)strlen(cur(&p)->text);
                        if ((int)strlen(args) + tlen + 2 < (int)sizeof args) {
                            if (args[0]) strcat(args, " ");
                            strcat(args, cur(&p)->text);
                        }
                        p.pos++;
                    } else { p.pos++; break; }
                }
            }
            if (accept(&p, ":")) {
                while (cur(&p)->type == T_IDENT) p.pos++;
            }
            if (accept(&p, "{")) {
                int depth = 1;
                while (cur(&p)->type != T_EOF && depth > 0) {
                    if (strcmp(cur(&p)->text, "{") == 0) depth++;
                    else if (strcmp(cur(&p)->text, "}") == 0) depth--;
                    if (depth > 0) p.pos++;
                    else { end = cur(&p)->off + (int)strlen(cur(&p)->text); p.pos++; break; }
                }
            } else {
                while (cur(&p)->type != T_EOF && strcmp(cur(&p)->text, ";") != 0) p.pos++;
                end = cur(&p)->off + (int)strlen(cur(&p)->text);
                accept(&p, ";");
            }
            {
                d3dx9_fx_effect *e = p.out;
                if (e->function_count >= e->function_cap) {
                    e->function_cap = e->function_cap ? e->function_cap * 2 : 8;
                    e->functions = realloc(e->functions, e->function_cap * sizeof *e->functions);
                    if (!e->functions) { snprintf(e->error, sizeof e->error, "out of memory"); goto fail; }
                }
                d3dx9_fx_function *fn = &e->functions[e->function_count++];
                memset(fn, 0, sizeof *fn);
                snprintf(fn->name, sizeof fn->name, "%s", name);
                snprintf(fn->return_type, sizeof fn->return_type, "%s", rettype);
                snprintf(fn->args, sizeof fn->args, "%s", args);
                fn->line = line;
                size_t n = (size_t)(end - start);
                if (n >= sizeof fn->source) n = sizeof fn->source - 1;
                memcpy(fn->source, p.source + start, n);
                fn->source[n] = 0;
            }
        } else {
            int r = parse_param(&p);
            if (r == -2) {
                seterr_tok(&p, cur(&p),"unexpected top-level construct");
                r = -1;
            }
            if (r != 0) {
                if (!had_error) { snprintf(err0, sizeof err0, "%s", out->error); el0 = out->error_line; ec0 = out->error_col; }
                had_error = 1; sync_top(&p);
            }
        }
    }
    free(p.toks);
    if (had_error) {
        /* Report the first error but keep all successfully parsed constructs. */
        snprintf(out->error, sizeof out->error, "%s", err0);
        out->error_line = el0; out->error_col = ec0;
        return -1;
    }
    return 0;
fail:
    free(p.toks);
    return -1;
}

void d3dx9_fxtext_free(d3dx9_fx_effect *out) {
    if (!out) return;
    for (int i = 0; i < out->param_count; i++) free(out->params[i].sampler_states);
    free(out->functions);
    free(out->structs);
    for (int i = 0; i < out->tech_count; i++) {
        for (int j = 0; j < out->techniques[i].pass_count; j++) {
            free(out->techniques[i].passes[j].states);
            free(out->techniques[i].passes[j].vs.asm_src);
            free(out->techniques[i].passes[j].ps.asm_src);
        }
        free(out->techniques[i].passes);
    }
    free(out->techniques);
    free(out->params);
    memset(out, 0, sizeof *out);
}
