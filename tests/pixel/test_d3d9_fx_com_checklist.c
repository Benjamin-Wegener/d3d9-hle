/* COM-CHECKLISTE: every public slot of ID3DXEffect (79) and ID3DXEffectCompiler
 * (61) must be occupied, use the documented stdcall argument count and leave
 * esp unchanged. Source: d3dx9effect.h method order as documented by Microsoft
 * learn pages and mirrored in Wine's public header (order/signatures only).
 * No game content. TEST: needs=vkd3d
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3dx9_effect_hle.h"

const recomp_dispatch_entry_t recomp_dispatch_table[1] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)

/* QueryInterface + 54 ID3DXBaseEffect + 22 ID3DXEffect, argc INCLUDING this. */
static const unsigned char effect_argc[79] = {
  3,2,1,2,3,3,3,3,3,3,3,3,2,2,3,3,2,2,3,3,4,4,3,3,4,4,3,3,4,4,3,3,4,4,3,3,4,4,3,3,4,4,4,4,3,3,4,4,4,4,3,3,3,3,3,3,4,2,2,1,2,3,3,3,2,1,1,1,2,1,1,2,2,1,1,2,2,3,5
};
/* QueryInterface + 54 base + 4 compiler methods (SetLiteral/GetLiteral/
 * CompileEffect/CompileShader), argc including this. */
static const unsigned char compiler_argc[61] = {
  3,2,1,2,3,3,3,3,3,3,3,3,2,2,3,3,2,2,3,3,4,4,3,3,4,4,3,3,4,4,3,3,4,4,3,3,4,4,3,3,4,4,4,4,3,3,4,4,4,4,3,3,3,3,3,3,4,3,3,4,7
};

static uint32_t g_bp, g_bl, g_dev, g_param, g_tech;
static uint32_t fresh_effect(void) {
    uint32_t *pFX = (uint32_t *)hle_alloc(4);
    uint32_t *pErr = (uint32_t *)hle_alloc(4);
    *pFX = 0; *pErr = 0;
    call("D3DXCreateEffect", 9,
         (uint32_t[]){ g_dev, g_bp, g_bl, 0, 0, 0, 0, A(pFX), A(pErr) });
    return *pFX;
}
static int walk(const char *label, uint32_t obj, uint32_t dev, const unsigned char *argc, int n, int effect) {
    if (effect) g_dev = dev;
    int bad = 0, empty = 0;
    uint32_t buf = hle_va(hle_alloc(1024));
    for (int slot = 0; slot < n; slot++) {
        if (effect) { uint32_t fresh = fresh_effect(); if (fresh) obj = fresh; }
        uint32_t vt = MEM32(obj);
        uint32_t fn = MEM32(vt + 4u * (uint32_t)slot);
        if (!fn) { empty++; continue; }
        uint32_t args[9];
        memset(args, 0, sizeof args);
        args[0] = obj;                          /* stdcall this on the stack */
        args[1] = (effect && slot == 77) ? dev : g_param;  /* real handle, not a data block */
        if (effect && (slot == 14 || slot == 15)) args[1] = g_tech;  /* GetPass/GetPassByName */
        for (int i = 2; i < argc[slot] && i < 9; i++) args[i] = buf;
        uint32_t esp = g_esp;
        hle_call_guest(fn, argc[slot], args);
        if (g_esp != esp) {
            if (bad < 4) printf("    %s slot %d: esp %u -> %u (argc %u)\n",
                                label, slot, esp, g_esp, argc[slot]);
            bad++;
        }
    }
    ok(label && !strcmp(label, "effect") ? "all 79 ID3DXEffect slots keep esp" :
       "all 61 compiler slots keep esp", bad == 0 && empty == 0);
    if (empty) printf("    empty slots: %d\n", empty);
    return bad;
}

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    win32hle_register(win32hle_d3d9fx);
    uint32_t dev = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof *pp);
    pp->BackBufferWidth = 32; pp->BackBufferHeight = 32;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->Windowed = 1;
    uint32_t *pDev = (uint32_t *)hle_alloc(4);
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
       (uint32_t[]){ dev, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING,
                     A(pp), A(pDev) }) == D3D_OK && *pDev);
    uint32_t *pComp = (uint32_t *)hle_alloc(4);
    *pComp = 0;
    const char *fxsrc =
        "float g_p = 1;\n"
        "float4 PS() : COLOR { return float4(1,0,0,1); }\n"
        "technique T { pass P { PixelShader = compile ps_2_0 PS(); } }\n";
    void *src = hle_alloc(strlen(fxsrc) + 1);
    memcpy(src, fxsrc, strlen(fxsrc) + 1);
    ok("D3DXCreateEffectCompiler", call("D3DXCreateEffectCompiler", 6,
       (uint32_t[]){ A(src), (uint32_t)strlen(fxsrc), 0, 0, 0, A(pComp) }) == D3D_OK && *pComp);
    if (!*pComp) return 1;
    uint32_t *pErr = (uint32_t *)hle_alloc(4); *pErr = 0;
    uint32_t *pBuf = (uint32_t *)hle_alloc(4); *pBuf = 0;
    uint32_t cvt = MEM32(*pComp);
    uint32_t rv = hle_call_guest(MEM32(cvt + 4u * 59u), 4,
                                 (uint32_t[]){ *pComp, 0, A(pBuf), A(pErr) });
    ok("CompileEffect", rv == D3D_OK && *pBuf);
    if (!*pBuf) return 1;
    uint32_t bp = call("ID3DXBuffer::GetBufferPointer", 1, (uint32_t[]){ *pBuf });
    uint32_t bl = call("ID3DXBuffer::GetBufferSize", 1, (uint32_t[]){ *pBuf });
    uint32_t *pFX = (uint32_t *)hle_alloc(4); *pFX = 0;
    ok("D3DXCreateEffect from blob", call("D3DXCreateEffect", 9,
       (uint32_t[]){ *pDev, bp, bl, 0, 0, 0, 0, A(pFX), A(pErr) }) == D3D_OK && *pFX);
    if (!*pFX) return 1;

    walk("compiler", *pComp, *pDev, compiler_argc, 61, 0);
    g_bp = bp; g_bl = bl;
    void *np = hle_alloc(5); memcpy(np, "g_p", 4);
    g_param = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ *pFX, 0, A(np) });
    ok("parameter handle for checklist", g_param != 0);
    g_tech = hle_call_guest(MEM32(MEM32(*pFX) + 4u * 12u), 2, (uint32_t[]){ *pFX, 0 });
    ok("technique handle for checklist", g_tech != 0);
    walk("effect", *pFX, *pDev, effect_argc, 79, 1);
    printf(fails ? "test_d3d9_fx_com_checklist: FAILED\n" : "test_d3d9_fx_com_checklist: OK\n");
    return fails != 0;
}
