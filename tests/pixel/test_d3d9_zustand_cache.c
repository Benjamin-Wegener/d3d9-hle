/*
 * test_d3d9_zustand_cache.c - redundant-state pixel test on the real Metal GPU.
 *
 * Two coloured triangles are drawn in one scene. Between them, thousands of
 * SetRenderState / SetSamplerState / SetTextureStageState / SetTexture calls
 * repeat values that are already active. A broken cache must not change a
 * single pixel: the left triangle stays red, the right one blue, and the
 * background stays black. All drawing uses public D3D9 calls and the framebuffer
 * is read back from the Metal render target.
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

static int fails;
static void ok(const char *what, int cond) {
    printf("  [%s] %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) fails++;
}
static uint32_t call(const char *name, int n, const uint32_t *a) {
    return hle_call_guest(hle_resolve(name), n, a);
}
#define A(p) hle_va(p)
#define W 64
#define H 64

typedef struct {
    float x, y, z, w;
    float r, g, b, a;
    float u, v;
} Vertex;

static Vertex ndc_vertex(float px, float py, float r, float g, float b) {
    Vertex v;
    v.x = (px / (float)W) * 2.0f - 1.0f;
    v.y = 1.0f - (py / (float)H) * 2.0f;
    v.z = 0.5f; v.w = 1.0f;
    v.r = r; v.g = g; v.b = b; v.a = 1.0f;
    v.u = 0.0f; v.v = 0.0f;
    return v;
}

/* Every value below is set once before the first draw, then repeated. */
static void set_baseline_states(uint32_t dev) {
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 22, 0 }); /* CULLMODE=NONE */
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 27, 0 }); /* ALPHABLENDENABLE=off */
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev,  7, 0 }); /* ZENABLE=off */
    for (uint32_t stage = 0; stage < 2; stage++) {
        call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, stage, 1, 3 }); /* ADDRESSU=CLAMP */
        call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, stage, 5, 1 }); /* MAGFILTER=POINT */
        call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, stage, 6, 1 }); /* MINFILTER=POINT */
        call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, stage, 7, 0 }); /* MIPFILTER=NONE */
    }
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, 1, 1 }); /* COLOROP=SELECTARG1 */
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, 2, 1 }); /* COLORARG1=DIFFUSE */
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, 4, 1 }); /* ALPHAOP=SELECTARG1 */
    call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 0, 0 });
    call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 1, 0 });
}

static void redundant_state_storm(uint32_t dev, int rounds) {
    for (int i = 0; i < rounds; i++) {
        call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 22, 0 });
        call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 27, 0 });
        call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev,  7, 0 });
        call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, 0, 1, 3 });
        call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, 0, 5, 1 });
        call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, 0, 6, 1 });
        call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, 0, 7, 0 });
        call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, 1, 1, 3 });
        call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, 1, 1 });
        call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, 2, 1 });
        call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, 0, 4, 1 });
        call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 0, 0 });
        call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 1, 0 });
    }
}

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) {
        printf("  [FAIL] Metal backend available\n");
        return 1;
    }
    ok("Metal backend available", hle_d3d9_metal_is_active());
    printf("=== Test: 26000 redundant D3D9 states between two Metal draws ===\n");

    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    ok("Direct3DCreate9", d3d9 != 0);
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    uint32_t *pDev = (uint32_t *)hle_alloc(4); *pDev = 0;
    uint32_t hr = call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0,
                      D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pDev) });
    ok("CreateDevice", hr == D3D_OK && *pDev != 0);
    uint32_t dev = *pDev;

    const uint32_t vb_size = sizeof(Vertex) * 6;
    uint32_t *pVB = (uint32_t *)hle_alloc(4); *pVB = 0;
    hr = call("IDirect3DDevice9::CreateVertexBuffer", 7,
        (uint32_t[]){ dev, vb_size, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 });
    ok("CreateVertexBuffer", hr == D3D_OK && *pVB != 0);
    uint32_t vb = *pVB;
    uint32_t *pData = (uint32_t *)hle_alloc(4);
    ok("VertexBuffer::Lock", call("IDirect3DVertexBuffer9::Lock", 5,
        (uint32_t[]){ vb, 0, vb_size, A(pData), 0 }) == D3D_OK);
    Vertex *v = (Vertex *)hle_ptr(*pData);
    v[0] = ndc_vertex(20.0f, 10.0f, 1.0f, 0.0f, 0.0f); /* left triangle, red */
    v[1] = ndc_vertex(30.0f, 40.0f, 1.0f, 0.0f, 0.0f);
    v[2] = ndc_vertex(10.0f, 40.0f, 1.0f, 0.0f, 0.0f);
    v[3] = ndc_vertex(44.0f, 10.0f, 0.0f, 0.0f, 1.0f); /* right triangle, blue */
    v[4] = ndc_vertex(54.0f, 40.0f, 0.0f, 0.0f, 1.0f);
    v[5] = ndc_vertex(34.0f, 40.0f, 0.0f, 0.0f, 1.0f);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ vb });

    float z = 1.0f; uint32_t z_raw; memcpy(&z_raw, &z, 4);
    ok("Clear(black)", call("IDirect3DDevice9::Clear", 7,
        (uint32_t[]){ dev, 0, 0, D3DCLEAR_TARGET, 0xFF000000u, z_raw, 0 }) == D3D_OK);
    ok("SetStreamSource", call("IDirect3DDevice9::SetStreamSource", 5,
        (uint32_t[]){ dev, 0, vb, 0, sizeof(Vertex) }) == D3D_OK);
    call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0 });
    set_baseline_states(dev);

    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    ok("first DrawPrimitive", call("IDirect3DDevice9::DrawPrimitive", 4,
        (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 1 }) == D3D_OK);
    redundant_state_storm(dev, 2000); /* 13 calls x 2000 = 26000 redundant setters */
    ok("second DrawPrimitive", call("IDirect3DDevice9::DrawPrimitive", 4,
        (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 3, 1 }) == D3D_OK);
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });

    uint32_t pixels[W * H];
    ok("Metal readback", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W * 4) == 0);
    uint32_t left = pixels[20 * W + 20];
    uint32_t right = pixels[20 * W + 44];
    ok("left triangle still red after redundant states", left == 0xFFFF0000u);
    ok("right triangle still blue after redundant states", right == 0xFF0000FFu);
    if (left != 0xFFFF0000u) printf("    left got 0x%08X\n", left);
    if (right != 0xFF0000FFu) printf("    right got 0x%08X\n", right);
    int outside_ok = 1;
    const int px[4] = { 5, 60, 5, 60 }, py[4] = { 5, 5, 60, 60 };
    for (int i = 0; i < 4; i++)
        if (pixels[py[i] * W + px[i]] != 0xFF000000u) outside_ok = 0;
    ok("background still black", outside_ok);

    call("IDirect3DVertexBuffer9::Release", 1, (uint32_t[]){ vb });
    call("IDirect3DDevice9::Release", 1, (uint32_t[]){ dev });
    call("IDirect3D9::Release", 1, (uint32_t[]){ d3d9 });
    hle_d3d9_metal_shutdown_device();
    printf(fails ? "test_d3d9_zustand_cache: FAILED\n" : "test_d3d9_zustand_cache: OK\n");
    return fails != 0;
}
