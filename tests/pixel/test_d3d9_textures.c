/* test_d3d9_texturen_fix.c - Fixes for d3d9par-05 (textures).
 *
 * Public D3D9 only, no game content. Each check is red without the fix and
 * green with it:
 *  1) IDirect3DSurface9::LockRect with a sub-rect returns the offset pointer.
 *  2) IDirect3DSurface9::GetContainer returns the parent texture.
 *  3) IDirect3DDevice9::UpdateSurface allows a MANAGED destination.
 *  4) IDirect3DDevice9::GetRenderTargetData requires a SYSTEMMEM destination.
 *  5) IDirect3DDevice9::StretchRect with D3DTEXF_LINEAR on DXT1 is INVALIDCALL.
 *  6) IDirect3DTexture9::AddDirtyRect + UpdateTexture copies only the dirty area.
 */
// TEST: timeout=60
#include "test_d3d9_common.h"

#ifndef D3DTEXF_LINEAR
#define D3DTEXF_LINEAR 2u
#endif

static uint32_t surf_level(uint32_t dev, uint32_t tex, uint32_t level) {
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0;
    call("IDirect3DTexture9::GetSurfaceLevel", 3, (uint32_t[]){ tex, level, A(p) });
    return *p;
}

static void fill_surf(uint32_t surf, uint32_t color) {
    uint32_t *lr = (uint32_t *)hle_alloc(8);
    call("IDirect3DSurface9::LockRect", 4, (uint32_t[]){ surf, A(lr), 0, 0 });
    uint32_t pitch = lr[0];
    uint32_t bits = lr[1];
    /* 8x8 A8R8G8B8 assumed by the callers below. */
    for (int y = 0; y < 8; y++) {
        uint32_t *row = (uint32_t *)hle_ptr(bits + y * pitch);
        for (int x = 0; x < 8; x++) row[x] = color;
    }
    call("IDirect3DSurface9::UnlockRect", 1, (uint32_t[]){ surf });
}

static uint32_t read_texel(uint32_t surf, int x, int y) {
    uint32_t *lr = (uint32_t *)hle_alloc(8);
    call("IDirect3DSurface9::LockRect", 4, (uint32_t[]){ surf, A(lr), 0, 0 });
    uint32_t pitch = lr[0];
    uint32_t bits = lr[1];
    uint32_t v = *(uint32_t *)hle_ptr(bits + (uint32_t)y * pitch + (uint32_t)x * 4);
    call("IDirect3DSurface9::UnlockRect", 1, (uint32_t[]){ surf });
    return v;
}

int main(void) {
    uint32_t dev = make_device();
    if (!dev) return 1;

    /* 1) LockRect sub-rect offset (8x8 A8R8G8B8, rect [2,2,6,6]). */
    {
        uint32_t *pTex = (uint32_t *)hle_alloc(4); *pTex = 0;
        call("IDirect3DDevice9::CreateTexture", 9,
             (uint32_t[]){ dev, 8, 8, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, A(pTex), 0 });
        uint32_t tex = *pTex;
        ok("CreateTexture 8x8", tex != 0);
        uint32_t surf = surf_level(dev, tex, 0);
        ok("GetSurfaceLevel", surf != 0);
        uint32_t *lrFull = (uint32_t *)hle_alloc(8);
        call("IDirect3DSurface9::LockRect", 4, (uint32_t[]){ surf, A(lrFull), 0, 0 });
        uint32_t base = lrFull[1];
        uint32_t pitch = lrFull[0];
        call("IDirect3DSurface9::UnlockRect", 1, (uint32_t[]){ surf });
        int32_t *rc = (int32_t *)hle_alloc(16);
        rc[0] = 2; rc[1] = 2; rc[2] = 6; rc[3] = 6;
        uint32_t *lrSub = (uint32_t *)hle_alloc(8);
        uint32_t hr = call("IDirect3DSurface9::LockRect", 4,
                           (uint32_t[]){ surf, A(lrSub), A(rc), 0 });
        uint32_t sub = lrSub[1];
        ok("LockRect sub-rect offset", hr == D3D_OK && sub == base + 2 * pitch + 2 * 4);
        call("IDirect3DSurface9::UnlockRect", 1, (uint32_t[]){ surf });
        /* Out-of-bounds rect must fail, not hand out a wild pointer. */
        rc[0] = 6; rc[1] = 6; rc[2] = 20; rc[3] = 20;
        hr = call("IDirect3DSurface9::LockRect", 4,
                  (uint32_t[]){ surf, A(lrSub), A(rc), 0 });
        ok("LockRect OOB rect -> INVALIDCALL", hr == D3DERR_INVALIDCALL);
        call("IDirect3DTexture9::Release", 1, (uint32_t[]){ tex });
    }

    /* 2) GetContainer returns the parent texture. */
    {
        uint32_t *pTex = (uint32_t *)hle_alloc(4); *pTex = 0;
        call("IDirect3DDevice9::CreateTexture", 9,
             (uint32_t[]){ dev, 4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, A(pTex), 0 });
        uint32_t tex = *pTex;
        uint32_t surf = surf_level(dev, tex, 0);
        uint32_t *pCont = (uint32_t *)hle_alloc(4); *pCont = 0;
        uint32_t hr = call("IDirect3DSurface9::GetContainer", 3,
                           (uint32_t[]){ surf, 0, A(pCont) });
        ok("GetContainer returns parent texture", hr == D3D_OK && *pCont == tex);
        call("IDirect3DTexture9::Release", 1, (uint32_t[]){ tex });
    }

    /* 3) UpdateSurface to a MANAGED destination is allowed. */
    {
        uint32_t *pSrc = (uint32_t *)hle_alloc(4), *pDst = (uint32_t *)hle_alloc(4);
        *pSrc = *pDst = 0;
        call("IDirect3DDevice9::CreateOffscreenPlainSurface", 7,
             (uint32_t[]){ dev, 4, 4, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, A(pSrc), 0 });
        call("IDirect3DDevice9::CreateOffscreenPlainSurface", 7,
             (uint32_t[]){ dev, 4, 4, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, A(pDst), 0 });
        uint32_t hr = call("IDirect3DDevice9::UpdateSurface", 5,
                           (uint32_t[]){ dev, *pSrc, 0, *pDst, 0 });
        ok("UpdateSurface sysmem->managed", hr == D3D_OK);
        call("IDirect3DSurface9::Release", 1, (uint32_t[]){ *pSrc });
        call("IDirect3DSurface9::Release", 1, (uint32_t[]){ *pDst });
    }

    /* 4) GetRenderTargetData requires a SYSTEMMEM destination. */
    {
        uint32_t *pRT = (uint32_t *)hle_alloc(4), *pDst = (uint32_t *)hle_alloc(4);
        *pRT = *pDst = 0;
        call("IDirect3DDevice9::CreateRenderTarget", 9,
             (uint32_t[]){ dev, 32, 32, D3DFMT_A8R8G8B8, 0, 0, 0, A(pRT), 0 });
        call("IDirect3DDevice9::CreateOffscreenPlainSurface", 7,
             (uint32_t[]){ dev, 32, 32, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, A(pDst), 0 });
        uint32_t hr = call("IDirect3DDevice9::GetRenderTargetData", 3,
                           (uint32_t[]){ dev, *pRT, *pDst });
        ok("GetRenderTargetData to DEFAULT -> INVALIDCALL", hr == D3DERR_INVALIDCALL);
        call("IDirect3DSurface9::Release", 1, (uint32_t[]){ *pRT });
        call("IDirect3DSurface9::Release", 1, (uint32_t[]){ *pDst });
    }

    /* 5) StretchRect LINEAR on DXT1 is INVALIDCALL. */
    {
        uint32_t *pA = (uint32_t *)hle_alloc(4), *pB = (uint32_t *)hle_alloc(4);
        *pA = *pB = 0;
        call("IDirect3DDevice9::CreateOffscreenPlainSurface", 7,
             (uint32_t[]){ dev, 8, 8, D3DFMT_DXT1, D3DPOOL_SYSTEMMEM, A(pA), 0 });
        call("IDirect3DDevice9::CreateOffscreenPlainSurface", 7,
             (uint32_t[]){ dev, 8, 8, D3DFMT_DXT1, D3DPOOL_SYSTEMMEM, A(pB), 0 });
        uint32_t hr = call("IDirect3DDevice9::StretchRect", 6,
                           (uint32_t[]){ dev, *pA, 0, *pB, 0, D3DTEXF_LINEAR });
        ok("StretchRect DXT1 LINEAR -> INVALIDCALL", hr == D3DERR_INVALIDCALL);
        call("IDirect3DSurface9::Release", 1, (uint32_t[]){ *pA });
        call("IDirect3DSurface9::Release", 1, (uint32_t[]){ *pB });
    }

    /* 6) AddDirtyRect + UpdateTexture copies only the dirty area. */
    {
        uint32_t *pSrc = (uint32_t *)hle_alloc(4), *pDst = (uint32_t *)hle_alloc(4);
        *pSrc = *pDst = 0;
        call("IDirect3DDevice9::CreateTexture", 9,
             (uint32_t[]){ dev, 8, 8, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, A(pSrc), 0 });
        call("IDirect3DDevice9::CreateTexture", 9,
             (uint32_t[]){ dev, 8, 8, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, A(pDst), 0 });
        uint32_t src = *pSrc, dst = *pDst;
        fill_surf(surf_level(dev, dst, 0), 0xFF0000FFu); /* dst all blue */
        fill_surf(surf_level(dev, src, 0), 0xFF00FF00u); /* src all green */
        int32_t *rc = (int32_t *)hle_alloc(16);
        rc[0] = 0; rc[1] = 0; rc[2] = 4; rc[3] = 4;
        uint32_t hr = call("IDirect3DTexture9::AddDirtyRect", 2,
                           (uint32_t[]){ src, A(rc) });
        ok("AddDirtyRect", hr == D3D_OK);
        hr = call("IDirect3DDevice9::UpdateTexture", 3,
                  (uint32_t[]){ dev, src, dst });
        ok("UpdateTexture", hr == D3D_OK);
        uint32_t inside = read_texel(surf_level(dev, dst, 0), 1, 1);
        uint32_t outside = read_texel(surf_level(dev, dst, 0), 6, 6);
        ok("dirty inside copied", inside == 0xFF00FF00u);
        ok("dirty outside kept", outside == 0xFF0000FFu);
        call("IDirect3DTexture9::Release", 1, (uint32_t[]){ src });
        call("IDirect3DTexture9::Release", 1, (uint32_t[]){ dst });
    }

    printf(fails == 0 ? "test_d3d9_texturen_fix: OK\n" : "test_d3d9_texturen_fix: FAILED\n");
    return fails != 0;
}
