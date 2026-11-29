// TEST: needs=vkd3d
/* FX with a global context -> D3DXCreateEffect -> real Metal pixel test.
 * The HLSL compiler must see the whole preprocessed unit: static const int as
 * an array size, a global float4 array read through a swizzle, a struct, and a
 * sampler_state (blanked to a plain sampler declaration). Synthetic effect. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"
#include "d3dx9_effect_hle.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails;
static void ok(const char *what, int cond) { printf("  [%s] %s\n", cond ? "PASS" : "FAIL", what); if (!cond) fails++; }
static uint32_t call(const char *name, int n, const uint32_t *a) { return hle_call_guest(hle_resolve(name), n, a); }
#define A(p) hle_va(p)
#define PX(x, y) pixels[(y) * 32 + (x)]

static const char *FX =
    "static const int N = 2;\n"
    "static const float4 Palette[N] = { float4(1,0,0,1), float4(0,1,0,1) };\n"
    "float4 Bones[4];\n"
    "float4 Tint;\n"
    "texture SrcTex;\n"
    "sampler2D S = sampler_state { Texture = (SrcTex); MinFilter = Point; MagFilter = Point; };\n"
    "struct VSIn  { float4 pos : POSITION; float2 uv : TEXCOORD0; };\n"
    "struct VSOut { float4 pos : POSITION; float2 uv : TEXCOORD0; };\n"
    "VSOut VS(VSIn In) {\n"
    "  VSOut Out; Out.pos = In.pos; Out.uv = In.uv;\n"
    "  for (int i = 0; i < N; i++) Out.pos += float4(Bones[i].xyz, 0.0) * 0.0;\n"
    "  Out.pos += float4(Palette[1].rgb, 0.0) * 0.0;\n"
    "  return Out;\n"
    "}\n"
    "float4 PS(VSOut In) : COLOR {\n"
    "  return tex2D(S, In.uv) * float4(Palette[0].rgb, 1.0) * Tint;\n"
    "}\n"
    "technique T {\n"
    "  pass P {\n"
    "    VertexShader = compile vs_1_1 VS();\n"
    "    PixelShader = compile ps_2_0 PS();\n"
    "  }\n"
    "}\n";

int main(void)
{
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    win32hle_register(win32hle_d3d9fx);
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
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 7 /* ZENABLE */, 0 });

    uint32_t *pTex = (uint32_t *)hle_alloc(4);
    ok("CreateTexture", call("IDirect3DDevice9::CreateTexture", 9,
        (uint32_t[]){ dev, 2, 2, 1, 0, D3DFMT_A8R8G8B8, 1, A(pTex), 0 }) == D3D_OK && *pTex);
    uint32_t tex = *pTex;
    D3DLOCKED_RECT *lr = (D3DLOCKED_RECT *)hle_alloc(8);
    call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ tex, 0, A(lr), 0, 0 });
    uint32_t *t = (uint32_t *)hle_ptr(lr->pBits);
    t[0] = 0xFFFF0000u; t[1] = 0xFF00FF00u; t[2] = 0xFF0000FFu; t[3] = 0xFFFFFF00u;
    call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ tex, 0 });

    const float pos[6][2] = { { -1,1 }, { 1,1 }, { -1,-1 }, { -1,-1 }, { 1,1 }, { 1,-1 } };
    float *verts = (float *)hle_alloc(sizeof(float) * 6 * 16 * 4);
    memset(verts, 0, sizeof(float) * 6 * 16 * 4);
    for (int i = 0; i < 6; i++) {
        float *q = verts + i * 16 * 4;
        q[0] = pos[i][0]; q[1] = pos[i][1]; q[2] = 0.5f; q[3] = 1.0f;
        q[4] = pos[i][0] > 0 ? 1.0f : 0.0f;
        q[5] = pos[i][1] > 0 ? 0.0f : 1.0f;
    }
    uint32_t bytes = (uint32_t)(sizeof(float) * 6 * 16 * 4);
    uint32_t *pVB = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer", 7, (uint32_t[]){ dev, bytes, 0, 0, 1, A(pVB), 0 });
    uint32_t *pData = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pVB, 0, bytes, A(pData), 0 });
    memcpy(hle_ptr(*pData), verts, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, *pVB, 0, bytes / 6 });
    void *decl = hle_alloc(24);
    uint8_t *db = (uint8_t *)decl;
    memset(db, 0, 24);
    db[4] = 3;
    db[8+2] = 16; db[8+4] = 1; db[8+6] = 5;
    db[16] = 0xFF; db[16+4] = 17;
    uint32_t *pDecl = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(decl), A(pDecl) });
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pDecl });

    uint32_t srclen = (uint32_t)strlen(FX);
    void *src = hle_alloc(srclen + 1);
    memcpy(src, FX, srclen + 1);
    uint32_t *pFX = (uint32_t *)hle_alloc(4), *pErr = (uint32_t *)hle_alloc(4);
    *pFX = *pErr = 0;
    uint32_t hr = call("D3DXCreateEffect", 9,
        (uint32_t[]){ dev, A(src), srclen, 0, 0, 0, 0, A(pFX), A(pErr) });
    if (hr != D3D_OK && *pErr)
        printf("    compiler: %s\n", (const char *)hle_ptr(MEM32(*pErr)));
    ok("D3DXCreateEffect with global float4 array / static const / struct", hr == D3D_OK && *pFX);
    if (hr != D3D_OK || !*pFX) return 1;
    uint32_t effect = *pFX;

    void *n_tint = hle_alloc(8), *n_tex = hle_alloc(8);
    memcpy(n_tint, "Tint", 5); memcpy(n_tex, "SrcTex", 7);
    uint32_t tint = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ effect, 0, A(n_tint) });
    uint32_t texparam = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ effect, 0, A(n_tex) });
    ok("effect parameters found by name", tint != 0 && texparam != 0);
    ok("SetTexture(SrcTex)", call("ID3DXEffect::SetTexture", 3,
        (uint32_t[]){ effect, texparam, tex }) == D3D_OK);

    uint32_t pixels[32 * 32];
    float white[4] = { 1, 1, 1, 1 }, green[4] = { 0, 1, 0, 1 };
    void *wg = hle_alloc(16), *gg = hle_alloc(16);
    memcpy(wg, white, 16); memcpy(gg, green, 16);
    uint32_t *pn = (uint32_t *)hle_alloc(4); *pn = 0;
#define DRAW_FRAME() do { \
        call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, 0, 0 }); \
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev }); \
        call("ID3DXEffect::Begin", 3, (uint32_t[]){ effect, A(pn), 0 }); \
        call("ID3DXEffect::BeginPass", 2, (uint32_t[]){ effect, 0 }); \
        call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 2 }); \
        call("ID3DXEffect::EndPass", 1, (uint32_t[]){ effect }); \
        call("ID3DXEffect::End", 1, (uint32_t[]){ effect }); \
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev }); \
    } while (0)

    call("ID3DXEffect::SetVector", 3, (uint32_t[]){ effect, tint, A(wg) });
    ok("CommitChanges == D3D_OK", call("ID3DXEffect::CommitChanges", 1, (uint32_t[]){ effect }) == D3D_OK);
    DRAW_FRAME();
    ok("one pass", *pn == 1);
    ok("Metal readback", hle_d3d9_metal_read_pixels(0, 0, 32, 32, pixels, 32 * 4) == 0);
    /* Palette[0].rgb is red: sampled red stays red, sampled green is blanked.
     * This only happens if the global array + swizzle reached vkd3d. */
    ok("global Palette[0].rgb red: TL red, TR black, BL black, BR red",
       PX(8,8) == 0xFFFF0000u && PX(24,8) == 0xFF000000u &&
       PX(8,24) == 0xFF000000u && PX(24,24) == 0xFFFF0000u);

    call("ID3DXEffect::SetVector", 3, (uint32_t[]){ effect, tint, A(gg) });
    DRAW_FRAME();
    ok("Metal readback after Tint change", hle_d3d9_metal_read_pixels(0, 0, 32, 32, pixels, 32 * 4) == 0);
    ok("green Tint multiplies the global Palette[0].rgb away",
       PX(8,8) == 0xFF000000u && PX(24,24) == 0xFF000000u);
    return fails ? 1 : 0;
}
