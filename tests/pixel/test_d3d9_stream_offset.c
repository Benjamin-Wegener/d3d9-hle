/* SetStreamSource OffsetInBytes applies to stream 0 as a BYTE offset.
 *
 * Public D3D9: vertex i of stream 0 is fetched at OffsetInBytes + i*Stride.
 * The offset is independent of Stride and need not be a multiple of it; a
 * declaration only gives element offsets inside the bound stride. Folding the
 * offset into vertexStart/baseVertex, or using the declaration's span as the
 * layout stride, reads wrong vertices: meshes disappear and stray geometry is
 * drawn.
 *
 * Two non-overlapping triangles use the same FVF (XYZRHW|DIFFUSE, natural
 * span 20 bytes) but SetStreamSource stride 40:
 *   - green: byte offset 12 (not a multiple of 40)
 *   - blue:  byte offset 160 (a multiple of 40, but still not 20)
 * Without the fix the green draw is refused and the blue draw is fetched with
 * a 20-byte Metal layout stride, so neither expected pixel is drawn. */
#include "test_d3d9_common.h"

#define FVF_XYZRHW_DIFFUSE 0x44u
#define GROUND 0xFFFF0000u           /* clear: red */
#define GREEN  0xFF00FF00u
#define BLUE   0xFF0000FFu

typedef struct {
    float x, y, z, rhw;
    uint32_t color;
} RhwVtx;

static void put_vertex(uint8_t *buf, uint32_t off, float x, float y, uint32_t color) {
    RhwVtx v;
    v.x = x; v.y = y; v.z = 0.5f; v.rhw = 1.0f; v.color = color;
    memcpy(buf + off, &v, sizeof v);
}

int main(void) {
    uint32_t dev = make_device();
    if (!dev) return 1;

    const uint32_t stride = 40, off_green = 12, off_blue = 160;
    uint32_t bytes = off_blue + 3 * stride;
    uint8_t *data = (uint8_t *)calloc(1, bytes);
    put_vertex(data, off_green + 0 * stride,  4,  4, GREEN);
    put_vertex(data, off_green + 1 * stride, 15, 14, GREEN);
    put_vertex(data, off_green + 2 * stride,  4, 14, GREEN);
    put_vertex(data, off_blue  + 0 * stride, 18, 18, BLUE);
    put_vertex(data, off_blue  + 1 * stride, 29, 28, BLUE);
    put_vertex(data, off_blue  + 2 * stride, 18, 28, BLUE);

    uint32_t *pVB = (uint32_t *)hle_alloc(4);
    uint32_t hr = call("IDirect3DDevice9::CreateVertexBuffer", 7,
                       (uint32_t[]){ dev, bytes, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 });
    ok("CreateVertexBuffer", hr == D3D_OK && *pVB);
    uint32_t *pData = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pVB, 0, bytes, A(pData), 0 });
    memcpy(hle_ptr(*pData), data, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });

    call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, FVF_XYZRHW_DIFFUSE });
    clear(dev, GROUND, 1, 1.0f);
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });

    call("IDirect3DDevice9::SetStreamSource", 5,
         (uint32_t[]){ dev, 0, *pVB, off_green, stride });
    hr = call("IDirect3DDevice9::DrawPrimitive", 4,
              (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 1 });
    ok("unaligned stream offset == D3D_OK", hr == D3D_OK);

    call("IDirect3DDevice9::SetStreamSource", 5,
         (uint32_t[]){ dev, 0, *pVB, off_blue, stride });
    hr = call("IDirect3DDevice9::DrawPrimitive", 4,
              (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 1 });
    ok("aligned stream offset == D3D_OK", hr == D3D_OK);
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });

    uint32_t pixels[32 * 32];
    read_all(pixels);
    uint32_t green = pixels[11 * 32 + 8];
    uint32_t blue = pixels[24 * 32 + 22];
    ok("byte offset 12/stride 40 draws green triangle", green == GREEN);
    if (green != GREEN) printf("    green pixel got 0x%08X\n", green);
    ok("byte offset 160/stride 40 draws blue triangle", blue == BLUE);
    if (blue != BLUE) printf("    blue pixel got 0x%08X\n", blue);
    ok("background untouched", pixels[2 * 32 + 2] == GROUND);

    free(data);
    printf(fails == 0 ? "test_d3d9_stream_offset: OK\n"
                      : "test_d3d9_stream_offset: FAILED\n");
    return fails != 0;
}
