// TEST: needs=vkd3d
/* Runtime FX error lines: an HLSL syntax error inside a file pulled in with
 * #include must be reported by D3DXCreateEffect through ppErrorMsgs with that
 * file's name and original line -- not the hard-coded "effect.fx" and not the
 * physical line of the preprocessed unit (vkd3d ignores #line). The same must
 * hold for ID3DXEffectCompiler::CompileEffect and for a long include name,
 * which used to corrupt the remapped message. No game content. */
#define RECOMP_GENERATED_CODE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)

/* The included body is broken on its second physical line, column 20. */
static const char *bad_body =
    "float4 bad(float2 uv) : COLOR {\n"
    "    return uv.xxxx + ;\n"
    "}\n";

static void write_include(const char *name) {
    FILE *f = fopen(name, "wb");
    if (f) { fputs(bad_body, f); fclose(f); }
}

/* Build an effect whose only technique compiles a valid entry point; the
 * broken function in the #include still makes the whole translation unit
 * fail to compile, so this is an HLSL-stage error, not a parser error. */
static void make_source(char *dst, size_t cap, const char *incname) {
    snprintf(dst, cap,
        "#include \"%s\"\n"
        "float4 PS() : COLOR { return 0; }\n"
        "technique T { pass P { PixelShader = compile ps_2_0 PS(); } }\n", incname);
}

/* D3DXCreateEffect, then copy ppErrorMsgs into a host buffer for inspection. */
static void create_effect(const char *src, uint32_t dev, char *out, size_t outsz) {
    uint32_t *psrc = (uint32_t *)hle_alloc(strlen(src) + 1);
    memcpy(hle_ptr(hle_va(psrc)), src, strlen(src) + 1);
    uint32_t *pp = (uint32_t *)hle_alloc(4), *perr = (uint32_t *)hle_alloc(4);
    *pp = *perr = 0;
    call("D3DXCreateEffect", 9,
         (uint32_t[]){ dev, hle_va(psrc), (uint32_t)strlen(src), 0, 0, 0, 0, A(pp), A(perr) });
    out[0] = 0;
    if (*perr) {
        const char *s = (const char *)hle_ptr(*perr);
        if (s) snprintf(out, outsz, "%s", s);
    }
}

/* ID3DXEffectCompiler::CompileEffect lives at vtable slot 59. */
static void compile_effect(const char *src, char *out, size_t outsz) {
    void *s = hle_alloc(strlen(src) + 1);
    memcpy(s, src, strlen(src) + 1);
    uint32_t *pc = (uint32_t *)hle_alloc(4), *perr = (uint32_t *)hle_alloc(4);
    *pc = *perr = 0;
    call("D3DXCreateEffectCompiler", 7,
         (uint32_t[]){ A(s), (uint32_t)strlen(src), 0, 0, 0, A(pc), A(perr) });
    out[0] = 0;
    if (*pc) {
        uint32_t *pbuf = (uint32_t *)hle_alloc(4), *pe = (uint32_t *)hle_alloc(4);
        *pbuf = *pe = 0;
        uint32_t vt = MEM32(*pc);
        hle_call_guest(MEM32(vt + 4u * 59u), 4, (uint32_t[]){ *pc, 0, A(pbuf), A(pe) });
        if (*pe) {
            const char *t = (const char *)hle_ptr(*pe);
            if (t) snprintf(out, outsz, "%s", t);
        }
    }
}

/* Require: a real diagnostic naming include's line 2 and column 20, in the
 * native "file(line,col): error Xnnnn" form; no raw effect.fx mapping left. */
static void check_named(const char *what, const char *err, const char *name) {
    char want[600];
    snprintf(want, sizeof want, "%s(2,20)", name);
    ok(what, strstr(err, want) && strstr(err, "error X5000") && !strstr(err, "effect.fx:"));
    if (!strstr(err, want)) printf("    err: %s\n", err);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    extern const win32hle_shim win32hle_d3dx9_fxsource[];
    win32hle_register(win32hle_d3dx9_fxsource);

    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *ppp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*ppp));
    memset(ppp, 0, sizeof(*ppp));
    ppp->BackBufferWidth = 32; ppp->BackBufferHeight = 32;
    ppp->BackBufferFormat = D3DFMT_A8R8G8B8; ppp->BackBufferCount = 1; ppp->Windowed = 1;
    uint32_t *pDev = (uint32_t *)hle_alloc(4); *pDev = 0;
    uint32_t hrdev = call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING, A(ppp), A(pDev) });
    ok("CreateDevice", hrdev == D3D_OK && *pDev);

    char dir[] = "/tmp/d3d9fx-zeilen-XXXXXX";
    char *d = mkdtemp(dir);
    if (!d) { printf("  [FAIL] mkdtemp\n"); return 1; }
    chdir(d);

    char src[512], err[2048];

    /* Short include name: the original file/line must reach ppErrorMsgs. */
    const char *inc = "bad_hlsl.fxh";
    write_include(inc);
    make_source(src, sizeof src, inc);
    create_effect(src, *pDev, err, sizeof err);
    check_named("D3DXCreateEffect: #include file/line in ppErrors", err, inc);

    /* A long #line name used to overflow fx_remap_message and mangle the
     * message into "...fxh: [hlsl]" without a line; it must stay intact. */
    const char *longinc = "this_is_a_very_long_include_filename_with_bad_hlsl.fxh";
    write_include(longinc);
    make_source(src, sizeof src, longinc);
    create_effect(src, *pDev, err, sizeof err);
    check_named("D3DXCreateEffect: long #include name keeps file/line", err, longinc);

    /* Same mapping through the effect compiler's CompileEffect path. */
    make_source(src, sizeof src, inc);
    compile_effect(src, err, sizeof err);
    check_named("CompileEffect: #include file/line in ppErrors", err, inc);

    printf(fails == 0 ? "test_d3d9_fx_fehlerzeilen: OK\n" : "test_d3d9_fx_fehlerzeilen: FAILED\n");
    return fails != 0;
}
