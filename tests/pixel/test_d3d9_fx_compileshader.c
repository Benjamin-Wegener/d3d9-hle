/* TEST: needs=vkd3d
 * ID3DXEffectCompiler::CompileShader with a D3DXHANDLE (function name) must
 * really compile the named function through the HLSL path: D3D_OK with an
 * ID3DXBuffer whose first DWORD is the public D3D9 shader version token and a
 * non-NULL ID3DXConstantTable. An unknown function must be an honest failure
 * with a non-empty error buffer. Expected tokens follow the public vs_2_0 /
 * ps_2_0 bytecode version encoding, not the implementation's own output. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3dx9_effect_hle.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails;
static void ok(const char *what, int cond) {
    printf("  [%s] %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) fails++;
}
static uint32_t call(const char *name, int n, const uint32_t *a) {
    return hle_call_guest(hle_resolve(name), n, a);
}
#define A(p) hle_va(p)

static const char *FX =
    "float4 VS(float4 pos : POSITION) : POSITION { return pos; }\n"
    "float4 PS() : COLOR { return float4(0.0f, 1.0f, 0.0f, 1.0f); }\n"
    "technique T { pass P { VertexShader = compile vs_2_0 VS(); "
    "PixelShader = compile ps_2_0 PS(); } }\n";

/* Public 61-slot ID3DXEffectCompiler layout: CompileEffect=59, CompileShader=60.
 * ID3DXBuffer: Release=2, GetBufferPointer=3, GetBufferSize=4. */
static uint32_t compile_shader(uint32_t comp, uint32_t hfn, uint32_t target,
                               uint32_t *pCode, uint32_t *pErr, uint32_t *pCT) {
    *pCode = *pCT = 0;
    if (pErr) *pErr = 0;
    uint32_t vt = MEM32(comp);
    uint32_t args[7] = { comp, hfn, target, 0u, A(pCode), pErr ? A(pErr) : 0u, A(pCT) };
    return hle_call_guest(MEM32(vt + 4u * 60u), 7, args);
}
static uint32_t buf_size(uint32_t buf) {
    return buf ? hle_call_guest(MEM32(MEM32(buf) + 4u * 4u), 1, (uint32_t[]){ buf }) : 0u;
}
static uint32_t token(uint32_t buf) {
    if (!buf) return 0;
    uint32_t ptr = hle_call_guest(MEM32(MEM32(buf) + 4u * 3u), 1, (uint32_t[]){ buf });
    return ptr ? MEM32(ptr) : 0u;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9fx);

    uint32_t len = (uint32_t)strlen(FX);
    void *src = hle_alloc(len + 1);
    memcpy(src, FX, len + 1);
    uint32_t *pComp = (uint32_t *)hle_alloc(4);
    *pComp = 0;
    ok("D3DXCreateEffectCompiler", call("D3DXCreateEffectCompiler", 7,
        (uint32_t[]){ A(src), len, 0u, 0u, 0u, A(pComp), 0u }) == 0u && *pComp);
    if (!*pComp) return 1;
    uint32_t comp = *pComp;

    uint32_t hvs = hle_guest_strdup("VS");
    uint32_t hps = hle_guest_strdup("PS");
    uint32_t v20 = hle_guest_strdup("vs_2_0");
    uint32_t p20 = hle_guest_strdup("ps_2_0");
    uint32_t *pCode = (uint32_t *)hle_alloc(4), *pErr = (uint32_t *)hle_alloc(4);
    uint32_t *pCT = (uint32_t *)hle_alloc(4);

    uint32_t hr = compile_shader(comp, hvs, v20, pCode, pErr, pCT);
    ok("CompileShader(VS, vs_2_0) == D3D_OK", hr == 0u);
    ok("CompileShader returns a bytecode buffer", *pCode != 0u && buf_size(*pCode) >= 4u);
    ok("vs_2_0 version token is 0xFFFE0200", token(*pCode) == 0xFFFE0200u);
    if (token(*pCode) != 0xFFFE0200u) printf("    token 0x%08X\n", token(*pCode));
    ok("CompileShader returns a constant table", *pCT != 0u && MEM32(*pCT) != 0u);
    ok("no error message on success", *pErr == 0u);

    hr = compile_shader(comp, hps, p20, pCode, pErr, pCT);
    ok("CompileShader(PS, ps_2_0) == D3D_OK", hr == 0u);
    ok("ps_2_0 version token is 0xFFFF0200", token(*pCode) == 0xFFFF0200u);
    if (token(*pCode) != 0xFFFF0200u) printf("    token 0x%08X\n", token(*pCode));
    ok("PS constant table present", *pCT != 0u);

    /* Counter-case: unknown function handle must be an honest error. */
    uint32_t hbad = hle_guest_strdup("NoSuchFunction");
    hr = compile_shader(comp, hbad, v20, pCode, pErr, pCT);
    ok("unknown function -> E_FAIL", hr != 0u);
    ok("unknown function -> no code buffer", *pCode == 0u);
    ok("unknown function -> no constant table", *pCT == 0u);
    ok("unknown function -> non-empty error message",
       *pErr != 0u && strnlen((const char *)hle_ptr(*pErr), 64) > 0u);

    /* Counter-case 2: a function whose HLSL body does not compile must fail
     * through the compiler and report the diagnostic, never return an empty
     * bytecode object with D3D_OK. */
    static const char *BADFX = "float4 Bad() : COLOR { return undefined_symbol; }\n";
    uint32_t blen = (uint32_t)strlen(BADFX);
    void *bsrc = hle_alloc(blen + 1);
    memcpy(bsrc, BADFX, blen + 1);
    uint32_t *pBadComp = (uint32_t *)hle_alloc(4);
    *pBadComp = 0;
    ok("compiler for broken HLSL", call("D3DXCreateEffectCompiler", 7,
        (uint32_t[]){ A(bsrc), blen, 0u, 0u, 0u, A(pBadComp), 0u }) == 0u && *pBadComp);
    if (*pBadComp) {
        uint32_t hbadfn = hle_guest_strdup("Bad");
        hr = compile_shader(*pBadComp, hbadfn, p20, pCode, pErr, pCT);
        ok("broken HLSL -> E_FAIL", hr != 0u);
        ok("broken HLSL -> no code buffer", *pCode == 0u);
        ok("broken HLSL -> non-empty error message",
           *pErr != 0u && strnlen((const char *)hle_ptr(*pErr), 64) > 0u);
    }

    printf(fails == 0 ? "test_d3d9_fx_compileshader: OK\n"
                      : "test_d3d9_fx_compileshader: FAILED\n");
    return fails != 0;
}
