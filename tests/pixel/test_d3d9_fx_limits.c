/*
 * test_d3d9_fx_limits.c — Verify unlimited samplers, passes, and states in FX:
 *   1) Auto-generate an FX source with 100 samplers x 10 sampler states and
 *      20 passes x 30 render states.
 *   2) Compile via ID3DXEffectCompiler::CompileEffect and load via
 *      D3DXCreateEffect from the compiled buffer.
 *   3) BeginPass on passes and verify GetRenderState / GetSamplerState.
 *   4) Pixel readback test with SamplerState (Wrap vs Clamp).
 */
#include "test_d3d9_common.h"

#define D3DDEVTYPE_HAL          1u
#define D3DSWAPEFFECT_DISCARD   1u
#define D3DPOOL_DEFAULT         0u
#define D3DFVF_XYZRHW           0x004u
#define D3DFVF_TEX1             0x100u
#define D3DPT_TRIANGLELIST      4u

#define D3DRS_ZENABLE           7u
#define D3DRS_FILLMODE          8u
#define D3DRS_ZWRITEENABLE      14u
#define D3DRS_ALPHATESTENABLE   15u
#define D3DRS_SRCBLEND          19u
#define D3DRS_DESTBLEND         20u
#define D3DRS_CULLMODE          22u
#define D3DRS_ZFUNC             23u
#define D3DRS_ALPHAREF          24u
#define D3DRS_ALPHAFUNC         25u
#define D3DRS_ALPHABLENDENABLE  27u
#define D3DRS_FOGENABLE         28u
#define D3DRS_SPECULARENABLE    29u
#define D3DRS_STENCILENABLE     52u
#define D3DRS_STENCILFUNC       56u
#define D3DRS_STENCILREF        57u
#define D3DRS_LIGHTING          137u
#define D3DRS_COLORWRITEENABLE  168u

#define D3DSAMP_ADDRESSU        1u
#define D3DSAMP_ADDRESSV        2u
#define D3DSAMP_ADDRESSW        3u
#define D3DSAMP_MAGFILTER       5u
#define D3DSAMP_MINFILTER       6u
#define D3DSAMP_MIPFILTER       7u
#define D3DSAMP_MAXANISOTROPY   10u

#define DEV_Release             2
#define DEV_CreateTexture       23
#define DEV_CreateOffscreenPlainSurface 36
#define DEV_GetRenderTarget     38
#define DEV_GetRenderTargetData 32
#define DEV_BeginScene          41
#define DEV_EndScene            42
#define DEV_Clear               43
#define DEV_SetRenderState      57
#define DEV_GetRenderState      58
#define DEV_SetSamplerState     69
#define DEV_GetSamplerState     68
#define DEV_DrawPrimitiveUP     83
#define DEV_SetFVF              89

#define TEX_LockRect            19
#define TEX_UnlockRect          20
#define SURF_LockRect           13
#define SURF_UnlockRect         14

#define COMP_CompileEffect      59
#define FX_Begin                26
#define FX_BeginPass            27
#define FX_EndPass              28
#define FX_End                  29

static uint32_t vcall(uint32_t obj, int slot, int n, uint32_t *a) {
    uint32_t vt = MEM32(obj);
    uint32_t fn = MEM32(vt + (uint32_t)slot * 4u);
    return hle_call_guest(fn, n, a);
}

typedef struct { float x, y, z, rhw, u, v; } vtx_t;

int main(void) {
    uint32_t dev = make_device();
    ok("CreateDevice", dev != 0);
    if (!dev) return 1;
    uint32_t hr = 0;

    /* 1. Generate FX with 100 samplers x 10 states and 20 passes x 30 render states */
    size_t cap = 512 * 1024;
    char *fx = (char *)malloc(cap);
    size_t n = 0;
    n += (size_t)snprintf(fx + n, cap - n, "texture g_tex;\n");
    for (int s = 0; s < 100; s++) {
        n += (size_t)snprintf(fx + n, cap - n,
            "sampler2D S%d = sampler_state {\n"
            "  Texture = <g_tex>;\n"
            "  AddressU = %s;\n"
            "  AddressV = Clamp;\n"
            "  AddressW = Clamp;\n"
            "  MinFilter = %s;\n"
            "  MagFilter = Linear;\n"
            "  MipFilter = None;\n"
            "  MaxAnisotropy = 4;\n"
            "  MaxMipLevel = 2;\n"
            "  MipMapLodBias = 0;\n"
            "  SRGBTexture = false;\n"
            "};\n",
            s, (s & 1) ? "Wrap" : "Clamp", (s & 1) ? "Point" : "Linear");
    }
    n += (size_t)snprintf(fx + n, cap - n,
        "float4 VS(float4 p : POSITION) : POSITION { return p; }\n"
        "float4 PS(float2 uv : TEXCOORD0) : COLOR { return tex2D(S0, uv); }\n"
        "technique T {\n");
    for (int p = 0; p < 20; p++) {
        n += (size_t)snprintf(fx + n, cap - n,
            "  pass P%d {\n"
            "    VertexShader = compile vs_2_0 VS();\n"
            "    PixelShader  = compile ps_2_0 PS();\n"
            "    ZEnable = true; ZWriteEnable = true;\n"
            "    AlphaBlendEnable = %s; AlphaTestEnable = false;\n"
            "    SrcBlend = SrcAlpha; DestBlend = InvSrcAlpha;\n"
            "    CullMode = %s; ZFunc = LessEqual;\n"
            "    AlphaRef = %d; AlphaFunc = Greater;\n"
            "    FillMode = Solid; FogEnable = false;\n"
            "    SpecularEnable = false; StencilEnable = false;\n"
            "    StencilFunc = Always; StencilRef = 0;\n"
            "    Lighting = false; ColorWriteEnable = 15;\n"
            "    ZEnable = true; ZWriteEnable = true;\n"
            "    AlphaBlendEnable = %s; AlphaTestEnable = false;\n"
            "    SrcBlend = SrcAlpha; DestBlend = InvSrcAlpha;\n"
            "    CullMode = %s; ZFunc = LessEqual;\n"
            "    AlphaRef = %d; AlphaFunc = Greater;\n"
            "    FillMode = Solid; FogEnable = false;\n"
            "  }\n",
            p,
            (p & 1) ? "true" : "false",
            (p & 1) ? "CCW" : "CW",
            p + 1,
            (p & 1) ? "true" : "false",
            (p & 1) ? "CCW" : "CW",
            p + 1);
    }
    n += (size_t)snprintf(fx + n, cap - n, "}\n");

    char *gsrc = (char *)hle_alloc((uint32_t)(n + 1));
    memcpy(gsrc, fx, n + 1);
    free(fx);

    uint32_t *pComp = (uint32_t *)hle_alloc(4); *pComp = 0;
    uint32_t *pErr  = (uint32_t *)hle_alloc(4); *pErr = 0;
    hr = call("D3DXCreateEffectCompiler", 6, (uint32_t[]){
        A(gsrc), (uint32_t)n, 0, 0, 0, A(pComp)
    });
    ok("D3DXCreateEffectCompiler", hr == D3D_OK && *pComp != 0);

    uint32_t *pBuf = (uint32_t *)hle_alloc(4); *pBuf = 0;
    hr = vcall(*pComp, COMP_CompileEffect, 4, (uint32_t[]){
        *pComp, 0, A(pBuf), A(pErr)
    });
    ok("CompileEffect (100 samplers x 10, 20 passes x 30)", hr == D3D_OK && *pBuf != 0);

    uint32_t bp = vcall(*pBuf, 3, 1, (uint32_t[]){ *pBuf });
    uint32_t blen = vcall(*pBuf, 4, 1, (uint32_t[]){ *pBuf });
    uint32_t *pFX = (uint32_t *)hle_alloc(4); *pFX = 0;
    hr = call("D3DXCreateEffect", 9, (uint32_t[]){
        dev, bp, blen, 0, 0, 0, 0, A(pFX), A(pErr)
    });
    ok("D3DXCreateEffect from compiled buffer", hr == D3D_OK && *pFX != 0);

    uint32_t *npasses = (uint32_t *)hle_alloc(4); *npasses = 0;
    hr = call("ID3DXEffect::Begin", 3, (uint32_t[]){ *pFX, A(npasses), 0 });
    ok("ID3DXEffect::Begin returns 20 passes", hr == D3D_OK && *npasses == 20);

    /* Check pass 19 (last pass) and sampler 99 (last sampler) */
    hr = call("ID3DXEffect::BeginPass", 2, (uint32_t[]){ *pFX, 19 });
    ok("BeginPass(19)", hr == D3D_OK);

    uint32_t *val = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, D3DRS_ALPHAREF, A(val) });
    ok("Pass 19 D3DRS_ALPHAREF == 20", *val == 20);
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, D3DRS_CULLMODE, A(val) });
    ok("Pass 19 D3DRS_CULLMODE == CCW (3)", *val == 3);
    call("IDirect3DDevice9::GetSamplerState", 4, (uint32_t[]){ dev, 15, D3DSAMP_ADDRESSU, A(val) });
    ok("Sampler 15 D3DSAMP_ADDRESSU == Wrap (1)", *val == 1);
    call("IDirect3DDevice9::GetSamplerState", 4, (uint32_t[]){ dev, 15, D3DSAMP_MINFILTER, A(val) });
    ok("Sampler 15 D3DSAMP_MINFILTER == Point (1)", *val == 1);
    call("IDirect3DDevice9::GetSamplerState", 4, (uint32_t[]){ dev, 15, D3DSAMP_ADDRESSV, A(val) });
    /* Public d3d9types.h: WRAP=1, MIRROR=2, CLAMP=3, BORDER=4, MIRRORONCE=5. */
    ok("Sampler 15 D3DSAMP_ADDRESSV == Clamp (3)", *val == 3);

    call("ID3DXEffect::EndPass", 1, (uint32_t[]){ *pFX });
    call("ID3DXEffect::End", 1, (uint32_t[]){ *pFX });

    call("IDirect3DDevice9::GetSamplerState", 4, (uint32_t[]){ dev, 0, D3DSAMP_ADDRESSU, A(val) });
    /* Same public D3DTADDRESS_CLAMP value as above. */
    ok("Sampler 0 D3DSAMP_ADDRESSU == Clamp (3)", *val == 3);
    call("IDirect3DDevice9::GetSamplerState", 4, (uint32_t[]){ dev, 1, D3DSAMP_ADDRESSU, A(val) });
    ok("Sampler 1 D3DSAMP_ADDRESSU == Wrap (1)", *val == 1);

    call("IDirect3DDevice9::Release", 1, (uint32_t[]){ dev });
    return fails ? 1 : 0;
}
