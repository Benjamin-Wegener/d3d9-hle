/* Error-diagnosis test: every CompileEffect / D3DXCreateEffect* failure must
 * report the exact cause in ppErrorMsgs as a native-like
 * "file(line,col): error Xnnnn: msg [stage, token '...']" string, and
 * D3DX9FXDUMP must write the source, the defines and every #include file to a
 * directory. Each case fails at a different stage (lexer/parser/HLSL/
 * serialise); the expected substrings are the public error contract, not the
 * implementation. */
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

static uint32_t comp_new(const void *src, uint32_t len, uint32_t defs, uint32_t inc, uint32_t *perr) {
    uint32_t *pc = (uint32_t *)hle_alloc(4); *pc = 0;
    void *s = hle_alloc(len + 1); memcpy(s, src, len + 1);
    call("D3DXCreateEffectCompiler", 7, (uint32_t[]){ A(s), len, defs, inc, 0, A(pc), A(perr) });
    return *pc;
}
/* CompileEffect at slot 59; returns HRESULT, *ppBuf and *ppErr set. */
static uint32_t compile(uint32_t comp, uint32_t *ppBuf, uint32_t *ppErr) {
    *ppBuf = 0; *ppErr = 0;
    uint32_t vt = MEM32(comp);
    return hle_call_guest(MEM32(vt + 4u * 59u), 4, (uint32_t[]){ comp, 0, A(ppBuf), A(ppErr) });
}
static const char *err_text(uint32_t ppErr) {
    static char buf[1024];
    buf[0] = 0;
    if (ppErr) { const char *s = (const char *)hle_ptr(ppErr); if (s) snprintf(buf, sizeof buf, "%s", s); }
    return buf;
}

/* Compile src; require hr != 0, no buffer, and the error text to contain all
 * the given concrete substrings (native code, stage, token, ...). */
static void run_case(const char *name, const char *src, const char *w1, const char *w2, const char *w3) {
    uint32_t *perr = (uint32_t *)hle_alloc(4);
    uint32_t comp = comp_new(src, (uint32_t)strlen(src), 0, 0, perr);
    uint32_t *pbuf = (uint32_t *)hle_alloc(4);
    uint32_t hr = compile(comp, pbuf, perr);
    const char *et = err_text(*perr);
    int good = hr != 0 && *pbuf == 0 && strstr(et, w1) && (!w2 || strstr(et, w2)) && (!w3 || strstr(et, w3));
    ok(name, good);
    if (!good) printf("    got err: %s\n    want substrings: '%s' '%s' '%s'\n", et, w1, w2 ? w2 : "", w3 ? w3 : "");
    if (comp) hle_call_guest(MEM32(MEM32(comp) + 8u), 1, (uint32_t[]){ comp });
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    extern const win32hle_shim win32hle_d3dx9_fxsource[];
    win32hle_register(win32hle_d3dx9_fxsource);

    /* Lexer: an unexpected character at line 1, column 1. */
    run_case("lexer error: file(line,col) + X-code + stage + token",
             "@ this is not fx\n",
             "effect.fx(1,1): error X5000", "lexer", "token '@'");

    /* Parser: a parameter whose name is missing, at a known line/column. */
    run_case("parser error: file(line,col) + X-code + stage + token",
             "float 4;\n",
             "effect.fx(1,7): error X5001", "parser", "token '4'");

    /* HLSL: valid FX structure, but the shader body does not compile. The
     * message must carry the hlsl stage and a real diagnostic (the native
     * compiler's "error Xnnnn" when vkd3d-shader is present, else a clear
     * "shader compile failed"), never a silent OK. */
    run_case("hlsl error: stage tagged, real diagnostic",
             "float4 PS() : COLOR { return ; }\ntechnique T { pass P { PixelShader = compile ps_2_0 PS(); } }\n",
             "[hlsl]", "error", NULL);

    /* Serialise: too many parameters for the fixed table (now 512, so use 600). */
    {
        static const char bad_bin[9] = { 0x01, 0x09, (char)0xFF, (char)0xFE, 0x01, 0x01, 0x01, 0x01, 0x00 };
        run_case("serialise error: X-code + stage",
                 bad_bin, "error X5003", "serialise", NULL);
    }

    /* D3DX9FXDUMP: source, defines and #include files land as separate files. */
    {
        char dir[] = "/tmp/fxdump-XXXXXX";
        char *d = mkdtemp(dir);
        setenv("D3DX9FXDUMP", d, 1);

        /* An include file the dump must pick up from the dump directory. */
        char ipath[600]; snprintf(ipath, sizeof ipath, "%s/common.fx", d);
        FILE *inf = fopen(ipath, "wb");
        if (inf) { fputs("// INCLUDED-COMMON\n", inf); fclose(inf); }

        /* A D3DXMACRO array { "FOO", "1", NULL }. */
        void *mname = hle_alloc(4), *mdef = hle_alloc(2);
        memcpy(mname, "FOO", 4); memcpy(mdef, "1", 2);
        uint32_t *mac = (uint32_t *)hle_alloc(16);
        mac[0] = A(mname); mac[1] = A(mdef); mac[2] = mac[3] = 0;
        uint32_t mva = A(mac);

        const char *src =
            "#include \"common.fx\"\n"
            "float4 PS() : COLOR { return 0; }\n"
            "technique T { pass P { PixelShader = compile ps_2_0 PS(); } }\n";
        uint32_t *perr = (uint32_t *)hle_alloc(4);
        uint32_t comp = comp_new(src, (uint32_t)strlen(src), mva, 0, perr);

        char path[600];
        snprintf(path, sizeof path, "%s/effect.fx", d);
        FILE *f = fopen(path, "rb");
        ok("D3DX9FXDUMP wrote effect.fx", f != NULL);
        if (f) { char tmp[1024]; size_t r = fread(tmp, 1, sizeof tmp - 1, f); tmp[r] = 0; fclose(f);
                ok("dump source contains the effect", strstr(tmp, "technique T") != NULL); }

        snprintf(path, sizeof path, "%s/defines.txt", d);
        f = fopen(path, "rb");
        ok("D3DX9FXDUMP wrote defines.txt", f != NULL);
        if (f) { char tmp[256]; size_t r = fread(tmp, 1, sizeof tmp - 1, f); tmp[r] = 0; fclose(f);
                ok("defines file has FOO=1", strstr(tmp, "FOO=1") != NULL); }

        snprintf(path, sizeof path, "%s/include_common.fx", d);
        f = fopen(path, "rb");
        ok("D3DX9FXDUMP wrote the #include file", f != NULL);
        if (f) { char tmp[256]; size_t r = fread(tmp, 1, sizeof tmp - 1, f); tmp[r] = 0; fclose(f);
                ok("include dump has the include body", strstr(tmp, "INCLUDED-COMMON") != NULL); }

        if (comp) hle_call_guest(MEM32(MEM32(comp) + 8u), 1, (uint32_t[]){ comp });
        unsetenv("D3DX9FXDUMP");
    }

    /* D3DX9FXDUMP must also fire from D3DXCreateEffect (not just the compiler). */
    {
        char dir[] = "/tmp/fxdump2-XXXXXX";
        char *d = mkdtemp(dir);
        setenv("D3DX9FXDUMP", d, 1);
        const char *src = "float4 PS() : COLOR { return 0; }\ntechnique T { pass P { PixelShader = compile ps_2_0 PS(); } }\n";
        uint32_t *psrc = (uint32_t *)hle_alloc(strlen(src) + 1);
        memcpy(hle_ptr(hle_va(psrc)), src, strlen(src) + 1);
        uint32_t *pp = (uint32_t *)hle_alloc(4), *perr = (uint32_t *)hle_alloc(4);
        call("D3DXCreateEffect", 9, (uint32_t[]){ 0, hle_va(psrc), (uint32_t)strlen(src), 0, 0, 0, 0, A(pp), A(perr) });
        char path[600]; snprintf(path, sizeof path, "%s/effect.fx", d);
        FILE *f = fopen(path, "rb");
        ok("D3DXCreateEffect also dumps the source", f != NULL);
        if (f) fclose(f);
        unsetenv("D3DX9FXDUMP");
    }

    printf(fails == 0 ? "test_d3d9_fx_fehlerdiagnose: OK\n" : "test_d3d9_fx_fehlerdiagnose: FAILED\n");
    return fails != 0;
}