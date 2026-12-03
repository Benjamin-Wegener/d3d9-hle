/* test_d3d9_format_render_targets.c - formats and render targets.
 *
 * Public D3D9 only. Each check is red without the fix and green with it:
 *  1) CreateTexture with unsupported format (UNKNOWN, MULTI2_ARGB8) -> NOTAVAILABLE.
 *  2) CreateVolumeTexture with DXT1 -> NOTAVAILABLE (no 3D BC on Metal).
 *  3) format_bpp consistency: L16 pitch == w*2 (was w*4 before the fix).
 *  4) CreateRenderTarget without Lockable -> LockRect INVALIDCALL;
 *     with Lockable=TRUE -> LockRect OK.
 *  5) CreateDepthStencilSurface with D16_LOCKABLE -> OK.
 *  6) ColorFill on DXT1 -> INVALIDCALL (no defined solid-colour encoding).
 *  7) GetRenderTargetData from a non-RT source -> INVALIDCALL.
 */
// TEST: timeout=60
#include "test_d3d9_common.h"

int main(void) {
    uint32_t dev = make_device();
    if (!dev) return 1;

    /* 1) Unsupported texture formats are rejected honestly. */
    {
        uint32_t *pTex = (uint32_t *)hle_alloc(4); *pTex = 0;
        uint32_t hr = call("IDirect3DDevice9::CreateTexture", 9,
                           (uint32_t[]){ dev, 4, 4, 1, 0, 0 /* UNKNOWN */, D3DPOOL_MANAGED, A(pTex), 0 });
        ok("CreateTexture UNKNOWN -> NOTAVAILABLE",
           hr == D3DERR_NOTAVAILABLE && *pTex == 0);
        hr = call("IDirect3DDevice9::CreateTexture", 9,
                  (uint32_t[]){ dev, 4, 4, 1, 0, 44 /* MULTI2_ARGB8 */, D3DPOOL_MANAGED, A(pTex), 0 });
        ok("CreateTexture MULTI2_ARGB8 -> NOTAVAILABLE",
           hr == D3DERR_NOTAVAILABLE && *pTex == 0);
    }

    /* 2) Volume textures cannot be block-compressed. */
    {
        uint32_t *pVol = (uint32_t *)hle_alloc(4); *pVol = 0;
        uint32_t hr = call("IDirect3DDevice9::CreateVolumeTexture", 10,
                           (uint32_t[]){ dev, 4, 4, 4, 1, 0, D3DFMT_DXT1, D3DPOOL_MANAGED, A(pVol), 0 });
        ok("CreateVolumeTexture DXT1 -> NOTAVAILABLE",
           hr == D3DERR_NOTAVAILABLE && *pVol == 0);
    }

    /* 3) L16 pitch is w*2 (public 16-bit luminance), not w*4. */
    {
        uint32_t *pTex = (uint32_t *)hle_alloc(4); *pTex = 0;
        uint32_t hr = call("IDirect3DDevice9::CreateTexture", 9,
                           (uint32_t[]){ dev, 8, 4, 1, 0, D3DFMT_L16, D3DPOOL_MANAGED, A(pTex), 0 });
        ok("CreateTexture L16", hr == D3D_OK && *pTex != 0);
        uint32_t *pSurf = (uint32_t *)hle_alloc(4); *pSurf = 0;
        call("IDirect3DTexture9::GetSurfaceLevel", 3,
             (uint32_t[]){ *pTex, 0, A(pSurf) });
        uint32_t *lr = (uint32_t *)hle_alloc(8);
        call("IDirect3DSurface9::LockRect", 4,
             (uint32_t[]){ *pSurf, A(lr), 0, 0 });
        ok("L16 pitch == 8*2", lr[0] == 8 * 2);
        call("IDirect3DSurface9::UnlockRect", 1, (uint32_t[]){ *pSurf });
        call("IDirect3DTexture9::Release", 1, (uint32_t[]){ *pTex });
    }

    /* 4) Render-target Lockable flag is honoured. */
    {
        uint32_t *pRT = (uint32_t *)hle_alloc(4); *pRT = 0;
        call("IDirect3DDevice9::CreateRenderTarget", 9,
             (uint32_t[]){ dev, 16, 16, D3DFMT_A8R8G8B8, 0, 0, 0 /* Lockable=FALSE */, A(pRT), 0 });
        uint32_t *lr = (uint32_t *)hle_alloc(8);
        uint32_t hr = call("IDirect3DSurface9::LockRect", 4,
                           (uint32_t[]){ *pRT, A(lr), 0, 0 });
        ok("RT Lockable=FALSE -> INVALIDCALL", hr == D3DERR_INVALIDCALL);
        call("IDirect3DSurface9::Release", 1, (uint32_t[]){ *pRT });
        *pRT = 0;
        call("IDirect3DDevice9::CreateRenderTarget", 9,
             (uint32_t[]){ dev, 16, 16, D3DFMT_A8R8G8B8, 0, 0, 1 /* Lockable=TRUE */, A(pRT), 0 });
        hr = call("IDirect3DSurface9::LockRect", 4,
                  (uint32_t[]){ *pRT, A(lr), 0, 0 });
        ok("RT Lockable=TRUE -> OK", hr == D3D_OK);
        call("IDirect3DSurface9::UnlockRect", 1, (uint32_t[]){ *pRT });
        call("IDirect3DSurface9::Release", 1, (uint32_t[]){ *pRT });
    }

    /* 5) D16_LOCKABLE depth surface works. */
    {
        uint32_t *pDS = (uint32_t *)hle_alloc(4); *pDS = 0;
        uint32_t hr = call("IDirect3DDevice9::CreateDepthStencilSurface", 9,
                           (uint32_t[]){ dev, 16, 16, D3DFMT_D16_LOCKABLE, 0, 0, 0, A(pDS), 0 });
        ok("CreateDepthStencilSurface D16_LOCKABLE", hr == D3D_OK && *pDS != 0);
        if (*pDS) call("IDirect3DSurface9::Release", 1, (uint32_t[]){ *pDS });
    }

    /* 6) ColorFill on compressed surfaces is rejected. */
    {
        uint32_t *pSurf = (uint32_t *)hle_alloc(4); *pSurf = 0;
        call("IDirect3DDevice9::CreateOffscreenPlainSurface", 7,
             (uint32_t[]){ dev, 8, 8, D3DFMT_DXT1, D3DPOOL_DEFAULT, A(pSurf), 0 });
        uint32_t hr = call("IDirect3DDevice9::ColorFill", 4,
                           (uint32_t[]){ dev, *pSurf, 0, 0xFFFF0000u });
        ok("ColorFill DXT1 -> INVALIDCALL", hr == D3DERR_INVALIDCALL);
        call("IDirect3DSurface9::Release", 1, (uint32_t[]){ *pSurf });
    }

    /* 7) GetRenderTargetData needs a real render-target source. */
    {
        uint32_t *pA = (uint32_t *)hle_alloc(4), *pB = (uint32_t *)hle_alloc(4);
        *pA = *pB = 0;
        call("IDirect3DDevice9::CreateOffscreenPlainSurface", 7,
             (uint32_t[]){ dev, 16, 16, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, A(pA), 0 });
        call("IDirect3DDevice9::CreateOffscreenPlainSurface", 7,
             (uint32_t[]){ dev, 16, 16, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, A(pB), 0 });
        uint32_t hr = call("IDirect3DDevice9::GetRenderTargetData", 3,
                           (uint32_t[]){ dev, *pA, *pB });
        ok("GetRenderTargetData non-RT -> INVALIDCALL", hr == D3DERR_INVALIDCALL);
        call("IDirect3DSurface9::Release", 1, (uint32_t[]){ *pA });
        call("IDirect3DSurface9::Release", 1, (uint32_t[]){ *pB });
    }

    printf(fails == 0 ? "test_d3d9_format_render_targets: OK\n" : "test_d3d9_format_render_targets: FAILED\n");
    return fails != 0;
}
