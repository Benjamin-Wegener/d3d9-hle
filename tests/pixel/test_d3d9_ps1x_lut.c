/* ps_1_1 colour-lookup pass on real Metal, as a post-processing pass draws
 * it: a pre-transformed quad (FVF XYZRHW|DIFFUSE|TEX1, no vertex shader),
 * tex t0, texreg2ar/texreg2gb into three lookup textures, result in r0.
 * The lookup tables map red -> 255-red, green -> green/2, blue -> blue, so
 * the expected colour follows from the public D3D9 rules alone. */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { {0,0} };
const uint32_t recomp_dispatch_count = 0;
static int fails;
static uint32_t dev;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)
#define W 32
#define H 32

/* A 2D A8R8G8B8 texture filled from texel(i). */
static uint32_t make_tex(uint32_t w, uint32_t h, uint32_t (*texel)(uint32_t)) {
    uint32_t *pt = (uint32_t *)hle_alloc(4); *pt = 0;
    call("IDirect3DDevice9::CreateTexture", 9,
         (uint32_t[]){ dev, w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, A(pt), 0 });
    uint32_t *lr = (uint32_t *)hle_alloc(8);
    call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ *pt, 0, A(lr), 0, 0 });
    uint32_t pitch = lr[0], bits = lr[1];
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            MEM32(bits + y * pitch + 4 * x) = texel(w == 1 ? y : x);
    call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ *pt, 0 });
    return *pt;
}
static uint32_t scene_texel(uint32_t i) { (void)i; return 0xFF4080C0u; }        /* r 64, g 128, b 192 */
static uint32_t lut_red(uint32_t i)   { return (255u - i) << 16; }
static uint32_t lut_green(uint32_t i) { return (i / 2u) << 8; }
static uint32_t lut_blue(uint32_t i)  { return i; }

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { ok("Metal", 0); return 1; }
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1; pp->Windowed = 1;
    uint32_t *pd = (uint32_t *)hle_alloc(4); *pd = 0;
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
       (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pd) }) == 0u && *pd);
    if (!*pd) return 1;
    dev = *pd;

    /* ps_1_1: tex t0; texreg2ar t1,t0; texreg2gb t2,t0; texreg2gb t3,t0;
     * add r0.rgb,t1,t3; add r0.rgb,r0,t2; +mov r0.a,v0.a */
    static const uint32_t code[] = {
        0xffff0101, 0x42, 0xb00f0000, 0x45, 0xb00f0001, 0xb0e40000,
        0x46, 0xb00f0002, 0xb0e40000, 0x46, 0xb00f0003, 0xb0e40000,
        0x02, 0x80070000, 0xb0e40001, 0xb0e40003, 0x02, 0x80070000, 0x80e40000, 0xb0e40002,
        0x40000001, 0x80080000, 0x90ff0000, 0x0000ffff };
    uint32_t *g = (uint32_t *)hle_alloc(sizeof code); memcpy(g, code, sizeof code);
    uint32_t *pps = (uint32_t *)hle_alloc(4); *pps = 0;
    ok("CreatePixelShader(ps_1_1)", call("IDirect3DDevice9::CreatePixelShader", 3,
       (uint32_t[]){ dev, A(g), A(pps) }) == 0u && *pps);

    uint32_t scene = make_tex(4, 4, scene_texel);
    uint32_t tr = make_tex(1, 256, lut_red), tg = make_tex(256, 1, lut_green), tb = make_tex(1, 256, lut_blue);
    uint32_t tex[4] = { scene, tr, tg, tb };
    for (uint32_t i = 0; i < 4; i++) {
        call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, i, tex[i] });
        for (uint32_t s = 1; s <= 2; s++)      /* ADDRESSU/V = CLAMP */
            call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, i, s, 3 });
        for (uint32_t s = 5; s <= 6; s++)      /* MAG/MIN = POINT */
            call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, i, s, 1 });
    }

    /* x y z rhw, diffuse, u v */
    uint32_t *pvb = (uint32_t *)hle_alloc(4); *pvb = 0;
    call("IDirect3DDevice9::CreateVertexBuffer", 7, (uint32_t[]){ dev, 4 * 28, 0, 0x144, 1, A(pvb), 0 });
    uint32_t *pl = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pvb, 0, 4 * 28, A(pl), 0 });
    const float q[4][4] = { {0,0,0,0}, {W,0,1,0}, {0,H,0,1}, {W,H,1,1} };
    for (int i = 0; i < 4; i++) {
        float *v = (float *)hle_ptr(*pl + (uint32_t)i * 28u);
        v[0] = q[i][0] - 0.5f; v[1] = q[i][1] - 0.5f; v[2] = 0.0f; v[3] = 1.0f;
        uint32_t white = 0xFFFFFFFFu; memcpy(v + 4, &white, 4);
        v[5] = q[i][2]; v[6] = q[i][3];
    }
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pvb });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, *pvb, 0, 28 });
    call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0x144 });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 7, 0 });    /* ZENABLE off */
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 22, 1 });   /* CULL none */
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, 0 });
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, *pps });
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFF202020u, 0, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    ok("DrawPrimitive", call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 5, 0, 2 }) == 0u);
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });

    uint32_t got = 0;
    hle_d3d9_metal_read_pixels(W / 2, H / 2, 1, 1, &got, 4);
    int r = (got >> 16) & 255, gg = (got >> 8) & 255, b = got & 255;
    /* red 64 -> 191, green 128 -> 64, blue 192 -> 192 */
    ok("lookup result at the centre", r >= 189 && r <= 193 && gg >= 62 && gg <= 66 && b >= 190 && b <= 194);
    printf("    got rgb %d %d %d (want 191 64 192)\n", r, gg, b);

    printf(fails == 0 ? "test_d3d9_ps1x_lut: OK\n" : "test_d3d9_ps1x_lut: FAILED\n");
    return fails != 0;
}
