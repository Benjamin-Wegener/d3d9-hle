/* Replication of the documented D3DX effect-compiler call chain that a real
 * title runs before it reads the returned buffer itself:
 *   D3DXCreateEffectCompiler -> ID3DXEffectCompiler::CompileEffect ->
 *   ID3DXBuffer::GetBufferPointer / GetBufferSize -> read the fx_2_0 container.
 * It checks the HLE-side return values and the COM vtable slot order (the
 * typical causes of a "text bytes as pointer" SIGBUS): a wrong slot would call
 * the wrong function, and a source-text buffer would start with ASCII. */
#define RECOMP_GENERATED_CODE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)

static const char *FX =
    "float4 Tint;\n"
    "float4 VS(float4 pos : POSITION) : POSITION { return pos; }\n"
    "float4 PS() : COLOR { return float4(0.0f, 1.0f, 0.0f, 1.0f); }\n"
    "technique T { pass P { ZEnable = true; VertexShader = compile vs_2_0 VS(); PixelShader = compile ps_2_0 PS(); } }\n";

/* ID3DXEffectCompiler (61 slots): CompileEffect at 59. ID3DXBuffer: Release=2,
 * GetBufferPointer=3, GetBufferSize=4 (public d3dx9effect.h). */
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    extern const win32hle_shim win32hle_d3dx9_fxsource[];
    win32hle_register(win32hle_d3dx9_fxsource);

    uint32_t srclen = (uint32_t)strlen(FX);
    void *src = hle_alloc(srclen + 1);
    memcpy(src, FX, srclen + 1);
    uint32_t *pErr = (uint32_t *)hle_alloc(4);

    uint32_t *pComp = (uint32_t *)hle_alloc(4); *pComp = 0;
    uint32_t hr = call("D3DXCreateEffectCompiler", 7,
        (uint32_t[]){ A(src), srclen, 0, 0, 0, A(pComp), A(pErr) });
    ok("D3DXCreateEffectCompiler == D3D_OK", hr == D3D_OK && *pComp != 0);
    uint32_t comp = *pComp, vt = MEM32(comp);
    ok("ID3DXEffectCompiler slot 59 (CompileEffect) is bound", MEM32(vt + 4u * 59u) != 0);

    uint32_t *pBuf = (uint32_t *)hle_alloc(4); *pBuf = 0;
    uint32_t chr = hle_call_guest(MEM32(vt + 4u * 59u), 4, (uint32_t[]){ comp, 0, A(pBuf), A(pErr) });
    ok("CompileEffect == D3D_OK", chr == D3D_OK && *pBuf != 0);
    uint32_t buf = *pBuf, bvt = MEM32(buf);
    ok("ID3DXBuffer slot 3 (GetBufferPointer) is bound", MEM32(bvt + 4u * 3u) != 0);
    ok("ID3DXBuffer slot 4 (GetBufferSize) is bound", MEM32(bvt + 4u * 4u) != 0);

    uint32_t ptr = hle_call_guest(MEM32(bvt + 4u * 3u), 1, (uint32_t[]){ buf });
    uint32_t bsz = hle_call_guest(MEM32(bvt + 4u * 4u), 1, (uint32_t[]){ buf });
    const uint8_t *bp = (const uint8_t *)hle_ptr(ptr);
    uint32_t magic = (uint32_t)bp[0] | ((uint32_t)bp[1] << 8) | ((uint32_t)bp[2] << 16) | ((uint32_t)bp[3] << 24);
    ok("buffer starts with fx_2_0 magic 0xFEFF0901 (not text)", magic == 0xFEFF0901u);
    ok("first byte is not an ASCII letter (would be text-as-pointer)",
       !(bp[0] >= 'A' && bp[0] <= 'z'));
    ok("GetBufferSize matches a 4-byte-aligned container", bsz >= 24u && (bsz & 3u) == 0u);

    hle_call_guest(MEM32(bvt + 4u * 2u), 1, (uint32_t[]){ buf });  /* Release buffer */
    hle_call_guest(MEM32(vt + 4u * 2u), 1, (uint32_t[]){ comp });  /* Release compiler */

    printf(fails == 0 ? "test_d3d9_fx_absturz: OK\n" : "test_d3d9_fx_absturz: FAILED\n");
    return fails != 0;
}