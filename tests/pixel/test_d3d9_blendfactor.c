/*
 * test_d3d9_blendfactor.c - D3DRS_BLENDFACTOR / BLENDFACTOR-blend pixel test.
 *
 * Public D3D9 (d3d9types.h / MSDN): D3DRS_BLENDFACTOR (193) holds a D3DCOLOR
 * used by D3DBLEND_BLENDFACTOR (14) / D3DBLEND_INVBLENDFACTOR (15). The Metal
 * backend maps them to MTLBlendFactorBlendColor / OneMinusBlendColor and
 * uploads the factor via the encoder blend color. Before the fix the backend
 * mapped 14/15 (and 11) silently to One, so these pixels came out wrong.
 * D3DBLEND_BOTHSRCALPHA (12) / BOTHINVSRCALPHA (13) are obsolete with no
 * Metal equivalent: drawing with them must fail honestly (D3DERR_NOTAVAILABLE).
 * D3DRS_CLIPPING (136, default TRUE) gates the CLIPPLANEENABLE mask: with
 * CLIPPING=0 a set clip plane must not clip. All expectations are hand
 * computed from the public semantics, never read back from the implementation.
 */
#include "test_d3d9_common.h"

#define W 32
#define H 32
#define D3DRS_CLIPPING 136u
#define D3DRS_BLENDFACTOR 193u
#define D3DRS_CLIPPLANEENABLE 152u
#define D3DRS_SRCBLEND 19u
#define D3DRS_DESTBLEND 20u
#define D3DRS_ALPHABLENDENABLE 27u
#define D3DRS_LIGHTING 137u
#define D3DBLEND_ZERO 1u
#define D3DBLEND_ONE 2u
#define D3DBLEND_SRCALPHASAT 11u
#define D3DBLEND_BOTHSRCALPHA 12u
#define D3DBLEND_BOTHINVSRCALPHA 13u
#define D3DBLEND_BLENDFACTOR 14u
#define D3DBLEND_INVBLENDFACTOR 15u
#define D3DCULL_NONE 1u
#define D3DCULL_CCW 3u

static void rs(uint32_t dev, uint32_t s, uint32_t v) {
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, s, v });
}

/* Fullscreen white quad (two triangles), FFP vertex colour. */
static void draw_white_quad(uint32_t dev) {
    Vtx q[6] = {
        vertex(0, 0, 0.5f, 1, 1, 1, 1), vertex(32, 0, 0.5f, 1, 1, 1, 1),
        vertex(0, 32, 0.5f, 1, 1, 1, 1), vertex(0, 32, 0.5f, 1, 1, 1, 1),
        vertex(32, 0, 0.5f, 1, 1, 1, 1), vertex(32, 32, 0.5f, 1, 1, 1, 1)
    };
    uint32_t vb = make_vb(dev, q, 6);
    if (!vb) return;
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitive", 4,
         (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 2 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    call("IDirect3DVertexBuffer9::Release", 1, (uint32_t[]){ vb });
}

static int close3(uint32_t got, uint32_t want, int tol) {
    for (int s = 0; s < 24; s += 8) {
        int d = (int)((got >> s) & 255) - (int)((want >> s) & 255);
        if (d < -tol || d > tol) return 0;
    }
    return 1;
}

int main(void) {
    uint32_t dev = make_device();
    if (!dev) return 1;
    /* make_device already disables lighting and culling; be explicit about
     * what this test needs. */
    rs(dev, D3DRS_LIGHTING, 0);
    rs(dev, 22 /* CULLMODE */, D3DCULL_NONE);

    /* Public defaults on a fresh device (d3d9types.h / MSDN state tables). */
    {
        uint32_t *v = (uint32_t *)hle_alloc(4);
        call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, D3DRS_CLIPPING, A(v) });
        ok("default CLIPPING == TRUE", *v == 1u);
        call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, D3DRS_BLENDFACTOR, A(v) });
        ok("default BLENDFACTOR == 0xFFFFFFFF", *v == 0xFFFFFFFFu);
    }

    /* Invalid values are rejected (public docs: D3DERR_INVALIDCALL). */
    ok("SetRenderState(CULLMODE,0) invalid",
       call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 22, 0 }) == D3DERR_INVALIDCALL);
    ok("SetRenderState(CULLMODE,4) invalid",
       call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 22, 4 }) == D3DERR_INVALIDCALL);
    ok("SetRenderState(FILLMODE,0) invalid",
       call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 8, 0 }) == D3DERR_INVALIDCALL);
    ok("SetRenderState(SHADEMODE,4) invalid",
       call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 9, 4 }) == D3DERR_INVALIDCALL);
    ok("SetRenderState(ZENABLE,3) invalid",
       call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 7, 3 }) == D3DERR_INVALIDCALL);
    ok("SetRenderState(256,0) invalid state",
       call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 256, 0 }) == D3DERR_INVALIDCALL);
    ok("GetRenderState(256) invalid state",
       call("IDirect3DDevice9::GetRenderState", 3,
            (uint32_t[]){ dev, 256, A(hle_alloc(4)) }) == D3DERR_INVALIDCALL);
    /* Valid neighbours still accepted. */
    ok("SetRenderState(CULLMODE,CCW) accepted",
       call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 22, D3DCULL_CCW }) == D3D_OK);
    ok("SetRenderState(FILLMODE,SOLID) accepted",
       call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 8, 3 }) == D3D_OK);
    rs(dev, 22, D3DCULL_NONE);

    /* BLENDFACTOR pixel: white src * (0.5,0.5,0.5) over black = mid grey.
     * With the old mapping (BLENDFACTOR -> One) this came out white. */
    uint32_t pixels[W * H];
    rs(dev, D3DRS_ALPHABLENDENABLE, 1);
    rs(dev, D3DRS_SRCBLEND, D3DBLEND_BLENDFACTOR);
    rs(dev, D3DRS_DESTBLEND, D3DBLEND_ZERO);
    rs(dev, D3DRS_BLENDFACTOR, 0xFF808080u);
    clear(dev, 0xFF000000u, 1, 1.0f);
    draw_white_quad(dev);
    ok("Metal readback (blendfactor)", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W * 4) == 0);
    ok("BLENDFACTOR 0.5 white->grey", close3(pixels[16 * W + 16], 0xFF808080u, 4));
    if (!close3(pixels[16 * W + 16], 0xFF808080u, 4))
        printf("    got 0x%08X want ~0xFF808080\n", pixels[16 * W + 16]);

    /* INVBLENDFACTOR inverts per channel: white * (1-0.5, 1-0.25, 1-0.125)
     * = (0.5, 0.75, 0.875). With the old mapping (INVBLENDFACTOR -> One)
     * this came out white. */
    rs(dev, D3DRS_SRCBLEND, D3DBLEND_INVBLENDFACTOR);
    rs(dev, D3DRS_BLENDFACTOR, 0xFF804020u);
    clear(dev, 0xFF000000u, 1, 1.0f);
    draw_white_quad(dev);
    hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W * 4);
    ok("INVBLENDFACTOR white->(0.5,0.75,0.875)", close3(pixels[16 * W + 16], 0xFF80BFDFu, 4));
    if (!close3(pixels[16 * W + 16], 0xFF80BFDFu, 4))
        printf("    got 0x%08X want ~0xFF80BFDF\n", pixels[16 * W + 16]);

    /* SRCALPHASAT with opaque background: min(1, 1-1) = 0 -> black.
     * With the old mapping (One) this came out white. */
    rs(dev, D3DRS_SRCBLEND, D3DBLEND_SRCALPHASAT);
    rs(dev, D3DRS_DESTBLEND, D3DBLEND_ZERO);
    clear(dev, 0xFF000000u, 1, 1.0f);
    draw_white_quad(dev);
    hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W * 4);
    ok("SRCALPHASAT over opaque -> black", close3(pixels[16 * W + 16], 0xFF000000u, 2));
    if (!close3(pixels[16 * W + 16], 0xFF000000u, 2))
        printf("    got 0x%08X want 0xFF000000\n", pixels[16 * W + 16]);

    /* Obsolete D3DBLEND 12/13: valid enum values (Set accepts), but drawing
     * must fail honestly instead of rendering with a wrong factor. */
    ok("SetRenderState(SRCBLEND,BOTHSRCALPHA) accepted",
       call("IDirect3DDevice9::SetRenderState", 3,
            (uint32_t[]){ dev, D3DRS_SRCBLEND, D3DBLEND_BOTHSRCALPHA }) == D3D_OK);
    {
        Vtx q[3] = { vertex(0, 0, 0.5f, 1, 1, 1, 1), vertex(32, 0, 0.5f, 1, 1, 1, 1),
                     vertex(0, 32, 0.5f, 1, 1, 1, 1) };
        uint32_t vb = make_vb(dev, q, 3);
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
        uint32_t hr = call("IDirect3DDevice9::DrawPrimitive", 4,
                           (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 1 });
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
        ok("draw with BOTHSRCALPHA == D3DERR_NOTAVAILABLE", hr == D3DERR_NOTAVAILABLE);
        call("IDirect3DVertexBuffer9::Release", 1, (uint32_t[]){ vb });
    }
    rs(dev, D3DRS_SRCBLEND, D3DBLEND_ONE);
    rs(dev, D3DRS_DESTBLEND, D3DBLEND_ZERO);
    rs(dev, D3DRS_ALPHABLENDENABLE, 0);

    /* CLIPPING gates CLIPPLANEENABLE: plane x>=0 keeps the right half. */
    {
        Vtx v[3] = {
            vertex(-16.0f, 48.0f, 0.5f, 1, 1, 1, 1),
            vertex(48.0f, 48.0f, 0.5f, 1, 1, 1, 1),
            vertex(16.0f, -32.0f, 0.5f, 1, 1, 1, 1)
        };
        uint32_t vb = make_vb(dev, v, 3);
        const float keep_right[4] = { 1.0f, 0, 0, 0 };
        void *g = G_copy(keep_right, sizeof keep_right);
        call("IDirect3DDevice9::SetClipPlane", 3, (uint32_t[]){ dev, 0, A(g) });
        rs(dev, D3DRS_CLIPPLANEENABLE, 1);

        rs(dev, D3DRS_CLIPPING, 0);
        clear(dev, 0xFF000000u, 1, 1.0f);
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
        call("IDirect3DDevice9::DrawPrimitive", 4,
             (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 1 });
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
        hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W * 4);
        ok("CLIPPING=0: left visible", pixels[16 * W + 8] == 0xFFFFFFFFu);
        ok("CLIPPING=0: right visible", pixels[16 * W + 24] == 0xFFFFFFFFu);

        rs(dev, D3DRS_CLIPPING, 1);
        clear(dev, 0xFF000000u, 1, 1.0f);
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
        call("IDirect3DDevice9::DrawPrimitive", 4,
             (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 1 });
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
        hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W * 4);
        ok("CLIPPING=1: left clipped", pixels[16 * W + 8] == 0xFF000000u);
        ok("CLIPPING=1: right visible", pixels[16 * W + 24] == 0xFFFFFFFFu);
        if (pixels[16 * W + 8] != 0xFF000000u || pixels[16 * W + 24] != 0xFFFFFFFFu)
            printf("    got left=0x%08X right=0x%08X\n", pixels[16 * W + 8], pixels[16 * W + 24]);
        rs(dev, D3DRS_CLIPPLANEENABLE, 0);
        call("IDirect3DVertexBuffer9::Release", 1, (uint32_t[]){ vb });
    }

    call("IDirect3DDevice9::Release", 1, (uint32_t[]){ dev });
    hle_d3d9_metal_shutdown_device();
    printf(fails ? "test_d3d9_blendfactor: FAILED\n" : "test_d3d9_blendfactor: OK\n");
    return fails != 0;
}
