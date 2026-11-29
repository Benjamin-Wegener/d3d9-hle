/*
 * test_d3d9_upload_in_scene.c - A resource upload between BeginScene and
 * EndScene must not swallow the draws that follow it. D3D9 permits
 * UpdateTexture inside a scene; the Metal backend has to keep a usable
 * render encoder for the rest of the scene.
 *
 * Own data only: two coloured quads and a hand-written 2x2 texture.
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

#define W 64
#define H 64

/* The backend's default vertex layout: float4 pos, float4 colour, float2 uv. */
typedef struct {
    float x, y, z, w;
    float r, g, b, a;
    float u, v;
} Vertex;

static Vertex vert(float px, float py, float r, float g, float b) {
    Vertex v;
    v.x = (px / (float)W) * 2.0f - 1.0f;
    v.y = 1.0f - (py / (float)H) * 2.0f;
    v.z = 0.5f; v.w = 1.0f;
    v.r = r; v.g = g; v.b = b; v.a = 1.0f;
    v.u = 0.0f; v.v = 0.0f;
    return v;
}

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) {
        printf("  [FAIL] Metal backend available\n");
        return 1;
    }
    ok("Metal backend available", hle_d3d9_metal_is_active());
    printf("=== Test: resource upload inside a D3D9 scene ===\n");

    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    ok("Direct3DCreate9", d3d9 != 0);

    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    uint32_t *pDev = (uint32_t *)hle_alloc(4);
    uint32_t hr = call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, 0,
                      D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pDev) });
    ok("CreateDevice", hr == D3D_OK && *pDev != 0);
    uint32_t dev = *pDev;

    uint32_t *pSrc = (uint32_t *)hle_alloc(4);
    hr = call("IDirect3DDevice9::CreateTexture", 9,
        (uint32_t[]){ dev, 2, 2, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, A(pSrc), 0 });
    ok("CreateTexture(SYSTEMMEM source)", hr == D3D_OK && *pSrc != 0);
    uint32_t src = *pSrc;
    uint32_t *pDst = (uint32_t *)hle_alloc(4);
    hr = call("IDirect3DDevice9::CreateTexture", 9,
        (uint32_t[]){ dev, 2, 2, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, A(pDst), 0 });
    ok("CreateTexture(DEFAULT destination)", hr == D3D_OK && *pDst != 0);
    uint32_t dst = *pDst;

    D3DLOCKED_RECT *lr = (D3DLOCKED_RECT *)hle_alloc(sizeof(*lr));
    hr = call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ src, 0, A(lr), 0, 0 });
    ok("LockRect(source)", hr == D3D_OK && lr->pBits != 0);
    uint32_t *texels = (uint32_t *)hle_ptr(lr->pBits);
    for (int i = 0; i < 4; i++) texels[i] = 0xFFFF00FFu;
    call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ src, 0 });

    uint32_t *pVB = (uint32_t *)hle_alloc(4);
    uint32_t vb_size = sizeof(Vertex) * 8;
    hr = call("IDirect3DDevice9::CreateVertexBuffer", 7,
        (uint32_t[]){ dev, vb_size, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 });
    ok("CreateVertexBuffer", hr == D3D_OK && *pVB != 0);
    uint32_t vb = *pVB;
    uint32_t *pData = (uint32_t *)hle_alloc(4);
    hr = call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ vb, 0, vb_size, A(pData), 0 });
    ok("VertexBuffer::Lock", hr == D3D_OK);
    Vertex *v = (Vertex *)hle_ptr(*pData);
    v[0] = vert(16.0f, 10.0f, 0, 1, 0);
    v[1] = vert(28.0f, 50.0f, 0, 1, 0);
    v[2] = vert( 4.0f, 50.0f, 0, 1, 0);
    v[3] = vert(16.0f, 10.0f, 0, 1, 0);
    v[4] = vert(48.0f, 10.0f, 1, 0, 1);
    v[5] = vert(60.0f, 50.0f, 1, 0, 1);
    v[6] = vert(36.0f, 50.0f, 1, 0, 1);
    v[7] = vert(48.0f, 10.0f, 1, 0, 1);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ vb });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, vb, 0, sizeof(Vertex) });
    call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0 });

    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    float z = 1.0f; uint32_t z_raw; memcpy(&z_raw, &z, 4);
    hr = call("IDirect3DDevice9::Clear", 7,
        (uint32_t[]){ dev, 0, 0, D3DCLEAR_TARGET, 0xFF000000u, z_raw, 0 });
    ok("Clear(black)", hr == D3D_OK);
    hr = call("IDirect3DDevice9::DrawPrimitive", 4,
        (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 1 });
    ok("DrawPrimitive(green bar)", hr == D3D_OK);

    hr = call("IDirect3DDevice9::UpdateTexture", 3, (uint32_t[]){ dev, src, dst });
    ok("UpdateTexture inside scene", hr == D3D_OK);
    hr = call("IDirect3DDevice9::DrawPrimitive", 4,
        (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 4, 1 });
    ok("DrawPrimitive(after upload)", hr == D3D_OK);
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });

    uint32_t pixels[W * H];
    ok("Metal readback", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W * 4) == 0);
    uint32_t bar = pixels[36 * W + 16];
    uint32_t after = pixels[36 * W + 48];
    ok("bar before upload == green", bar == 0xFF00FF00u);
    ok("quad after upload == magenta", after == 0xFFFF00FFu);
    if (bar != 0xFF00FF00u) printf("    bar got 0x%08X\n", bar);
    if (after != 0xFFFF00FFu) printf("    after got 0x%08X\n", after);

    call("IDirect3DVertexBuffer9::Release", 1, (uint32_t[]){ vb });
    call("IDirect3DTexture9::Release", 1, (uint32_t[]){ dst });
    call("IDirect3DTexture9::Release", 1, (uint32_t[]){ src });
    call("IDirect3DDevice9::Release", 1, (uint32_t[]){ dev });
    call("IDirect3D9::Release", 1, (uint32_t[]){ d3d9 });
    hle_d3d9_metal_shutdown_device();

    printf(fails == 0 ? "test_d3d9_upload_in_scene: OK\n"
                      : "test_d3d9_upload_in_scene: FAILED\n");
    return fails != 0;
}
