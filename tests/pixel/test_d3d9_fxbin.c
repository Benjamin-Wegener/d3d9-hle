/* Binary FX (0xFEFF0901) -> ID3DXEffectCompiler::CompileEffect & D3DXCreateEffect -> real Metal pixel test. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"
#include "d3dx9_effect_hle.h"
#include "d3dx9_fxbin_hle.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails;
static void ok(const char *what, int cond) { printf("  [%s] %s\n", cond ? "PASS" : "FAIL", what); if (!cond) fails++; }
static uint32_t call(const char *name, int n, const uint32_t *a) { return hle_call_guest(hle_resolve(name), n, a); }
#define A(p) hle_va(p)

static void put32(uint8_t *b, uint32_t off, uint32_t v) {
    b[off] = (uint8_t)v; b[off + 1] = (uint8_t)(v >> 8);
    b[off + 2] = (uint8_t)(v >> 16); b[off + 3] = (uint8_t)(v >> 24);
}

/* Hand-built fx_2_0 binary effect with 1 param ("Tint"), 1 technique ("TechBin"),
 * 1 pass ("Pass0") containing D3DRS_ZENABLE=0, a vs_1_1 (mov oPos, v0) and a
 * ps_2_0 (def c0, 0,1,0,1; mov oC0, c0 -> solid green). */
static uint32_t build_fxbin_blob(uint32_t *size_out) {
    uint32_t va = hle_va(hle_alloc(4096));
    uint8_t *b = (uint8_t *)hle_ptr(va);
    memset(b, 0, 4096);

    /* CTAB layout starting at byte 8:
     *   0: "Tint\0"
     *   8: "TechBin\0"
     *  16: "Pass0\0"
     *  24: vs_1_1 [len, tokens...]
     *  64: ps_2_0 [len, tokens...]
     */
    uint8_t *ctab = b + 8;
    memcpy(ctab + 0, "Tint", 5);
    memcpy(ctab + 8, "TechBin", 8);
    memcpy(ctab + 16, "Pass0", 6);

    /* vs_1_1: dcl_position v0; mov oPos, v0; end */
    static const uint32_t vs_tok[] = {
        0xFFFE0101u,
        0x0200001Fu, 0x80000000u, 0x900F0000u, /* dcl_position v0 */
        0x02000001u, 0xC00F0000u, 0x90E40000u, /* mov oPos, v0 */
        0x0000FFFFu
    };
    put32(ctab, 24, (uint32_t)sizeof(vs_tok));
    memcpy(ctab + 28, vs_tok, sizeof(vs_tok));

    /* ps_2_0: def c0, 0.0, 1.0, 0.0, 1.0; mov oC0, c0; end */
    static const uint32_t ps_tok[] = {
        0xFFFF0200u,
        0x05000051u, 0xA00F0000u, 0x00000000u, 0x3F800000u, 0x00000000u, 0x3F800000u, /* def c0 = (0,1,0,1) */
        0x02000001u, 0x800F0800u, 0xA0E40000u, /* mov oC0, c0 */
        0x0000FFFFu
    };
    put32(ctab, 64, (uint32_t)sizeof(ps_tok));
    memcpy(ctab + 68, ps_tok, sizeof(ps_tok));

    uint32_t ctab_size = 128u;
    put32(b, 0, D3DXFX_TOKEN);
    put32(b, 4, ctab_size);

    uint32_t p = 8u + ctab_size;
    put32(b, p + 0, 1u); /* param_count */
    put32(b, p + 4, 1u); /* technique_count */
    put32(b, p + 8, 0u); /* object_count */
    put32(b, p + 12, 0u); /* group_count */
    p += 16;

    /* param 0: Tint */
    put32(b, p + 0, 0u); put32(b, p + 4, 0u); put32(b, p + 8, 0x2004u); put32(b, p + 12, 0u);
    p += 16;

    /* technique 0: TechBin, 0 annots, 1 pass */
    put32(b, p + 0, 8u); put32(b, p + 4, 0u); put32(b, p + 8, 1u);
    p += 12;

    /* pass 0: Pass0, 0 annots, 3 states */
    put32(b, p + 0, 16u); put32(b, p + 4, 0u); put32(b, p + 8, 3u);
    p += 12;

    /* state 0: D3DRS_ZENABLE (7) = 0 */
    put32(b, p + 0, 7u); put32(b, p + 4, 0u); put32(b, p + 8, 0u); put32(b, p + 12, 0u);
    p += 16;

    /* state 1: VertexShader (0x92) -> ctab + 24 */
    put32(b, p + 0, 0x92u); put32(b, p + 4, 1u); put32(b, p + 8, 0u); put32(b, p + 12, 24u);
    p += 16;

    /* state 2: PixelShader (0x93) -> ctab + 64 */
    put32(b, p + 0, 0x93u); put32(b, p + 4, 1u); put32(b, p + 8, 0u); put32(b, p + 12, 64u);
    p += 16;

    *size_out = p;
    return va;
}

/* A malformed container: CTAB only 4 bytes long and a shader offset far
 * outside it. All names live at CTAB offset 0, so the only thing that can
 * reject it is the bounds check on the state value. Before the fix, the
 * unsigned csize-8 subtraction wrapped and the parser read out of bounds. */
static uint32_t build_tiny_fxbin(uint32_t *size_out) {
    uint32_t va = hle_va(hle_alloc(128));
    uint32_t *w = (uint32_t *)hle_ptr(va);
    memset(w, 0, 128);
    w[0] = D3DXFX_TOKEN;
    w[1] = 4u;                 /* too small for a shader length + version */
    w[3] = 0u; w[4] = 1u; w[5] = 0u; w[6] = 0u;
    w[7] = 0u; w[8] = 0u; w[9] = 1u;                /* one technique, one pass */
    w[10] = 0u; w[11] = 0u; w[12] = 1u;             /* one state */
    w[13] = 0x92u; w[14] = 1u; w[15] = 0u;
    w[16] = 0xFFFFFF00u;                            /* bogus CTAB byte offset */
    *size_out = 17u * 4u;
    return va;
}

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    win32hle_register(win32hle_d3d9fx);
    extern const win32hle_shim win32hle_d3dx9_fxsource[];
    win32hle_register(win32hle_d3dx9_fxsource);

    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = 32; pp->BackBufferHeight = 32;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    uint32_t *pDev = (uint32_t *)hle_alloc(4);
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING,
                      A(pp), A(pDev) }) == D3D_OK && *pDev);
    uint32_t dev = *pDev;

    /* Fullscreen quad (16 float4 per vertex). */
    const float pos[6][2] = { { -1,1 }, { 1,1 }, { -1,-1 }, { -1,-1 }, { 1,1 }, { 1,-1 } };
    float *verts = (float *)hle_alloc(sizeof(float) * 6 * 16 * 4);
    memset(verts, 0, sizeof(float) * 6 * 16 * 4);
    for (int i = 0; i < 6; i++) {
        float *q = verts + i * 16 * 4;
        q[0] = pos[i][0]; q[1] = pos[i][1]; q[2] = 0.5f; q[3] = 1.0f;
    }
    uint32_t vbytes = (uint32_t)(sizeof(float) * 6 * 16 * 4);
    uint32_t *pVB = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer", 7, (uint32_t[]){ dev, vbytes, 0, 0, 1, A(pVB), 0 });
    uint32_t *pData = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pVB, 0, vbytes, A(pData), 0 });
    memcpy(hle_ptr(*pData), verts, vbytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, *pVB, 0, 16u * 4u * 4u });
    D3DVERTEXELEMENT9 *ve = (D3DVERTEXELEMENT9 *)hle_alloc(sizeof(D3DVERTEXELEMENT9) * 2);
    ve[0] = (D3DVERTEXELEMENT9){ 0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0 };
    ve[1] = (D3DVERTEXELEMENT9){ 0xFF, 0, 17 /* D3DDECLTYPE_UNUSED */, 0, 0, 0 };
    uint32_t *pVD = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(ve), A(pVD) });
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pVD });

    uint32_t blob_sz = 0;
    uint32_t blob = build_fxbin_blob(&blob_sz);

    /* 1. ID3DXEffectCompiler::CompileEffect on binary FX -> returns ID3DXBuffer with same bytes. */
    uint32_t *pComp = (uint32_t *)hle_alloc(4);
    uint32_t hr = call("D3DXCreateEffectCompiler", 7,
        (uint32_t[]){ blob, blob_sz, 0, 0, 0, A(pComp), 0 });
    ok("D3DXCreateEffectCompiler(binary) == D3D_OK", hr == D3D_OK && *pComp != 0);
    if (*pComp) {
        uint32_t comp = *pComp;
        uint32_t vt = MEM32(comp);
        uint32_t *pBuf = (uint32_t *)hle_alloc(4);
        /* ID3DXEffectCompiler has 61 vtable slots; CompileEffect is slot 59
         * (d3dx9_fxvtbl.c, public interface layout). */
        uint32_t fn_compile = MEM32(vt + 4u * 59u);
        uint32_t args[4] = { comp, 0, A(pBuf), 0 };
        uint32_t chr = hle_call_guest(fn_compile, 4, args);
        ok("ID3DXEffectCompiler::CompileEffect(binary) == D3D_OK", chr == D3D_OK && *pBuf != 0);
        if (*pBuf) {
            uint32_t buf = *pBuf;
            uint32_t bvt = MEM32(buf);
            uint32_t bptr = hle_call_guest(MEM32(bvt + 4u * 3u), 1, (uint32_t[]){ buf });
            uint32_t bsz  = hle_call_guest(MEM32(bvt + 4u * 4u), 1, (uint32_t[]){ buf });
            ok("CompileEffect buffer matches input", bsz == blob_sz && bptr != 0 &&
               memcmp(hle_ptr(bptr), hle_ptr(blob), blob_sz) == 0);
            hle_call_guest(MEM32(bvt + 4u * 2u), 1, (uint32_t[]){ buf });
        }
        hle_call_guest(MEM32(vt + 4u * 2u), 1, (uint32_t[]){ comp });
    }

    /* 2. D3DXCreateEffect on binary FX -> render TechBin -> expect solid green (0xFF00FF00). */
    uint32_t *pEff = (uint32_t *)hle_alloc(4);
    hr = call("D3DXCreateEffect", 9, (uint32_t[]){ dev, blob, blob_sz, 0, 0, 0, 0, A(pEff), 0 });
    ok("D3DXCreateEffect(binary) == D3D_OK", hr == D3D_OK && *pEff != 0);
    if (*pEff) {
        uint32_t eff = *pEff;
        uint32_t vt = MEM32(eff);
        char *tname = (char *)hle_alloc(16);
        strcpy(tname, "TechBin");
        uint32_t tech = hle_call_guest(MEM32(vt + 4u * 13u), 2, (uint32_t[]){ eff, A(tname) });
        ok("GetTechniqueByName(TechBin) != 0", tech != 0);
        hle_call_guest(MEM32(vt + 4u * 58u), 2, (uint32_t[]){ eff, tech });

        call("IDirect3DDevice9::Clear", 6, (uint32_t[]){ dev, 0, 0, 1, 0xFFFF0000u, 0, 0 });
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
        uint32_t *pPasses = (uint32_t *)hle_alloc(4);
        hle_call_guest(MEM32(vt + 4u * 63u), 3, (uint32_t[]){ eff, A(pPasses), 0 });
        ok("Begin npasses == 1", *pPasses == 1u);
        hle_call_guest(MEM32(vt + 4u * 64u), 2, (uint32_t[]){ eff, 0 });
        call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 2 });
        hle_call_guest(MEM32(vt + 4u * 66u), 1, (uint32_t[]){ eff });
        hle_call_guest(MEM32(vt + 4u * 67u), 1, (uint32_t[]){ eff });
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
        call("IDirect3DDevice9::Present", 5, (uint32_t[]){ dev, 0, 0, 0, 0 });

        uint32_t *px = (uint32_t *)hle_alloc(32 * 32 * 4);
        ok("read_pixels", hle_d3d9_metal_read_pixels(0, 0, 32, 32, px, 32 * 4) == 0);
        ok("binary FX technique rendered green (0xFF00FF00)", px[16 * 32 + 16] == 0xFF00FF00u);
        hle_call_guest(MEM32(vt + 4u * 2u), 1, (uint32_t[]){ eff });
    }

    /* 3. Counter-case: truncated binary FX -> clean failure, ppEffect == 0. */
    uint32_t *pBad = (uint32_t *)hle_alloc(4);
    *pBad = 0xDEADBEEFu;
    hr = call("D3DXCreateEffect", 9, (uint32_t[]){ dev, blob, 12, 0, 0, 0, 0, A(pBad), 0 });
    ok("truncated binary FX rejected", hr != D3D_OK && *pBad == 0);

    /* 4. Adversarial tiny CTAB: must be rejected cleanly, not read out of
     * bounds and not accepted as an effect. */
    uint32_t tiny_sz = 0;
    uint32_t tiny = build_tiny_fxbin(&tiny_sz);
    uint32_t *pTiny = (uint32_t *)hle_alloc(4);
    *pTiny = 0xDEADBEEFu;
    hr = call("D3DXCreateEffect", 9,
              (uint32_t[]){ dev, tiny, tiny_sz, 0, 0, 0, 0, A(pTiny), 0 });
    ok("tiny-CTAB FX with out-of-range offset rejected", hr != D3D_OK && *pTiny == 0);

    printf(fails == 0 ? "test_d3d9_fxbin: OK\n" : "test_d3d9_fxbin: FAILED\n");
    return fails != 0;
}
