/* D3DRS_COLORWRITEENABLE = 0 is a valid public D3D9 mask meaning "protect all
 * colour channels" (d3d9types.h / IDirect3DDevice9::SetRenderState docs).
 * The HLE used `rs[168] ? rs[168] : 0xF`, turning 0 into the default 0xF.
 *
 * Expected values, worked out by hand from the public documentation:
 *   Clear color    0xFF0000FF (blue), vertex colour red (1,0,0,1).
 *   mask 0xF       -> all channels from red vertex:       0xFFFF0000.
 *   mask 0x1       -> same result (red channel only).
 *   mask 0x0       -> no channel written:     0xFF0000FF (unchanged blue).
 * The last case is red without the fix and green with it. */
#include "test_d3d9_common.h"

#define W 32
#define H 32
#define D3DRS_COLORWRITEENABLE 168u

static uint32_t get_rs(uint32_t dev, uint32_t rs) {
    uint32_t *v = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, rs, A(v) });
    return *v;
}
static void set_rs(uint32_t dev, uint32_t rs, uint32_t value) {
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, rs, value });
}
/* Clear first, then set the write mask: the mask governs DrawPrimitive, and
 * this keeps the expected clear colour independent of mask handling. */
static uint32_t draw_with_mask(uint32_t dev, uint32_t mask) {
    clear(dev, 0xFF0000FFu, D3DCLEAR_TARGET, 1.0f);
    set_rs(dev, D3DRS_COLORWRITEENABLE, mask);
    draw_triangle(dev, 0);
    uint32_t px[W * H];
    hle_d3d9_metal_read_pixels(0, 0, W, H, px, (uint32_t)(W * 4));
    return px[8 * W + 8];              /* inside the (4,4)-(28,4)-(4,28) triangle */
}

int main(void) {
    uint32_t dev = make_device();
    if (!dev) return 1;
    Vtx tri[3] = { vertex(4.0f, 4.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f),
                   vertex(28.0f, 4.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f),
                   vertex(4.0f, 28.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f) };
    uint32_t vb = make_vb(dev, tri, 3);
    ok("CreateVertexBuffer for write-mask draw", vb != 0);
    set_rs(dev, 7 /* D3DRS_ZENABLE */, 0);

    /* Control: the draw and the readback work with a normal mask. */
    set_rs(dev, D3DRS_COLORWRITEENABLE, 0xFu);
    ok("COLORWRITEENABLE=0xF roundtrip", get_rs(dev, D3DRS_COLORWRITEENABLE) == 0xFu);
    uint32_t full = draw_with_mask(dev, 0xFu);
    ok("control: full mask writes red over blue", full == 0xFFFF0000u);
    if (full != 0xFFFF0000u) printf("    full-mask pixel 0x%08X (want 0xFFFF0000)\n", full);

    uint32_t red_only = draw_with_mask(dev, 0x1u);
    ok("COLORWRITEENABLE=0x1 writes red only", red_only == 0xFFFF00FFu);
    if (red_only != 0xFFFF00FFu) printf("    red-only pixel 0x%08X (want 0xFFFF00FF)\n", red_only);

    /* The actual regression: 0 must survive as 0, not become 0xF. */
    set_rs(dev, D3DRS_COLORWRITEENABLE, 0u);
    ok("COLORWRITEENABLE=0 roundtrip", get_rs(dev, D3DRS_COLORWRITEENABLE) == 0u);
    uint32_t masked = draw_with_mask(dev, 0u);
    ok("COLORWRITEENABLE=0 protects all channels", masked == 0xFF0000FFu);
    if (masked != 0xFF0000FFu)
        printf("    masked pixel 0x%08X (want 0xFF0000FF)\n", masked);

    call("IDirect3DVertexBuffer9::Release", 1, (uint32_t[]){ vb });
    printf(fails == 0 ? "test_d3d9_colorwrite_zero: OK\n" : "test_d3d9_colorwrite_zero: FAILED\n");
    return fails != 0;
}
