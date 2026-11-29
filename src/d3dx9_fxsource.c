/*
 * d3dx9_fxsource.c - build ID3DXEffect objects from .fx SOURCE text.
 *
 * The text is parsed with d3dx9_fxtext, each pass's HLSL function is compiled
 * with D3DXCompileShader (vkd3d bridge) to legacy D3D9 bytecode, and the
 * resulting shader objects are bound by the effect state machine. Parameter
 * registers come from the compiler's ID3DXConstantTable, never from declaration
 * order. Defines, the include interface and compile flags are passed through
 * to every shader compile. The banned binary FX container (9b20a12 /
 * d3dx9_fxbin) is neither read nor registered. Anything the text parser or the
 * compiler cannot do is an error with a log.
 */
#include <stdio.h>
#include "d3d9_hle.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "win32hle.h"
void d3d_QueryInterface(void);
#include "d3dx9_fxtext.h"
#include "d3dx9_fxneutral.h"
#include "d3dx9_fxpp.h"
#include "d3dx9_fxneutral.h"
#include "d3dx9_effect_hle.h"
#include "d3dx9_fxbin_hle.h"
#include "d3dx9_fxvtbl.h"
#include "d3dx9_asm.h"

extern uint32_t hle_d3d9fx_compile_source(const char *src, size_t src_len,
    const char *src_name, uint32_t macros_va, uint32_t include_va,
    const char *entry, const char *profile, uint32_t flags,
    uint32_t ppShader, uint32_t ppErr, uint32_t ppCT);

#define D3D_OK 0u
#define D3DERR_INVALIDCALL 0x8876086Cu
#define E_FAIL 0x80004005u
#define D3DXERR_NOTAVAILABLE 0x88760866u

static void set_err(uint32_t ppErr, const char *msg) {
    if (!ppErr) return;
    uint32_t s = hle_guest_strdup(msg ? msg : "fx source error");
    if (s) MEM32(ppErr) = s;
}

/* Native-like FX/HLSL error codes per stage (the "Xnnnn" in the message). */
#define FXCODE_LEXER   "X5000"
#define FXCODE_PARSER  "X5001"
#define FXCODE_HLSL    "X5014"
#define FXCODE_ASM     "X5002"
#define FXCODE_SERIAL  "X5003"

/* Report a stage-specific FX error both to the trace and to ppErrorMsgs in the
 * native "file(line,col): error Xnnnn: msg" form, tagged with the stage (and
 * the offending token when known), so the caller sees the exact cause
 * (lexer/parser/HLSL/assembler/serialise) instead of a generic failure. */
static void set_err_stage(uint32_t ppErr, const char *file, int line, int col,
                          const char *token, const char *code, const char *stage,
                          const char *msg) {
    char native[512], full[640];
    const char *f = file ? file : "effect.fx";
    const char *m = (msg && *msg) ? msg : "error";
    if (line > 0 && col > 0)
        snprintf(native, sizeof native, "%s(%d,%d): error %s: %s", f, line, col, code, m);
    else if (line > 0)
        snprintf(native, sizeof native, "%s(%d): error %s: %s", f, line, code, m);
    else
        snprintf(native, sizeof native, "%s: error %s: %s", f, code, m);
    if (token && *token)
        snprintf(full, sizeof full, "%s [%s, token '%s']", native, stage, token);
    else
        snprintf(full, sizeof full, "%s [%s]", native, stage);
    fprintf(stderr, "[d3dx9fx] %s error: %s\n", stage, full);
    set_err(ppErr, full);
}

/* Report a parser/lexer error captured by d3dx9_fxtext. The stage (lexer vs
 * parser) and its X-code are chosen from the parser's own classification, and
 * line, column and the offending token are passed through. */
static void set_err_parsed(uint32_t ppErr, const d3dx9_fx_effect *fx) {
    const char *file = fx->error_file[0] ? fx->error_file : "effect.fx";
    if (fx->error_lexer)
        set_err_stage(ppErr, file, fx->error_line, fx->error_col,
                      fx->error_token, FXCODE_LEXER, "lexer", fx->error);
    else
        set_err_stage(ppErr, file, fx->error_line, fx->error_col,
                      fx->error_token, FXCODE_PARSER, "parser", fx->error);
}

/* ---- line map: physical line in the preprocessed unit -> original file/line
 * vkd3d ignores #line, so its diagnostics use physical lines; translate them
 * back with the #line markers the preprocessor emitted. Index 1-based. */
typedef struct { char file[256]; int line; } fx_lmap_t;
static fx_lmap_t *g_fx_lmap = NULL;
static int g_fx_nlines = 0;

static fx_lmap_t *fx_build_linemap(const char *pp, size_t len) {
    if (g_fx_lmap) { free(g_fx_lmap); g_fx_lmap = NULL; g_fx_nlines = 0; }
    int cap = 1; for (size_t k = 0; k < len; k++) if (pp[k]=='\n') cap++;
    fx_lmap_t *map = (fx_lmap_t *)calloc((size_t)cap + 2, sizeof(fx_lmap_t));
    if (!map) return NULL;
    char cur_file[256]; snprintf(cur_file, sizeof cur_file, "%s", "effect.fx");
    int cur_line = 1, phys = 1;
    size_t i = 0;
    while (i < len) {
        size_t le = i; while (le < len && pp[le] != '\n') le++;
        const char *p = pp + i; size_t ll = le - i;
        size_t q = 0; while (q < ll && (p[q]==' '||p[q]=='\t')) q++;
        if (q + 5 <= ll && memcmp(p + q, "#line", 5) == 0) {
            int N = 0; char fn[256] = "";
            if (sscanf(p + q + 5, "%d \"%255[^\"]\"", &N, fn) >= 1) {
                if (N > 0) cur_line = N;
                if (fn[0]) snprintf(cur_file, sizeof cur_file, "%s", fn);
            }
        }
        if (phys <= cap + 1) {
            snprintf(map[phys].file, sizeof map[phys].file, "%s", cur_file);
            map[phys].line = cur_line;
        }
        if (!(q + 5 <= ll && memcmp(p + q, "#line", 5) == 0)) cur_line++;
        phys++;
        i = (le < len) ? le + 1 : len;
    }
    g_fx_nlines = phys - 1;
    g_fx_lmap = map;
    return map;
}

/* Replace the hard-coded "effect.fx:<physline>" prefix of each vkd3d
 * diagnostic with the original file/line from the map. vkd3d ignores #line,
 * so the number it prints is the physical line of the preprocessed unit.
 *
 * A mapped name can be up to 255 bytes, far longer than "effect.fx", so the
 * buffer is sized for the worst-case growth per line and every write is
 * bounded. snprintf's return value is the UNtruncated length; adding it to
 * the write offset (as an earlier version did) walked off the allocation. */
static char *fx_remap_message(const char *msg) {
    if (!msg) return NULL;
    if (!g_fx_lmap) return strdup(msg);
    const char *needle = "effect.fx";
    const size_t nlen = strlen(needle);
    size_t lines = 1;
    for (const char *q = msg; *q; q++) if (*q == '\n') lines++;
    /* Worst case per remapped line: "effect.fx:<digits>" (at least 11 bytes)
     * becomes "<file>:<line>" (at most 255+1+10 bytes): growth <= 255. */
    const size_t cap = strlen(msg) + 1 + lines * (sizeof g_fx_lmap->file + 32);
    char *out = (char *)malloc(cap);
    if (!out) return strdup(msg);
    size_t oi = 0;
    const char *p = msg;
    while (*p && oi + 1 < cap) {
        const char *nl = strchr(p, '\n');
        size_t linelen = nl ? (size_t)(nl - p) : strlen(p);
        if (linelen > nlen + 1 && memcmp(p, needle, nlen) == 0 && p[nlen] == ':') {
            const char *q = p + nlen + 1;
            char *end = NULL;
            long P = strtol(q, &end, 10);
            if (end > q && P >= 1 && P <= g_fx_nlines && g_fx_lmap[P].file[0]) {
                /* Replace only "effect.fx:<physline>". The rest of the line
                 * (":<col>: <code>: <msg>") is copied by the loop below --
                 * formatting `end` here as well would duplicate it. */
                int w = snprintf(out + oi, cap - oi, "%s:%d",
                                 g_fx_lmap[P].file, g_fx_lmap[P].line);
                if (w > 0) {
                    size_t adv = (size_t)w;
                    if (adv > cap - oi - 1) adv = cap - oi - 1;
                    oi += adv;
                    p = end;
                    continue;
                }
            }
        }
        out[oi++] = *p++;
    }
    out[oi] = 0;
    return out;
}
/* Report an HLSL/assembler failure. The real compiler (vkd3d-shader) returns a
 * "file:line:col: Ecode: message" string; reformat it to the native D3DX
 * "file(line,col): error Xcode: message" form and tag the stage. Without a
 * compiler we still emit a clear "shader compile failed" diagnostic. */
/* Report an HLSL/assembler failure. The real compiler (vkd3d-shader) returns a
 * "file:line:col: Ecode: message" string; reformat it to the native D3DX
 * "file(line,col): error Xcode: message" form and tag the stage. Without a
 * compiler we still emit a clear "shader compile failed" diagnostic. */
static void set_err_hlsl(uint32_t ppErr, const char *raw) {
    char full[768];
    const char *m = (raw && *raw) ? raw : "shader compile failed";
    /* The compiler output lists warnings and errors in source order; report
     * the first error line ("...: E<nnnn>: ..."), not a preceding warning. */
    for (const char *ln = m; ln && *ln; ) {
        const char *e = strstr(ln, ": E");
        const char *nl = strchr(ln, '\n');
        if (e && (!nl || e < nl) && e[3] >= '0' && e[3] <= '9') { m = ln; break; }
        ln = nl ? nl + 1 : NULL;
    }
    /* Try to parse "<file>:<line>:<col>: <code>: <msg>" (vkd3d/fxc style). */
    const char *p = m;
    const char *c1 = strchr(p, ':');
    if (c1) {
        const char *c2 = strchr(c1 + 1, ':');
        if (c2) {
            const char *c3 = strchr(c2 + 1, ':');
            if (c3 && c3 > c2 + 1) {
                char file[256], code[32];
                size_t flen = (size_t)(c1 - p);
                if (flen >= sizeof file) flen = sizeof file - 1;
                memcpy(file, p, flen); file[flen] = 0;
                int line = atoi(c1 + 1);
                int col = atoi(c2 + 1);
                const char *cs = c3 + 1;
                while (*cs == ' ') cs++;
                size_t cl = 0;
                while (cs[cl] && cs[cl] != ':' && cl + 1 < sizeof code) { code[cl] = cs[cl]; cl++; }
                code[cl] = 0;
                const char *msg = cl ? cs + cl : cs;
                if (*msg == ':') msg++;
                while (*msg == ' ') msg++;
                /* Native code is Xnnnn; vkd3d uses E/Wnnnn. */
                char xcode[40];
                if (code[0] == 'E' || code[0] == 'W') snprintf(xcode, sizeof xcode, "X%s", code + 1);
                else snprintf(xcode, sizeof xcode, "%s", code);
                if (line > 0 && col > 0)
                    snprintf(full, sizeof full, "%s(%d,%d): error %s: %s [hlsl]", file, line, col, xcode, msg);
                else
                    snprintf(full, sizeof full, "%s: error %s: %s [hlsl]", file, xcode, msg);
                fprintf(stderr, "[d3dx9fx] hlsl error: %s\n", full);
                set_err(ppErr, full);
                return;
            }
        }
    }
    snprintf(full, sizeof full, "%s [hlsl]", m);
    fprintf(stderr, "[d3dx9fx] hlsl error: %s\n", full);
    set_err(ppErr, full);
}

/* ---- D3DX9FXDUMP: write the exact inputs to <dir> for offline inspection ---- */

/* Resolve one #include file through the guest ID3DXInclude (Open/Close) and
 * return a malloc'd copy of its bytes, or NULL. Mirrors the include_open
 * calling convention used by d3dx9_compiler.c. */
static char *dump_include_open(uint32_t inc, const char *name, uint32_t *out_len) {
    *out_len = 0;
    if (!inc || !name || !*name) return NULL;
    uint32_t vt = MEM32(inc);
    if (!vt) return NULL;
    uint32_t fn_open = MEM32(vt + 0u * 4u);
    uint32_t fn_close = MEM32(vt + 1u * 4u);
    if (!fn_open) return NULL;
    uint32_t g_fname = hle_guest_strdup(name);
    uint32_t g_ppdata = hle_va(hle_alloc(4));
    uint32_t g_pbytes = hle_va(hle_alloc(4));
    MEM32(g_ppdata) = 0; MEM32(g_pbytes) = 0;
    uint32_t args[6] = { inc, 0u, g_fname, 0u, g_ppdata, g_pbytes };
    uint32_t hr = hle_call_guest(fn_open, 6, args);
    char *copy = NULL;
    if (hr == 0) {
        uint32_t d_va = MEM32(g_ppdata), b = MEM32(g_pbytes);
        if (d_va && b) {
            copy = (char *)malloc(b);
            if (copy) { memcpy(copy, hle_ptr(d_va), b); *out_len = b; }
        }
        if (fn_close) { uint32_t ca[2] = { inc, d_va }; hle_call_guest(fn_close, 2, ca); }
    }
    hle_free(hle_ptr(g_fname)); hle_free(hle_ptr(g_ppdata)); hle_free(hle_ptr(g_pbytes));
    return copy;
}

/* Read a whole file from disk into a malloc'd buffer (fallback for #include
 * dumping when no ID3DXInclude interface is given). Returns NULL if absent. */
static char *dump_read_file(const char *path, uint32_t *out_len) {
    *out_len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz <= 0 || sz > (long)D3DX9_FXTEXT_MAX_SRC) { fclose(f); return NULL; }
    rewind(f);
    char *b = (char *)malloc((size_t)sz);
    if (!b) { fclose(f); return NULL; }
    size_t rd = fread(b, 1, (size_t)sz, f);
    fclose(f);
    *out_len = (uint32_t)rd;
    return b;
}

/* Write source, defines and every #include file to <dir> as separate files so
 * the coordinator can reproduce the exact failing input. Never committed. */
static void fx_dump_source(const char *s, size_t len, uint32_t defs, uint32_t inc,
                           const char *srcname) {
    const char *dir = getenv("D3DX9FXDUMP");
    if (!dir || !*dir || !s || !len) return;
    char path[1024];
    const char *base = srcname ? strrchr(srcname, '/') : NULL;
    base = base ? base + 1 : (srcname ? srcname : "effect.fx");
    snprintf(path, sizeof path, "%s/%s", dir, base);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "[d3dx9fx] D3DX9FXDUMP: cannot write %s\n", path); return; }
    fwrite(s, 1, len, f);
    fclose(f);
    fprintf(stderr, "[d3dx9fx] D3DX9FXDUMP: wrote %s (%zu bytes)\n", path, len);

    /* Defines: a NULL-terminated D3DXMACRO array { Name, Definition }. */
    if (defs) {
        snprintf(path, sizeof path, "%s/defines.txt", dir);
        f = fopen(path, "wb");
        if (f) {
            uint32_t *mac = (uint32_t *)hle_ptr(defs);
            for (uint32_t i = 0; mac && mac[i] && i < 512u; i += 2) {
                const char *nm = (const char *)hle_ptr(mac[i]);
                const char *df = mac[i + 1] ? (const char *)hle_ptr(mac[i + 1]) : "";
                fprintf(f, "%s=%s\n", nm ? nm : "", df ? df : "");
            }
            fclose(f);
            fprintf(stderr, "[d3dx9fx] D3DX9FXDUMP: wrote %s\n", path);
        }
    }

    /* #include files: scan the source for #include "x" / <x> directives and
     * dump each resolved file. Bounded so a hostile source cannot flood disk. */
    {
        int dumped = 0;
        size_t i = 0;
        while (i < len && dumped < 64) {
            if (s[i] == '#' ) {
                size_t j = i + 1;
                while (j < len && (s[j] == ' ' || s[j] == '\t')) j++;
                if (j + 7 <= len && strncmp(s + j, "include", 7) == 0) {
                    j += 7;
                    while (j < len && (s[j] == ' ' || s[j] == '\t')) j++;
                    char open = 0;
                    if (j < len && (s[j] == '"' || s[j] == '<')) { open = s[j]; j++; }
                    if (open) {
                        char incname[256]; size_t bi = 0;
                        char close = (open == '"') ? '"' : '>';
                        while (j < len && s[j] != close && bi + 1 < sizeof incname) incname[bi++] = s[j++];
                        incname[bi] = 0;
                        if (bi) {
                            uint32_t ilen = 0;
                            char *ib = dump_include_open(inc, incname, &ilen);
                            if (!ib) {
                                /* No (or failing) include interface: try the
                                 * dump dir, then the source dir, then CWD. */
                                char try[1200];
                                snprintf(try, sizeof try, "%s/%s", dir, incname);
                                ib = dump_read_file(try, &ilen);
                                if (!ib && srcname) {
                                    const char *sd = strrchr(srcname, '/');
                                    if (sd) { snprintf(try, sizeof try, "%.*s%s", (int)(sd - srcname + 1), srcname, incname);
                                              ib = dump_read_file(try, &ilen); }
                                }
                                if (!ib) ib = dump_read_file(incname, &ilen);
                            }
                            if (ib) {
                                const char *ib2 = strrchr(incname, '/');
                                ib2 = ib2 ? ib2 + 1 : incname;
                                snprintf(path, sizeof path, "%s/include_%s", dir, ib2);
                                FILE *inf = fopen(path, "wb");
                                if (inf) { fwrite(ib, 1, ilen, inf); fclose(inf);
                                    fprintf(stderr, "[d3dx9fx] D3DX9FXDUMP: wrote %s (%u bytes)\n", path, ilen); }
                                free(ib);
                                dumped++;
                            } else {
                                fprintf(stderr, "[d3dx9fx] D3DX9FXDUMP: include '%s' not resolved\n", incname);
                            }
                        }
                    }
                }
            }
            i++;
        }
    }
}

static const d3dx9_fx_function *find_function(const d3dx9_fx_effect *fx, const char *name) {
    if (!fx || !name) return NULL;
    for (int i = 0; i < fx->function_count; i++)
        if (strcmp(fx->functions[i].name, name) == 0) return &fx->functions[i];
    return NULL;
}

/* ------------------------------------------------------------ parameters */

/* HLSL matrix declarations have the form floatRxC (R,C in 1..4), optionally
 * prefixed with row_major/column_major. Public D3DXMATRIX values are row-major
 * 4x4 floats. A matrix parameter declared without an initialiser is the neutral
 * transform (identity) — in particular an un-set WorldViewProjection must not
 * collapse every vertex to the origin. */
static int fx_matrix_dims(const char *t, int *rows, int *cols) {
    int r = 0, c = 0;
    if (!strncmp(t, "column_major ", 13)) t += 13;
    else if (!strncmp(t, "row_major ", 10)) t += 10;
    if (strncmp(t, "float", 5) || sscanf(t + 5, "%dx%d", &r, &c) != 2) return 0;
    if (r < 1 || r > 4 || c < 1 || c > 4) return 0;
    *rows = r; *cols = c;
    return 1;
}

/* Store a declared parameter in the effect pool. Samplers get the next free
 * sampler stage. Returns 0 on failure. */
static int declare_param(uint32_t pool, const d3dx9_fx_param *p, uint32_t *stage) {
    uint32_t h = hle_d3d9fx_pool_param(pool, p->name, 1);
    if (!h) return 0;
    hle_d3d9fx_param_set_meta(h, p->semantic, p->annotation);
    int is_sampler = !strncmp(p->type, "sampler", 7);
    int is_texture = !strncmp(p->type, "texture", 7) || is_sampler;
    if (is_texture) {
        /* A plain `texture` declaration is just a resource; only a sampler
         * occupies a sampler stage (the shader's s0, s1, ...). */
        if (is_sampler) {
            hle_d3d9fx_param_set_stage(h, *stage);
            (*stage)++;
        }
        return hle_d3d9fx_param_set_texture(h, 0) == D3D_OK;
    }
    const char *s = p->default_value;
    while (*s == ' ' || *s == '\t') s++;
    int rows, cols;
    if (fx_matrix_dims(p->type, &rows, &cols)) {
        float m[16] = { 0 };
        if (*s) {                       /* explicit numeric initialiser list */
            int n = 0;
            const char *q = s;
            while (n < 16 && *q) {
                while (*q && !isdigit((unsigned char)*q) && *q != '-' && *q != '+' && *q != '.') q++;
                if (!*q) break;
                char *end = NULL;
                m[n++] = (float)strtof(q, &end);
                if (!end || end == q) break;
                q = end;
            }
        } else {
            for (int i = 0; i < rows && i < cols; i++) m[i * cols + i] = 1.0f;
        }
        return hle_d3d9fx_param_set_matrix(h, m) == D3D_OK;
    }
    if (!strncmp(p->type, "float4", 6)) {
        float f[4] = { 0, 0, 0, 0 };
        /* float4(a,b,c,d): take the numbers inside the constructor. */
        const char *q = strchr(s, '(');
        if (q) {
            for (int k = 0; k < 4; k++) {
                q++;
                while (*q == ' ' || *q == ',') q++;
                if (!isdigit((unsigned char)*q) && *q != '-' && *q != '.') break;
                f[k] = (float)atof(q);
                while (*q && *q != ',' && *q != ')') q++;
            }
        }
        return hle_d3d9fx_param_set_vector(h, f) == D3D_OK;
    }
    float v = 0.0f;
    if (*s) v = (float)atof(s);
    return hle_d3d9fx_param_set_float(h, v) == D3D_OK;
}

/* ------------------------------------------------------------ device states */

/* Public D3D9 render-state values used by the pass states we accept. */
enum {
    RS_ZENABLE = 7, RS_FILLMODE = 8, RS_ZWRITEENABLE = 14, RS_ALPHATESTENABLE = 15,
    RS_SRCBLEND = 19, RS_DESTBLEND = 20, RS_CULLMODE = 22, RS_ZFUNC = 23,
    RS_ALPHAREF = 24, RS_ALPHAFUNC = 25, RS_DITHERENABLE = 26, RS_ALPHABLENDENABLE = 27
};
/* Public D3DSAMP_* values. */
enum {
    SAMP_ADDRESSU = 1, SAMP_ADDRESSV = 2, SAMP_ADDRESSW = 3, SAMP_BORDERCOLOR = 4,
    SAMP_MAGFILTER = 5, SAMP_MINFILTER = 6, SAMP_MIPFILTER = 7, SAMP_MAXANISOTROPY = 8,
    SAMP_MAXMIPLEVEL = 9, SAMP_MIPMAPLODBIAS = 10, SAMP_SRGBTEXTURE = 11,
    SAMP_ELEMENTINDEX = 12, SAMP_DMAPOFFSET = 13
};
/* Public D3DTSS_* values used by indexed texture-stage pass states. */
enum {
    TSS_COLOROP = 1, TSS_COLORARG1 = 2, TSS_COLORARG2 = 3,
    TSS_ALPHAOP = 4, TSS_ALPHAARG1 = 5, TSS_ALPHAARG2 = 6,
    TSS_TEXCOORDINDEX = 11, TSS_BUMPENVLSCALE = 22, TSS_BUMPENVLOFFSET = 23,
    TSS_TEXTURETRANSFORMFLAGS = 24, TSS_COLORARG0 = 26, TSS_ALPHAARG0 = 27,
    TSS_RESULTARG = 28, TSS_CONSTANT = 32
};
/* A state record in either the direct path or the compiled blob. */
enum { FXS_RENDER = 0, FXS_SAMPLER = 1, FXS_TEXTURESTAGE = 2, FXS_TEXTURE = 3,
       FXS_SHADERCONST = 4 };
typedef struct { uint32_t kind, stage, state; } fx_state_desc;

static int parse_uint(const char *s, uint32_t *out) {
    if (!s || !*s) return 0;
    char *end;
    unsigned long v = strtoul(s, &end, 0);
    while (*end == ' ' || *end == '\t') end++;
    if (*end) return 0;
    *out = (uint32_t)v;
    return 1;
}
static int map_bool(const char *s, uint32_t *out) {
    if (!s) return 0;
    if (d3dx9_fx_strieq(s, "true") || !strcmp(s, "1")) { *out = 1; return 1; }
    if (d3dx9_fx_strieq(s, "false") || !strcmp(s, "0")) { *out = 0; return 1; }
    return 0;
}
static int map_enum(const char *s, const char *const *names, const uint32_t *vals,
                    int n, uint32_t *out) {
    for (int i = 0; i < n && names[i]; i++)
        if (d3dx9_fx_strieq(s, names[i])) { *out = vals[i]; return 1; }
    return 0;
}
/* D3DSAMP_BORDERCOLOR is an A8R8G8B8 D3DCOLOR. Accept float4(r,g,b,a)
 * (0..1 floats or 0..255 integers) and a plain comma-separated list. */
static int ieq_prefix(const char *s, const char *prefix) {
    while (*prefix) {
        if (!*s || tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return 0;
        s++; prefix++;
    }
    return 1;
}
static int parse_color4(const char *s, uint32_t *out) {
    if (!s) return 0;
    const char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (ieq_prefix(p, "float4")) {
        p += 6;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '(') p++;
    }
    uint32_t c[4]; int n = 0;
    while (n < 4 && *p && *p != ')') {
        char *end; double v = strtod(p, &end);
        if (end == p) break;
        int comp = (v <= 1.0) ? (int)(v * 255.0 + 0.5) : (int)(v + 0.5);
        if (comp < 0) comp = 0;
        if (comp > 255) comp = 255;
        c[n++] = (uint32_t)comp;
        while (*end == ' ' || *end == '\t' || *end == ',') end++;
        p = end;
    }
    if (n != 4) return 0;
    *out = (c[3] << 24) | (c[0] << 16) | (c[1] << 8) | c[2];
    return 1;
}

/* D3DX allows indexed state names like Texture[0] or ColorOp[1]; the index
 * selects a stage and does not change the state kind we record here. */
static const char *base_key(const char *key) {
    static char buf[D3DX9_FXTEXT_MAX_NAME];
    size_t n = 0;
    while (key && key[n] && key[n] != '[' && n + 1 < sizeof buf) { buf[n] = key[n]; n++; }
    buf[n] = 0;
    return buf;
}

/* Every D3DRENDERSTATETYPE from the public d3d9types.h, with the kind of
 * value an effect file may give it. Names compare case-insensitively and
 * ignore '_' (PointSize_Min == PointSizeMin), as effect files use both. */
enum { RV_BOOL, RV_CULL, RV_CMP, RV_BLEND, RV_FILL, RV_UINT, RV_COLOR, RV_FLOAT,
       RV_BLENDOP, RV_STENCILOP, RV_SHADE, RV_FOGMODE, RV_ZBUF, RV_MATSRC,
       RV_VBLEND, RV_PATCHEDGE, RV_DEGREE,
       RV_COLORWRITE, RV_WRAP, RV_CLIPPLANE };
static const struct { const char *k; uint16_t rs; uint8_t kind; } g_rs_tbl[] = {
    { "ZEnable", 7, RV_ZBUF }, { "FillMode", 8, RV_FILL }, { "ShadeMode", 9, RV_SHADE },
    { "ZWriteEnable", 14, RV_BOOL }, { "AlphaTestEnable", 15, RV_BOOL },
    { "LastPixel", 16, RV_BOOL }, { "SrcBlend", 19, RV_BLEND }, { "DestBlend", 20, RV_BLEND },
    { "CullMode", 22, RV_CULL }, { "ZFunc", 23, RV_CMP }, { "AlphaRef", 24, RV_UINT },
    { "AlphaFunc", 25, RV_CMP }, { "DitherEnable", 26, RV_BOOL },
    { "AlphaBlendEnable", 27, RV_BOOL }, { "BlendEnable", 27, RV_BOOL },
    { "FogEnable", 28, RV_BOOL }, { "SpecularEnable", 29, RV_BOOL },
    { "FogColor", 34, RV_COLOR }, { "FogTableMode", 35, RV_FOGMODE },
    { "FogStart", 36, RV_FLOAT }, { "FogEnd", 37, RV_FLOAT }, { "FogDensity", 38, RV_FLOAT },
    { "RangeFogEnable", 48, RV_BOOL }, { "StencilEnable", 52, RV_BOOL },
    { "StencilFail", 53, RV_STENCILOP }, { "StencilZFail", 54, RV_STENCILOP },
    { "StencilPass", 55, RV_STENCILOP }, { "StencilFunc", 56, RV_CMP },
    { "StencilRef", 57, RV_UINT }, { "StencilMask", 58, RV_UINT },
    { "StencilWriteMask", 59, RV_UINT }, { "TextureFactor", 60, RV_COLOR },
    { "Wrap0", 128, RV_WRAP }, { "Wrap1", 129, RV_WRAP }, { "Wrap2", 130, RV_WRAP },
    { "Wrap3", 131, RV_WRAP }, { "Wrap4", 132, RV_WRAP }, { "Wrap5", 133, RV_WRAP },
    { "Wrap6", 134, RV_WRAP }, { "Wrap7", 135, RV_WRAP },
    { "Clipping", 136, RV_BOOL }, { "Lighting", 137, RV_BOOL }, { "Ambient", 139, RV_COLOR },
    { "FogVertexMode", 140, RV_FOGMODE }, { "ColorVertex", 141, RV_BOOL },
    { "LocalViewer", 142, RV_BOOL }, { "NormalizeNormals", 143, RV_BOOL },
    { "DiffuseMaterialSource", 145, RV_MATSRC }, { "SpecularMaterialSource", 146, RV_MATSRC },
    { "AmbientMaterialSource", 147, RV_MATSRC }, { "EmissiveMaterialSource", 148, RV_MATSRC },
    { "VertexBlend", 151, RV_VBLEND }, { "ClipPlaneEnable", 152, RV_CLIPPLANE },
    { "PointSize", 154, RV_FLOAT }, { "PointSize_Min", 155, RV_FLOAT },
    { "PointSpriteEnable", 156, RV_BOOL }, { "PointScaleEnable", 157, RV_BOOL },
    { "PointScale_A", 158, RV_FLOAT }, { "PointScale_B", 159, RV_FLOAT },
    { "PointScale_C", 160, RV_FLOAT }, { "MultiSampleAntialias", 161, RV_BOOL },
    { "MultiSampleMask", 162, RV_UINT }, { "PatchEdgeStyle", 163, RV_PATCHEDGE },
    { "DebugMonitorToken", 165, RV_UINT }, { "PointSize_Max", 166, RV_FLOAT },
    { "IndexedVertexBlendEnable", 167, RV_BOOL }, { "ColorWriteEnable", 168, RV_COLORWRITE },
    { "TweenFactor", 170, RV_FLOAT }, { "BlendOp", 171, RV_BLENDOP },
    { "PositionDegree", 172, RV_DEGREE }, { "NormalDegree", 173, RV_DEGREE },
    { "ScissorTestEnable", 174, RV_BOOL }, { "SlopeScaleDepthBias", 175, RV_FLOAT },
    { "AntialiasedLineEnable", 176, RV_BOOL }, { "MinTessellationLevel", 178, RV_FLOAT },
    { "MaxTessellationLevel", 179, RV_FLOAT }, { "AdaptiveTess_X", 180, RV_FLOAT },
    { "AdaptiveTess_Y", 181, RV_FLOAT }, { "AdaptiveTess_Z", 182, RV_FLOAT },
    { "AdaptiveTess_W", 183, RV_FLOAT }, { "EnableAdaptiveTessellation", 184, RV_BOOL },
    { "TwoSidedStencilMode", 185, RV_BOOL }, { "CCW_StencilFail", 186, RV_STENCILOP },
    { "CCW_StencilZFail", 187, RV_STENCILOP }, { "CCW_StencilPass", 188, RV_STENCILOP },
    { "CCW_StencilFunc", 189, RV_CMP }, { "ColorWriteEnable1", 190, RV_COLORWRITE },
    { "ColorWriteEnable2", 191, RV_COLORWRITE }, { "ColorWriteEnable3", 192, RV_COLORWRITE },
    { "BlendFactor", 193, RV_COLOR }, { "SRGBWriteEnable", 194, RV_BOOL },
    { "DepthBias", 195, RV_FLOAT },
    { "Wrap8", 198, RV_WRAP }, { "Wrap9", 199, RV_WRAP }, { "Wrap10", 200, RV_WRAP },
    { "Wrap11", 201, RV_WRAP }, { "Wrap12", 202, RV_WRAP }, { "Wrap13", 203, RV_WRAP },
    { "Wrap14", 204, RV_WRAP }, { "Wrap15", 205, RV_WRAP },
    { "SeparateAlphaBlendEnable", 206, RV_BOOL }, { "SrcBlendAlpha", 207, RV_BLEND },
    { "DestBlendAlpha", 208, RV_BLEND }, { "BlendOpAlpha", 209, RV_BLENDOP },
};

/* Case-insensitive compare that skips '_' on both sides. */
static int rs_name_eq(const char *a, const char *b) {
    for (;;) {
        while (*a == '_') a++;
        while (*b == '_') b++;
        if (!*a || !*b) return *a == *b;
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
}
static int rs_lookup(const char *key) {
    key = base_key(key);
    for (size_t i = 0; i < sizeof g_rs_tbl / sizeof g_rs_tbl[0]; i++)
        if (rs_name_eq(key, g_rs_tbl[i].k)) return (int)i;
    return -1;
}

/* D3DRS render-state enum for a key (case-insensitive), value ignored. Used to
 * record a state whose value is a <parameter> reference. */
static uint32_t render_state_enum(const char *key) {
    int i = rs_lookup(key);
    return i < 0 ? 0u : g_rs_tbl[i].rs;
}

/* A float-valued state holds the IEEE bits of the float in its DWORD. */
static int parse_float_bits(const char *s, uint32_t *out) {
    if (!s || !*s) return 0;
    char *end;
    float f = strtof(s, &end);
    while (*end == 'f' || *end == 'F' || *end == ' ' || *end == '\t') end++;
    if (end == s || *end) return 0;
    memcpy(out, &f, 4);
    return 1;
}

static int or_flags(const char *val, int (*fn)(const char *, uint32_t *), uint32_t *out);
/* D3DCOLORWRITEENABLE_* flags. */
static int colorwrite_one(const char *s, uint32_t *v) {
    static const char *const n[] = { "Red", "Green", "Blue", "Alpha", NULL };
    static const uint32_t vv[] = { 1, 2, 4, 8 };
    return map_enum(s, n, vv, 4, v);
}
/* D3DWRAPCOORD_* / D3DWRAP_U,V,W flags. */
static int wrap_one(const char *s, uint32_t *v) {
    static const char *const n[] = { "Coord0", "Coord1", "Coord2", "Coord3", "U", "V", "W", NULL };
    static const uint32_t vv[] = { 1, 2, 4, 8, 1, 2, 4 };
    return map_enum(s, n, vv, 7, v);
}
/* D3DCLIPPLANE0..5 flags. */
static int clipplane_one(const char *s, uint32_t *v) {
    static const char *const n[] = { "ClipPlane0", "ClipPlane1", "ClipPlane2",
                                     "ClipPlane3", "ClipPlane4", "ClipPlane5", NULL };
    static const uint32_t vv[] = { 1, 2, 4, 8, 16, 32 };
    return map_enum(s, n, vv, 6, v);
}

static int render_value(const char *key, const char *val, uint32_t *state, uint32_t *value) {
    /* Parameter references like <pEnable> must pass through to be resolved at BeginPass.
     * Don't attempt to evaluate them here. */
    if (val && val[0] == '<' && val[strlen(val) - 1] == '>') {
        *state = 0;
        *value = 0;
        return 1;
    }
    static const char *const cull_n[] = { "None", "CW", "CCW", NULL };
    static const uint32_t cull_v[]    = { 1, 2, 3 };
    static const char *const cmp_n[]  = { "Never", "Less", "Equal", "LessEqual", "Greater",
                                          "NotEqual", "GreaterEqual", "Always", NULL };
    static const uint32_t cmp_v[]     = { 1, 2, 3, 4, 5, 6, 7, 8 };
    static const char *const blend_n[]= { "Zero", "One", "SrcColor", "InvSrcColor",
                                          "SrcAlpha", "InvSrcAlpha", "DestAlpha", "InvDestAlpha",
                                          "DestColor", "InvDestColor", "SrcAlphaSat",
                                          "BothSrcAlpha", "BothInvSrcAlpha", "BlendFactor",
                                          "InvBlendFactor", "SrcColor2", "InvSrcColor2", NULL };
    static const uint32_t blend_v[]   = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17 };
    static const char *const fill_n[] = { "Point", "Wireframe", "Solid", NULL };
    static const uint32_t fill_v[]    = { 1, 2, 3 };
    static const char *const bop_n[]  = { "Add", "Subtract", "RevSubtract", "Min", "Max", NULL };
    static const uint32_t bop_v[]     = { 1, 2, 3, 4, 5 };
    static const char *const sop_n[]  = { "Keep", "Zero", "Replace", "IncrSat", "DecrSat",
                                          "Invert", "Incr", "Decr", NULL };
    static const uint32_t sop_v[]     = { 1, 2, 3, 4, 5, 6, 7, 8 };
    static const char *const shade_n[]= { "Flat", "Gouraud", "Phong", NULL };
    static const uint32_t shade_v[]   = { 1, 2, 3 };
    static const char *const fog_n[]  = { "None", "Exp", "Exp2", "Linear", NULL };
    static const uint32_t fog_v[]     = { 0, 1, 2, 3 };
    static const char *const zb_n[]   = { "False", "True", "UseW", NULL };
    static const uint32_t zb_v[]      = { 0, 1, 2 };
    static const char *const mat_n[]  = { "Material", "Color1", "Color2", NULL };
    static const uint32_t mat_v[]     = { 0, 1, 2 };
    static const char *const vb_n[]   = { "Disable", "1Weights", "2Weights", "3Weights",
                                          "Tweening", "0Weights", NULL };
    static const uint32_t vb_v[]      = { 0, 1, 2, 3, 255, 256 };
    static const char *const pe_n[]   = { "Discrete", "Continuous", NULL };
    static const uint32_t pe_v[]      = { 0, 1 };
    static const char *const deg_n[]  = { "Linear", "Quadratic", "Cubic", "Quintic", NULL };
    static const uint32_t deg_v[]     = { 1, 2, 3, 5 };

    int i = rs_lookup(key);
    if (i < 0) return 0;
    *state = g_rs_tbl[i].rs;
    /* A plain number is always accepted (effect files may give the raw enum). */
    if (g_rs_tbl[i].kind != RV_FLOAT && g_rs_tbl[i].kind != RV_COLOR && parse_uint(val, value))
        return 1;
    switch (g_rs_tbl[i].kind) {
    case RV_BOOL:      return map_bool(val, value);
    case RV_CULL:      return map_enum(val, cull_n, cull_v, 3, value);
    case RV_CMP:       return map_enum(val, cmp_n, cmp_v, 8, value);
    case RV_BLEND:     return map_enum(val, blend_n, blend_v, 17, value);
    case RV_FILL:      return map_enum(val, fill_n, fill_v, 3, value);
    case RV_UINT:      return parse_uint(val, value);
    case RV_COLOR:     return parse_color4(val, value) || parse_uint(val, value);
    case RV_FLOAT:     return parse_float_bits(val, value);
    case RV_BLENDOP:   return map_enum(val, bop_n, bop_v, 5, value);
    case RV_STENCILOP: return map_enum(val, sop_n, sop_v, 8, value);
    case RV_SHADE:     return map_enum(val, shade_n, shade_v, 3, value);
    case RV_FOGMODE:   return map_enum(val, fog_n, fog_v, 4, value);
    case RV_ZBUF:      return map_enum(val, zb_n, zb_v, 3, value) || map_bool(val, value);
    case RV_MATSRC:    return map_enum(val, mat_n, mat_v, 3, value);
    case RV_VBLEND:    return map_enum(val, vb_n, vb_v, 6, value);
    case RV_PATCHEDGE: return map_enum(val, pe_n, pe_v, 2, value);
    case RV_DEGREE:    return map_enum(val, deg_n, deg_v, 4, value);
    /* "0" and "false" write no channel; names combine with '|'. */
    case RV_COLORWRITE: if (d3dx9_fx_strieq(val, "false")) { *value = 0; return 1; }
                       return or_flags(val, colorwrite_one, value);
    case RV_WRAP:      return or_flags(val, wrap_one, value);
    case RV_CLIPPLANE: return or_flags(val, clipplane_one, value);
    }
    return 0;
}

static int sampler_state_enum(const char *key, uint32_t *state) {
    static const struct { const char *k; uint32_t st; } tbl[] = {
        { "AddressU", SAMP_ADDRESSU }, { "AddressV", SAMP_ADDRESSV },
        { "AddressW", SAMP_ADDRESSW },
        { "MinFilter", SAMP_MINFILTER }, { "MagFilter", SAMP_MAGFILTER },
        { "MipFilter", SAMP_MIPFILTER },
        { "MaxAnisotropy", SAMP_MAXANISOTROPY }, { "MaxMipLevel", SAMP_MAXMIPLEVEL },
        { "MipMapLodBias", SAMP_MIPMAPLODBIAS },
        { "SRGBTexture", SAMP_SRGBTEXTURE }, { "BorderColor", SAMP_BORDERCOLOR },
        { "ElementIndex", SAMP_ELEMENTINDEX }, { "DMAPOffset", SAMP_DMAPOFFSET }
    };
    for (size_t i = 0; i < sizeof tbl / sizeof tbl[0]; i++)
        if (d3dx9_fx_strieq(key, tbl[i].k)) { *state = tbl[i].st; return 1; }
    return 0;
}

static int sampler_value(const char *key, const char *val, uint32_t *state, uint32_t *value) {
    static const char *const addr_n[] = { "Wrap", "Clamp", "Mirror", "Border", "MirrorOnce", NULL };
    /* Public D3D9 d3d9types.h: D3DTADDRESS_WRAP=1, MIRROR=2, CLAMP=3,
     * BORDER=4, MIRRORONCE=5. addr_n[] is in the same order as addr_v[]. */
    static const uint32_t addr_v[]    = { 1, 3, 2, 4, 5 };
    static const char *const filt_n[] = { "None", "Point", "Linear", "Anisotropic",
                                          "PyramidalQuad", "GaussianQuad", NULL };
    static const uint32_t filt_v[]    = { 0, 1, 2, 3, 6, 7 };
    key = base_key(key);
    if (!sampler_state_enum(key, state)) return 0;
    /* D3DSAMP_MIPMAPLODBIAS holds a float as DWORD bits (public docs). */
    if (d3dx9_fx_strieq(key, "MipMapLodBias")) return parse_float_bits(val, value);
    /* D3DSAMP_BORDERCOLOR is a D3DCOLOR: float4(...) or a raw 0xAARRGGBB. */
    if (d3dx9_fx_strieq(key, "BorderColor")) return parse_color4(val, value) || parse_uint(val, value);
    if (parse_uint(val, value)) return 1;                 /* raw enum value */
    if (d3dx9_fx_strieq(key, "AddressU") || d3dx9_fx_strieq(key, "AddressV") ||
        d3dx9_fx_strieq(key, "AddressW"))
        return map_enum(val, addr_n, addr_v, 5, value);
    if (d3dx9_fx_strieq(key, "MinFilter") || d3dx9_fx_strieq(key, "MagFilter") ||
        d3dx9_fx_strieq(key, "MipFilter"))
        return map_enum(val, filt_n, filt_v, 6, value);
    if (d3dx9_fx_strieq(key, "SRGBTexture")) return map_bool(val, value);
    return 0;
}

/* D3DTEXTUREOP / D3DTA_* names used by indexed texture-stage pass states. */
static int texture_stage_enum(const char *key, uint32_t *state) {
    static const struct { const char *k; uint32_t st; } tbl[] = {
        { "ColorOp", TSS_COLOROP }, { "ColorArg0", TSS_COLORARG0 },
        { "ColorArg1", TSS_COLORARG1 }, { "ColorArg2", TSS_COLORARG2 },
        { "AlphaOp", TSS_ALPHAOP }, { "AlphaArg0", TSS_ALPHAARG0 },
        { "AlphaArg1", TSS_ALPHAARG1 }, { "AlphaArg2", TSS_ALPHAARG2 },
        { "TexCoordIndex", TSS_TEXCOORDINDEX }, { "TextureCoordIndex", TSS_TEXCOORDINDEX },
        { "TextureTransformFlags", TSS_TEXTURETRANSFORMFLAGS },
        { "BumpEnvMat00", 7 }, { "BumpEnvMat01", 8 }, { "BumpEnvMat10", 9 }, { "BumpEnvMat11", 10 },
        { "BumpEnvLScale", TSS_BUMPENVLSCALE }, { "BumpEnvLOffset", TSS_BUMPENVLOFFSET },
        { "ResultArg", TSS_RESULTARG }, { "Constant", TSS_CONSTANT }
    };
    for (size_t i = 0; i < sizeof tbl / sizeof tbl[0]; i++)
        if (d3dx9_fx_strieq(key, tbl[i].k)) { *state = tbl[i].st; return 1; }
    return 0;
}

/* Split "A | B | C" and OR the mapped parts; each part goes through fn. */
static int or_flags(const char *val, int (*fn)(const char *, uint32_t *), uint32_t *out) {
    char buf[256];
    snprintf(buf, sizeof buf, "%s", val ? val : "");
    uint32_t acc = 0;
    int any = 0;
    for (char *tok = strtok(buf, "|"); tok; tok = strtok(NULL, "|")) {
        while (*tok == ' ' || *tok == '\t') tok++;
        char *e = tok + strlen(tok);
        while (e > tok && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        uint32_t v;
        if (!*tok || !(parse_uint(tok, &v) || fn(tok, &v))) return 0;
        acc |= v; any = 1;
    }
    if (!any) return 0;
    *out = acc;
    return 1;
}
/* D3DTA_* argument with optional Complement / AlphaReplicate / Temp. */
static int ta_one(const char *s, uint32_t *v) {
    static const char *const n[] = { "Diffuse", "Current", "Texture", "TFactor", "Specular",
                                     "Temp", "Constant", "Complement", "AlphaReplicate",
                                     "TextureAlpha", "DiffuseAlpha", "CurrentAlpha",
                                     "ConstantAlpha", "SpecularAlpha", NULL };
    static const uint32_t vv[] = { 0, 1, 2, 3, 4, 5, 6, 0x10, 0x20,
                                   0x22, 0x20, 0x21, 0x26, 0x24 };
    return map_enum(s, n, vv, 14, v);
}
static int ta_value(const char *val, uint32_t *out) { return or_flags(val, ta_one, out); }
static int ttf_one(const char *s, uint32_t *v) {
    static const char *const n[] = { "Disable", "Count1", "Count2", "Count3", "Count4",
                                     "Projected", NULL };
    static const uint32_t vv[] = { 0, 1, 2, 3, 4, 256 };
    return map_enum(s, n, vv, 6, v);
}
static int ttf_value(const char *val, uint32_t *out) { return or_flags(val, ttf_one, out); }
static int tci_one(const char *s, uint32_t *v) {
    static const char *const n[] = { "PassThru", "CameraSpaceNormal", "CameraSpacePosition",
                                     "CameraSpaceReflectionVector", "SphereMap", NULL };
    static const uint32_t vv[] = { 0, 0x10000, 0x20000, 0x30000, 0x40000 };
    return map_enum(s, n, vv, 5, v);
}
static int tci_value(const char *val, uint32_t *out) { return or_flags(val, tci_one, out); }

static int texture_stage_value(const char *key, const char *val, uint32_t *state, uint32_t *value) {
    /* D3DTEXTUREOP, public d3d9types.h order (D3DTOP_DISABLE = 1 ... LERP = 26). */
    static const char *const op_n[] = {
        "Disable", "SelectArg1", "SelectArg2", "Modulate", "Modulate2X", "Modulate4X",
        "Add", "AddSigned", "AddSigned2X", "Subtract", "AddSmooth",
        "BlendDiffuseAlpha", "BlendTextureAlpha", "BlendFactorAlpha",
        "BlendTextureAlphaPM", "BlendCurrentAlpha", "PreModulate",
        "ModulateAlpha_AddColor", "ModulateColor_AddAlpha", "ModulateInvAlpha_AddColor",
        "ModulateInvColor_AddAlpha", "BumpEnvMap", "BumpEnvMapLuminance",
        "DotProduct3", "MultiplyAdd", "Lerp", NULL
    };
    static const uint32_t op_v[] = {
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17,
        18, 19, 20, 21, 22, 23, 24, 25, 26
    };
    key = base_key(key);
    if (!texture_stage_enum(key, state)) return 0;
    /* Bump-mapping matrix, luminance scale and offset are floats (DWORD bits). */
    if (ieq_prefix(key, "BumpEnvMat") || d3dx9_fx_strieq(key, "BumpEnvLScale") ||
        d3dx9_fx_strieq(key, "BumpEnvLOffset"))
        return parse_float_bits(val, value);
    if (d3dx9_fx_strieq(key, "Constant")) return parse_color4(val, value) || parse_uint(val, value);
    if (parse_uint(val, value)) return 1;                 /* raw enum / flags value */
    if (d3dx9_fx_strieq(key, "ColorOp") || d3dx9_fx_strieq(key, "AlphaOp")) {
        for (int i = 0; op_n[i]; i++)
            if (rs_name_eq(val, op_n[i])) { *value = op_v[i]; return 1; }
        return 0;
    }
    if (strstr(key, "Arg") || d3dx9_fx_strieq(key, "ResultArg"))
        return ta_value(val, value);
    if (d3dx9_fx_strieq(key, "TextureTransformFlags"))
        return ttf_value(val, value);
    if (d3dx9_fx_strieq(key, "TexCoordIndex") || d3dx9_fx_strieq(key, "TextureCoordIndex"))
        return tci_value(val, value);
    return 0;
}

/* Classify a pass/sampler state name. base_key() removes a trailing [n]; the
 * explicit index in st->stage selects the sampler or texture stage. A key that
 * is only meaningful through a stage is refused without the index. */
/* VertexShaderConstant[F|I|B|1..4][n] / PixelShaderConstant...[n] (public
 * D3DX effect states). Returns the packed kind-4 state code, 0 if no match. */
static uint32_t shader_const_code(const char *key) {
    int ps;
    const char *rest;
    if (ieq_prefix(key, "VertexShaderConstant")) { ps = 0; rest = key + 20; }
    else if (ieq_prefix(key, "PixelShaderConstant")) { ps = 1; rest = key + 19; }
    else return 0;
    uint32_t ctype = 0, count = 0;
    if (!*rest || d3dx9_fx_strieq(rest, "F")) ctype = 0;
    else if (d3dx9_fx_strieq(rest, "I")) ctype = 1;
    else if (d3dx9_fx_strieq(rest, "B")) ctype = 2;
    else if (rest[0] >= '1' && rest[0] <= '4' && !rest[1]) count = (uint32_t)(rest[0] - '0');
    else return 0;
    return 0x100u | ((uint32_t)ps << 7) | (ctype << 4) | count;
}

static int describe_fx_state(const d3dx9_fx_state *st, fx_state_desc *out) {
    const char *key = base_key(st->key);
    int indexed = st->stage >= 0;
    uint32_t sc = shader_const_code(key);
    if (sc) {
        if (!indexed) return 0;              /* the index is the start register */
        out->kind = FXS_SHADERCONST; out->stage = (uint32_t)st->stage; out->state = sc & 0xFFu;
        return 1;
    }
    if (d3dx9_fx_strieq(key, "Texture") && indexed) {
        out->kind = FXS_TEXTURE; out->stage = (uint32_t)st->stage; out->state = 0;
        return 1;
    }
    if (sampler_state_enum(key, &out->state)) {
        out->kind = FXS_SAMPLER;
        out->stage = indexed ? (uint32_t)st->stage : 0u;
        return 1;
    }
    if (texture_stage_enum(key, &out->state)) {
        out->kind = FXS_TEXTURESTAGE;
        if (!indexed) return 0;              /* texture stages must be indexed */
        out->stage = (uint32_t)st->stage;
        return 1;
    }
    if (render_state_enum(key)) {
        out->kind = FXS_RENDER; out->stage = 0;
        out->state = render_state_enum(key);
        return 1;
    }
    return 0;
}

/* Return 1 for a well-formed <param> value, 0 for a constant, -1 for a broken
 * angle-bracket expression. The caller turns -1 into a parser error. */
static int fx_parse_ref(const char *value, char *ref, size_t cap) {
    const char *p = value;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '<') return 0;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    size_t n = 0;
    while (*p && *p != '>' && n + 1 < cap) ref[n++] = *p++;
    while (n && (ref[n-1] == ' ' || ref[n-1] == '\t')) n--;
    ref[n] = 0;
    if (*p != '>' || !n) return -1;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p) return -1;
    return 1;
}

static int fx_parse_value(const d3dx9_fx_state *st, const fx_state_desc *d,
                          const char *value_in, uint32_t *out) {
    const char *key = base_key(st->key);
    /* The parser joins value tokens with spaces ("- 0.5", "float4 ( 1 , 0 )");
     * a state value never needs whitespace, so drop it before evaluating. */
    char value[D3DX9_FXTEXT_MAX_VALUE];
    size_t vn = 0;
    for (const char *q = value_in ? value_in : ""; *q && vn + 1 < sizeof value; q++)
        if (*q != ' ' && *q != '\t') value[vn++] = *q;
    value[vn] = 0;
    uint32_t state = 0;
    int ok = 0;
    switch (d->kind) {
    case FXS_RENDER:       ok = render_value(key, value, &state, out); break;
    case FXS_SAMPLER:      ok = sampler_value(key, value, &state, out); break;
    case FXS_TEXTURESTAGE: ok = texture_stage_value(key, value, &state, out); break;
    default:               return 0;              /* textures need a <param> */
    }
    return ok && state == d->state;
}

/* Shared pass-state handler for the direct source path and the compiled-blob
 * reader's source serialiser. Every state family is accepted, constants and
 * <parameter> references alike; an unknown name is never silently ignored. */
static int add_fx_state(uint32_t effect, const d3dx9_fx_state *st, uint32_t err,
                        int tech, int pass) {
    const char *file = st->file[0] ? st->file : "effect.fx";
    fx_state_desc d;
    if (!describe_fx_state(st, &d)) {
        fprintf(stderr, "[d3dx9] effect: unsupported pass state %s = %s\n", st->key, st->value);
        set_err_stage(err, file, st->line, 0, st->key, FXCODE_PARSER, "parser",
                      "unsupported pass state");
        return 0;
    }
    char ref[D3DX9_FXTEXT_MAX_NAME];
    int isref = fx_parse_ref(st->value, ref, sizeof ref);
    if (isref < 0) {
        set_err_stage(err, file, st->line, 0, st->key, FXCODE_PARSER, "parser",
                      "malformed parameter reference");
        return 0;
    }
    int added;
    if (isref) {
        added = hle_d3d9fx_effect_add_state_ref(effect, d.kind, d.stage, d.state,
                                                ref, tech, pass);
    } else {
        uint32_t value = 0;
        if (!fx_parse_value(st, &d, st->value, &value)) {
            fprintf(stderr, "[d3dx9] effect: unsupported pass state %s = %s\n", st->key, st->value);
            set_err_stage(err, file, st->line, 0, st->key, FXCODE_PARSER, "parser",
                          "unsupported pass state value");
            return 0;
        }
        added = hle_d3d9fx_effect_add_state(effect, d.kind, d.stage, d.state,
                                            value, tech, pass);
    }
    if (!added)
        set_err_stage(err, file, st->line, 0, st->key, FXCODE_SERIAL, "serialise",
                      "too many device states");
    return !!added;
}

/* Structured sampler_state blocks apply globally. Their values may be
 * <parameter> references too, and an explicit [n] selects a sampler stage. */
static int add_fx_sampler_state(uint32_t effect, const d3dx9_fx_state *ss,
                                uint32_t sampler_stage, uint32_t err) {
    const char *file = ss->file[0] ? ss->file : "effect.fx";
    char ref[D3DX9_FXTEXT_MAX_NAME];
    int isref = fx_parse_ref(ss->value, ref, sizeof ref);
    uint32_t stage = ss->stage >= 0 ? (uint32_t)ss->stage : sampler_stage;
    if (d3dx9_fx_strieq(base_key(ss->key), "Texture")) {
        if (isref < 0) {
            set_err_stage(err, file, ss->line, 0, ss->key, FXCODE_PARSER, "parser",
                          "malformed texture reference");
            return 0;
        }
        if (isref > 0) {
            if (!hle_d3d9fx_effect_add_state_ref(effect, FXS_TEXTURE, stage, 0, ref, -1, -1)) {
                set_err_stage(err, file, ss->line, 0, ss->key, FXCODE_SERIAL, "serialise",
                              "too many device states");
                return 0;
            }
        }
        return 1;
    }
    uint32_t state = 0, value = 0;
    if (isref < 0 ||
        (isref ? !sampler_state_enum(base_key(ss->key), &state)
               : !sampler_value(base_key(ss->key), ss->value, &state, &value))) {
        fprintf(stderr, "[d3dx9] effect: unsupported sampler state %s = %s\n", ss->key, ss->value);
        set_err_stage(err, file, ss->line, 0, ss->key, FXCODE_PARSER, "parser",
                      "unsupported sampler state");
        return 0;
    }
    int added = isref
        ? hle_d3d9fx_effect_add_state_ref(effect, FXS_SAMPLER, stage, state, ref, -1, -1)
        : hle_d3d9fx_effect_add_state(effect, FXS_SAMPLER, stage, state, value, -1, -1);
    if (!added)
        set_err_stage(err, file, ss->line, 0, ss->key, FXCODE_SERIAL, "serialise",
                      "too many device states");
    return !!added;
}

/* ------------------------------------------------------------ shader compile */

typedef struct { uint32_t code, ct; } compiled_t;

/* `VertexShader/PixelShader = asm { ... }` (public FX syntax): assemble the
 * inline body with D3DXAssembleShader semantics. Such a shader has no
 * constant table. Returns the guest ID3DXBuffer holding the tokens, or 0 and
 * a message in msg. */
static uint32_t assemble_ref(const d3dx9_fx_shader_ref *ref, char *msg, size_t msg_max) {
    uint32_t *words = NULL, count = 0;
    char err[256] = { 0 };
    if (!ref->asm_src || d3dx9_assemble(ref->asm_src, (uint32_t)strlen(ref->asm_src),
                                        &words, &count, err, sizeof err) != 0 || !words) {
        if (msg && msg_max) snprintf(msg, msg_max, "effect.fx: asm shader: %s", err[0] ? err : "assembly failed");
        fprintf(stderr, "[d3dx9fx] asm error: %s\n", err[0] ? err : "assembly failed");
        const char *dir = getenv("HLE_HLSL_DUMP_DIR");
        if (dir && *dir && ref->asm_src) {
            uint64_t h = 1469598103934665603ull;
            for (const char *q = ref->asm_src; *q; q++) { h ^= (unsigned char)*q; h *= 1099511628211ull; }
            char path[1024];
            snprintf(path, sizeof path, "%s/%016llx_asm.txt", dir, (unsigned long long)h);
            FILE *f = fopen(path, "wb");
            if (f) { fputs(ref->asm_src, f); fputs("\n// error: ", f); fputs(err, f); fclose(f); }
        }
        free(words);
        return 0;
    }
    uint32_t buf = d3dx9_asm_make_buffer(words, (size_t)count * 4u);
    free(words);
    if (!buf && msg && msg_max) snprintf(msg, msg_max, "effect.fx: asm shader: out of memory");
    return buf;
}

/* Compile one shader reference; returns 0 on failure. Defines, the include
 * interface and flags are forwarded unchanged to D3DXCompileShader. */
static int compile_ref(const d3dx9_fx_effect *fx, const d3dx9_fx_shader_ref *ref,
                       const char *hlsl, uint32_t macros, uint32_t include,
                       uint32_t flags, uint32_t ppErr, compiled_t *out) {
    out->code = out->ct = 0;
    if (ref->asm_src) {
        char msg[300];
        uint32_t buf = assemble_ref(ref, msg, sizeof msg);
        if (!buf) { set_err_hlsl(ppErr, msg); return 0; }
        out->code = hle_call_guest(hle_resolve("ID3DXBuffer::GetBufferPointer"), 1, (uint32_t[]){ buf });
        return out->code != 0;                 /* out->ct stays 0: no constant table */
    }
    if (!ref->entry[0] || !ref->profile[0] || !hlsl) return 0;
    if (!find_function(fx, ref->entry)) return 0;
    /* The neutralised whole translation unit carries the global context
     * (arrays, static const, structs, typedefs, samplers) the entry uses. */
    uint32_t *pcode = (uint32_t *)hle_alloc(4), *pct = (uint32_t *)hle_alloc(4);
    if (!pcode || !pct) { if (pcode) hle_free(pcode); if (pct) hle_free(pct); return 0; }
    *pcode = *pct = 0;
    uint32_t rc = hle_d3d9fx_compile_source(hlsl, strlen(hlsl), "effect.fx",
        macros, include, ref->entry, ref->profile, flags,
        hle_va(pcode), ppErr, hle_va(pct));
    uint32_t codebuf = *pcode, ctbuf = *pct;
    hle_free(pcode); hle_free(pct);
    if (rc != D3D_OK || !codebuf) {
        /* vkd3d ignores #line and names the hard-coded source_name on every
         * diagnostic. Map that physical line back to the original #include
         * file/line and emit the native form, so D3DXCreateEffect's ppErrors
         * carries the real location. */
        if (ppErr && MEM32(ppErr)) {
            uint32_t gp = hle_resolve("ID3DXBuffer::GetBufferPointer");
            uint32_t ep = gp ? hle_call_guest(gp, 1, (uint32_t[]){ MEM32(ppErr) }) : 0;
            const char *raw = ep ? (const char *)hle_ptr(ep) : NULL;
            char *rm = raw ? fx_remap_message(raw) : NULL;
            set_err_hlsl(ppErr, rm ? rm : raw);
            free(rm);
        }
        return 0;
    }
    /* Create*Shader and the constant table are ID3DXBuffer objects; take the
     * token pointer, not the COM object itself. */
    uint32_t gp = hle_resolve("ID3DXBuffer::GetBufferPointer");
    out->code = hle_call_guest(gp, 1, (uint32_t[]){ codebuf });
    /* Keep the ID3DXConstantTable COM object itself: the effect queries it
     * through GetConstantByName/GetConstantDesc at commit time. Only the
     * shader bytecode is unwrapped to its token pointer. */
    out->ct = ctbuf;
    if (!out->ct) {
        fprintf(stderr, "[d3dx9] effect: shader %s/%s has no constant table\n",
                ref->entry, ref->profile);
        return 0;
    }
    return out->code != 0;
}

/* ------------------------------------------------------------- factory */

static int is_binary_fx(const void *src, size_t len) {
    if (!src || len < 8u) return 0;
    const uint8_t *p = (const uint8_t *)src;
    uint32_t tok = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                   ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    return tok == D3DXFX_TOKEN || tok == D3DXFX_TOKEN_XNA4;
}

/* Owns both the parsed FX and the neutralised HLSL view of the same
 * preprocessed translation unit on every error path of the three compile
 * entry points below. */
#define FXCLEAN(fxv, hlslv) do { d3dx9_fxtext_free(&(fxv)); free(hlslv); } while (0)

/* `Sampler[n] = <samplerName>;` (public D3DX effect state) binds a whole
 * sampler to stage n. Replace it with the states of that sampler's
 * sampler_state block, including its texture, indexed with n. Unknown
 * sampler names are left alone so they are reported as unsupported. */
static int expand_sampler_states(d3dx9_fx_effect *fx) {
    for (int t = 0; t < fx->tech_count; t++)
        for (int k = 0; k < fx->techniques[t].pass_count; k++) {
            d3dx9_fx_pass *pass = &fx->techniques[t].passes[k];
            for (int si = 0; si < pass->state_count; si++) {
                d3dx9_fx_state st = pass->states[si];
                if (!d3dx9_fx_strieq(base_key(st.key), "Sampler") || st.stage < 0) continue;
                /* value is "< name >", "( name )" or "name" */
                char name[D3DX9_FXTEXT_MAX_NAME]; size_t n = 0;
                for (const char *q = st.value; *q && n + 1 < sizeof name; q++)
                    if (!strchr("<>() \t", *q)) name[n++] = *q;
                name[n] = 0;
                const d3dx9_fx_param *sp = NULL;
                for (int i = 0; i < fx->param_count; i++)
                    if (fx->params[i].sampler_state_count && !strcmp(fx->params[i].name, name)) {
                        sp = &fx->params[i]; break;
                    }
                if (!sp) continue;
                int add = sp->sampler_state_count;
                int total = pass->state_count - 1 + add;
                if (total > pass->state_cap) {
                    d3dx9_fx_state *nw = realloc(pass->states, (size_t)total * sizeof *nw);
                    if (!nw) return -1;
                    pass->states = nw; pass->state_cap = total;
                }
                memmove(&pass->states[si + add], &pass->states[si + 1],
                        (size_t)(pass->state_count - si - 1) * sizeof pass->states[0]);
                for (int j = 0; j < add; j++) {
                    d3dx9_fx_state *d = &pass->states[si + j];
                    *d = sp->sampler_states[j];
                    snprintf(d->key, sizeof d->key, "%s", base_key(sp->sampler_states[j].key));
                    d->stage = st.stage;
                    snprintf(d->file, sizeof d->file, "%s", st.file);
                    d->line = st.line;
                    if (d3dx9_fx_strieq(d->key, "Texture")) {
                        /* sampler_state allows (tex); pass states need <tex>. */
                        char tn[D3DX9_FXTEXT_MAX_NAME]; size_t m = 0;
                        for (const char *q = d->value; *q && m + 1 < sizeof tn; q++)
                            if (!strchr("<>() \t", *q)) tn[m++] = *q;
                        tn[m] = 0;
                        snprintf(d->value, sizeof d->value, "<%s>", tn);
                    }
                }
                pass->state_count = total;
                si += add - 1;
            }
        }
    return 0;
}

static int parse_fx_preprocessed(const char *src, size_t len, uint32_t macros,
                                 uint32_t include, d3dx9_fx_effect *fx, uint32_t ppErr,
                                 char **out_hlsl) {
    if (out_hlsl) *out_hlsl = NULL;
    char *pp_src = NULL; size_t pp_len = 0; char pp_err[512] = {0};
    if (d3dx9_fxpp_preprocess(src, len, "effect.fx", macros, include, NULL,
                               &pp_src, &pp_len, pp_err, sizeof pp_err) != 0) {
        set_err(ppErr, pp_err);
        return -1;
    }
    /* Debug aid: with HLE_HLSL_DUMP_DIR set, keep the whole preprocessed
     * effect so fxprobe can replay it offline. */
    {
        const char *dir = getenv("HLE_HLSL_DUMP_DIR");
        if (dir && *dir) {
            uint64_t h = 1469598103934665603ull;
            for (size_t i = 0; i < pp_len; i++) { h ^= (unsigned char)pp_src[i]; h *= 1099511628211ull; }
            char path[1024];
            snprintf(path, sizeof path, "%s/%016llx_effect.fx", dir, (unsigned long long)h);
            FILE *f = fopen(path, "wb");
            if (f) { fwrite(pp_src, 1, pp_len, f); fclose(f); }
        }
    }
    /* Build the physical->original line map (vkd3d ignores #line). */
    fx_build_linemap(pp_src, pp_len);
    /* Prepare the HLSL view of the same preprocessed unit: the shader
     * compiler must see globals/functions the parser only records by name. */
    char *hlsl = out_hlsl ? d3dx9_fx_neutralize(pp_src, pp_len) : NULL;
    if (out_hlsl && !hlsl) {
        free(pp_src);
        set_err(ppErr, "cannot allocate neutralised FX source");
        return -1;
    }
    int rc = d3dx9_fxtext_parse(pp_src, fx);
    free(pp_src);
    if (rc == 0 && expand_sampler_states(fx) != 0) {
        free(hlsl);
        set_err(ppErr, "out of memory expanding Sampler[n] states");
        return -1;
    }
    if (rc != 0) {
        free(hlsl);
        if (out_hlsl) *out_hlsl = NULL;
        set_err_parsed(ppErr, fx);
        return -1;
    }
    if (out_hlsl) *out_hlsl = hlsl;
    return 0;
}

uint32_t hle_d3d9fx_effect_from_source(uint32_t dev, const char *src, size_t len,
                                       uint32_t pool, uint32_t macros, uint32_t include,
                                       uint32_t flags, uint32_t *out, uint32_t ppErr) {
    if (!dev || !src || !out) return D3DERR_INVALIDCALL;
    *out = 0;
    if (is_binary_fx(src, len)) {
        fxbin_desc_t desc;
        if (!hle_d3d9fxbin_parse((const uint8_t *)src, (uint32_t)len, &desc)) {
            fprintf(stderr, "[d3dx9] effect: invalid binary FX container\n");
            set_err_stage(ppErr, "effect.fx", 0, 0, NULL, FXCODE_SERIAL, "serialise",
                          "invalid binary FX container");
            return E_FAIL;
        }
        if (!pool) pool = hle_d3d9fx_pool_new();
        uint32_t eff = hle_d3d9fx_effect_from_desc(pool, &desc);
        hle_d3d9fxbin_free(&desc);
        if (!eff) {
            set_err_stage(ppErr, "effect.fx", 0, 0, NULL, FXCODE_SERIAL, "serialise",
                          "failed to create binary FX effect");
            return E_FAIL;
        }
        hle_d3d9fx_effect_set_device(eff, dev);
        *out = eff;
        return D3D_OK;
    }

    d3dx9_fx_effect fx;
    char *hlsl = NULL;
    memset(&fx, 0, sizeof fx);
    if (parse_fx_preprocessed(src, len, macros, include, &fx, ppErr, &hlsl) != 0) {
        FXCLEAN(fx, hlsl);
        return E_FAIL;
    }
    if (!fx.tech_count) {   /* shader functions are optional: passes may use asm { } */
        set_err_stage(ppErr, "effect.fx", 0, 0, NULL, FXCODE_PARSER, "parser",
                      "effect has no technique or no shader functions");
        FXCLEAN(fx, hlsl);
        return E_FAIL;
    }
    if (!pool) pool = hle_d3d9fx_pool_new();
    uint32_t stage = 0;
    for (int i = 0; i < fx.param_count; i++)
        if (!declare_param(pool, &fx.params[i], &stage)) {
            set_err_stage(ppErr, "effect.fx", 0, 0, NULL, FXCODE_PARSER, "parser",
                          "cannot declare effect parameter");
            FXCLEAN(fx, hlsl);
            return E_FAIL;
        }

    uint32_t effect = hle_d3d9fx_effect_new(pool);
    hle_d3d9fx_effect_set_functions(effect, fx.function_count);
    hle_d3d9fx_effect_set_device(effect, dev);
    for (int t = 0; t < fx.tech_count; t++) {
        d3dx9_fx_technique *tech = &fx.techniques[t];
        const char *names[64];
        uint32_t vs[64], ps[64], vct[64], pct[64];
        if (tech->pass_count > 64) { set_err_stage(ppErr, "effect.fx", 0, 0, NULL, FXCODE_SERIAL, "serialise", "too many passes"); FXCLEAN(fx, hlsl); return E_FAIL; }
        for (int k = 0; k < tech->pass_count; k++) {
            d3dx9_fx_pass *pass = &tech->passes[k];
            names[k] = pass->name;
            compiled_t c;
            vs[k] = ps[k] = vct[k] = pct[k] = 0;
            if (pass->has_vs) {
                if (!compile_ref(&fx, &pass->vs, hlsl, macros, include, flags, ppErr, &c)) {
                    /* compile_ref already emitted the remapped HLSL diagnostic;
                     * only fall back to a generic one when it produced none. */
                    if (!ppErr || !MEM32(ppErr)) set_err_hlsl(ppErr, NULL);
                    FXCLEAN(fx, hlsl); return E_FAIL;
                }
                vs[k] = c.code; vct[k] = c.ct;
            }
            if (pass->has_ps) {
                if (!compile_ref(&fx, &pass->ps, hlsl, macros, include, flags, ppErr, &c)) {
                    if (!ppErr || !MEM32(ppErr)) set_err_hlsl(ppErr, NULL);
                    FXCLEAN(fx, hlsl); return E_FAIL;
                }
                ps[k] = c.code; pct[k] = c.ct;
            }
            /* Pass states. Shader assignments are compiled separately. */
            for (int si = 0; si < pass->state_count; si++) {
                d3dx9_fx_state *st = &pass->states[si];
                if (d3dx9_fx_strieq(st->key, "VertexShader") || d3dx9_fx_strieq(st->key, "PixelShader"))
                    continue;
                if (!add_fx_state(effect, st, ppErr, t, k)) {
                    FXCLEAN(fx, hlsl); return E_FAIL;
                }
            }
        }
        int tid = hle_d3d9fx_effect_add_tech_ct(effect, tech->name, names, tech->pass_count,
                                                vs, ps, vct, pct);
        if (!tid) {
            set_err_stage(ppErr, "effect.fx", 0, 0, NULL, FXCODE_SERIAL, "serialise",
                          "cannot add technique");
            FXCLEAN(fx, hlsl);
            return E_FAIL;
        }
        if (tech->annotation[0])
            hle_d3d9fx_tech_set_annotation(effect, tid - 1, tech->annotation);
    }

    /* Sampler states from structured sampler_state blocks become D3DSAMP
     * states on the sampler's stage. Unknown keys/values are errors. */
    for (int i = 0; i < fx.param_count; i++) {
        d3dx9_fx_param *p = &fx.params[i];
        if (strncmp(p->type, "sampler", 7)) continue;
        uint32_t h = hle_d3d9fx_pool_param(pool, p->name, 0);
        if (!h) continue;
        uint32_t stg = hle_d3d9fx_param_get_stage(h);
        for (int k = 0; k < p->sampler_state_count; k++) {
            if (!add_fx_sampler_state(effect, &p->sampler_states[k], stg, ppErr)) {
                FXCLEAN(fx, hlsl); return E_FAIL;
            }
        }
    }

    FXCLEAN(fx, hlsl);
    *out = effect;
    return D3D_OK;
}

/* ---- stdcall shims ---- */

static void s_D3DXCreateEffect(void) {   /* (device, src, len, defines, include, flags, pool, ppEffect, ppErrors) */
    uint32_t dev = A32(0), src = A32(1), len = A32(2), defs = A32(3), inc = A32(4),
             flags = A32(5), pool = A32(6), pp = A32(7), err = A32(8);
    if (pp) MEM32(pp) = 0;
    if (!src || !len) { set_err_stage(err, "effect.fx", 0, 0, NULL, FXCODE_PARSER, "parser", "empty effect source"); FAIL_RET(D3DERR_INVALIDCALL, 9); }
    fx_dump_source((const char *)hle_ptr(src), len, defs, inc, "effect.fx");
    RET(hle_d3d9fx_effect_from_source(dev, (const char *)hle_ptr(src), len, pool,
                                      defs, inc, flags, hle_ptr(pp), err), 9);
}

static void s_D3DXCreateEffectEx(void) { /* (device, src, len, defines, include, skip, flags, pool, ppEffect, ppErrors) */
    uint32_t dev = A32(0), src = A32(1), len = A32(2), defs = A32(3), inc = A32(4),
             skip = A32(5), flags = A32(6), pool = A32(7), pp = A32(8), err = A32(9);
    if (pp) MEM32(pp) = 0;
    if (!src || !len) { set_err_stage(err, "effect.fx", 0, 0, NULL, FXCODE_PARSER, "parser", "empty effect source"); FAIL_RET(D3DERR_INVALIDCALL, 10); }
    fx_dump_source((const char *)hle_ptr(src), len, defs, inc, "effect.fx");
    if (skip) {
        fprintf(stderr, "[d3dx9] D3DXCreateEffectEx: pSkipConstants not supported\n");
        set_err_stage(err, "effect.fx", 0, 0, NULL, FXCODE_PARSER, "parser", "pSkipConstants not supported");
        RET(D3DXERR_NOTAVAILABLE, 10);
    }
    RET(hle_d3d9fx_effect_from_source(dev, (const char *)hle_ptr(src), len, pool,
                                      defs, inc, flags, hle_ptr(pp), err), 10);
}

static void s_D3DXCreateEffectFromFileA(void) { /* (device, file, defines, include, flags, pool, ppEffect, ppErrors) */
    uint32_t dev = A32(0), path = A32(1), defs = A32(2), inc = A32(3),
             flags = A32(4), pool = A32(5), pp = A32(6), err = A32(7);
    if (pp) MEM32(pp) = 0;
    const char *name = path ? (const char *)hle_ptr(path) : NULL;
    if (!name) { set_err_stage(err, "effect.fx", 0, 0, NULL, FXCODE_PARSER, "parser", "no effect file"); FAIL_RET(D3DERR_INVALIDCALL, 8); }
    FILE *f = fopen(name, "rb");
    if (!f) { set_err_stage(err, name, 0, 0, NULL, FXCODE_PARSER, "parser", "cannot open effect file"); FAIL_RET(E_FAIL, 8); }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); FAIL_RET(E_FAIL, 8); }
    long sz = ftell(f);
    if (sz <= 0 || sz > (long)D3DX9_FXTEXT_MAX_SRC) { fclose(f); set_err_stage(err, name, 0, 0, NULL, FXCODE_PARSER, "parser", "effect file too large"); FAIL_RET(E_FAIL, 8); }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); FAIL_RET(E_FAIL, 8); }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = 0;
    fx_dump_source(buf, rd, defs, inc, name);
    uint32_t hr = hle_d3d9fx_effect_from_source(dev, buf, rd, pool, defs, inc, flags,
                                                hle_ptr(pp), err);
    free(buf);
    RET(hr, 8);
}

/* ------------------------------------------------------------- compiler */

/* A minimal ID3DXEffectCompiler. CompileEffect would produce the banned binary
 * FX container, so it is an explicit error; CompileShader is unsupported. */
static uint32_t g_vt_compiler;
typedef struct { uint32_t src, len, defs, inc, flags; } compiler_t;
/* Public ID3DXEffectCompiler::SetLiteral/GetLiteral: tool-facing hint only. */
typedef struct { char name[64]; uint32_t literal; } literal_t;
static literal_t g_literals[64];
static int g_literal_n;
static void cm_set_literal(void) {
    uint32_t n = A32(1), lit = A32(2);
    const char *name = n ? (const char *)hle_ptr(n) : NULL;
    if (!name) RET(0x80070057u, 3);
    for (int i = 0; i < g_literal_n; i++)
        if (!strcmp(g_literals[i].name, name)) { g_literals[i].literal = lit; RET(0u, 3); }
    if (g_literal_n < 64) {
        snprintf(g_literals[g_literal_n].name, 64, "%s", name);
        g_literals[g_literal_n++].literal = lit;
    }
    RET(0u, 3);
}
static void cm_get_literal(void) {
    uint32_t n = A32(1), out = A32(2);
    const char *name = n ? (const char *)hle_ptr(n) : NULL;
    if (!out) RET(0x80070057u, 3);
    MEM32(out) = 0;
    if (name) for (int i = 0; i < g_literal_n; i++)
        if (!strcmp(g_literals[i].name, name)) { MEM32(out) = g_literals[i].literal; break; }
    RET(0u, 3);
}
#define COMP(o) ((compiler_t *)((char *)hle_ptr(o) + 8u))

static void cm_query(void) {
    uint32_t self = A32(0), ppv = A32(2);
    if (!ppv) { RET(0x80004003u /* E_POINTER */, 3); return; }
    MEM32(ppv) = self;
    MEM32(self + 4)++;
    RET(D3D_OK, 3);
}
static void cm_release(void) { uint32_t self = A32(0), n = --MEM32(self + 4); if (!n) hle_com_free(self); RET(n, 1); }
static uint32_t g_vt_fxbuf;
typedef struct { uint32_t ptr, size; } fxbuf_t;
#define FXBUF(o) ((fxbuf_t *)((char *)hle_ptr(o) + 8u))

/* Trace the D3DX effect-compiler call chain (args + returns) when the host
 * sets D3DX9FXTRACE=1. The coordinator runs the real title; these lines show
 * exactly what our HLE returns so a text-as-pointer crash can be localised. */
static int fx_trace(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("D3DX9FXTRACE"); v = (e && *e && strcmp(e, "0")) ? 1 : 0; }
    return v;
}

static void fxbuf_release(void) {
    uint32_t self = A32(0), n = --MEM32(self + 4);
    if (fx_trace()) fprintf(stderr, "[d3dx9fx] ID3DXBuffer::Release(self=0x%X) -> %u\n", self, n);
    if (!n) hle_com_free(self);
    RET(n, 1);
}
static void fxbuf_get_ptr(void) {
    uint32_t self = A32(0), p = FXBUF(self)->ptr;
    if (fx_trace()) fprintf(stderr, "[d3dx9fx] ID3DXBuffer::GetBufferPointer(self=0x%X) -> 0x%X (size %u)\n", self, p, FXBUF(self)->size);
    RET(p, 1);
}
static void fxbuf_get_size(void) {
    uint32_t self = A32(0), s = FXBUF(self)->size;
    if (fx_trace()) fprintf(stderr, "[d3dx9fx] ID3DXBuffer::GetBufferSize(self=0x%X) -> %u\n", self, s);
    RET(s, 1);
}

static uint32_t make_fx_buffer(const void *data, uint32_t len) {
    if (!g_vt_fxbuf) {
        static const win32hle_shim m[] = {
            { "QueryInterface", d3d_QueryInterface },
            { "AddRef", hle_com_AddRef },
            { "Release", fxbuf_release },
            { "GetBufferPointer", fxbuf_get_ptr },
            { "GetBufferSize", fxbuf_get_size },
            { 0, 0 }
        };
        g_vt_fxbuf = hle_com_vtable(m);
    }
    void *mem = hle_alloc(len ? len : 1u);
    if (!mem) return 0;
    if (len && data) memcpy(mem, data, len);
    uint32_t o = hle_com_new(g_vt_fxbuf, 8u + sizeof(fxbuf_t));
    if (!o) return 0;
    FXBUF(o)->ptr = hle_va(mem);
    FXBUF(o)->size = len;
    return o;
}

/* Release an ID3DXBuffer/ID3DXConstantTable COM object (vtable slot 2). */
static void release_com(uint32_t o) {
    if (o) { uint32_t rel[1] = { o }; hle_call_guest(MEM32(MEM32(o) + 8u), 1, rel); }
}

/* Compile one shader reference through the real HLSL path, handing the
 * compiler the full neutralised translation unit (global context included).
 * On success returns the code data (host ptr + len) and the code ID3DXBuffer
 * (caller releases it); the constant table and error buffer are released. */
static int compile_keep(const d3dx9_fx_effect *fx, const d3dx9_fx_shader_ref *ref,
                        const char *hlsl, compiler_t *c, uint32_t err,
                        const uint8_t **code, uint32_t *codelen,
                        uint32_t *codebuf_out, char *hlsl_msg, size_t hlsl_max) {
    (void)err;  /* the caller emits the single staged HLSL error from hlsl_msg */
    if (ref->asm_src) {
        uint32_t buf = assemble_ref(ref, hlsl_msg, hlsl_max);
        if (!buf) return 0;
        uint32_t ptr = hle_call_guest(hle_resolve("ID3DXBuffer::GetBufferPointer"), 1, (uint32_t[]){ buf });
        uint32_t sz = hle_call_guest(hle_resolve("ID3DXBuffer::GetBufferSize"), 1, (uint32_t[]){ buf });
        *code = (const uint8_t *)hle_ptr(ptr);
        *codelen = sz;
        *codebuf_out = buf;
        return 1;
    }
    if (!find_function(fx, ref->entry) || !hlsl) {
        if (hlsl_msg && hlsl_max) snprintf(hlsl_msg, hlsl_max, "shader entry function not found");
        return 0;
    }
    uint32_t *pcode = (uint32_t *)hle_alloc(4), *pct = (uint32_t *)hle_alloc(4), *perr = (uint32_t *)hle_alloc(4);
    if (!pcode || !pct || !perr) { if (pcode) hle_free(pcode); if (pct) hle_free(pct); if (perr) hle_free(perr); if (hlsl_msg && hlsl_max) snprintf(hlsl_msg, hlsl_max, "out of memory"); return 0; }
    *pcode = *pct = *perr = 0;
    uint32_t rc = hle_d3d9fx_compile_source(hlsl, strlen(hlsl), "effect.fx",
        c->defs, c->inc, ref->entry, ref->profile, c->flags,
        hle_va(pcode), hle_va(perr), hle_va(pct));
    uint32_t codebuf = *pcode, ctbuf = *pct, errbuf = *perr;
    hle_free(pcode); hle_free(pct); hle_free(perr);
    if (rc != D3D_OK || !codebuf) {
        if (hlsl_msg && hlsl_max && errbuf) {
            uint32_t ep = hle_call_guest(hle_resolve("ID3DXBuffer::GetBufferPointer"), 1, (uint32_t[]){ errbuf });
            const char *et = ep ? (const char *)hle_ptr(ep) : NULL;
            char *rm = et ? fx_remap_message(et) : NULL;
            snprintf(hlsl_msg, hlsl_max, "%s", rm ? rm : (et ? et : "shader compile failed"));
            free(rm);
        } else if (hlsl_msg && hlsl_max) {
            snprintf(hlsl_msg, hlsl_max, "shader compile failed");
        }
        release_com(codebuf); release_com(ctbuf); release_com(errbuf);
        return 0;
    }
    uint32_t gp = hle_resolve("ID3DXBuffer::GetBufferPointer");
    uint32_t gs = hle_resolve("ID3DXBuffer::GetBufferSize");
    uint32_t ptr = hle_call_guest(gp, 1, (uint32_t[]){ codebuf });
    uint32_t sz = hle_call_guest(gs, 1, (uint32_t[]){ codebuf });
    release_com(ctbuf);
    release_com(errbuf);
    *code = (const uint8_t *)hle_ptr(ptr);
    *codelen = sz;
    *codebuf_out = codebuf;
    return 1;
}

/* ---- fx_2_0 binary writer (public format; see d3dx9_fxbin.c reader) ---- */
typedef struct { uint8_t *p; size_t n, cap; } fxgbuf;
static void fxgb(fxgbuf *b, const void *d, size_t n) {
    if (b->n + n > b->cap) { b->cap = (b->n + n) * 2u + 64u; b->p = (uint8_t *)realloc(b->p, b->cap); }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void fxgb32(fxgbuf *b, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; fxgb(b, t, 4); }
static void fxgb_pad(fxgbuf *b) { while (b->n & 3u) fxgb(b, "\0", 1); }
/* Append bytes to the CTAB (4-byte aligned), return the byte offset. */
static uint32_t fxctab(fxgbuf *ct, const void *d, size_t n) { uint32_t off = (uint32_t)ct->n; fxgb(ct, d, n); fxgb_pad(ct); return off; }
static uint32_t fxctab_str(fxgbuf *ct, const char *s) { return fxctab(ct, s, strlen(s) + 1u); }
/* Append a shader blob ([len][ver+tokens]) to the CTAB, return its offset. */
static uint32_t fxctab_shader(fxgbuf *ct, const uint8_t *code, uint32_t len) {
    uint32_t off = (uint32_t)ct->n;
    fxgb32(ct, len);
    fxgb(ct, code, len);
    fxgb_pad(ct);
    return off;
}

/* Parse, compile every pass's shaders and serialise a real fx_2_0 blob.
 * Returns 1 and a malloc'd buffer (caller frees) on success, 0 on error. */
typedef struct { uint32_t type, vtype, name, value; } fx_state_rec;
typedef struct { fx_state_rec *data; uint32_t n, cap; } fx_state_vec;

static int fx_push_state(fx_state_vec *v, uint32_t type,
                         uint32_t vtype, uint32_t name, uint32_t value) {
    if (v->n >= v->cap) {
        uint32_t nc = v->cap ? v->cap * 2u : 16u;
        fx_state_rec *np = realloc(v->data, nc * sizeof *np);
        if (!np) return 0;
        v->data = np;
        v->cap = nc;
    }
    v->data[v->n].type = type; v->data[v->n].vtype = vtype;
    v->data[v->n].name = name; v->data[v->n].value = value;
    v->n++;
    return 1;
}

/* The first CTAB byte is reserved so that offset 0 can mean "no reference"
 * while every real string offset is non-zero. Duplicate <param> names share
 * one CTAB copy. */
typedef struct {
    char (*names)[D3DX9_FXTEXT_MAX_NAME];
    uint32_t *offs;
    uint32_t n, cap;
} fx_ref_vec;

static uint32_t fxctab_intern(fxgbuf *ct, const char *s, fx_ref_vec *rv) {
    for (uint32_t i = 0; i < rv->n; i++)
        if (!strcmp(rv->names[i], s)) return rv->offs[i];
    if (rv->n >= rv->cap) {
        uint32_t nc = rv->cap ? rv->cap * 2u : 64u;
        char (*nn)[D3DX9_FXTEXT_MAX_NAME] = realloc(rv->names, nc * sizeof *nn);
        uint32_t *no = realloc(rv->offs, nc * sizeof *no);
        if (!nn || !no) {
            if (nn) rv->names = nn;
            if (no) rv->offs = no;
            return 0;
        }
        rv->names = nn;
        rv->offs = no;
        rv->cap = nc;
    }
    uint32_t off = fxctab_str(ct, s);
    snprintf(rv->names[rv->n], D3DX9_FXTEXT_MAX_NAME, "%s", s);
    rv->offs[rv->n] = off;
    rv->n++;
    return off;
}

static uint32_t fx_param_flags(const d3dx9_fx_param *p) {
    const char *t = p->type;
    int r, c;
    if (fx_matrix_dims(t, &r, &c)) return D3DXFX_PT_MATRIX;
    if (!strncmp(t, "sampler", 7) || !strncmp(t, "texture", 7)) return D3DXFX_PT_TEXTURE;
    if (!strncmp(t, "float4", 6) || !strncmp(t, "float3", 6) ||
        !strncmp(t, "float2", 6))                                return D3DXFX_PT_VECTOR;
    if (!strncmp(t, "int", 3))                                   return D3DXFX_PT_INT;
    if (!strncmp(t, "bool", 4))                                  return D3DXFX_PT_BOOL;
    return D3DXFX_PT_FLOAT;
}

/* Parse, compile every pass's shaders and serialise a real fx_2_0 blob.
 * All CTAB strings (names, shader blobs and <param> reference names) are
 * appended BEFORE the header/csize/CTAB bytes are copied to the output.
 * Returns 1 and a malloc'd buffer (caller frees) on success, 0 on error. */
static int compile_effect_source(compiler_t *c, uint32_t err, uint8_t **out, uint32_t *outlen) {
    const char *src = (const char *)hle_ptr(c->src);
    d3dx9_fx_effect fx;
    char *hlsl = NULL;
    memset(&fx, 0, sizeof fx);
    if (parse_fx_preprocessed(src, c->len, c->defs, c->inc, &fx, err, &hlsl) != 0) {
        FXCLEAN(fx, hlsl);
        return 0;
    }
    if (!fx.tech_count || !fx.techniques[0].pass_count) {   /* asm-only effects have no functions */
        set_err_stage(err, "effect.fx", 0, 0, NULL, FXCODE_PARSER, "parser",
                      "effect has no technique, pass or shader functions");
        FXCLEAN(fx, hlsl);
        return 0;
    }

    typedef struct {
        uint32_t vsoff, psoff, codebuf[2], passname;
        fx_state_vec srec;
    } fx_pass_comp_t;
    typedef struct {
        uint32_t tname;
        fx_pass_comp_t *passes;
        int npass;
    } fx_tech_comp_t;

    fxgbuf ct = { 0 };
    fxgb(&ct, "\0", 1);                 /* reserve offset 0 for "no reference" */
    fxgb_pad(&ct);
    uint32_t *pname = fx.param_count ? calloc((size_t)fx.param_count, sizeof *pname) : NULL;
    uint32_t *pflag = fx.param_count ? calloc((size_t)fx.param_count, sizeof *pflag) : NULL;
    fx_tech_comp_t *tcomp = calloc((size_t)fx.tech_count, sizeof *tcomp);
    fx_ref_vec rvec = { 0 };
    int fail = (!tcomp || (fx.param_count && (!pname || !pflag)));
    for (int t = 0; t < fx.tech_count && !fail; t++) {
        tcomp[t].npass = fx.techniques[t].pass_count;
        if (tcomp[t].npass > 0) {
            tcomp[t].passes = calloc((size_t)tcomp[t].npass, sizeof *tcomp[t].passes);
            if (!tcomp[t].passes) fail = 1;
        }
    }

    /* Every CTAB string is created here, including parameter references. */
    for (int i = 0; i < fx.param_count && !fail; i++) {
        pname[i] = fxctab_str(&ct, fx.params[i].name);
        pflag[i] = fx_param_flags(&fx.params[i]);
    }
    for (int t = 0; t < fx.tech_count && !fail; t++) {
        d3dx9_fx_technique *tech = &fx.techniques[t];
        tcomp[t].tname = fxctab_str(&ct, tech->name);
        for (int k = 0; k < tech->pass_count && !fail; k++) {
            d3dx9_fx_pass *pass = &tech->passes[k];
            fx_pass_comp_t *pc = &tcomp[t].passes[k];
            pc->passname = fxctab_str(&ct, pass->name);
            char msg[4096] = { 0 };
            if (pass->has_vs) {
                const uint8_t *code; uint32_t len;
                if (!compile_keep(&fx, &pass->vs, hlsl, c, err, &code, &len, &pc->codebuf[0], msg, sizeof msg)) {
                    set_err_hlsl(err, msg); fail = 1; break;
                }
                pc->vsoff = fxctab_shader(&ct, code, len);
            }
            if (pass->has_ps) {
                const uint8_t *code; uint32_t len;
                if (!compile_keep(&fx, &pass->ps, hlsl, c, err, &code, &len, &pc->codebuf[1], msg, sizeof msg)) {
                    set_err_hlsl(err, msg); fail = 1; break;
                }
                pc->psoff = fxctab_shader(&ct, code, len);
            }
        }
    }

    /* Pass states: render, sampler, texture-stage and texture-resource states,
     * each with a constant, an enum or a <param> reference. */
    for (int t = 0; t < fx.tech_count && !fail; t++) {
        d3dx9_fx_technique *tech = &fx.techniques[t];
        for (int k = 0; k < tech->pass_count && !fail; k++) {
            d3dx9_fx_pass *pass = &tech->passes[k];
            for (int si = 0; si < pass->state_count && !fail; si++) {
                d3dx9_fx_state *st = &pass->states[si];
                const char *file = st->file[0] ? st->file : "effect.fx";
                if (d3dx9_fx_strieq(st->key, "VertexShader") ||
                    d3dx9_fx_strieq(st->key, "PixelShader")) continue;
                fx_state_desc d;
                if (!describe_fx_state(st, &d)) {
                    fprintf(stderr, "[d3dx9] effect: unsupported pass state %s = %s\n", st->key, st->value);
                    set_err_stage(err, file, st->line, 0, st->key, FXCODE_PARSER,
                                  "parser", "unsupported pass state");
                    fail = 1; break;
                }
                char ref[D3DX9_FXTEXT_MAX_NAME];
                int isref = fx_parse_ref(st->value, ref, sizeof ref);
                if (isref < 0) {
                    set_err_stage(err, file, st->line, 0, st->key, FXCODE_PARSER,
                                  "parser", "malformed parameter reference");
                    fail = 1; break;
                }
                uint32_t vtype = 0, value = 0;
                if (isref) {
                    vtype = 0xFFFFFFFFu;
                    value = fxctab_intern(&ct, ref, &rvec);
                    if (!value) {
                        set_err_stage(err, file, st->line, 0, st->key, FXCODE_SERIAL,
                                      "serialise", "out of memory for parameter reference");
                        fail = 1; break;
                    }
                } else if (!fx_parse_value(st, &d, st->value, &value)) {
                    fprintf(stderr, "[d3dx9] effect: unsupported pass state %s = %s\n", st->key, st->value);
                    set_err_stage(err, file, st->line, 0, st->key, FXCODE_PARSER,
                                  "parser", "unsupported pass state value");
                    fail = 1; break;
                }
                uint32_t type = D3DXFX_ST(d.kind, d.stage, d.state, 0);
                fx_pass_comp_t *pc = &tcomp[t].passes[k];
                if (!fx_push_state(&pc->srec, type, vtype, 0, value)) {
                    set_err_stage(err, file, st->line, 0, st->key, FXCODE_SERIAL,
                                  "serialise", "out of memory for device state");
                    fail = 1; break;
                }
            }
            if (fail) break;
            fx_pass_comp_t *pc = &tcomp[t].passes[k];
            if (pass->has_vs && !fx_push_state(&pc->srec, 0x92u, 1u, 0, pc->vsoff)) {
                set_err_stage(err, "effect.fx", 0, 0, NULL, FXCODE_SERIAL,
                              "serialise", "out of memory for device state"); fail = 1; break;
            }
            if (pass->has_ps && !fx_push_state(&pc->srec, 0x93u, 1u, 0, pc->psoff)) {
                set_err_stage(err, "effect.fx", 0, 0, NULL, FXCODE_SERIAL,
                              "serialise", "out of memory for device state"); fail = 1; break;
            }
        }
    }

    /* sampler_state blocks are effect-global; the global bit in the state type
     * makes the reader apply them to every pass. */
    uint32_t sampler_stage = 0;
    for (int i = 0; i < fx.param_count && !fail; i++) {
        d3dx9_fx_param *p = &fx.params[i];
        if (strncmp(p->type, "sampler", 7)) continue;
        uint32_t stg = sampler_stage++;
        for (int k = 0; k < p->sampler_state_count && !fail; k++) {
            d3dx9_fx_state *ss = &p->sampler_states[k];
            const char *file = ss->file[0] ? ss->file : "effect.fx";
            const char *key = base_key(ss->key);
            if (d3dx9_fx_strieq(key, "Texture")) continue; /* bound with SetTexture */
            uint32_t state = 0, value = 0;
            char ref[D3DX9_FXTEXT_MAX_NAME];
            int isref = fx_parse_ref(ss->value, ref, sizeof ref);
            if (isref < 0) {
                set_err_stage(err, file, ss->line, 0, ss->key, FXCODE_PARSER,
                              "parser", "malformed parameter reference");
                fail = 1; break;
            }
            uint32_t vtype = 0;
            if (isref) {
                vtype = 0xFFFFFFFFu;
                value = fxctab_intern(&ct, ref, &rvec);
                if (!value) {
                    set_err_stage(err, file, ss->line, 0, ss->key, FXCODE_SERIAL,
                                  "serialise", "out of memory for parameter reference");
                    fail = 1; break;
                }
            } else {
                uint32_t parsed_state = 0;
                if (!sampler_value(key, ss->value, &parsed_state, &value)) {
                    set_err_stage(err, file, ss->line, 0, ss->key, FXCODE_PARSER,
                                  "parser", "unsupported sampler state");
                    fail = 1; break;
                }
                state = parsed_state;
            }
            if (!sampler_state_enum(key, &state)) {
                set_err_stage(err, file, ss->line, 0, ss->key, FXCODE_PARSER,
                              "parser", "unsupported sampler state");
                fail = 1; break;
            }
            uint32_t stage = ss->stage >= 0 ? (uint32_t)ss->stage : stg;
            uint32_t type = D3DXFX_ST(FXS_SAMPLER, stage, state, 1);
            if (!fx_push_state(&tcomp[0].passes[0].srec, type, vtype, 0, value)) {
                set_err_stage(err, file, ss->line, 0, ss->key, FXCODE_SERIAL,
                              "serialise", "out of memory for device state");
                fail = 1; break;
            }
        }
    }

    /* Parse and intern technique annotations into CTAB before finalising CTAB size. */
    typedef struct { uint32_t name[16], val[16], n; } tech_ann_comp_t;
    tech_ann_comp_t *tann = fx.tech_count ? calloc((size_t)fx.tech_count, sizeof *tann) : NULL;
    if (!fail && tann) {
        for (int t = 0; t < fx.tech_count; t++) {
            const char *ap = fx.techniques[t].annotation;
            while (*ap && tann[t].n < 16) {
                while (*ap == ' ' || *ap == '\t' || *ap == '\r' || *ap == '\n' || *ap == ';') ap++;
                if (!*ap) break;
                while (*ap && *ap != ' ' && *ap != '\t' && *ap != ';' && *ap != '=') ap++;
                if (!*ap || *ap == ';') { if (*ap == ';') ap++; continue; }
                while (*ap == ' ' || *ap == '\t') ap++;
                const char *ns = ap;
                while (*ap && *ap != ' ' && *ap != '\t' && *ap != '=' && *ap != ';' && *ap != '[') ap++;
                size_t nl = (size_t)(ap - ns);
                if (!nl) { while (*ap && *ap != ';') ap++; continue; }
                while (*ap && *ap != '=' && *ap != ';') ap++;
                if (*ap != '=') { if (*ap == ';') ap++; continue; }
                ap++;
                while (*ap == ' ' || *ap == '\t') ap++;
                const char *vs = ap;
                while (*ap && *ap != ';') {
                    if (*ap == '"') {
                        ap++;
                        while (*ap && *ap != '"') { if (*ap == '\\' && ap[1]) ap += 2; else ap++; }
                        if (*ap == '"') ap++;
                    } else ap++;
                }
                const char *ve = ap;
                while (ve > vs && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;
                char nbuf[D3DX9_FXTEXT_MAX_NAME], vbuf[256];
                if (nl >= sizeof(nbuf)) nl = sizeof(nbuf) - 1;
                memcpy(nbuf, ns, nl); nbuf[nl] = 0;
                if (ve - vs >= 2 && vs[0] == '"' && ve[-1] == '"') {
                    size_t bi = 0;
                    for (const char *c = vs + 1; c < ve - 1 && bi + 1 < sizeof(vbuf); c++) {
                        if (*c == '\\' && c + 1 < ve - 1) c++;
                        vbuf[bi++] = *c;
                    }
                    vbuf[bi] = 0;
                } else {
                    size_t vl = (size_t)(ve - vs);
                    if (vl >= sizeof(vbuf)) vl = sizeof(vbuf) - 1;
                    memcpy(vbuf, vs, vl); vbuf[vl] = 0;
                }
                uint32_t noff = fxctab_intern(&ct, nbuf, &rvec);
                uint32_t voff = fxctab_intern(&ct, vbuf, &rvec);
                if (noff && voff) {
                    uint32_t idx = tann[t].n++;
                    tann[t].name[idx] = noff;
                    tann[t].val[idx] = voff;
                }
            }
        }
    }

    fxgbuf b = { 0 };
    if (!fail) {
        fxgb32(&b, D3DXFX_TOKEN);
        fxgb32(&b, (uint32_t)ct.n);          /* final csize, after every CTAB append */
        fxgb(&b, ct.p, ct.n);
        fxgb32(&b, (uint32_t)fx.param_count);
        fxgb32(&b, (uint32_t)fx.tech_count);
        fxgb32(&b, 0);                        /* object count */
        fxgb32(&b, 0);                        /* group count */
        for (int i = 0; i < fx.param_count; i++) {
            fxgb32(&b, pname[i]); fxgb32(&b, 0); fxgb32(&b, pflag[i]); fxgb32(&b, 0);
        }
        for (int t = 0; t < fx.tech_count; t++) {
            fxgb32(&b, tcomp[t].tname);
            uint32_t na = tann ? tann[t].n : 0;
            fxgb32(&b, na);                   /* annotation count */
            fxgb32(&b, (uint32_t)tcomp[t].npass);
            for (uint32_t ai = 0; ai < na; ai++) {
                fxgb32(&b, tann[t].name[ai]);
                fxgb32(&b, tann[t].val[ai]);
            }
            for (int k = 0; k < tcomp[t].npass; k++) {
                const fx_pass_comp_t *pc = &tcomp[t].passes[k];
                fxgb32(&b, pc->passname);
                fxgb32(&b, 0);                /* pass annotation count */
                fxgb32(&b, pc->srec.n);
                for (uint32_t s = 0; s < pc->srec.n; s++) {
                    fxgb32(&b, pc->srec.data[s].type);
                    fxgb32(&b, pc->srec.data[s].vtype);
                    fxgb32(&b, pc->srec.data[s].name);
                    fxgb32(&b, pc->srec.data[s].value);
                }
            }
        }
        *out = b.p; *outlen = (uint32_t)b.n;
    } else free(b.p);

    /* Release only the entries that were actually initialised. */
    if (tcomp) {
        for (int t = 0; t < fx.tech_count; t++) {
            if (tcomp[t].passes) {
                for (int k = 0; k < tcomp[t].npass; k++) {
                    release_com(tcomp[t].passes[k].codebuf[0]);
                    release_com(tcomp[t].passes[k].codebuf[1]);
                    free(tcomp[t].passes[k].srec.data);
                }
                free(tcomp[t].passes);
            }
        }
        free(tcomp);
    }
    free(tann);
    free(pname); free(pflag);
    free(rvec.names); free(rvec.offs);
    free(ct.p);
    FXCLEAN(fx, hlsl);
    return !fail && *out != NULL;
}

static void cm_compile_effect(void) {
    /* (this, Flags, ppEffect, ppErrorMsgs) */
    uint32_t self = A32(0), pp = A32(2), err = A32(3);
    if (pp) MEM32(pp) = 0;
    if (err) MEM32(err) = 0;
    compiler_t *c = self ? COMP(self) : NULL;
    if (fx_trace()) fprintf(stderr, "[d3dx9fx] CompileEffect(self=0x%X flags=0x%X ppEffect=%u ppErr=%u src=%u len=%u)\n",
                            self, A32(1), pp, err, c ? c->src : 0, c ? c->len : 0);
    if (c && c->src && is_binary_fx(hle_ptr(c->src), c->len)) {
        const uint8_t *data = (const uint8_t *)hle_ptr(c->src);
        fxbin_desc_t desc;
        if (!hle_d3d9fxbin_parse(data, c->len, &desc)) {
            fprintf(stderr, "[d3dx9] ID3DXEffectCompiler::CompileEffect: invalid binary FX container\n");
            set_err_stage(err, "effect.fx", 0, 0, NULL, FXCODE_SERIAL, "serialise", "invalid binary FX container");
            FAIL_RET(E_FAIL, 4);
            return;
        }
        hle_d3d9fxbin_free(&desc);
        uint32_t buf = make_fx_buffer(data, c->len);
        if (!buf) { FAIL_RET(E_FAIL, 4); return; }
        if (pp) MEM32(pp) = buf;
        if (fx_trace()) fprintf(stderr, "[d3dx9fx] CompileEffect(binary) -> D3D_OK buf=0x%X\n", buf);
        RET(D3D_OK, 4);
        return;
    }
    /* FX source text: parse it, compile every pass's HLSL through the existing
     * shader-compiler path and serialise a real fx_2_0 binary container (the
     * documented standard format, 0xFEFF0901). Any error goes to ppErrorMsgs
     * (never a silent OK). The program can read the returned buffer itself. */
    if (c && c->src) {
        uint8_t *blob = NULL; uint32_t blen = 0;
        if (!compile_effect_source(c, err, &blob, &blen) || !blob) {
            if (fx_trace()) fprintf(stderr, "[d3dx9fx] CompileEffect(source) -> E_FAIL (compile/serialise error)\n");
            FAIL_RET(E_FAIL, 4); return;
        }
        uint32_t buf = make_fx_buffer(blob, blen);
        free(blob);
        if (!buf) { set_err_stage(err, "effect.fx", 0, 0, NULL, FXCODE_SERIAL, "serialise", "out of memory"); FAIL_RET(E_FAIL, 4); return; }
        if (pp) MEM32(pp) = buf;
        if (fx_trace()) fprintf(stderr, "[d3dx9fx] CompileEffect(source) -> D3D_OK buf=0x%X blobLen=%u firstDword=0x%08X\n",
                                buf, blen, blen >= 4u ? ((const uint8_t *)hle_ptr(FXBUF(buf)->ptr))[0]
                                                       | (((const uint8_t *)hle_ptr(FXBUF(buf)->ptr))[1] << 8)
                                                       | (((const uint8_t *)hle_ptr(FXBUF(buf)->ptr))[2] << 16)
                                                       | (((const uint8_t *)hle_ptr(FXBUF(buf)->ptr))[3] << 24) : 0u);
        RET(D3D_OK, 4);
        return;
    }
    set_err_stage(err, "effect.fx", 0, 0, NULL, FXCODE_PARSER, "parser", "no effect source");
    RET(D3DXERR_NOTAVAILABLE, 4);
}
/* Compile the named function of the effect behind this compiler through the
 * same HLSL path as CompileEffect. hFunction is a D3DXHANDLE, i.e. the guest
 * string naming the function (public ID3DXEffectCompiler::CompileShader). */
static void cm_compile_shader(void) {
    /* (this, hFunction, pTarget, Flags, ppCode, ppErrorMsgs, ppConstantTable) */
    uint32_t self = A32(0), hfn = A32(1), target = A32(2), flags = A32(3);
    uint32_t ppCode = A32(4), ppErr = A32(5), ppCT = A32(6);
    if (ppCode) MEM32(ppCode) = 0;
    if (ppErr) MEM32(ppErr) = 0;
    if (ppCT) MEM32(ppCT) = 0;

    compiler_t *c = self ? COMP(self) : NULL;
    const char *name = hfn ? (const char *)hle_ptr(hfn) : NULL;
    const char *profile = target ? (const char *)hle_ptr(target) : NULL;
    if (!c || !c->src || !name || !*name || !profile || !*profile) {
        fprintf(stderr, "[d3dx9] CompileShader: invalid function handle or target\n");
        set_err_stage(ppErr, "effect.fx", 0, 0, name, FXCODE_PARSER, "parser", "invalid function handle or target");
        FAIL_RET(D3DERR_INVALIDCALL, 7);
        return;
    }

    d3dx9_fx_effect fx;
    char *hlsl = NULL;
    memset(&fx, 0, sizeof fx);
    if (parse_fx_preprocessed((const char *)hle_ptr(c->src), c->len, c->defs, c->inc, &fx, ppErr, &hlsl) != 0) {
        fprintf(stderr, "[d3dx9] CompileShader: effect parse failed\n");
        FXCLEAN(fx, hlsl);
        FAIL_RET(E_FAIL, 7);
        return;
    }
    const d3dx9_fx_function *fn = find_function(&fx, name);
    if (!fn) {
        fprintf(stderr, "[d3dx9] CompileShader: function %s not found\n", name);
        set_err_stage(ppErr, "effect.fx", 0, 0, name, FXCODE_PARSER, "parser", "shader function not found");
        FXCLEAN(fx, hlsl);
        FAIL_RET(E_FAIL, 7);
        return;
    }

    /* Compile the whole neutralised translation unit: the function's global
     * context (arrays, static const, structs, samplers) stays visible. */
    uint32_t *pcode = (uint32_t *)hle_alloc(4), *pct = (uint32_t *)hle_alloc(4);
    uint32_t *perr = (uint32_t *)hle_alloc(4);
    if (!pcode || !pct || !perr) {
        if (pcode) hle_free(pcode);
        if (pct) hle_free(pct);
        if (perr) hle_free(perr);
        set_err_stage(ppErr, "effect.fx", 0, 0, NULL, FXCODE_SERIAL, "serialise", "out of memory");
        FXCLEAN(fx, hlsl);
        FAIL_RET(E_FAIL, 7);
        return;
    }
    *pcode = *pct = *perr = 0;
    uint32_t rc = hle_d3d9fx_compile_source(hlsl, strlen(hlsl), "effect.fx",
        c->defs, c->inc, name, profile, flags,
        hle_va(pcode), hle_va(perr), hle_va(pct));
    uint32_t code = *pcode, ct = *pct, errbuf = *perr;
    hle_free(pcode); hle_free(pct); hle_free(perr);
    FXCLEAN(fx, hlsl);

    if (rc != D3D_OK || !code || !ct) {
        fprintf(stderr, "[d3dx9] CompileShader: compile of %s/%s failed (0x%08X)\n",
                name, profile, rc);
        const char *errmsg = NULL;
        char *remapped = NULL;
        if (errbuf) {
            uint32_t gp = hle_resolve("ID3DXBuffer::GetBufferPointer");
            uint32_t ep = gp ? hle_call_guest(gp, 1, (uint32_t[]){ errbuf }) : 0;
            const char *raw = ep ? (const char *)hle_ptr(ep) : NULL;
            if (raw) remapped = fx_remap_message(raw);
            errmsg = remapped ? remapped : raw;
        }
        set_err_hlsl(ppErr, errmsg);
        free(remapped);
        if (errbuf) release_com(errbuf);
        release_com(code);
        release_com(ct);
        FAIL_RET(E_FAIL, 7);
        return;
    }
    /* On success no error message is expected; keep ppErrorMsgs zero. */
    if (errbuf) release_com(errbuf);
    if (ppCode) MEM32(ppCode) = code;
    if (ppCT) MEM32(ppCT) = ct;
    RET(D3D_OK, 7);
}
/* ID3DXEffectCompiler: public 61-slot layout; CompileEffect and CompileShader
 * are implemented here, the rest are the logged "not supported" slots of
 * d3dx9_fxvtbl.c. */
static const win32hle_shim s_compiler_impl[] = {
    { "QueryInterface", d3d_QueryInterface },
    { "AddRef", hle_com_AddRef },
    { "Release", cm_release },
    { "SetLiteral", cm_set_literal }, { "GetLiteral", cm_get_literal },
    { "CompileEffect", cm_compile_effect },
    { "CompileShader", cm_compile_shader },
    { 0, 0 }
};

static void s_D3DXCreateEffectCompiler(void) { /* (src, len, defines, include, flags, ppCompiler, ppErrors) */
    uint32_t src = A32(0), len = A32(1), defs = A32(2), inc = A32(3), flags = A32(4),
             pp = A32(5), err = A32(6);
    if (pp) MEM32(pp) = 0;
    if (fx_trace()) fprintf(stderr, "[d3dx9fx] D3DXCreateEffectCompiler(src=%u len=%u defs=%u inc=%u flags=0x%X ppCompiler=%u ppErr=%u)\n",
                            src, len, defs, inc, flags, pp, err);
    if (!src || !len) { set_err_stage(err, "effect.fx", 0, 0, NULL, FXCODE_PARSER, "parser", "empty effect source"); FAIL_RET(D3DERR_INVALIDCALL, 7); }
    fx_dump_source((const char *)hle_ptr(src), len, defs, inc, "effect.fx");
    if (!g_vt_compiler) g_vt_compiler = d3dx9_fx_vtable("ID3DXEffectCompiler", 1, s_compiler_impl);
    uint32_t o = hle_com_new(g_vt_compiler, 8u + sizeof(compiler_t));
    COMP(o)->src = src; COMP(o)->len = len;
    COMP(o)->defs = defs; COMP(o)->inc = inc; COMP(o)->flags = flags;
    if (pp) MEM32(pp) = o;
    if (fx_trace()) fprintf(stderr, "[d3dx9fx] D3DXCreateEffectCompiler -> D3D_OK compiler=0x%X\n", o);
    RET(D3D_OK, 7);
}

const win32hle_shim win32hle_d3dx9_fxsource[] = {
    { "D3DXCreateEffect",        s_D3DXCreateEffect },
    { "D3DXCreateEffectEx",      s_D3DXCreateEffectEx },
    { "D3DXCreateEffectFromFileA", s_D3DXCreateEffectFromFileA },
    { "D3DXCreateEffectCompiler", s_D3DXCreateEffectCompiler },
    { 0, 0 }
};
