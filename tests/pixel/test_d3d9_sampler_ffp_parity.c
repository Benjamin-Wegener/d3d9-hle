#include "test_d3d9_common.h"
#include "d3d9_caps.h"

#define D3DSAMP_ADDRESSU      1u
#define D3DSAMP_ADDRESSV      2u
#define D3DSAMP_ADDRESSW      3u
#define D3DSAMP_MAGFILTER     5u
#define D3DSAMP_MINFILTER     6u
#define D3DSAMP_MIPFILTER     7u
#define D3DSAMP_MAXANISOTROPY 8u
#define D3DSAMP_MAXMIPLEVEL   10u

#define D3DTEXF_NONE          0u
#define D3DTEXF_POINT         1u
#define D3DTEXF_LINEAR        2u
#define D3DTADDRESS_WRAP      1u

#define D3DRS_FOGEND          37u
#define D3DRS_FOGDENSITY      38u
#define D3DRS_COLORVERTEX     141u
#define D3DRS_LIGHTING        137u

#define D3DTSS_COLOROP        1u
#define D3DTSS_COLORARG1      2u
#define D3DTSS_COLORARG2      3u
#define D3DTSS_ALPHAOP        4u
#define D3DTSS_ALPHAARG1      5u
#define D3DTSS_ALPHAARG2      6u

#define D3DTOP_SELECTARG1     2u
#define D3DTOP_MODULATEALPHA_ADDCOLOR 18u
#define D3DTOP_MODULATECOLOR_ADDALPHA 19u
#define D3DTOP_DOTPRODUCT3    24u

#define D3DTA_DIFFUSE         0u
#define D3DTA_CURRENT         1u
#define D3DTA_TEXTURE         2u

#define D3DFVF_XYZRHW         0x004u
#define D3DFVF_DIFFUSE        0x040u
#define D3DFVF_TEX1           0x100u

typedef struct {
    float x, y, z, rhw;
    uint32_t color;
    float u, v;
} TexVtx;

int main(void) {
    uint32_t dev = make_device();
    if (!dev) return 1;

    /* 1. Sampler-Defaults via GetSamplerState before the first SetSamplerState.
     * Oeffentliche Doku (MSDN D3DSAMPLERSTATETYPE + StateBlock-Tabelle):
     * MAG/MIN = POINT (1), MIP = NONE (0), ADDRESS = WRAP (1),
     * MAXANISOTROPY = 1, MAXMIPLEVEL = 0. */
    uint32_t *val = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::GetSamplerState", 4, (uint32_t[]){ dev, 0, D3DSAMP_MAGFILTER, A(val) });
    ok("default MAGFILTER == POINT (1)", *val == D3DTEXF_POINT);
    call("IDirect3DDevice9::GetSamplerState", 4, (uint32_t[]){ dev, 0, D3DSAMP_MINFILTER, A(val) });
    ok("default MINFILTER == POINT (1)", *val == D3DTEXF_POINT);
    call("IDirect3DDevice9::GetSamplerState", 4, (uint32_t[]){ dev, 0, D3DSAMP_MIPFILTER, A(val) });
    ok("default MIPFILTER == NONE (0)", *val == D3DTEXF_NONE);
    call("IDirect3DDevice9::GetSamplerState", 4, (uint32_t[]){ dev, 0, D3DSAMP_ADDRESSU, A(val) });
    ok("default ADDRESSU == WRAP (1)", *val == D3DTADDRESS_WRAP);
    call("IDirect3DDevice9::GetSamplerState", 4, (uint32_t[]){ dev, 0, D3DSAMP_MAXANISOTROPY, A(val) });
    ok("default MAXANISOTROPY == 1", *val == 1u);
    call("IDirect3DDevice9::GetSamplerState", 4, (uint32_t[]){ dev, 0, D3DSAMP_MAXMIPLEVEL, A(val) });
    ok("default MAXMIPLEVEL == 0", *val == 0u);

    /* 2. Render-State-Defaults: FOGEND=1.0f, FOGDENSITY=1.0f, COLORVERTEX=1 */
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, D3DRS_FOGEND, A(val) });
    ok("default FOGEND == 1.0f (0x3f800000)", *val == 0x3f800000u);
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, D3DRS_FOGDENSITY, A(val) });
    ok("default FOGDENSITY == 1.0f (0x3f800000)", *val == 0x3f800000u);
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, D3DRS_COLORVERTEX, A(val) });
    ok("default COLORVERTEX == 1", *val == 1u);

    /* 3. Caps: TextureFilterCaps, CubeTextureFilterCaps, TextureAddressCaps, MaxAnisotropy */
    D3DCAPS9 *caps = (D3DCAPS9 *)hle_alloc(sizeof(*caps));
    memset(caps, 0, sizeof(*caps));
    call("IDirect3DDevice9::GetDeviceCaps", 2, (uint32_t[]){ dev, A(caps) });
    uint32_t want_filter = D3D9_CAPS_TEXFILTER_MINFPOINT | D3D9_CAPS_TEXFILTER_MAGFPOINT |
                           D3D9_CAPS_TEXFILTER_MINFLINEAR | D3D9_CAPS_TEXFILTER_MAGFLINEAR |
                           D3D9_CAPS_TEXFILTER_MIPFPOINT | D3D9_CAPS_TEXFILTER_MIPFLINEAR;
    ok("TextureFilterCaps includes point+linear+mip", (caps->TextureFilterCaps & want_filter) == want_filter);
    ok("CubeTextureFilterCaps includes point+linear+mip", (caps->CubeTextureFilterCaps & want_filter) == want_filter);
    uint32_t want_addr = D3D9_CAPS_ADDRESS_WRAP | D3D9_CAPS_ADDRESS_MIRROR |
                         D3D9_CAPS_ADDRESS_CLAMP | D3D9_CAPS_ADDRESS_BORDER |
                         D3D9_CAPS_ADDRESS_MIRRORONCE;
    ok("TextureAddressCaps includes all 5 modes", (caps->TextureAddressCaps & want_addr) == want_addr);
    ok("MaxAnisotropy >= 16", caps->MaxAnisotropy >= 16u);

    /* 3b. Default behaviour without SetSamplerState: POINT samples the
      * nearest texel (u=0.4 -> texel 0 = black); LINEAR would give about 76.
      * Get says POINT, so the backend must do the same (no divergence). */
    uint32_t *pTex = (uint32_t *)hle_alloc(4);
    uint32_t hr = call("IDirect3DDevice9::CreateTexture", 8,
                       (uint32_t[]){ dev, 2, 1, 1, 0, D3DFMT_A8R8G8B8, 1 /*MANAGED*/, A(pTex), 0 });
    ok("CreateTexture 2x1", hr == 0 && *pTex != 0);
    D3DLOCKED_RECT *lr = (D3DLOCKED_RECT *)hle_alloc(sizeof(*lr));
    call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ *pTex, 0, A(lr), 0, 0 });
    uint32_t *px = (uint32_t *)hle_ptr(lr->pBits);
    px[0] = 0xFF000000u; /* schwarz */
    px[1] = 0xFFFFFFFFu; /* white */
    call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ *pTex, 0 });

    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_LIGHTING, 0 });
    call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 0, *pTex });
    call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1 });
    TexVtx defq[4] = {
        {  0.0f,  0.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.4f, 0.5f },
        { 32.0f,  0.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.4f, 0.5f },
        {  0.0f, 32.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.4f, 0.5f },
        { 32.0f, 32.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.4f, 0.5f },
    };
    void *gdefq = G_copy(defq, sizeof(defq));
    call("IDirect3DDevice9::Clear", 6, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, 0x3f800000u, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitiveUP", 5, (uint32_t[]){ dev, 5 /*TRIANGLESTRIP*/, 2, A(gdefq), sizeof(TexVtx) });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::Present", 5, (uint32_t[]){ dev, 0, 0, 0, 0 });
    uint32_t out0[32 * 32];
    hle_d3d9_metal_read_pixels(0, 0, 32, 32, out0, 32 * 4);
    uint8_t dr = (out0[16 * 32 + 16] >> 16) & 0xFF;
    ok("default sampler samples POINT (black, not interpolated)", dr < 30);
    if (!(dr < 30)) printf("    got r=%u want <30\n", dr);

    /* 4. SetSamplerState(LINEAR) interpoliert linear */
    call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 0, *pTex });
    call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, 0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR });
    call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, 0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR });
    call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1 });

    TexVtx quad[4] = {
        {  0.0f,  0.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.5f, 0.5f },
        { 32.0f,  0.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.5f, 0.5f },
        {  0.0f, 32.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.5f, 0.5f },
        { 32.0f, 32.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.5f, 0.5f },
    };
    void *gquad = G_copy(quad, sizeof(quad));

    call("IDirect3DDevice9::Clear", 6, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, 0x3f800000u, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitiveUP", 5, (uint32_t[]){ dev, 5 /*TRIANGLESTRIP*/, 2, A(gquad), sizeof(TexVtx) });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::Present", 5, (uint32_t[]){ dev, 0, 0, 0, 0 });

    uint32_t out[32 * 32];
    hle_d3d9_metal_read_pixels(0, 0, 32, 32, out, 32 * 4);
    uint8_t r = (out[16 * 32 + 16] >> 16) & 0xFF;
    ok("default sampler interpolates linearly (~128)", r >= 100 && r <= 155);

    /* 5. D3DSAMP_MAXMIPLEVEL im Backend wirksam */
    uint32_t *pMipTex = (uint32_t *)hle_alloc(4);
    hr = call("IDirect3DDevice9::CreateTexture", 8,
              (uint32_t[]){ dev, 4, 4, 2, 0, D3DFMT_A8R8G8B8, 1 /*MANAGED*/, A(pMipTex), 0 });
    ok("CreateTexture 4x4x2 mip", hr == 0 && *pMipTex != 0);
    /* Level 0: Rot */
    call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ *pMipTex, 0, A(lr), 0, 0 });
    px = (uint32_t *)hle_ptr(lr->pBits);
    for (int i = 0; i < 16; i++) px[i] = 0xFFFF0000u;
    call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ *pMipTex, 0 });
    /* Level 1: Gruen */
    call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ *pMipTex, 1, A(lr), 0, 0 });
    px = (uint32_t *)hle_ptr(lr->pBits);
    for (int i = 0; i < 4; i++) px[i] = 0xFF00FF00u;
    call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ *pMipTex, 1 });

    call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 0, *pMipTex });
    call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, 0, D3DSAMP_MIPFILTER, D3DTEXF_POINT });
    call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, 0, D3DSAMP_MAXMIPLEVEL, 1 });

    call("IDirect3DDevice9::Clear", 6, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, 0x3f800000u, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitiveUP", 5, (uint32_t[]){ dev, 5, 2, A(gquad), sizeof(TexVtx) });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::Present", 5, (uint32_t[]){ dev, 0, 0, 0, 0 });

    hle_d3d9_metal_read_pixels(0, 0, 32, 32, out, 32 * 4);
    uint32_t pix = out[16 * 32 + 16];
    uint8_t mr = (pix >> 16) & 0xFF, mg = (pix >> 8) & 0xFF;
    ok("MAXMIPLEVEL=1 samples mip level 1 (green)", mg > 200 && mr < 50);

    /* 6. Alpha side of MODULATEALPHA_ADDCOLOR (18), MODULATECOLOR_ADDALPHA
      * (19) and DOTPRODUCT3 (24) as D3DTSS_ALPHAOP. Single stage (stage 0):
      * colour = texel 0 (red), alpha after the op. Diffuse is white with a=1.0: the
      * incoming alpha (255) differs from every expected value,
      * so each check is red without the fix. (Note: stage 1 would not be
      * processed without a second UV set - stage_count follows the
      * texcoord count; to be settled separately, single stage on purpose.) */
    /* Own texels for the alpha tests: texel 0 = red with a=0.25,
      * texel 1 = white with a=1.0 (section 5 bound a mipmapped
      * texture, so bind again). */
    call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ *pTex, 0, A(lr), 0, 0 });
    px = (uint32_t *)hle_ptr(lr->pBits);
    px[0] = 0x40FF0000u;
    px[1] = 0xFFFFFFFFu;
    call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ *pTex, 0 });
    call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 0, *pTex });
    call("IDirect3DDevice9::SetSamplerState", 3, (uint32_t[]){ dev, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT });
    call("IDirect3DDevice9::SetSamplerState", 3, (uint32_t[]){ dev, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT });
    /* Stage 0: colour = texture (red), alpha per test case. */
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1 });
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE });
    /* Make sure stage 1 is off (earlier sections). */
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 1, D3DTSS_COLOROP, 1 /*DISABLE*/ });
    TexVtx aq[4] = {
        {  0.0f,  0.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.25f, 0.5f },
        { 32.0f,  0.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.25f, 0.5f },
        {  0.0f, 32.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.25f, 0.5f },
        { 32.0f, 32.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.25f, 0.5f },
    };
    void *gaq = G_copy(aq, sizeof(aq));
    uint32_t alpha_at = 0;
    /* 18: alpha = arg2.a = texture.a = 0.25 (64); without the fix
      * diffuse.a = 1.0 (255) remains. */
    call("IDirect3DDevice9::Clear", 6, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, 0x3f800000u, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, D3DTSS_ALPHAOP, D3DTOP_MODULATEALPHA_ADDCOLOR });
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE });
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, D3DTSS_ALPHAARG2, D3DTA_TEXTURE });
    call("IDirect3DDevice9::DrawPrimitiveUP", 5, (uint32_t[]){ dev, 5, 2, A(gaq), sizeof(TexVtx) });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::Present", 5, (uint32_t[]){ dev, 0, 0, 0, 0 });
    hle_d3d9_metal_read_pixels(0, 0, 32, 32, out, 32 * 4);
    alpha_at = (out[16 * 32 + 16] >> 24) & 0xFF;
    ok("ALPHAOP=MODULATEALPHA_ADDCOLOR -> arg2.a (64)", alpha_at >= 60 && alpha_at <= 68);
    if (!(alpha_at >= 60 && alpha_at <= 68)) printf("    got a=%u want ~64\n", alpha_at);
    /* 19: Alpha = arg1.a = texture.a = 0.25 (64); a swapped implementation
     * (arg2.a = Diffuse.a = 255) fails here as well. */
    call("IDirect3DDevice9::Clear", 6, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, 0x3f800000u, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, D3DTSS_ALPHAOP, D3DTOP_MODULATECOLOR_ADDALPHA });
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE });
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE });
    call("IDirect3DDevice9::DrawPrimitiveUP", 5, (uint32_t[]){ dev, 5, 2, A(gaq), sizeof(TexVtx) });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::Present", 5, (uint32_t[]){ dev, 0, 0, 0, 0 });
    hle_d3d9_metal_read_pixels(0, 0, 32, 32, out, 32 * 4);
    alpha_at = (out[16 * 32 + 16] >> 24) & 0xFF;
    ok("ALPHAOP=MODULATECOLOR_ADDALPHA -> arg1.a (64)", alpha_at >= 60 && alpha_at <= 68);
    if (!(alpha_at >= 60 && alpha_at <= 68)) printf("    got a=%u want ~64\n", alpha_at);
    /* 24: Alpha = dot(arg1.rgb, arg2.rgb) mit COLORARG1=TEXTURE (red),
     * COLORARG2=DIFFUSE (white): (1,-1,-1).(1,1,1) = -1 -> clamp 0. */
    call("IDirect3DDevice9::Clear", 6, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, 0x3f800000u, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE });
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, D3DTSS_COLORARG2, D3DTA_DIFFUSE });
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, D3DTSS_ALPHAOP, D3DTOP_DOTPRODUCT3 });
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE });
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE });
    call("IDirect3DDevice9::DrawPrimitiveUP", 5, (uint32_t[]){ dev, 5, 2, A(gaq), sizeof(TexVtx) });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::Present", 5, (uint32_t[]){ dev, 0, 0, 0, 0 });
    hle_d3d9_metal_read_pixels(0, 0, 32, 32, out, 32 * 4);
    alpha_at = (out[16 * 32 + 16] >> 24) & 0xFF;
    ok("ALPHAOP=DOTPRODUCT3 -> dot clamped 0", alpha_at <= 4);
    if (!(alpha_at <= 4)) printf("    got a=%u want ~0\n", alpha_at);

    printf("test_d3d9_sampler_ffp_parity: %d failure(s)\n", fails);
    return fails ? 1 : 0;
}
