/*
 * test_d3d9_perf_split.c - HLE_PERF_SPLIT=1 attribution counters.
 *
 * The per-frame [perf] line counts buffer snapshot copies (cumulative).
 * Texture uploads (replaceRegion) were not counted at all, so a
 * loading-time log cannot tell streaming uploads apart from vertex/index
 * snapshot copies. This test covers the new counters behind the switch:
 * hle_d3d9_metal_upload_stats() must report texture uploads, and
 * hle_d3d9_metal_buffer_stats() the snapshot copies. Counting is always on
 * (two integer adds); only the extended "[perf] ... tex up/by" line itself
 * is gated behind HLE_PERF_SPLIT=1, the default output is byte-identical.
 */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails = 0;
static void ok(const char *name, int cond) {
    printf("  [%s] %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) fails++;
}
static uint32_t call(const char *name, int n, const uint32_t *a) {
    return hle_call_guest(hle_resolve(name), n, a);
}
#define A(p) hle_va(p)

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) {
        printf("  [FAIL] Metal backend available\n");
        return 1;
    }
    ok("Metal backend available", hle_d3d9_metal_is_active());

    uint64_t tu0 = 0, tb0 = 0, c0 = 0, b0 = 0;
    hle_d3d9_metal_upload_stats(&tu0, &tb0);
    hle_d3d9_metal_buffer_stats(&c0);
    (void)b0;
    ok("upload counters start at zero", tu0 == 0 && tb0 == 0);

    uint32_t a_create[1] = { 32 };
    uint32_t d3d9 = call("Direct3DCreate9", 1, a_create);
    ok("Direct3DCreate9", d3d9 != 0);

    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = 64; pp->BackBufferHeight = 64;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    uint32_t *pDev = (uint32_t *)hle_alloc(4);
    uint32_t a_cdev[7] = { d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, 0,
        D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pDev) };
    uint32_t hr = call("IDirect3D9::CreateDevice", 7, a_cdev);
    ok("CreateDevice", hr == D3D_OK && *pDev != 0);
    uint32_t dev = *pDev;

    /* One 4x2 texture upload: UnlockRect stages exactly one replaceRegion of
     * height*rowbytes. */
    uint32_t *pTex = (uint32_t *)hle_alloc(4);
    uint32_t a_ctex[9] = { dev, 4, 2, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, A(pTex), 0 };
    hr = call("IDirect3DDevice9::CreateTexture", 9, a_ctex);
    ok("CreateTexture(4x2)", hr == D3D_OK && *pTex != 0);
    uint32_t tex = *pTex;
    D3DLOCKED_RECT *lr = (D3DLOCKED_RECT *)hle_alloc(sizeof(*lr));
    hr = call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ tex, 0, A(lr), 0, 0 });
    ok("Texture::LockRect", hr == D3D_OK && lr->pBits != 0);
    memset(hle_ptr(lr->pBits), 0x7F, 4u * 4u * 2u);
    hr = call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ tex, 0 });
    ok("Texture::UnlockRect", hr == D3D_OK);

    uint64_t tu1 = 0, tb1 = 0;
    hle_d3d9_metal_upload_stats(&tu1, &tb1);
    ok("one texture upload counted", tu1 == tu0 + 1);
    ok("upload bytes counted (height*rowbytes)", tb1 > tb0);
    printf("    uploads=%llu bytes=%llu (rowbytes=%u)\n",
           (unsigned long long)(tu1 - tu0), (unsigned long long)(tb1 - tb0), lr->Pitch);
    ok("upload bytes match staged region", tb1 - tb0 == (uint64_t)2u * (uint64_t)lr->Pitch);

    /* A NOOVERWRITE rewrite must snapshot-copy at the rebind: plain
     * Lock/DISCARD renames the buffer (fresh storage needs no copy), while
     * NOOVERWRITE writes in place and bumps the generation, so the next bind
     * snapshots it to protect recorded draws. This is the classic D3D9
     * streaming pattern behind the production copy volumes. */
    uint32_t *pVB = (uint32_t *)hle_alloc(4);
    hr = call("IDirect3DDevice9::CreateVertexBuffer", 7,
              (uint32_t[]){ dev, 48, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 });
    ok("CreateVertexBuffer", hr == D3D_OK && *pVB != 0);
    uint32_t vb = *pVB;
    uint32_t *pData = (uint32_t *)hle_alloc(4);
    hr = call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ vb, 0, 48, A(pData), 0 });
    ok("VertexBuffer::Lock", hr == D3D_OK);
    memset(hle_ptr(*pData), 0, 48);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ vb });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, vb, 0, 16 });
    call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0x002u });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitive", 4,
         (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 1 });
    uint64_t c1 = 0;
    hle_d3d9_metal_buffer_stats(&c1);
    hr = call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ vb, 0, 48, A(pData), 0x1000 /* D3DLOCK_NOOVERWRITE */ });
    ok("VertexBuffer::Lock(2,NOOVERWRITE)", hr == D3D_OK);
    memset(hle_ptr(*pData), 0xFF, 48);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ vb });
    call("IDirect3DDevice9::DrawPrimitive", 4,
         (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 1 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    uint64_t c2 = 0;
    hle_d3d9_metal_buffer_stats(&c2);
    ok("snapshot copy counted at rebind", c2 > c1);
    printf("    snapshot copies=%llu\n", (unsigned long long)(c2 - c1));

    call("IDirect3DDevice9::Release", 1, (uint32_t[]){ dev });
    hle_d3d9_metal_shutdown_device();
    printf(fails ? "test_d3d9_perf_split: FAILED\n" : "test_d3d9_perf_split: OK\n");
    return fails != 0;
}
