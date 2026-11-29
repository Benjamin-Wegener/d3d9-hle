/* Buffer renaming, step 1: several Lock/Draw sequences in one frame.
 * Each lock flag combination must draw the colour written after the lock:
 *   flags 0 (copy path), D3DLOCK_DISCARD (new storage),
 *   D3DLOCK_NOOVERWRITE (in place), then DrawPrimitiveUP.
 * Four quadrants are drawn so all four results are checked independently.
 */
#include "test_d3d9_common.h"

typedef struct {
    float x, y, z, rhw;
    uint32_t diffuse;
} VtxC;

static void quad(VtxC v[4], float x0, float y0, float x1, float y1, uint32_t color) {
    v[0].x=x0; v[0].y=y0; v[1].x=x1; v[1].y=y0;
    v[2].x=x1; v[2].y=y1; v[3].x=x0; v[3].y=y1;
    for (int i = 0; i < 4; i++) { v[i].z=0.5f; v[i].rhw=1.0f; v[i].diffuse=color; }
}

int main(void) {
    uint32_t dev = make_device();
    if (!dev) return 1;
    uint32_t bytes = (uint32_t)(4 * sizeof(VtxC));
    uint32_t *pVB = (uint32_t *)hle_alloc(4);
    ok("CreateVertexBuffer", call("IDirect3DDevice9::CreateVertexBuffer", 7,
       (uint32_t[]){ dev, bytes, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 }) == D3D_OK && *pVB);
    ok("SetFVF", call("IDirect3DDevice9::SetFVF", 2,
       (uint32_t[]){ dev, 0x004u | 0x040u }) == D3D_OK);
    ok("SetStreamSource", call("IDirect3DDevice9::SetStreamSource", 5,
       (uint32_t[]){ dev, 0, *pVB, 0, sizeof(VtxC) }) == D3D_OK);

    VtxC v[4];
    clear(dev, 0xFF000000u, 1, 1.0f);
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });

    /* 1. ordinary lock: the copy path */
    uint32_t *pData = (uint32_t *)hle_alloc(4);
    quad(v, 0.0f, 0.0f, 16.0f, 16.0f, 0xFFFF0000u);            /* top-left red */
    call("IDirect3DVertexBuffer9::Lock", 5,
         (uint32_t[]){ *pVB, 0, bytes, A(pData), 0 });
    memcpy(hle_ptr(*pData), v, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    ok("draw 1 (plain)", call("IDirect3DDevice9::DrawPrimitive", 4,
         (uint32_t[]){ dev, D3DPT_TRIANGLEFAN, 0, 2 }) == D3D_OK);

    /* 2. DISCARD: fresh storage, old draw keeps its snapshot */
    quad(v, 16.0f, 0.0f, 32.0f, 16.0f, 0xFF00FF00u);          /* top-right green */
    call("IDirect3DVertexBuffer9::Lock", 5,
         (uint32_t[]){ *pVB, 0, bytes, A(pData), D3DLOCK_DISCARD });
    ok("Lock(DISCARD)", hle_ptr(*pData) != NULL);
    memcpy(hle_ptr(*pData), v, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    call("IDirect3DDevice9::DrawPrimitive", 4,
         (uint32_t[]){ dev, D3DPT_TRIANGLEFAN, 0, 2 });

    /* 3. NOOVERWRITE: write in place */
    quad(v, 0.0f, 16.0f, 16.0f, 32.0f, 0xFF0000FFu);          /* bottom-left blue */
    call("IDirect3DVertexBuffer9::Lock", 5,
         (uint32_t[]){ *pVB, 0, bytes, A(pData), D3DLOCK_NOOVERWRITE });
    memcpy(hle_ptr(*pData), v, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    call("IDirect3DDevice9::DrawPrimitive", 4,
         (uint32_t[]){ dev, D3DPT_TRIANGLEFAN, 0, 2 });

    /* 4. DrawPrimitiveUP for the last quadrant (yellow) */
    VtxC up[6];
    quad(v, 16.0f, 16.0f, 32.0f, 32.0f, 0xFFFFFF00u);
    for (int i = 0; i < 4; i++) up[i] = v[i];
    up[4] = v[2]; up[5] = v[0];
    void *gpu_up = G_copy(up, sizeof up);
    call("IDirect3DDevice9::DrawPrimitiveUP", 5,
         (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 2, A(gpu_up), sizeof(VtxC) });

    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });

    uint32_t pixels[32 * 32];
    read_all(pixels);
    ok("plain lock draw: top-left red",   pixels[8 * 32 + 8] == 0xFFFF0000u);
    ok("DISCARD draw: top-right green",   pixels[8 * 32 + 24] == 0xFF00FF00u);
    ok("NOOVERWRITE draw: bottom-left blue", pixels[24 * 32 + 8] == 0xFF0000FFu);
    ok("DrawPrimitiveUP: bottom-right yellow", pixels[24 * 32 + 24] == 0xFFFFFF00u);
    if (pixels[8*32+8] != 0xFFFF0000u) printf("    TL 0x%08X\n", pixels[8*32+8]);
    if (pixels[8*32+24] != 0xFF00FF00u) printf("    TR 0x%08X\n", pixels[8*32+24]);
    if (pixels[24*32+8] != 0xFF0000FFu) printf("    BL 0x%08X\n", pixels[24*32+8]);
    if (pixels[24*32+24] != 0xFFFFFF00u) printf("    BR 0x%08X\n", pixels[24*32+24]);

    call("IDirect3DVertexBuffer9::Release", 1, (uint32_t[]){ *pVB });
    printf(fails == 0 ? "test_d3d9_buffer_discard: OK\n"
                      : "test_d3d9_buffer_discard: FAILED\n");
    return fails != 0;
}
