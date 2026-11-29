/* IDirect3DDevice9::StretchRect filter test (public D3D9 semantics).
 *
 * d3d9types.h D3DTEXTUREFILTERTYPE: D3DTEXF_NONE=0, POINT=1, LINEAR=2.
 * A 16x16 source with a green left half and a black right half is stretched
 * to 32x32. At destination pixel (16,16) the sampling point is source (7.75,
 * 7.75): POINT picks source pixel 8 (black, 0xFF000000), LINEAR blends 25 %
 * of green pixel 7 with 75 % black -> G = 0.25*255 = 64 = 0x40, i.e.
 * 0xFF004000. The Sollwerte are derived by hand from the public filter rule,
 * not from the implementation. The LINEAR seam check is red without the fix
 * and green with it. */
#include "test_d3d9_common.h"

#define W 32
#define H 32
#define D3DTEXF_POINT  1u
#define D3DTEXF_LINEAR 2u

static int near_px(uint32_t got, uint32_t want, int tol) {
    for (int shift = 0; shift < 32; shift += 8) {
        int d = (int)((got >> shift) & 0xFFu) - (int)((want >> shift) & 0xFFu);
        if (d < -tol || d > tol) return 0;
    }
    return 1;
}

static uint32_t make_rt(uint32_t dev, uint32_t w, uint32_t h) {
    uint32_t *p = (uint32_t *)hle_alloc(4);
    *p = 0;
    call("IDirect3DDevice9::CreateRenderTarget", 9,
         (uint32_t[]){ dev, w, h, D3DFMT_A8R8G8B8, 0, 0, 1, A(p), 0 });
    return *p;
}

/* Stretch src[0..16)^2 into dst[0..32)^2 with the given public filter. */
static void stretch(uint32_t dev, uint32_t src, uint32_t dst, uint32_t filter) {
    int32_t *sr = (int32_t *)hle_alloc(16);
    sr[0] = 0; sr[1] = 0; sr[2] = 16; sr[3] = 16;
    int32_t *dr = (int32_t *)hle_alloc(16);
    dr[0] = 0; dr[1] = 0; dr[2] = W; dr[3] = H;
    call("IDirect3DDevice9::StretchRect", 6,
         (uint32_t[]){ dev, src, A(sr), dst, A(dr), filter });
}

static void read_dst(uint32_t dev, uint32_t dst, uint32_t *px) {
    call("IDirect3DDevice9::SetRenderTarget", 3, (uint32_t[]){ dev, 0, dst });
    ok("Metal readback of StretchRect target",
       hle_d3d9_metal_read_pixels(0, 0, W, H, px, (uint32_t)(W * 4)) == 0);
}

int main(void) {
    uint32_t dev = make_device();
    if (!dev) return 1;

    uint32_t src = make_rt(dev, 16, 16);
    uint32_t dst = make_rt(dev, W, H);
    ok("CreateRenderTarget 16x16 source", src != 0);
    ok("CreateRenderTarget 32x32 dest", dst != 0);
    if (!src || !dst) return 1;

    call("IDirect3DDevice9::SetRenderTarget", 3, (uint32_t[]){ dev, 0, src });
    clear(dev, 0xFF00FF00u, D3DCLEAR_TARGET, 1.0f);
    int32_t *half = (int32_t *)hle_alloc(16);
    half[0] = 8; half[1] = 0; half[2] = 16; half[3] = 16;
    call("IDirect3DDevice9::ColorFill", 4, (uint32_t[]){ dev, src, A(half), 0xFF000000u });

    uint32_t px[W * H];
    uint32_t seam_point = 0, seam_linear = 0;

    const uint32_t filters[2] = { D3DTEXF_POINT, D3DTEXF_LINEAR };
    for (unsigned i = 0; i < 2; i++) {
        call("IDirect3DDevice9::SetRenderTarget", 3, (uint32_t[]){ dev, 0, dst });
        clear(dev, 0xFF000000u, D3DCLEAR_TARGET, 1.0f);
        stretch(dev, src, dst, filters[i]);
        read_dst(dev, dst, px);
        if (filters[i] == D3DTEXF_POINT) {
            seam_point = px[16 * W + 16];
            ok("POINT left interior green", near_px(px[8 * W + 8], 0xFF00FF00u, 3));
            ok("POINT seam is black (source x=8)", seam_point == 0xFF000000u);
            if (seam_point != 0xFF000000u)
                printf("    POINT seam 0x%08X (want 0xFF000000)\n", seam_point);
        } else {
            seam_linear = px[16 * W + 16];
            ok("LINEAR left interior green", near_px(px[8 * W + 8], 0xFF00FF00u, 3));
            ok("LINEAR right interior black", near_px(px[16 * W + 24], 0xFF000000u, 3));
            ok("LINEAR seam blends green and black (want ~0xFF004000)",
               near_px(seam_linear, 0xFF004000u, 12));
            if (!near_px(seam_linear, 0xFF004000u, 12))
                printf("    LINEAR seam 0x%08X (want ~0xFF004000)\n", seam_linear);
        }
    }
    ok("POINT and LINEAR are distinguishable", seam_point != seam_linear);

    /* Public StretchRect accepts only NONE/POINT/LINEAR; an unknown filter
     * must be refused instead of silently doing a nearest-neighbour copy. */
    ok("StretchRect filter 42 -> D3DERR_INVALIDCALL",
       call("IDirect3DDevice9::StretchRect", 6,
            (uint32_t[]){ dev, src, 0, dst, 0, 42u }) == D3DERR_INVALIDCALL);

    call("IDirect3DSurface9::Release", 1, (uint32_t[]){ src });
    call("IDirect3DSurface9::Release", 1, (uint32_t[]){ dst });
    printf(fails == 0 ? "test_d3d9_stretchrect_linear: OK\n"
                      : "test_d3d9_stretchrect_linear: FAILED\n");
    return fails != 0;
}
