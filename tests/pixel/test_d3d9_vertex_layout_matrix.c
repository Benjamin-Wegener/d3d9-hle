/* Matrix test: which combination of D3D9 stream byte offset, stride and
 * vertex declaration layout makes a translated-vertex-shader triangle land
 * where it should? One device, many draws, one pixel check per case.
 * This isolates the HLE vertex path used by skinned characters. */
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

static uint32_t make_decl(uint32_t dev, int rich) {
    D3DVERTEXELEMENT9 e[5];
    memset(e, 0, sizeof e);
    e[0].Type = 3; e[0].Usage = 0;                     /* POSITION0 float4 @0 */
    if (rich) {
        e[1].Offset = 16; e[1].Type = 3; e[1].Usage = 5; e[1].UsageIndex = 0;
        e[2].Offset = 32; e[2].Type = 3; e[2].Usage = 5; e[2].UsageIndex = 1;
        e[3].Offset = 48; e[3].Type = 4; e[3].Usage = 10;
    }
    e[rich ? 4 : 1].Stream = 0xFF; e[rich ? 4 : 1].Type = 17;
    void *g = G_copy(e, rich ? sizeof e : sizeof(D3DVERTEXELEMENT9) * 2);
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0;
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(g), A(p) });
    return *p;
}

int main(void) {
    uint32_t dev = make_device();
    if (!dev) return 1;
    uint32_t vs = make_shader(dev, 0, VS_POS, V0);
    uint32_t ps = make_shader(dev, 1, PS_COL, C0);
    ok("shaders", vs != 0 && ps != 0);
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, vs });
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
    uint32_t decl_simple = make_decl(dev, 0), decl_rich = make_decl(dev, 1);
    ok("declarations", decl_simple != 0 && decl_rich != 0);

    float green[4] = { 0, 1, 0, 1 };
    void *gg = G_copy(green, sizeof green);
    call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 0, A(gg), 1 });

    struct { uint32_t off, stride; int rich; const char *name; } cases[] = {
        { 0, 64, 0, "simple decl, stride64, off0" },
        { 0, 52, 0, "simple decl, stride52, off0" },
        { 12, 52, 0, "simple decl, stride52, off12(unaligned stride)" },
        { 12, 52, 0, "simple decl, stride52, off12" },
        { 16, 52, 0, "simple decl, stride52, off16" },
        { 20, 52, 1, "rich decl, stride52, off20" },
        { 48, 52, 1, "rich decl, stride52, off48" },
        { 0, 52, 1, "rich decl, stride52, off0" },
        { 16, 52, 1, "rich decl, stride52, off16(unaligned stride)" },
        { 12, 64, 1, "rich decl, stride64, off12(unaligned stride)" },
        { 12, 40, 0, "simple decl, stride40, off12" },
        { 1604144, 40, 1, "game offset 1604144 stride40" },
        { 6155000, 52, 1, "game offset 6155000 stride52" },
    };
    const unsigned n = sizeof cases / sizeof cases[0];
    const float pos[3][4] = { { -1, 1, 0.5f, 1 }, { 1, 1, 0.5f, 1 }, { -1, -1, 0.5f, 1 } };

    for (unsigned c = 0; c < n; c++) {
        uint32_t off = cases[c].off, stride = cases[c].stride;
        uint32_t bytes = off + 3 * stride;
        uint8_t *data = (uint8_t *)calloc(1, bytes);
        for (unsigned i = 0; i < 3; i++) memcpy(data + off + i * stride, pos[i], 16);
        uint32_t *pVB = (uint32_t *)hle_alloc(4);
        call("IDirect3DDevice9::CreateVertexBuffer", 7,
             (uint32_t[]){ dev, bytes, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 });
        uint32_t *pD = (uint32_t *)hle_alloc(4);
        call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pVB, 0, bytes, A(pD), 0 });
        memcpy(hle_ptr(*pD), data, bytes);
        call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
        call("IDirect3DDevice9::SetVertexDeclaration", 2,
             (uint32_t[]){ dev, cases[c].rich ? decl_rich : decl_simple });
        call("IDirect3DDevice9::SetStreamSource", 5,
             (uint32_t[]){ dev, 0, *pVB, off, stride });
        clear(dev, 0xFFFF0000u, 1, 1.0f);
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
        call("IDirect3DDevice9::DrawPrimitive", 4,
             (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 1 });
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
        uint32_t px = 0;
        hle_d3d9_metal_read_pixels(8, 8, 1, 1, &px, 4);
        int okcase = (px == 0xFF00FF00u);
        printf("  [%s] %s -> pixel 0x%08X\n", okcase ? "PASS" : "FAIL", cases[c].name, px);
        if (!okcase) fails++;
        free(data);
    }
    printf(fails == 0 ? "test_d3d9_vertex_layout_matrix: OK\n"
                      : "test_d3d9_vertex_layout_matrix: FAILED\n");
    return fails != 0;
}
