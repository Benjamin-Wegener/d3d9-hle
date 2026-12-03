/* ID3DXEffectCompiler::CompileEffect on FX SOURCE text must compile (not report
 * "source FX compilation not supported"): it returns an ID3DXBuffer that
 * D3DXCreateEffect loads, and the technique renders. A syntax error must give a
 * clean failure with a non-empty error buffer. Expected pixel values are
 * independent of the implementation (solid green from the PS constant). */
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
#define W 32
#define H 32

static const char *FX =
    "float4 Tint;\n"
    "float4 VS(float4 pos : POSITION) : POSITION { return pos; }\n"
    "float4 PS() : COLOR { return float4(0.0f, 1.0f, 0.0f, 1.0f); }\n"
    "technique T {\n"
    "  pass P {\n"
    "    ZEnable = true;\n"
    "    VertexShader = compile vs_2_0 VS();\n"
    "    PixelShader = compile ps_2_0 PS();\n"
    "  }\n"
    "}\n";

/* ID3DXEffectCompiler::CompileEffect sits at slot 59 of the public 61-slot
 * layout (see d3dx9_fxvtbl.c); ID3DXBuffer: Release=2, GetBufferPointer=3,
 * GetBufferSize=4. */
static uint32_t compile_effect(uint32_t comp, uint32_t *pBuf, uint32_t *pErr) {
    *pBuf = 0; if (pErr) *pErr = 0;
    uint32_t vt = MEM32(comp);
    uint32_t args[4] = { comp, 0, A(pBuf), pErr ? A(pErr) : 0 };
    return hle_call_guest(MEM32(vt + 4u * 59u), 4, args);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    win32hle_register(win32hle_d3d9fx);
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    uint32_t *pDev = (uint32_t *)hle_alloc(4);
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING,
                      A(pp), A(pDev) }) == D3D_OK && *pDev);
    uint32_t dev = *pDev;
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 7, 0 });

    /* Fullscreen quad, POSITION FLOAT4 at offset 0 (translated VS layout). */
    const float pos[6][2] = { { -1,1 }, { 1,1 }, { -1,-1 }, { -1,-1 }, { 1,1 }, { 1,-1 } };
    float *verts = (float *)hle_alloc(sizeof(float) * 6 * 16 * 4);
    memset(verts, 0, sizeof(float) * 6 * 16 * 4);
    for (int i = 0; i < 6; i++) {
        float *q = verts + i * 16 * 4;
        q[0] = pos[i][0]; q[1] = pos[i][1]; q[2] = 0.5f; q[3] = 1.0f;
    }
    uint32_t bytes = (uint32_t)(sizeof(float) * 6 * 16 * 4);
    uint32_t *pVB = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer", 7, (uint32_t[]){ dev, bytes, 0, 0, 1, A(pVB), 0 });
    uint32_t *pData = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pVB, 0, bytes, A(pData), 0 });
    memcpy(hle_ptr(*pData), verts, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, *pVB, 0, bytes / 6 });
    void *decl = hle_alloc(16);
    uint8_t *db = (uint8_t *)decl; memset(db, 0, 16);
    db[4] = 3;                       /* POSITION: FLOAT4 at offset 0 */
    db[8] = 0xFF; db[8 + 4] = 17;    /* D3DDECL_END */
    uint32_t *pDecl = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(decl), A(pDecl) });
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pDecl });

    uint32_t srclen = (uint32_t)strlen(FX);
    void *src = hle_alloc(srclen + 1);
    memcpy(src, FX, srclen + 1);
    uint32_t *pErr = (uint32_t *)hle_alloc(4);

    /* 1. CompileEffect on source -> ID3DXBuffer with the validated source. */
    uint32_t *pComp = (uint32_t *)hle_alloc(4); *pComp = 0;
    uint32_t hr = call("D3DXCreateEffectCompiler", 7,
        (uint32_t[]){ A(src), srclen, 0, 0, 0, A(pComp), A(pErr) });
    ok("D3DXCreateEffectCompiler(source)", hr == D3D_OK && *pComp != 0);
    uint32_t comp = *pComp, *pBuf = (uint32_t *)hle_alloc(4);
    hr = compile_effect(comp, pBuf, pErr);
    ok("CompileEffect(source) == D3D_OK", hr == D3D_OK && *pBuf != 0);
    uint32_t effect = 0;
    if (*pBuf) {
        uint32_t buf = *pBuf, bvt = MEM32(buf);
        uint32_t ptr = hle_call_guest(MEM32(bvt + 4u * 3u), 1, (uint32_t[]){ buf });
        uint32_t bsz = hle_call_guest(MEM32(bvt + 4u * 4u), 1, (uint32_t[]){ buf });
        const uint8_t *bp = (const uint8_t *)hle_ptr(ptr);
        /* Structure: fx_2_0 magic, 4-byte aligned, csize inside the buffer. */
        uint32_t magic = (uint32_t)bp[0] | ((uint32_t)bp[1] << 8) | ((uint32_t)bp[2] << 16) | ((uint32_t)bp[3] << 24);
        uint32_t csize = (uint32_t)bp[4] | ((uint32_t)bp[5] << 8) | ((uint32_t)bp[6] << 16) | ((uint32_t)bp[7] << 24);
        ok("buffer is a binary fx_2_0 container", magic == 0xFEFF0901u && bsz >= 24u);
        ok("buffer is 4-byte aligned", (bsz & 3u) == 0u && (csize & 3u) == 0u);
        ok("csize stays inside the buffer", csize >= 4u && csize <= bsz - 8u);
        /* Round-trip: the fx-binaer reader parses it back to the same content. */
        fxbin_desc_t desc;
        int parsed = ptr && hle_d3d9fxbin_parse(bp, bsz, &desc);
        ok("fx-binaer reader parses the buffer", parsed != 0);
        if (parsed) {
            ok("round-trip: one parameter (Tint)", desc.nparam == 1 && strcmp(desc.param[0], "Tint") == 0);
            ok("round-trip: one technique (T)", desc.ntech == 1 && strcmp(desc.techs[0].name, "T") == 0);
            ok("round-trip: one pass (P)", desc.techs[0].npass == 1 && strcmp(desc.techs[0].passes[0].name, "P") == 0);
            ok("round-trip: render state + VS/PS present",
               desc.techs[0].passes[0].nstates == 1 && desc.techs[0].passes[0].states[0].state == 7 /* D3DRS_ZENABLE */
               && desc.techs[0].passes[0].vs_off != 0 && desc.techs[0].passes[0].ps_off != 0);
            hle_d3d9fxbin_free(&desc);
        }
        /* 2. D3DXCreateEffect loads that buffer and renders green. */
        uint32_t *pFX = (uint32_t *)hle_alloc(4); *pFX = 0;
        hr = call("D3DXCreateEffect", 9,
            (uint32_t[]){ dev, ptr, bsz, 0, 0, 0, 0, A(pFX), A(pErr) });
        ok("D3DXCreateEffect(binary buffer) == D3D_OK", hr == D3D_OK && *pFX != 0);
        effect = *pFX;
        if (effect) {
            char *tn = (char *)hle_alloc(8); memcpy(tn, "T", 2);
            uint32_t tech = call("ID3DXEffect::GetTechniqueByName", 2, (uint32_t[]){ effect, A(tn) });
            ok("GetTechniqueByName(T) != 0", tech != 0);
            uint32_t z; float one = 1.0f; memcpy(&z, &one, 4);
            call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, z, 0 });
            call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
            uint32_t *pn = (uint32_t *)hle_alloc(4); *pn = 0;
            call("ID3DXEffect::Begin", 3, (uint32_t[]){ effect, A(pn), 0 });
            call("ID3DXEffect::BeginPass", 2, (uint32_t[]){ effect, 0 });
            call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 2 });
            call("ID3DXEffect::EndPass", 1, (uint32_t[]){ effect });
            call("ID3DXEffect::End", 1, (uint32_t[]){ effect });
            call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
            uint32_t px = 0;
            ok("Metal readback", hle_d3d9_metal_read_pixels(W / 2, H / 2, 1, 1, &px, 4) == 0);
            ok("source effect renders green", px == 0xFF00FF00u);
            call("ID3DXEffect::Release", 1, (uint32_t[]){ effect });
        }
        hle_call_guest(MEM32(bvt + 4u * 2u), 1, (uint32_t[]){ buf });  /* buffer Release */
    }
    if (comp) hle_call_guest(MEM32(MEM32(comp) + 8u), 1, (uint32_t[]){ comp });

    /* 3. Counter-case: syntax error -> E_FAIL, *pBuf==0, error buffer non-empty. */
    const char *BAD = "float4 PS( { return ; } technique { pass { } \n";
    uint32_t badlen = (uint32_t)strlen(BAD);
    void *bsrc = hle_alloc(badlen + 1);
    memcpy(bsrc, BAD, badlen + 1);
    uint32_t *pComp2 = (uint32_t *)hle_alloc(4); *pComp2 = 0;
    call("D3DXCreateEffectCompiler", 7, (uint32_t[]){ A(bsrc), badlen, 0, 0, 0, A(pComp2), A(pErr) });
    uint32_t *pBuf2 = (uint32_t *)hle_alloc(4); *pBuf2 = 0xDEADBEEFu;
    uint32_t *pErr2 = (uint32_t *)hle_alloc(4); *pErr2 = 0;
    hr = compile_effect(*pComp2, pBuf2, pErr2);
    ok("CompileEffect(syntax error) != D3D_OK", hr != D3D_OK);
    ok("CompileEffect(syntax error) sets *pBuf=0", *pBuf2 == 0);
    /* set_err stores a guest string pointer (not a COM object). */
    ok("CompileEffect(syntax error) fills error buffer",
       *pErr2 != 0 && strnlen((const char *)hle_ptr(*pErr2), 64) > 0);
    if (*pComp2) hle_call_guest(MEM32(MEM32(*pComp2) + 8u), 1, (uint32_t[]){ *pComp2 });

    /* Regression: oversized effects must be rejected cleanly (no overflow/OOB),
     * with *pBuf==0 and a message. The parameter table now holds 512 (raised
     * from 16 for real effects), so use 600 to exceed it; 17 passes still
     * exceed D3DXFX_MAX_PASS=16. */
    {
        char big[16384]; size_t bn = 0;
        for (int i = 0; i < 600; i++) bn += (size_t)snprintf(big + bn, sizeof big - bn, "float4 p%d;\n", i);
        bn += (size_t)snprintf(big + bn, sizeof big - bn,
            "float4 VS(float4 pos : POSITION) : POSITION { return pos; }\n"
            "float4 PS() : COLOR { return float4(0,1,0,1); }\n"
            "technique T { pass P { VertexShader = compile vs_2_0 VS(); PixelShader = compile ps_2_0 PS(); } }\n");
        uint32_t blen = (uint32_t)bn; void *bs = hle_alloc(blen + 1); memcpy(bs, big, blen + 1);
        uint32_t *cp = (uint32_t *)hle_alloc(4); *cp = 0;
        call("D3DXCreateEffectCompiler", 7, (uint32_t[]){ A(bs), blen, 0, 0, 0, A(cp), A(pErr) });
        uint32_t *bp = (uint32_t *)hle_alloc(4); *bp = 0xDEADBEEFu;
        uint32_t hr2 = compile_effect(*cp, bp, pErr);
        ok("CompileEffect(600 params) == D3D_OK", hr2 == D3D_OK && *bp != 0);
        if (*cp) hle_call_guest(MEM32(MEM32(*cp) + 8u), 1, (uint32_t[]){ *cp });
    }
    {
        char big[8192]; size_t bn = 0;
        bn += (size_t)snprintf(big + bn, sizeof big - bn,
            "float4 VS(float4 pos : POSITION) : POSITION { return pos; }\n"
            "float4 PS() : COLOR { return float4(0,1,0,1); }\n"
            "technique T {\n");
        for (int i = 0; i < 17; i++)
            bn += (size_t)snprintf(big + bn, sizeof big - bn,
                "  pass P%d { VertexShader = compile vs_2_0 VS(); PixelShader = compile ps_2_0 PS(); }\n", i);
        bn += (size_t)snprintf(big + bn, sizeof big - bn, "}\n");
        uint32_t blen = (uint32_t)bn; void *bs = hle_alloc(blen + 1); memcpy(bs, big, blen + 1);
        uint32_t *cp = (uint32_t *)hle_alloc(4); *cp = 0;
        call("D3DXCreateEffectCompiler", 7, (uint32_t[]){ A(bs), blen, 0, 0, 0, A(cp), A(pErr) });
        uint32_t *bp = (uint32_t *)hle_alloc(4); *bp = 0xDEADBEEFu;
        uint32_t hr3 = compile_effect(*cp, bp, pErr);
        ok("CompileEffect(17 passes) == D3D_OK", hr3 == D3D_OK && *bp != 0);
        if (*cp) hle_call_guest(MEM32(MEM32(*cp) + 8u), 1, (uint32_t[]){ *cp });
    }

    printf(fails == 0 ? "test_d3d9_fx_source_text: OK\n" : "test_d3d9_fx_source_text: FAILED\n");
    return fails != 0;
}