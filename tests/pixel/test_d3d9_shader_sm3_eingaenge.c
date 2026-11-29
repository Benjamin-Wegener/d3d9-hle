/* SM3 inputs/outputs (v0..v9, o0..o11 semantic matching, vFace, vPos, MRT, _pp, _centroid). */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"
#include "d3d9_shader.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { {0,0} };
const uint32_t recomp_dispatch_count = 0;
static int fails;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)
#define W 32
#define H 32
#define REG(t,n) ((((uint32_t)(t)&7u)<<28u)|((((uint32_t)(t)>>3u)&3u)<<11u)|(uint32_t)(n))
#define DST(t,n) (0x80000000u|REG(t,n)|(0xFu<<16u))
#define DSTM(t,n,m) (0x80000000u|REG(t,n)|(0xFu<<16u)|((uint32_t)(m)<<20u))
#define SRC(t,n) (REG(t,n)|(0xE4u<<16u))
#define SRCM(t,n,m) (REG(t,n)|(0xE4u<<16u)|((uint32_t)(m)<<24u))
#define DCL(u,idx) (0x80000000u|((uint32_t)(u)&0x1Fu)|(((uint32_t)(idx)&0xFu)<<16u))
#define END 0x0000FFFFu

static void *G_copy(const void *s, size_t n) { void *p = hle_alloc((uint32_t)n); memcpy(p, s, n); return p; }
static uint32_t pixel_at(int x, int y) { uint32_t p = 0; hle_d3d9_metal_read_pixels(x, y, 1, 1, &p, 4); return p; }
static void expect_at(const char *w, int x, int y, uint32_t want) {
    uint32_t g = pixel_at(x, y);
    ok(w, g == want);
    if (g != want) printf("    (%d,%d) got 0x%08X want 0x%08X\n", x, y, g, want);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init(); win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { ok("Metal", 0); return 1; }
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp)); pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1; pp->Windowed = 1;
    uint32_t *pd = (uint32_t *)hle_alloc(4); *pd = 0;
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pd) }) == D3D_OK && *pd);
    uint32_t dev = *pd;
    uint32_t *pvs = (uint32_t *)hle_alloc(4), *pps = (uint32_t *)hle_alloc(4);

    /* Fullscreen quad. */
    const uint32_t stride = 256; uint32_t bytes = 6 * stride;
    uint32_t *pvb = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer", 7, (uint32_t[]){ dev, bytes, 0, 0, D3DPOOL_MANAGED, A(pvb), 0 });
    uint32_t vb = *pvb, *ppd = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ vb, 0, bytes, A(ppd), 0 });
    uint8_t *base = (uint8_t *)hle_ptr(*ppd);
    const float quad[6][2] = { { -1,1 }, { 1,1 }, { -1,-1 }, { -1,-1 }, { 1,1 }, { 1,-1 } };
    for (int i = 0; i < 6; i++) {
        float *q = (float *)(base + i * stride);
        q[0] = quad[i][0]; q[1] = quad[i][1]; q[2] = 0.5f; q[3] = 1.0f;
    }
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ vb });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, vb, 0, stride });
    D3DVERTEXELEMENT9 *ve = (D3DVERTEXELEMENT9 *)hle_alloc(sizeof(D3DVERTEXELEMENT9) * 2);
    ve[0] = (D3DVERTEXELEMENT9){ 0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0 };
    ve[1] = (D3DVERTEXELEMENT9){ 0xFF, 0, 17, 0, 0, 0 };
    uint32_t *pdecl = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(ve), A(pdecl) });
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pdecl });

    #define VS(toks, name) do { \
        char _msl[32768], _err[256]; \
        ok(name " (translate)", d3d9_translate_shader_to_msl((toks), sizeof(toks)/sizeof((toks)[0]), 0, _msl, sizeof _msl, _err, sizeof _err) == 0); \
        uint32_t *_g = (uint32_t *)hle_alloc(sizeof(toks)); memcpy(_g, (toks), sizeof(toks)); \
        ok(name, call("IDirect3DDevice9::CreateVertexShader", 3, (uint32_t[]){ dev, A(_g), A(pvs) }) == D3D_OK && *pvs); \
        call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, *pvs }); } while (0)
    #define PS(toks, name) do { \
        char _msl[32768], _err[256]; \
        ok(name " (translate)", d3d9_translate_shader_to_msl((toks), sizeof(toks)/sizeof((toks)[0]), 1, _msl, sizeof _msl, _err, sizeof _err) == 0); \
        uint32_t *_g = (uint32_t *)hle_alloc(sizeof(toks)); memcpy(_g, (toks), sizeof(toks)); \
        ok(name, call("IDirect3DDevice9::CreatePixelShader", 3, (uint32_t[]){ dev, A(_g), A(pps) }) == D3D_OK && *pps); \
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, *pps }); } while (0)
    #define DRAW do { uint32_t z; float one = 1; memcpy(&z, &one, 4); \
        call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 3, 0xFF000000u, z, 0 }); \
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev }); \
        call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 4, 0, 2 }); \
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev }); } while (0)

    /* 1. Semantic matching o0..o11 -> v0..v9 in DIFFERENT order:
     * VS outputs: o0=POSITION, o1=TEXCOORD3 (red), o2=COLOR1 (green), o9=TEXCOORD7 (blue).
     * PS inputs:  v0=TEXCOORD7 (blue), v2=COLOR1 (green), v9=TEXCOORD3 (red). */
    float red[4] = { 1, 0, 0, 1 }, green[4] = { 0, 1, 0, 1 }, blue[4] = { 0, 0, 1, 1 };
    call("IDirect3DDevice9::SetVertexShaderConstantF", 4, (uint32_t[]){ dev, 0, A(G_copy(red, 16)), 1 });
    call("IDirect3DDevice9::SetVertexShaderConstantF", 4, (uint32_t[]){ dev, 1, A(G_copy(green, 16)), 1 });
    call("IDirect3DDevice9::SetVertexShaderConstantF", 4, (uint32_t[]){ dev, 2, A(G_copy(blue, 16)), 1 });
    uint32_t vs[] = { 0xFFFE0300u,
        0x0200001Fu, DCL(0, 0), DST(4, 0),   /* dcl_position oPos */
        0x0200001Fu, DCL(5, 3), DST(6, 1),   /* dcl_texcoord3 o1 */
        0x0200001Fu, DCL(10, 1), DST(6, 2),  /* dcl_color1 o2 */
        0x0200001Fu, DCL(5, 7), DST(6, 9),   /* dcl_texcoord7 o9 */
        0x02000001u, DST(4, 0), SRC(1, 0),   /* mov oPos, v0 */
        0x02000001u, DST(6, 1), SRC(2, 0),   /* mov o1, c0 (red) */
        0x02000001u, DST(6, 2), SRC(2, 1),   /* mov o2, c1 (green) */
        0x02000001u, DST(6, 9), SRC(2, 2),   /* mov o9, c2 (blue) */
        END };
    VS(vs, "vs_3_0 semantic outputs");

    uint32_t ps_tex7[] = { 0xFFFF0300u,
        0x0200001Fu, DCL(5, 7), DST(1, 0),   /* dcl_texcoord7 v0 */
        0x02000001u, DST(8, 0), SRC(1, 0),   /* mov oC0, v0 -> blue */
        END };
    PS(ps_tex7, "ps_3_0 v0=TEXCOORD7"); DRAW;
    expect_at("v0(TEXCOORD7) <- o9(TEXCOORD7) is blue", 8, 8, 0xFF0000FFu);

    uint32_t ps_col1[] = { 0xFFFF0300u,
        0x0200001Fu, DCL(10, 1), DST(1, 2),  /* dcl_color1 v2 */
        0x02000001u, DST(8, 0), SRC(1, 2),   /* mov oC0, v2 -> green */
        END };
    PS(ps_col1, "ps_3_0 v2=COLOR1"); DRAW;
    expect_at("v2(COLOR1) <- o2(COLOR1) is green", 8, 8, 0xFF00FF00u);

    uint32_t ps_tex3[] = { 0xFFFF0300u,
        0x0200001Fu, DCL(5, 3), DST(1, 9),   /* dcl_texcoord3 v9 */
        0x02000001u, DST(8, 0), SRC(1, 9),   /* mov oC0, v9 -> red */
        END };
    PS(ps_tex3, "ps_3_0 v9=TEXCOORD3"); DRAW;
    expect_at("v9(TEXCOORD3) <- o1(TEXCOORD3) is red", 8, 8, 0xFFFF0000u);

    /* 2. vPos: slt r0.x, vPos.x, c0.x (16.0): left (x=4) -> 1 (red), right (x=24) -> 0 (black). */
    float sixteen[4] = { 16.0f, 0, 0, 2.0f };
    call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 0, A(G_copy(sixteen, 16)), 1 });
    uint32_t ps_vpos[] = { 0xFFFF0300u,
        0x0300000Cu, DST(0, 0), SRC(17, 0), SRC(2, 0), /* slt r0, vPos, c0 */
        0x02000001u, DST(8, 0), SRC(0, 0),             /* mov oC0, r0 */
        END };
    PS(ps_vpos, "ps_3_0 vPos"); DRAW;
    expect_at("vPos left (x=4 < 16) -> red", 4, 8, 0xFFFF0000u);
    expect_at("vPos right (x=24 >= 16) -> black", 24, 8, 0xFF000000u);

    /* 3. vFace: abs(vFace) -> 1 (white). */
    uint32_t ps_vface[] = { 0xFFFF0300u,
        0x02000001u, DST(0, 0), SRCM(17, 1, 11),
        0x02000001u, DST(8, 0), SRC(0, 0), END };
    PS(ps_vface, "ps_3_0 vFace"); DRAW;
    expect_at("abs(vFace) -> white", 8, 8, 0xFFFFFFFFu);

    /* 4. oC1..oC3 (MRT): backend supports 1 RT -> CreatePixelShader returns D3DERR_INVALIDCALL. */
    for (uint32_t rt = 1; rt <= 3; rt++) {
        uint32_t mrt[] = { 0xFFFF0300u, 0x02000001u, DST(8, rt), SRC(2, 0), END };
        ok("oC1..oC3 rejected", call("IDirect3DDevice9::CreatePixelShader", 3,
            (uint32_t[]){ dev, A(G_copy(mrt, sizeof mrt)), A(pps) }) == D3DERR_INVALIDCALL);
    }

    printf(fails == 0 ? "test_d3d9_shader_sm3_eingaenge: OK\n" : "test_d3d9_shader_sm3_eingaenge: FAILED\n");
    return fails != 0;
}
