/* ps_1_1 pixel shader with tex2D and several temporaries: vkd3d cannot target
 * ps_1_x (E7002 texld / E9015 register limits), so the HLE retries as ps_2_0
 * (our runtime re-translates to Metal, the version is only a label). The effect
 * must build and draw the texture correctly. No game content.
 * TEST: needs=vkd3d */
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
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)

/* Several temporaries (t0..t3) so the original ps_1_1 target is over its
 * register budget; the result is still exactly the sampled texel. */
static const char *FX =
    "texture SrcTex;\n"
    "sampler2D S = sampler_state { Texture = (SrcTex); MinFilter = Point; MagFilter = Point; };\n"
    "void VS(float4 pos : POSITION, float2 uv : TEXCOORD0, out float4 oPos : POSITION, out float2 oUv : TEXCOORD0)\n"
    "{ oPos = pos; oUv = uv; }\n"
    "float4 PS(float2 uv : TEXCOORD0) : COLOR {\n"
    "  float4 t0 = tex2D(S, uv);\n"
    "  float4 t1 = tex2D(S, uv);\n"
    "  float4 t2 = t0 + t1;\n"
    "  float4 t3 = t2 * 0.5;\n"
    "  return t3;\n"
    "}\n"
    "technique T {\n"
    "  pass P {\n"
    "    VertexShader = compile vs_1_1 VS();\n"
    "    PixelShader = compile ps_1_1 PS();\n"
    "  }\n"
    "}\n";

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    win32hle_register(win32hle_d3d9fx);
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = 32; pp->BackBufferHeight = 32;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1; pp->Windowed = 1;
    uint32_t *pDev = (uint32_t *)hle_alloc(4);
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pDev) }) == D3D_OK && *pDev);
    uint32_t dev = *pDev;
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 7 /*ZENABLE*/, 0 });

    /* 2x2 texture: TL red, TR green, BL blue, BR yellow. */
    uint32_t *pTex = (uint32_t *)hle_alloc(4);
    ok("CreateTexture", call("IDirect3DDevice9::CreateTexture", 9,
        (uint32_t[]){ dev, 2, 2, 1, 0, D3DFMT_A8R8G8B8, 1, A(pTex), 0 }) == D3D_OK && *pTex);
    uint32_t tex = *pTex;
    D3DLOCKED_RECT *lr = (D3DLOCKED_RECT *)hle_alloc(8);
    call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ tex, 0, A(lr), 0, 0 });
    uint32_t *t = (uint32_t *)hle_ptr(lr->pBits);
    t[0] = 0xFFFF0000u; t[1] = 0xFF00FF00u; t[2] = 0xFF0000FFu; t[3] = 0xFFFFFF00u;
    call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ tex, 0 });

    /* Fullscreen quad (16 float4 per vertex). */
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
    uint8_t *db = (uint8_t *)decl; memset(db, 0, 24);
    db[4]=3; db[8+2]=16; db[8+4]=1; db[8+6]=5; db[16]=0xFF; db[16+4]=17;
    uint32_t *pDecl = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(decl), A(pDecl) });
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pDecl });

    /* Build the ps_1_1 effect; must succeed via the ps_2_0 fallback. */
    uint32_t *pFX = (uint32_t *)hle_alloc(4), *pErr = (uint32_t *)hle_alloc(4);
    *pFX = 0; *pErr = 0;
    uint32_t srclen = (uint32_t)strlen(FX);
    void *src = hle_alloc(srclen + 1); memcpy(src, FX, srclen + 1);
    uint32_t hr = call("D3DXCreateEffect", 9,
        (uint32_t[]){ dev, A(src), srclen, 0, 0, 0, 0, A(pFX), A(pErr) });
    if (hr != D3D_OK && *pErr) printf("    compiler: %s\n", (const char *)hle_ptr(*pErr));
    ok("D3DXCreateEffect(ps_1_1) via fallback", hr == D3D_OK && *pFX);
    if (hr != D3D_OK || !*pFX) return 1;
    uint32_t effect = *pFX;

    uint32_t *pTexP = (uint32_t *)hle_alloc(4);
    void *n_tex = hle_alloc(7); memcpy(n_tex, "SrcTex", 7);
    *pTexP = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ effect, 0, A(n_tex) });
    ok("SrcTex parameter found", *pTexP != 0);
    ok("SetTexture(SrcTex)", call("ID3DXEffect::SetTexture", 3, (uint32_t[]){ effect, *pTexP, tex }) == D3D_OK);

    uint32_t pixels[32 * 32];
    const uint32_t RED = 0xFFFF0000u, GREEN = 0xFF00FF00u, BLUE = 0xFF0000FFu, YELLOW = 0xFFFFFF00u, BLACK = 0xFF000000u;
    uint32_t *pn = (uint32_t *)hle_alloc(4); *pn = 0;
#define PX(x, y) pixels[(y) * 32 + (x)]
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, BLACK, 0, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("ID3DXEffect::Begin", 3, (uint32_t[]){ effect, A(pn), 0 });
    call("ID3DXEffect::BeginPass", 2, (uint32_t[]){ effect, 0 });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 2 });
    call("ID3DXEffect::EndPass", 1, (uint32_t[]){ effect });
    call("ID3DXEffect::End", 1, (uint32_t[]){ effect });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    ok("one pass", *pn == 1);
    ok("Metal readback", hle_d3d9_metal_read_pixels(0, 0, 32, 32, pixels, 32 * 4) == 0);
    ok("ps_1_1 TL red",   PX(8, 8) == RED);
    ok("ps_1_1 TR green", PX(24, 8) == GREEN);
    ok("ps_1_1 BL blue",  PX(8, 24) == BLUE);
    ok("ps_1_1 BR yellow", PX(24, 24) == YELLOW);

    /* Note: the profile fallback only changes the compiled bytecode target
     * (ps_1_1 -> ps_2_0); the device caps / GetPixelShaderProfile are untouched
     * (they report the device, not the shader), and D3DXGetShaderVersion reads
     * the fallback bytecode version. The draw above proves the shader works. */

    printf(fails == 0 ? "test_d3d9_fx_ps1x: OK\n" : "test_d3d9_fx_ps1x: FAILED\n");
    return fails != 0;
}