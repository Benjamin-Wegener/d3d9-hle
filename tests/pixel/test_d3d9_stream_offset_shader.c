/* Stream-0 byte offsets with a vertex declaration + translated vertex shader,
 * as skinned characters use it: stride 52, an offset that is NOT a
 * multiple of 52, and an indexed draw. Vertex i must come from
 *   vb[OffsetInBytes + i * Stride]
 * independent of the declaration's own element span. If the offset is folded
 * into BaseVertexIndex or the layout stride is taken from the declaration,
 * the triangle is fetched from the wrong vertices and the centre pixel stays
 * background. */
#include "test_d3d9_common.h"

#define W 32
#define H 32
#define REG(t, n)  ((((uint32_t)(t) & 7u) << 28u) | ((((uint32_t)(t) >> 3u) & 3u) << 11u) | (uint32_t)(n))
#define DST(t, n)  (0x80000000u | REG(t, n) | (0xFu << 16u))
#define SRC(t, n)  (REG(t, n) | (0xE4u << 16u))
#define VS_POS  DST(4, 0)
#define PS_COL  DST(8, 0)
#define V0      SRC(1, 0)
#define C0      SRC(2, 0)
#define END     0x0000FFFFu

static uint32_t make_shader(uint32_t dev, int is_ps, uint32_t dst, uint32_t src) {
    uint32_t tokens[8] = { is_ps ? 0xFFFF0300u : 0xFFFE0300u,
                           0x02000001u, dst, src, END, 0, 0, 0 };
    uint32_t *g = (uint32_t *)G_copy(tokens, sizeof tokens);
    uint32_t *out = (uint32_t *)hle_alloc(4); *out = 0;
    call(is_ps ? "IDirect3DDevice9::CreatePixelShader"
               : "IDirect3DDevice9::CreateVertexShader",
         3, (uint32_t[]){ dev, A(g), A(out) });
    return *out;
}

int main(void) {
    uint32_t dev = make_device();
    if (!dev) return 1;

    uint32_t vs = make_shader(dev, 0, VS_POS, V0);
    uint32_t ps = make_shader(dev, 1, PS_COL, C0);
    ok("CreateVertexShader", vs != 0);
    ok("CreatePixelShader", ps != 0);
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, vs });
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });

    /* POSITION0 float4 @0, TEXCOORD0 float4 @16, TEXCOORD1 float4 @32,
     * COLOR0 @48 -> declaration span 52, same as the bound stream stride. */
    D3DVERTEXELEMENT9 elems[5];
    memset(elems, 0, sizeof elems);
    elems[0].Stream = 0; elems[0].Offset = 0;  elems[0].Type = 3; elems[0].Usage = 0; elems[0].UsageIndex = 0;
    elems[1].Stream = 0; elems[1].Offset = 16; elems[1].Type = 3; elems[1].Usage = 5; elems[1].UsageIndex = 0;
    elems[2].Stream = 0; elems[2].Offset = 32; elems[2].Type = 3; elems[2].Usage = 5; elems[2].UsageIndex = 1;
    elems[3].Stream = 0; elems[3].Offset = 48; elems[3].Type = 4; elems[3].Usage = 10; elems[3].UsageIndex = 0;
    elems[4].Stream = 0xFF; elems[4].Offset = 0; elems[4].Type = 17;
    void *elems_g = G_copy(elems, sizeof elems);
    uint32_t *pDecl = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(elems_g), A(pDecl) });
    ok("CreateVertexDeclaration", *pDecl != 0);
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pDecl });

    const uint32_t stride = 52, off = 12;   /* 4-byte aligned, NOT a multiple of stride */
    uint32_t bytes = off + 3 * stride;
    uint8_t *data = (uint8_t *)calloc(1, bytes);
    const float pos[3][4] = {
        { -1.0f,  1.0f, 0.5f, 1.0f },
        {  1.0f,  1.0f, 0.5f, 1.0f },
        { -1.0f, -1.0f, 0.5f, 1.0f }
    };
    for (unsigned i = 0; i < 3; i++) memcpy(data + off + i * stride, pos[i], 16);

    uint32_t *pVB = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer", 7,
         (uint32_t[]){ dev, bytes, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 });
    uint32_t *pData = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pVB, 0, bytes, A(pData), 0 });
    memcpy(hle_ptr(*pData), data, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    call("IDirect3DDevice9::SetStreamSource", 5,
         (uint32_t[]){ dev, 0, *pVB, off, stride });

    uint16_t indices[3] = { 0, 1, 2 };
    uint32_t *pIB = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateIndexBuffer", 7,
         (uint32_t[]){ dev, 6, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, A(pIB), 0 });
    uint32_t *pId = (uint32_t *)hle_alloc(4);
    call("IDirect3DIndexBuffer9::Lock", 5, (uint32_t[]){ *pIB, 0, 6, A(pId), 0 });
    memcpy(hle_ptr(*pId), indices, 6);
    call("IDirect3DIndexBuffer9::Unlock", 1, (uint32_t[]){ *pIB });
    call("IDirect3DDevice9::SetIndices", 2, (uint32_t[]){ dev, *pIB });

    float green[4] = { 0, 1, 0, 1 };
    void *gg = G_copy(green, sizeof green);
    call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
         (uint32_t[]){ dev, 0, A(gg), 1 });

    clear(dev, 0xFFFF0000u, 1, 1.0f);
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    uint32_t hr = call("IDirect3DDevice9::DrawIndexedPrimitive", 7,
                       (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1 });
    ok("DrawIndexedPrimitive with byte offset not a multiple of stride", hr == D3D_OK);
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });

    uint32_t px = 0;
    ok("readback", hle_d3d9_metal_read_pixels(8, 8, 1, 1, &px, 4) == 0);
    ok("vertex 0 read from offset+0*stride", px == 0xFF00FF00u);
    if (px != 0xFF00FF00u) printf("    pixel 0x%08X (want 0xFF00FF00)\n", px);
    uint32_t corner = 0;
    hle_d3d9_metal_read_pixels(30, 30, 1, 1, &corner, 4);
    ok("background untouched", corner == 0xFFFF0000u);

    free(data);
    printf(fails == 0 ? "test_d3d9_stream_offset_shader: OK\n"
                      : "test_d3d9_stream_offset_shader: FAILED\n");
    return fails != 0;
}
