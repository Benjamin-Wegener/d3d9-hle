/*
 * d3d9_shader_vkd3d.c - optional second shader path, selected at run time with
 * HLE_SHADER_BACKEND=vkd3d:
 *   D3D9 bytecode -> SPIR-V (libvkd3d-shader) -> MSL (SPIRV-Cross).
 * SPIRV-Cross's entry point is turned into a plain function and called from a
 * wrapper that has exactly the interface of d3d9_shader.c (entry names, stage
 * structs, buffer 1..5, textures, clip planes, fog), so the Metal backend, the
 * fixed-function vertex stage and the alpha-test patch work unchanged.
 * Only the public vkd3d-shader and SPIRV-Cross APIs are used.
 *
 * Built only with -DHLE_SHADER_SPIRV (needs both libraries' headers and a link
 * against SPIRV-Cross); otherwise this file is empty and the weak default in
 * d3d9_resources.c keeps the built-in translator.
 */
#ifdef HLE_SHADER_SPIRV
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <dlfcn.h>
#include <vkd3d_shader.h>
#include <spirv_cross_c.h>
#include "d3d9_shader.h"

typedef int (*pfn_compile)(const struct vkd3d_shader_compile_info *, struct vkd3d_shader_code *, char **);
typedef int (*pfn_scan)(const struct vkd3d_shader_compile_info *, char **);
typedef void (*pfn_free_code)(struct vkd3d_shader_code *);
typedef void (*pfn_free_msg)(char *);
typedef void (*pfn_free_sig)(struct vkd3d_shader_scan_signature_info *);
static struct { int state; pfn_compile compile; pfn_scan scan; pfn_free_code free_code;
                pfn_free_msg free_msg; pfn_free_sig free_sig; } vk;

static int vk_load(void) {
    if (!vk.state) {
        const char *p = getenv("HLE_VKD3D_SHADER");
        void *h = dlopen(p && *p ? p : "libvkd3d-shader.1.dylib", RTLD_NOW | RTLD_LOCAL);
        if (h) {
            vk.compile = (pfn_compile)dlsym(h, "vkd3d_shader_compile");
            vk.scan = (pfn_scan)dlsym(h, "vkd3d_shader_scan");
            vk.free_code = (pfn_free_code)dlsym(h, "vkd3d_shader_free_shader_code");
            vk.free_msg = (pfn_free_msg)dlsym(h, "vkd3d_shader_free_messages");
            vk.free_sig = (pfn_free_sig)dlsym(h, "vkd3d_shader_free_scan_signature_info");
        }
        vk.state = vk.compile && vk.scan && vk.free_code && vk.free_msg && vk.free_sig ? 1 : -1;
    }
    return vk.state > 0;
}

typedef struct { char *p; size_t cap, len; int over; } out_t;
static void put(out_t *o, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(o->p + o->len, o->cap - o->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= o->cap - o->len) { o->over = 1; return; }
    o->len += (size_t)n;
}

/* One member of a SPIRV-Cross stage struct. */
typedef struct { char type[24], name[48], attr[48]; } member_t;
static int parse_struct(const char *msl, const char *head, member_t *m, int max) {
    const char *p = strstr(msl, head);
    if (!p || !(p = strchr(p, '{'))) return 0;
    int n = 0;
    for (p = strchr(p, '\n'); p && n < max; p = strchr(p + 1, '\n')) {
        const char *l = p + 1;
        while (*l == ' ') l++;
        if (*l == '}') break;
        member_t *e = &m[n];
        e->attr[0] = 0;
        if (sscanf(l, "%23s %47[A-Za-z0-9_] [[%47[^]]", e->type, e->name, e->attr) >= 2) n++;
    }
    return n;
}

/* The HLE varying that carries a D3D9 semantic. */
static void varying_name(const struct vkd3d_shader_signature *sig, unsigned loc, char *out, size_t n) {
    for (unsigned i = 0; i < sig->element_count; i++) {
        const struct vkd3d_shader_signature_element *e = &sig->elements[i];
        if (e->register_index != loc) continue;
        if (!strcasecmp(e->semantic_name, "COLOR") && e->semantic_index < 2) snprintf(out, n, "color%u", e->semantic_index);
        else if (!strcasecmp(e->semantic_name, "TEXCOORD") && e->semantic_index < 8) snprintf(out, n, "uv%u", e->semantic_index);
        else if (!strcasecmp(e->semantic_name, "FOG")) snprintf(out, n, "fogc");
        else snprintf(out, n, "v%u", loc & 15);
        return;
    }
    snprintf(out, n, "v%u", loc & 15);
}

static unsigned d3d_usage(const char *s) {
    static const char *names[] = { "POSITION", "BLENDWEIGHT", "BLENDINDICES", "NORMAL", "PSIZE", "TEXCOORD",
        "TANGENT", "BINORMAL", "TESSFACTOR", "POSITIONT", "COLOR", "FOG", "DEPTH", "SAMPLE" };
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcasecmp(s, names[i])) return i;
    return 0;
}

static int width_of(const char *type) {
    char c = type[strlen(type) - 1];
    return c >= '2' && c <= '4' ? c - '0' : 1;
}
static const char *swz_of(int w) { return w == 1 ? ".x" : w == 2 ? ".xy" : w == 3 ? ".xyz" : ""; }

/* Metal's sample(..., bias()) does not select another mip level for a flat
 * coordinate.  The built-in path computes the D3D9 implicit LOD explicitly;
 * do the same here when SPIRV-Cross emitted a bias on a 2D texture.  Non-2D
 * textures keep bias() (same rule as d3d9_shader.c). */
static void put_bias_line(out_t *o, const char *line, size_t len, const char *params) {
    char buf[4096];
    if (len >= sizeof buf) { put(o, "%.*s\n", (int)len, line); return; }
    memcpy(buf, line, len); buf[len] = 0;
    char *pos = buf;
    for (;;) {
        char *sp = strstr(pos, ".sample(");
        if (!sp) break;
        char *args = sp + 8;
        int depth = 1;
        char *q = args;
        for (; *q && depth; q++) if (*q == '(') depth++; else if (*q == ')') depth--;
        if (depth) break;
        char *close = q - 1;
        /* find the third top-level argument: bias(expr) */
        char *bias = NULL; int d = 0; char *firstcomma = NULL, *secondcomma = NULL;
        for (char *c = args; c < close; c++) {
            if (*c == '(') d++;
            else if (*c == ')') d--;
            else if (*c == ',' && d == 0) {
                if (!firstcomma) firstcomma = c;
                else { secondcomma = c; bias = c + 1; break; }
            }
        }
        while (bias && *bias == ' ') bias++;
        if (!bias || strncmp(bias, "bias(", 5)) { pos = q; continue; }
        char *be = bias + 5;
        int bd = 1; char *r = be;
        for (; *r && bd; r++) if (*r == '(') bd++; else if (*r == ')') bd--;
        if (bd) { pos = q; continue; }
        char *cend = r - 1;
        /* texture expression immediately before .sample( */
        char *tex = sp;
        while (tex > buf && tex[-1] == ' ') tex--;
        char *te = tex;
        while (te > buf && (te[-1] == '_' || te[-1] == '0' ||
                            (te[-1] >= 'a' && te[-1] <= 'z') ||
                            (te[-1] >= 'A' && te[-1] <= 'Z'))) te--;
        char tn[128];
        size_t tlen = (size_t)(tex - te);
        if (!tlen || tlen >= sizeof tn) { pos = q; continue; }
        memcpy(tn, te, tlen); tn[tlen] = 0;
        char needle[160];
        snprintf(needle, sizeof needle, "texture2d<float> %s", tn);
        if (!strstr(params, needle)) { pos = q; continue; }
        char *coord = firstcomma ? firstcomma + 1 : args;
        while (*coord == ' ') coord++;
        size_t clen = secondcomma ? (size_t)(secondcomma - coord) : 0;
        while (clen && coord[clen - 1] == ' ') clen--;
        size_t blen = (size_t)(cend - be);
        char rep[3072];
        size_t rl = (size_t)snprintf(rep, sizeof rep,
            ".sample(%.*slevel(max(d3d9_bias_lod_2d(%s, %.*s, %.*s), 0.0)))",
            (int)(bias - args), args,
            tn, (int)clen, coord, (int)blen, be);
        if (rl >= sizeof rep) { pos = q; continue; }
        put(o, "%.*s%.*s%.*s\n", (int)(sp - buf), buf, (int)rl, rep,
            (int)strlen(q), q);   /* keep the trailing ';' etc. */
        return;
    }
    put(o, "%.*s\n", (int)len, line);
}

/* SPIRV-Cross describes the i# and b# constant files as arrays of float4 /
 * bool4 inside a generated struct, while the HLE uploads int4 / uint4 at
 * buffer 2 / 3.  Reinterpreting the bytes would turn an integer 1 into a
 * denormal float - a wrong result.  Find the generated struct's array member
 * so build_msl() can construct a thread-local copy with numeric conversions. */
/* Replace every occurrence of a generated address-space qualifier so a
 * converted constant file can be passed as a thread local instead. */
static void replace_all(char *s, size_t cap, const char *needle, const char *repl) {
    size_t n = strlen(needle), r = strlen(repl);
    if (!n || n == r) return;
    for (char *p = s; (p = strstr(p, needle)); ) {
        size_t used = strlen(s), tail = used - (size_t)(p - s) - n;
        if (used - n + r >= cap) return;
        memmove(p + r, p + n, tail + 1);
        memcpy(p, repl, r);
        p += r;
    }
}

static int cb_struct_member(const char *cross, const char *type,
                            char *member, size_t mem_max, char *mtype, size_t type_max,
                            unsigned *count) {
    char head[128];
    snprintf(head, sizeof head, "struct %s\n", type);
    const char *p = strstr(cross, head);
    if (!p) return -1;
    const char *b = strchr(p, '{');
    if (!b) return -1;
    for (const char *l = strchr(b, '\n'); l; l = strchr(l + 1, '\n')) {
        const char *s = l + 1;
        while (*s == ' ') s++;
        if (*s == '}') break;
        char decl[256];
        size_t n = 0;
        while (s[n] && s[n] != ';' && n + 1 < sizeof decl) { decl[n] = s[n]; n++; }
        decl[n] = 0;
        char *br = strchr(decl, '[');
        if (!br) continue;
        char *end = strchr(br + 1, ']');
        if (!end) continue;
        *br = 0;
        char name[128];
        if (sscanf(decl, "%63s %127s", mtype, name) != 2) continue;
        snprintf(member, mem_max, "%s", name);
        *count = (unsigned)strtoul(br + 1, NULL, 10);
        return 0;
    }
    return -1;
}

static int build_msl(char *cross, const struct vkd3d_shader_scan_signature_info *sig, int ps, unsigned major,
                     out_t *o, char *err, size_t errmax) {
    /* split SPIRV-Cross output at its entry point */
    const char *kw = ps ? "\nfragment " : "\nvertex ";
    char *entry = strstr(cross, kw);
    char *open = entry ? strchr(entry, '(') : NULL;
    char *brace = open ? strstr(open, ")\n{") : NULL;
    if (!brace) { snprintf(err, errmax, "no entry point in SPIRV-Cross output"); return -1; }
    member_t in[40], out[40];
    int nin = parse_struct(cross, "struct main0_in\n", in, 40);
    int nout = parse_struct(cross, "struct main0_out\n", out, 40);

    put(o, "// Translated from D3D9 %s (vkd3d-shader + SPIRV-Cross)\n", ps ? "ps" : "vs");
    if (!ps) {
        for (unsigned i = 0; i < sig->input.element_count; i++) {
            const struct vkd3d_shader_signature_element *e = &sig->input.elements[i];
            if (e->register_index < 16)
                put(o, "// D3D9_VS_INPUT %u %u %u\n", e->register_index, d3d_usage(e->semantic_name), e->semantic_index);
        }
    }
    put(o, "%.*s\n", (int)(entry - cross), cross);
    put(o, "static float d3d9_bias_lod_2d(texture2d<float> t, float2 uv, float bias) {\n"
           "    float2 dx = dfdx(uv), dy = dfdy(uv);\n"
           "    float2 dim = float2(float(t.get_width()), float(t.get_height()));\n"
           "    float d = max(max(abs(dx.x), abs(dy.x)) * dim.x,\n"
           "                  max(abs(dx.y), abs(dy.y)) * dim.y);\n"
           "    return max(log2(max(d, 1e-20f)), 0.0f) + bias;\n"
           "}\n\n");

    /* the entry becomes a plain function: strip its [[...]] attributes */
    char params[4096];
    size_t pl = (size_t)(brace - open - 1);
    if (pl >= sizeof params) { snprintf(err, errmax, "parameter list too long"); return -1; }
    memcpy(params, open + 1, pl); params[pl] = 0;
    char clean[4096]; size_t cl = 0;
    for (const char *s = params; *s; ) {
        if (s[0] == '[' && s[1] == '[') { const char *e = strstr(s, "]]"); if (e) { s = e + 2; continue; } }
        clean[cl++] = *s++;
    }
    clean[cl] = 0;
    /* The generated i#/b# constant structs cannot be read directly from the
     * HLE's int4/uint4 buffers.  build_msl() passes converted thread locals
     * instead, so make the inner function take them by thread reference. */
    char special[2][64] = { { 0 }, { 0 } };
    {
        char pcopy[4096];
        snprintf(pcopy, sizeof pcopy, "%s", params);
        char *save2 = NULL;
        for (char *tok = strtok_r(pcopy, ",", &save2); tok; tok = strtok_r(NULL, ",", &save2)) {
            while (*tok == ' ') tok++;
            char *attr = strstr(tok, "[[buffer(");
            unsigned slot = 0;
            if (!attr || sscanf(attr, "[[buffer(%u)", &slot) != 1 || (slot != 2 && slot != 3)) continue;
            char type[64] = "";
            sscanf(tok, "constant %63[A-Za-z0-9_]", type);
            if (*type) snprintf(special[slot - 2], sizeof special[0], "%s", type);
        }
    }
    for (unsigned i = 0; i < 2; i++) {
        if (!special[i][0]) continue;
        char needle[160], repl[160];
        snprintf(needle, sizeof needle, "constant %s&", special[i]);
        snprintf(repl, sizeof repl, "thread const %s&", special[i]);
        replace_all(clean, sizeof clean, needle, repl);
    }
    put(o, "\nstatic main0_out d3d9_inner(%s)\n", clean);
    /* SPIRV-Cross leaves registers uninitialised; a component a shader never
     * wrote would then differ from draw to draw. Zero them. */
    for (const char *l = brace + 2; *l; ) {
        const char *nl = strchr(l, '\n');
        size_t len = nl ? (size_t)(nl - l) : strlen(l);
        const char *s = l;
        while (s < l + len && *s == ' ') s++;
        int bare = !strncmp(s, "float4 ", 7) && len && l[len - 1] == ';' &&
                   !memchr(s, '=', len - (size_t)(s - l)) && !memchr(s, '(', len - (size_t)(s - l));
        if (bare) put(o, "%.*s = {};\n", (int)len - 1, l);
        else put_bias_line(o, l, len, params);
        l = nl ? nl + 1 : l + len;
    }

    put(o, "struct D3D9Clip { uint4 mask; float4 planes[6]; };\n"
           "struct D3D9Fog { float4x4 mvp; float4 color; float start; float end; float density; float pad; };\n");
    if (ps) {
        put(o, "struct PS_IN {\n    float4 pos [[position]];\n    bool front_face [[front_facing]];\n"
               "    float4 color0 [[user(color0)]];\n    float4 color1 [[user(color1)]];\n");
        for (int i = 0; i < 8; i++) put(o, "    float4 uv%d [[user(uv%d)]];\n", i, i);
        for (int i = 0; i < 16; i++) put(o, "    float4 v%d [[user(v%d)]];\n", i, i);
        put(o, "};\nstruct PS_OUT { float4 color0 [[color(0)]]; };\nstruct D3D9PSREGS { float4 oC[4]; };\n"
               "static PS_OUT d3d9_pack(thread D3D9PSREGS &s) { PS_OUT o; o.color0 = s.oC[0]; return o; }\n");
    } else {
        put(o, "struct VS_IN {\n");
        for (int i = 0; i < 16; i++) put(o, "    float4 v%d [[attribute(%d)]];\n", i, i);
        put(o, "};\nstruct VS_OUT {\n    float4 pos [[position]];\n"
               "    float4 color0 [[user(color0)]];\n    float4 color1 [[user(color1)]];\n");
        for (int i = 0; i < 8; i++) put(o, "    float4 uv%d [[user(uv%d)]];\n", i, i);
        for (int i = 0; i < 16; i++) put(o, "    float4 v%d [[user(v%d)]];\n", i, i);
        put(o, "    float clip_distance [[clip_distance]] [6];\n};\n");
    }
    put(o, "%s %s_main(%s_IN in [[stage_in]],\n"
           "          constant float4 *c [[buffer(1)]], constant int4 *ci [[buffer(2)]],\n"
           "          constant uint4 *cb [[buffer(3)]], constant D3D9Clip& clip [[buffer(4)]],\n"
           "          constant D3D9Fog& fog [[buffer(5)]]",
        ps ? "fragment PS_OUT" : "vertex VS_OUT", ps ? "ps" : "vs", ps ? "PS" : "VS");

    /* classify the inner parameters; textures keep their SPIRV-Cross attributes */
    char args[2048] = ""; size_t al = 0;
    char conv[2048] = ""; size_t vl = 0;
    char *save = NULL;
    for (char *tok = strtok_r(params, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        while (*tok == ' ') tok++;
        char a[200] = "";
        char *attr = strstr(tok, "[[");
        unsigned slot = 0;
        if (strstr(tok, "main0_in ")) snprintf(a, sizeof a, "x");
        else if (attr && sscanf(attr, "[[buffer(%u)", &slot) == 1) {
            char type[64] = "";
            sscanf(tok, "constant %63[A-Za-z0-9_]", type);
            if (slot == 2 || slot == 3) {
                /* i#/b# arrive as int4/uint4; SPIRV-Cross reads a float4
                 * struct.  Convert numerically instead of reinterpreting the
                 * bits, which would turn int 1 into a denormal float. */
                char member[64] = "", mtype[64] = "";
                unsigned count = 0;
                if (cb_struct_member(cross, type, member, sizeof member,
                                     mtype, sizeof mtype, &count) != 0 || !count) {
                    snprintf(err, errmax, "cannot map %s constant struct", type);
                    return -1;
                }
                snprintf(a, sizeof a, "cvt%u", slot);
                vl += (size_t)snprintf(conv + vl, sizeof conv - vl,
                    "    thread %s %s = {};\n"
                    "    for (uint i_ = 0u; i_ < %u; ++i_) %s.%s[i_] = float4(%s[i_]);\n",
                    type, a, count, a, member, slot == 2 ? "ci" : "cb");
                if (vl >= sizeof conv) { snprintf(err, errmax, "too many constant files"); return -1; }
            } else snprintf(a, sizeof a, "*reinterpret_cast<constant %s*>(c)", type);
        } else if (attr && (!strncmp(attr, "[[texture", 9) || !strncmp(attr, "[[sampler", 9))) {
            char decl[200];
            snprintf(decl, sizeof decl, "%s", tok);
            char *end = strstr(decl, " [[");
            if (!end) { snprintf(err, errmax, "unexpected resource parameter"); return -1; }
            *end = 0;
            char *name = strrchr(decl, ' ');
            if (!name) { snprintf(err, errmax, "unexpected resource parameter"); return -1; }
            put(o, ",\n          %s", tok);
            snprintf(a, sizeof a, "%s", name + 1);
        } else if (attr && !strncmp(attr, "[[position]]", 12)) snprintf(a, sizeof a, "in.pos");
        else if (attr && !strncmp(attr, "[[front_facing]]", 16)) snprintf(a, sizeof a, "in.front_face");
        else { snprintf(err, errmax, "unsupported shader parameter: %.80s", tok); return -1; }
        al += (size_t)snprintf(args + al, sizeof args - al, "%s%s", al ? ", " : "", a);
        if (al >= sizeof args) { snprintf(err, errmax, "too many parameters"); return -1; }
    }
    put(o, ") {\n%s%s    (void)in; (void)c; (void)ci; (void)cb; (void)%s;\n",
        nin ? "    main0_in x = {};\n" : "", conv, ps ? "clip" : "fog");
    for (int i = 0; i < nin; i++) {
        unsigned loc;
        if (!ps) {
            if (sscanf(in[i].attr, "attribute(%u)", &loc) == 1 && loc < 16)
                put(o, "    x.%s = %s(in.v%u%s);\n", in[i].name, in[i].type, loc, swz_of(width_of(in[i].type)));
        } else if (sscanf(in[i].attr, "user(locn%u", &loc) == 1) {
            char v[16];
            varying_name(&sig->input, loc, v, sizeof v);
            if (!strcmp(v, "fogc")) put(o, "    x.%s = %s(0.0);\n", in[i].name, in[i].type);
            else put(o, "    x.%s = %s(in.%s%s);\n", in[i].name, in[i].type, v, swz_of(width_of(in[i].type)));
        }
    }
    put(o, "    main0_out y = d3d9_inner(%s);\n", args);

    if (ps) {
        put(o, "    D3D9PSREGS s = {};\n");
        for (int i = 0; i < nout; i++) {
            unsigned idx;
            if (sscanf(out[i].attr, "color(%u)", &idx) == 1 && idx < 4)
                put(o, "    s.oC[%u].%.*s = y.%s;\n", idx, width_of(out[i].type), "xyzw", out[i].name);
        }
        put(o, "    if (fog.end > fog.start) {\n"
               "        float f = clamp((fog.end - fog.pad) / max(fog.end - fog.start, 1e-6f), 0.0f, 1.0f);\n"
               "        s.oC[0] = float4(mix(fog.color.rgb, s.oC[0].rgb, f), s.oC[0].a);\n"
               "    } else if (fog.density > 0.0f) {\n"
               "        float f = clamp(exp(-fog.density * fog.pad), 0.0f, 1.0f);\n"
               "        s.oC[0] = float4(mix(fog.color.rgb, s.oC[0].rgb, f), s.oC[0].a);\n"
               "    }\n"
               "    return d3d9_pack(s);\n}\n");
    } else {
        put(o, "    VS_OUT o = {};\n    o.pos = y.gl_Position;\n");
        for (int i = 0; i < nout; i++) {
            unsigned loc;
            if (sscanf(out[i].attr, "user(locn%u", &loc) != 1) continue;
            char v[16], val[96];
            varying_name(&sig->output, loc, v, sizeof v);
            if (!strcmp(v, "fogc")) continue;
            int w = width_of(out[i].type);
            snprintf(val, sizeof val, w == 4 ? "y.%s" : w == 3 ? "float4(y.%s, 1.0)" : w == 2 ? "float4(y.%s, 0.0, 1.0)"
                     : "float4(y.%s, 0.0, 0.0, 1.0)", out[i].name);
            put(o, "    o.%s = %s;\n", v, val);
            /* a ps_3_0 input with a TEXCOORD semantic reads uv#, and below
             * vs_3_0 a pixel shader may address oT# as v# */
            if (major < 3 && !strncmp(v, "uv", 2)) put(o, "    o.v%s = o.%s;\n", v + 2, v);
        }
        put(o, "    for (uint i = 0u; i < 6u; ++i)\n"
               "        o.clip_distance[i] = ((clip.mask.x & (1u << i)) != 0u) ? dot(clip.planes[i], o.pos) : 1.0f;\n"
               "    return o;\n}\n");
    }
    if (o->over) { snprintf(err, errmax, "output buffer too small"); return -1; }
    return 0;
}

/* vkd3d-shader 2.1 aborts the whole process on texldd from D3D9 bytecode
 * (assertion in spirv_compiler_find_resource) and rejects a small set of other
 * D3D9 opcodes that the built-in translator handles.  Such shaders go through
 * the built-in translator *inside* this wrapper, so callers see one translator
 * with a defined result instead of either a crash or a silent backend switch.
 * Opcode numbers are the public D3DSHADER_INSTRUCTION_OPCODE_TYPE values. */
static const char *known_unsupported(const uint32_t *t, uint32_t n) {
    for (uint32_t i = 1; i < n; ) {
        uint32_t op = t[i] & 0xFFFFu;
        if (op == 0xFFFFu) break;
        if (op == 0xFFFEu) { i += 1 + ((t[i] >> 16) & 0x7FFFu); continue; }
        switch (op) {
            case 0x11u: return "dst";
            case 0x21u: return "crs";
            case 0x44u: return "texbeml";
            case 0x4Eu: return "expp";
            case 0x5Du: return "texldd";
            default: break;
        }
        i += 1 + ((t[i] >> 24) & 0xFu);
    }
    return NULL;
}

/* A cached ps_3_0 shader with CTAB metadata declares an input register 9 for
 * which this vkd3d version cannot resolve the signature (E9022, type 0x1,
 * index 9).  Restrict the fallback to that documented combination: a shader
 * without a CTAB and with a missing dcl is invalid bytecode and must stay an
 * error instead of being silently accepted. */
static int has_ctab(const uint32_t *t, uint32_t n) {
    for (uint32_t i = 0; i + 1 < n; i++) {
        if ((t[i] & 0xFFFFu) != 0xFFFEu) continue;
        uint32_t len = (t[i] >> 16) & 0x7FFFu;
        for (uint32_t k = i + 1; k < n && k <= i + len; k++) {
            char tag[4];
            memcpy(tag, &t[k], sizeof tag);
            if (!memcmp(tag, "CTAB", 4)) return 1;
        }
    }
    return 0;
}

static int builtin_fallback(const char *cause, const uint32_t *t, uint32_t n, int ps,
                            char *msl, size_t msl_max, char *err, size_t err_max) {
    int rc = d3d9_translate_shader_to_msl(t, n, ps, msl, msl_max, err, err_max);
    if (!rc && err && err_max)
        snprintf(err, err_max, "unsupported by vkd3d (%s); built-in translator", cause);
    return rc;
}

int d3d9_translate_shader_vkd3d(const uint32_t *tokens, uint32_t token_count, int ps,
                                char *out_msl, size_t out_max, char *err, size_t errmax) {
    char dummy[1];
    if (!err || !errmax) err = dummy, errmax = 1;
    err[0] = 0;
    if (!tokens || token_count < 2 || !out_msl || !out_max) return -1;
    const char *unsupported = known_unsupported(tokens, token_count);
    if (unsupported)
        return builtin_fallback(unsupported, tokens, token_count, ps, out_msl, out_max, err, errmax);
    if (!vk_load()) { snprintf(err, errmax, "libvkd3d-shader not available"); return -1; }

    struct vkd3d_shader_scan_signature_info sig = { VKD3D_SHADER_STRUCTURE_TYPE_SCAN_SIGNATURE_INFO };
    struct vkd3d_shader_compile_info ci = { VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO };
    ci.next = &sig;
    ci.source.code = tokens;
    ci.source.size = (size_t)token_count * 4;
    ci.source_type = VKD3D_SHADER_SOURCE_D3D_BYTECODE;
    ci.target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY;
    ci.log_level = VKD3D_SHADER_LOG_ERROR;
    char *msg = NULL;
    if (vk.scan(&ci, &msg) < 0) {
        snprintf(err, errmax, "vkd3d scan: %s", msg ? msg : "failed");
        if (msg) vk.free_msg(msg);
        if (has_ctab(tokens, token_count) && strstr(err, "index 9"))
            return builtin_fallback("v9", tokens, token_count, ps, out_msl, out_max, err, errmax);
        return -1;
    }
    if (msg) vk.free_msg(msg), msg = NULL;
    if (ps) {
        /* the Metal backend binds one colour attachment and no depth output;
         * dropping a write silently would be a false success */
        for (unsigned i = 0; i < sig.output.element_count; i++) {
            const struct vkd3d_shader_signature_element *e = &sig.output.elements[i];
            if (strcasecmp(e->semantic_name, "SV_Target") && strcasecmp(e->semantic_name, "COLOR")) {
                snprintf(err, errmax, "pixel shader output %s is not supported", e->semantic_name);
                vk.free_sig(&sig);
                return -1;
            }
            if (e->semantic_index) {
                snprintf(err, errmax, "colour output %u is not supported", e->semantic_index);
                vk.free_sig(&sig);
                return -1;
            }
        }
    }

    /* constants: float/int/bool files at buffer 1/2/3; sampler k at texture k */
    enum vkd3d_shader_visibility vis = ps ? VKD3D_SHADER_VISIBILITY_PIXEL : VKD3D_SHADER_VISIBILITY_VERTEX;
    struct vkd3d_shader_resource_binding cbv[3];
    struct vkd3d_shader_combined_resource_sampler smp[16];
    memset(cbv, 0, sizeof cbv);
    memset(smp, 0, sizeof smp);
    for (unsigned i = 0; i < 3; i++) {
        cbv[i].type = VKD3D_SHADER_DESCRIPTOR_TYPE_CBV;
        cbv[i].register_index = i;
        cbv[i].shader_visibility = vis;
        cbv[i].flags = VKD3D_SHADER_BINDING_FLAG_BUFFER;
        cbv[i].binding.binding = i + 1;
        cbv[i].binding.count = 1;
    }
    for (unsigned i = 0; i < 16; i++) {
        smp[i].resource_index = smp[i].sampler_index = i;
        smp[i].shader_visibility = vis;
        smp[i].flags = VKD3D_SHADER_BINDING_FLAG_IMAGE;
        smp[i].binding.set = 1;
        smp[i].binding.binding = i;
        smp[i].binding.count = 1;
    }
    struct vkd3d_shader_interface_info iface = { VKD3D_SHADER_STRUCTURE_TYPE_INTERFACE_INFO };
    iface.bindings = cbv;
    iface.binding_count = 3;
    iface.combined_samplers = smp;
    iface.combined_sampler_count = 16;
    ci.next = &iface;
    struct vkd3d_shader_code spv = { 0 };
    int rc = -1;
    if (vk.compile(&ci, &spv, &msg) < 0) {
        snprintf(err, errmax, "vkd3d: %s", msg ? msg : "failed");
        if (msg) vk.free_msg(msg);
        vk.free_sig(&sig);
        if (has_ctab(tokens, token_count) && strstr(err, "index 9"))
            return builtin_fallback("v9", tokens, token_count, ps, out_msl, out_max, err, errmax);
        return -1;
    }
    if (msg) vk.free_msg(msg);

    spvc_context sc = NULL;
    spvc_parsed_ir ir = NULL;
    spvc_compiler comp = NULL;
    spvc_compiler_options opt = NULL;
    const char *cross = NULL;
    if (spvc_context_create(&sc) == SPVC_SUCCESS &&
        spvc_context_parse_spirv(sc, (const SpvId *)spv.code, spv.size / 4, &ir) == SPVC_SUCCESS &&
        spvc_context_create_compiler(sc, SPVC_BACKEND_MSL, ir, SPVC_CAPTURE_MODE_TAKE_OWNERSHIP, &comp) == SPVC_SUCCESS &&
        spvc_compiler_create_compiler_options(comp, &opt) == SPVC_SUCCESS) {
        spvc_compiler_options_set_uint(opt, SPVC_COMPILER_OPTION_MSL_VERSION, SPVC_MAKE_MSL_VERSION(2, 3, 0));
        spvc_compiler_install_compiler_options(comp, opt);
        SpvExecutionModel stage = ps ? SpvExecutionModelFragment : SpvExecutionModelVertex;
        for (unsigned i = 0; i < 19; i++) {
            spvc_msl_resource_binding b;
            spvc_msl_resource_binding_init(&b);
            b.stage = stage;
            b.desc_set = i < 3 ? 0 : 1;
            b.binding = i < 3 ? i + 1 : i - 3;
            b.msl_buffer = i < 3 ? i + 1 : 0;
            b.msl_texture = b.msl_sampler = i < 3 ? 0 : i - 3;
            spvc_compiler_msl_add_resource_binding(comp, &b);
        }
        /* vkd3d declares run-time parameters as specialisation constants;
         * Metal cannot use such a function unspecialised, so keep the defaults */
        const spvc_specialization_constant *spec = NULL;
        size_t nspec = 0;
        if (spvc_compiler_get_specialization_constants(comp, &spec, &nspec) == SPVC_SUCCESS)
            for (size_t i = 0; i < nspec; i++)
                spvc_compiler_unset_decoration(comp, spec[i].id, SpvDecorationSpecId);
        if (spvc_compiler_compile(comp, &cross) != SPVC_SUCCESS) cross = NULL;
    }
    if (!cross) snprintf(err, errmax, "SPIRV-Cross: %s", sc ? spvc_context_get_last_error_string(sc) : "no context");
    else {
        char *copy = strdup(cross);
        out_t o = { out_msl, out_max, 0, 0 };
        if (copy) rc = build_msl(copy, &sig, ps, (tokens[0] >> 8) & 0xFF, &o, err, errmax);
        free(copy);
    }
    if (rc) out_msl[0] = 0;
    if (sc) spvc_context_destroy(sc);
    vk.free_code(&spv);
    vk.free_sig(&sig);
    return rc;
}
#else
typedef int d3d9_shader_vkd3d_not_built;
#endif
