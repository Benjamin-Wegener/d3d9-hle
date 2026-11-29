/* Pass states written as <parameter> references must survive the
 * CompileEffect -> blob -> D3DXCreateEffect path and be re-evaluated from the
 * current parameter values at BeginPass/CommitChanges. This test loads the
 * COMPILED BUFFER (not the original source), checks the device render states
 * after SetBool/SetInt/SetVector/SetFloat, and reads back real Metal pixels to
 * prove that alpha blending follows the referenced enable/blend parameters.
 * No game content. TEST: needs=vkd3d */
#include "test_d3d9_common.h"
#include "d3dx9_effect_hle.h"

static const char *FX =
    "float pEnable = 1;\n"
    "float pSrc = 5;\n"
    "float pDst = 6;\n"
    "bool bAlphaTest = false;\n"
    "int iCull = 3;\n"
    "float4 vFog = { 0, 0, 0, 1 };\n"
    "void VS(float4 pos : POSITION, float2 uv : TEXCOORD0,\n"
    "        out float4 oPos : POSITION, out float2 oUv : TEXCOORD0)\n"
    "{ oPos = pos; oUv = uv; }\n"
    "float4 PS() : COLOR { return float4(1, 0, 0, 0.5); }\n"
    "technique T {\n"
    "  pass P {\n"
    "    AlphaBlendEnable = <pEnable>;\n"
    "    SrcBlend = <pSrc>;\n"
    "    DestBlend = <pDst>;\n"
    "    AlphaTestEnable = <bAlphaTest>;\n"
    "    CullMode = <iCull>;\n"
    "    FogColor = <vFog>;\n"
    "    VertexShader = compile vs_1_1 VS();\n"
    "    PixelShader = compile ps_2_0 PS();\n"
    "  }\n"
    "}\n";

static uint32_t make_fullscreen_quad(uint32_t dev) {
    const float pos[6][2] = { { -1,1 }, { 1,1 }, { -1,-1 },
                              { -1,-1 }, { 1,1 }, { 1,-1 } };
    float *verts = (float *)hle_alloc(sizeof(float) * 6 * 16 * 4);
    memset(verts, 0, sizeof(float) * 6 * 16 * 4);
    for (int i = 0; i < 6; i++) {
        float *q = verts + i * 16 * 4;
        q[0] = pos[i][0]; q[1] = pos[i][1]; q[2] = 0.5f; q[3] = 1.0f;
        q[4] = pos[i][0] > 0 ? 1.0f : 0.0f;
        q[5] = pos[i][1] > 0 ? 0.0f : 1.0f;
    }
    uint32_t bytes = (uint32_t)(sizeof(float) * 6 * 16 * 4);
    uint32_t *pVB = (uint32_t *)hle_alloc(4), *pData = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer", 7,
         (uint32_t[]){ 0, bytes, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 });
    call("IDirect3DVertexBuffer9::Lock", 5,
         (uint32_t[]){ *pVB, 0, bytes, A(pData), 0 });
    memcpy(hle_ptr(*pData), verts, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    call("IDirect3DDevice9::SetStreamSource", 5,
         (uint32_t[]){ dev, 0, *pVB, 0, bytes / 6 });
    uint8_t *decl = (uint8_t *)hle_alloc(24);
    memset(decl, 0, 24);
    decl[4] = 3;                                   /* POSITION, FLOAT4 @0 */
    decl[8 + 2] = 16; decl[8 + 4] = 1; decl[8 + 6] = 5; /* TEXCOORD0, FLOAT2 @16 */
    decl[16] = 0xFF; decl[16 + 4] = 17;             /* D3DDECL_END */
    uint32_t *pDecl = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexDeclaration", 3,
         (uint32_t[]){ dev, A(decl), A(pDecl) });
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pDecl });
    return *pVB;
}

#define DRAW_FRAME(fx) do {                                                  \
    call("IDirect3DDevice9::Clear", 7,                                       \
         (uint32_t[]){ dev, 0, 0, 1, 0xFF00FF00u, 0, 0 });                   \
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });             \
    call("ID3DXEffect::Begin", 3, (uint32_t[]){ (fx), A(pn), 0 });            \
    call("ID3DXEffect::BeginPass", 2, (uint32_t[]){ (fx), 0 });              \
    call("IDirect3DDevice9::DrawPrimitive", 4,                               \
         (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 2 });                     \
    call("ID3DXEffect::EndPass", 1, (uint32_t[]){ (fx) });                   \
    call("ID3DXEffect::End", 1, (uint32_t[]){ (fx) });                       \
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });              \
} while (0)

int main(void) {
    uint32_t dev = make_device();
    if (!dev) return 1;
    win32hle_register(win32hle_d3d9fx);
    make_fullscreen_quad(dev);
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 7 /*ZENABLE*/, 0 });

    /* Compile source -> compiled buffer -> effect. Loading the original source
     * here would hide the CTAB serialisation bug this test must catch. */
    uint32_t srclen = (uint32_t)strlen(FX);
    void *src = G_copy(FX, srclen + 1);
    uint32_t *pComp = (uint32_t *)hle_alloc(4), *pErr = (uint32_t *)hle_alloc(4);
    *pComp = 0; *pErr = 0;
    uint32_t hr = call("D3DXCreateEffectCompiler", 7,
         (uint32_t[]){ A(src), srclen, 0, 0, 0, A(pComp), A(pErr) });
    ok("D3DXCreateEffectCompiler", hr == D3D_OK && *pComp);
    if (hr != D3D_OK || !*pComp) return 1;
    uint32_t comp = *pComp, cvt = MEM32(comp);
    uint32_t *pBuf = (uint32_t *)hle_alloc(4);
    *pBuf = 0; *pErr = 0;
    hr = hle_call_guest(MEM32(cvt + 4u * 59u), 4,
         (uint32_t[]){ comp, 0, A(pBuf), A(pErr) });
    if (hr != D3D_OK && *pErr) printf("    CompileEffect: %s\n", (const char *)hle_ptr(*pErr));
    ok("ID3DXEffectCompiler::CompileEffect", hr == D3D_OK && *pBuf);
    if (hr != D3D_OK || !*pBuf) return 1;
    uint32_t blobptr = call("ID3DXBuffer::GetBufferPointer", 1, (uint32_t[]){ *pBuf });
    uint32_t bloblen = call("ID3DXBuffer::GetBufferSize", 1, (uint32_t[]){ *pBuf });
    ok("compiled buffer has bytes", blobptr != 0 && bloblen > 24u);
    uint32_t *pFX = (uint32_t *)hle_alloc(4);
    *pFX = 0; *pErr = 0;
    hr = call("D3DXCreateEffect", 9,
         (uint32_t[]){ dev, blobptr, bloblen, 0, 0, 0, 0, A(pFX), A(pErr) });
    if (hr != D3D_OK && *pErr) printf("    compiler: %s\n", (const char *)hle_ptr(*pErr));
    ok("D3DXCreateEffect from compiled buffer", hr == D3D_OK && *pFX);
    if (hr != D3D_OK || !*pFX) return 1;
    uint32_t eff = *pFX;

    void *nEnable = G_copy("pEnable", 8), *nSrc = G_copy("pSrc", 5),
         *nDst = G_copy("pDst", 5), *nTest = G_copy("bAlphaTest", 11),
         *nCull = G_copy("iCull", 6), *nFog = G_copy("vFog", 5);
    uint32_t hEnable = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ eff, 0, A(nEnable) });
    uint32_t hSrc = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ eff, 0, A(nSrc) });
    uint32_t hDst = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ eff, 0, A(nDst) });
    uint32_t hTest = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ eff, 0, A(nTest) });
    uint32_t hCull = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ eff, 0, A(nCull) });
    uint32_t hFog = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ eff, 0, A(nFog) });
    ok("all referenced parameters found", hEnable && hSrc && hDst && hTest && hCull && hFog);
    uint32_t *pn = (uint32_t *)hle_alloc(4), *pv = (uint32_t *)hle_alloc(4);
    *pn = 0;
    uint32_t tech = hle_call_guest(MEM32(MEM32(eff) + 4u * 13u), 2,
                                   (uint32_t[]){ eff, hle_guest_strdup("T") });
    hle_call_guest(MEM32(MEM32(eff) + 4u * 58u), 2, (uint32_t[]){ eff, tech });

    /* Set every referenced parameter explicitly: the task requires values to
     * come from the CURRENT parameter state at BeginPass; declared defaults in
     * a binary FX blob are a separate concern and are not asserted here. */
    float one = 1.0f, five = 5.0f, six = 6.0f, black[4] = { 0, 0, 0, 1 };
    uint32_t bits;
    memcpy(&bits, &one, 4);  call("ID3DXEffect::SetFloat", 3, (uint32_t[]){ eff, hEnable, bits });
    memcpy(&bits, &five, 4); call("ID3DXEffect::SetFloat", 3, (uint32_t[]){ eff, hSrc, bits });
    memcpy(&bits, &six, 4);  call("ID3DXEffect::SetFloat", 3, (uint32_t[]){ eff, hDst, bits });
    call("ID3DXEffect::SetBool", 3, (uint32_t[]){ eff, hTest, 0 });
    call("ID3DXEffect::SetInt", 3, (uint32_t[]){ eff, hCull, 3 });
    call("ID3DXEffect::SetVector", 3, (uint32_t[]){ eff, hFog, A(G_copy(black, sizeof black)) });

    /* First pass: references use the values just set through the effect API. */
    DRAW_FRAME(eff);
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, 27, A(pv) });
    ok("ALPHABLENDENABLE == pEnable (1)", *pv == 1);
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, 19, A(pv) });
    ok("SRCBLEND == pSrc (5)", *pv == 5);
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, 20, A(pv) });
    ok("DESTBLEND == pDst (6)", *pv == 6);
    uint32_t pixels[32 * 32];
    read_all(pixels);
    /* SRCALPHA/INVSRCALPHA with source alpha 0.5 over a green clear colour:
     * R and G both land near 127, B stays ~0. */
    uint32_t mixed = pixels[16 * 32 + 16];
    /* A8R8G8B8 in memory: low byte is blue, byte 1 green, byte 2 red. */
    int r = (int)((mixed >> 16) & 0xFF), g = (int)((mixed >> 8) & 0xFF), b = (int)(mixed & 0xFF);
    ok("alpha-blended pixel is a 50/50 red/green mix",
       r > 100 && r < 155 && g > 100 && g < 155 && b < 40);
    if (!(r > 100 && r < 155 && g > 100 && g < 155 && b < 40))
        printf("    blended 0x%08X (r=%d g=%d b=%d)\n", mixed, r, g, b);

    /* Change every supported setter between passes; BeginPass/CommitChanges
     * must re-evaluate all reference kinds. */
    float green[4] = { 0, 1, 0, 1 };
    void *gv = G_copy(green, sizeof green);
    call("ID3DXEffect::SetBool", 3, (uint32_t[]){ eff, hTest, 1 });
    call("ID3DXEffect::SetInt", 3, (uint32_t[]){ eff, hCull, 1 /* D3DCULL_NONE */ });
    call("ID3DXEffect::SetVector", 3, (uint32_t[]){ eff, hFog, A(gv) });
    float zero = 0.0f; uint32_t zero_bits;
    memcpy(&zero_bits, &zero, 4);
    call("ID3DXEffect::SetFloat", 3, (uint32_t[]){ eff, hEnable, zero_bits });
    DRAW_FRAME(eff);
    call("ID3DXEffect::CommitChanges", 1, (uint32_t[]){ eff });
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, 27, A(pv) });
    ok("ALPHABLENDENABLE after SetFloat == 0", *pv == 0);
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, 15, A(pv) });
    ok("ALPHATESTENABLE after SetBool == 1", *pv == 1);
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, 22, A(pv) });
    ok("CULLMODE after SetInt == 1", *pv == 1);
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, 34, A(pv) });
    ok("FOGCOLOR after SetVector == green", *pv == 0xFF00FF00u);
    read_all(pixels);
    uint32_t opaque = pixels[16 * 32 + 16];
    ok("pixel is red when blending is disabled", (opaque & 0x00FFFFFFu) == 0x00FF0000u);
    if ((opaque & 0x00FFFFFFu) != 0x00FF0000u) printf("    opaque 0x%08X\n", opaque);

    printf(fails == 0 ? "test_d3d9_fx_pass_param: OK\n" : "test_d3d9_fx_pass_param: FAILED\n");
    return fails != 0;
}
