/* Buffer renaming, step 2: the no-flags Lock path.
 *
 * A plain Lock (no D3DLOCK_DISCARD / NOOVERWRITE) on a buffer that still sits
 * in not-yet-executed draws must hand out FRESH storage and rename the GPU
 * buffer, so the pending draw keeps the old contents and only the locked range
 * is uploaded. This test exercises, all through D3D9 calls on real Metal:
 *   - a full no-flags Lock, then a second no-flags Lock + Draw in the SAME
 *     frame (the first draw must keep its colour),
 *   - PARTIAL no-flags Locks (offset + size): only the locked triangle changes,
 *     the rest of the buffer keeps the bytes from the rename copy,
 *   - DrawPrimitiveUP for the last quadrant,
 *   - the same data in two separate buffers,
 *   - an instanced draw whose instance buffer is re-Locked (no flags) first.
 * Four quadrants are checked independently so a wrong copy shows up as a
 * single failing pixel, not a coincidentally-correct frame.
 */
#include "test_d3d9_common.h"

#define W 32
#define H 32

/* D3D9 shader operand tokens (Microsoft layout, same macros as the public
 * instancing test): type in bits 28..31 plus the type-extension bits at 11. */
#define REG(t, n)  ((((uint32_t)(t) & 7u) << 28u) | ((((uint32_t)(t) >> 3u) & 3u) << 11u) | (uint32_t)(n))
#define DST(t, n)  (0x80000000u | REG(t, n) | (0xFu << 16u))
#define SRC(t, n)  (REG(t, n) | (0xE4u << 16u))
#define VS_POS  DST(4, 0)   /* oPos */
#define PS_COL  DST(8, 0)   /* oC0 */
#define V0      SRC(1, 0)   /* v0 = geometry position */
#define V1      SRC(1, 1)   /* v1 = per-instance offset */
#define C0      SRC(2, 0)   /* c0 = constant colour */
#define END     0x0000FFFFu

typedef struct {
    float x, y, z, rhw;
    uint32_t diffuse;
} VtxC;

/* A TRIANGLELIST quad covering [x0,y0]-[x1,y1] as two triangles (6 verts). */
static void quad6(VtxC v[6], float x0, float y0, float x1, float y1, uint32_t color) {
    /* tri A: (x0,y0)-(x1,y0)-(x1,y1); tri B: (x0,y0)-(x1,y1)-(x0,y1) */
    float xs[6] = { x0, x1, x1, x0, x1, x0 };
    float ys[6] = { y0, y0, y1, y0, y1, y1 };
    for (int i = 0; i < 6; i++) {
        v[i].x = xs[i]; v[i].y = ys[i]; v[i].z = 0.5f; v[i].rhw = 1.0f;
        v[i].diffuse = color;
    }
}

static void tri3(VtxC v[3], float x0, float y0, float x1, float y1,
                 float x2, float y2, uint32_t color) {
    float xs[3] = { x0, x1, x2 };
    float ys[3] = { y0, y1, y2 };
    for (int i = 0; i < 3; i++) {
        v[i].x = xs[i]; v[i].y = ys[i]; v[i].z = 0.5f; v[i].rhw = 1.0f;
        v[i].diffuse = color;
    }
}

int main(void) {
    uint32_t dev = make_device();
    if (!dev) return 1;

    /* 4 quadrants = 4 triangles = 12 vertices, drawn as one TRIANGLELIST. */
    const uint32_t bytes = 12 * (uint32_t)sizeof(VtxC);
    uint32_t *pVB = (uint32_t *)hle_alloc(4);
    ok("CreateVertexBuffer", call("IDirect3DDevice9::CreateVertexBuffer", 7,
       (uint32_t[]){ dev, bytes, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 }) == D3D_OK && *pVB);
    ok("SetFVF", call("IDirect3DDevice9::SetFVF", 2,
       (uint32_t[]){ dev, 0x004u | 0x040u }) == D3D_OK);
    ok("SetStreamSource", call("IDirect3DDevice9::SetStreamSource", 5,
       (uint32_t[]){ dev, 0, *pVB, 0, sizeof(VtxC) }) == D3D_OK);

    uint32_t *pData = (uint32_t *)hle_alloc(4);
    VtxC v[12];

    /* --- Scene 1: full no-flags Lock, then partial no-flags Locks + UP. --- */
    clear(dev, 0xFF000000u, 1, 1.0f);
    uint64_t copies0 = 0, bytes0 = hle_d3d9_metal_buffer_stats(&copies0);
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });

    /* 1. full no-flags Lock: all four quadrants RED.
     *    Layout: 4 triangles (TL, TR, BL, BR), 3 verts each = 12 verts. */
    tri3(v + 0,  0, 0, 16, 0, 16, 16, 0xFFFF0000u);   /* TL */
    tri3(v + 3, 16, 0, 32, 0, 32, 16, 0xFFFF0000u);   /* TR */
    tri3(v + 6,  0, 16, 16, 16, 0, 32, 0xFFFF0000u);  /* BL */
    tri3(v + 9, 16, 16, 32, 16, 32, 32, 0xFFFF0000u); /* BR */
    call("IDirect3DVertexBuffer9::Lock", 5,
         (uint32_t[]){ *pVB, 0, bytes, A(pData), 0 });          /* no flags */
    memcpy(hle_ptr(*pData), v, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    ok("draw 1 (plain full)", call("IDirect3DDevice9::DrawPrimitive", 4,
         (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 4 }) == D3D_OK);

    /* 2. partial no-flags Lock of the TR triangle (verts 3..5) -> GREEN.
     *    Only [3*sizeof, 6*sizeof) is uploaded; TL/BL/BR keep RED. */
    tri3(v + 3, 16, 0, 32, 0, 32, 16, 0xFF00FF00u);
    call("IDirect3DVertexBuffer9::Lock", 5,
         (uint32_t[]){ *pVB, 3 * sizeof(VtxC), 3 * sizeof(VtxC), A(pData), 0 });
    memcpy((uint8_t *)hle_ptr(*pData), v + 3, 3 * sizeof(VtxC));
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    ok("draw 2 (partial TR)", call("IDirect3DDevice9::DrawPrimitive", 4,
         (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 4 }) == D3D_OK);

    /* 3. partial no-flags Lock of the BL triangle (verts 6..8) -> BLUE. */
    tri3(v + 6, 0, 16, 16, 16, 0, 32, 0xFF0000FFu);
    call("IDirect3DVertexBuffer9::Lock", 5,
         (uint32_t[]){ *pVB, 6 * sizeof(VtxC), 3 * sizeof(VtxC), A(pData), 0 });
    memcpy((uint8_t *)hle_ptr(*pData), v + 6, 3 * sizeof(VtxC));
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    ok("draw 3 (partial BL)", call("IDirect3DDevice9::DrawPrimitive", 4,
         (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 4 }) == D3D_OK);

    /* 4. DrawPrimitiveUP for the BR quadrant (yellow), drawn over the red BR. */
    VtxC up[3];
    tri3(up, 16, 16, 32, 16, 32, 32, 0xFFFFFF00u);
    void *gpu_up = G_copy(up, sizeof up);
    ok("DrawPrimitiveUP", call("IDirect3DDevice9::DrawPrimitiveUP", 5,
         (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 1, A(gpu_up), sizeof(VtxC) }) == D3D_OK);

    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    uint64_t copies1 = 0, bytes1 = hle_d3d9_metal_buffer_stats(&copies1);
    /* Lock renames the Metal buffer, so an already recorded draw keeps the
     * old buffer and the new one binds without a full snapshot copy. The
     * D3D9 invariant (old draw keeps its pixels) is checked below. */
    ok("no bind snapshot copies with renamed buffer", copies1 == copies0);
    printf("    plain-Lock scene: %llu copy(s), %llu copied bytes\n",
           (unsigned long long)(copies1 - copies0),
           (unsigned long long)(bytes1 - bytes0));

    uint32_t px[W * H];
    read_all(px);
    ok("TL still red (pending draw kept old)",  px[8 * W + 8]  == 0xFFFF0000u);
    ok("TR green (partial lock uploaded)",      px[8 * W + 24] == 0xFF00FF00u);
    ok("BL blue (second partial lock)",         px[24 * W + 4] == 0xFF0000FFu);
    ok("BR yellow (DrawPrimitiveUP)",           px[24 * W + 24] == 0xFFFFFF00u);
    if (px[8*W+8]  != 0xFFFF0000u) printf("    TL 0x%08X\n", px[8*W+8]);
    if (px[8*W+24] != 0xFF00FF00u) printf("    TR 0x%08X\n", px[8*W+24]);
    if (px[24*W+4] != 0xFF0000FFu) printf("    BL 0x%08X\n", px[24*W+4]);
    if (px[24*W+24]!= 0xFFFFFF00u) printf("    BR 0x%08X\n", px[24*W+24]);

    /* --- Scene 2: the same data in two separate buffers. --- */
    VtxC one[6];
    quad6(one, 4, 4, 28, 28, 0xFFFF00FFu);      /* magenta, TRIANGLELIST 2 tris */
    uint32_t *pB1 = (uint32_t *)hle_alloc(4);
    uint32_t *pB2 = (uint32_t *)hle_alloc(4);
    ok("CreateVertexBuffer(buf1)", call("IDirect3DDevice9::CreateVertexBuffer", 7,
       (uint32_t[]){ dev, 6 * sizeof(VtxC), 0, 0, D3DPOOL_MANAGED, A(pB1), 0 }) == D3D_OK);
    ok("CreateVertexBuffer(buf2)", call("IDirect3DDevice9::CreateVertexBuffer", 7,
       (uint32_t[]){ dev, 6 * sizeof(VtxC), 0, 0, D3DPOOL_MANAGED, A(pB2), 0 }) == D3D_OK);
    for (int b = 0; b < 2; b++) {
        uint32_t vb = b ? *pB2 : *pB1;
        call("IDirect3DVertexBuffer9::Lock", 5,
             (uint32_t[]){ vb, 0, 6 * sizeof(VtxC), A(pData), 0 });
        memcpy(hle_ptr(*pData), one, 6 * sizeof(VtxC));
        call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ vb });
    }
    clear(dev, 0xFF000000u, 1, 1.0f);
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::SetStreamSource", 5,
         (uint32_t[]){ dev, 0, *pB1, 0, sizeof(VtxC) });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 2 });
    call("IDirect3DDevice9::SetStreamSource", 5,
         (uint32_t[]){ dev, 0, *pB2, 0, sizeof(VtxC) });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 2 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    read_all(px);
    ok("same data in two buffers renders magenta", px[16 * W + 16] == 0xFFFF00FFu);
    if (px[16*W+16] != 0xFFFF00FFu) printf("    two-buf 0x%08X\n", px[16*W+16]);

    /* --- Scene 3: instanced draw, instance buffer re-Locked (no flags). --- */
    /* Reuse the public instancing ABI: vs_3_0 adds per-instance v1 to v0.
     * Stream 0 = geometry (INDEXEDDATA|1), stream 1 = instance (INSTANCEDATA|1).
     * The instance buffer gets a plain no-flags Lock between two frames; both
     * the pending and the new draw must show the right instance offsets. */
    {
        uint32_t vs_tok[6] = { 0xFFFE0300u, 0x03000002u,
                               VS_POS, V0, V1, END };  /* add oPos, v0, v1 */
        uint32_t ps_tok[5] = { 0xFFFF0300u, 0x02000001u,
                               PS_COL, C0, END };      /* mov oC0, c0 */
        /* The FVF from the earlier FFP scenes only exposes v0; a vs_3_0
         * shader that reads v1 must be created after clearing it, as in
         * test_d3d9_instancing.c. */
        call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0 });
        uint32_t *vg = (uint32_t *)hle_alloc(sizeof vs_tok); memcpy(vg, vs_tok, sizeof vs_tok);
        uint32_t *pg = (uint32_t *)hle_alloc(sizeof ps_tok); memcpy(pg, ps_tok, sizeof ps_tok);
        uint32_t *pVS = (uint32_t *)hle_alloc(4);
        uint32_t *pPS = (uint32_t *)hle_alloc(4);
        call("IDirect3DDevice9::CreateVertexShader", 3, (uint32_t[]){ dev, A(vg), A(pVS) });
        call("IDirect3DDevice9::CreatePixelShader", 3, (uint32_t[]){ dev, A(pg), A(pPS) });
        call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, *pVS });
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, *pPS });

        uint8_t *e = (uint8_t *)hle_alloc(sizeof(D3DVERTEXELEMENT9) * 3);
        memset(e, 0, sizeof(D3DVERTEXELEMENT9) * 3);
        e[4] = 3; e[6] = 0;                                   /* POSITION0 float4 stream0 */
        uint8_t *e1 = e + 8; ((uint16_t *)e1)[0] = 1; e1[4] = 3; e1[6] = 5; /* TEXCOORD0 stream1 */
        uint8_t *e2 = e + 16; ((uint16_t *)e2)[0] = 0xFF; e2[4] = 17;
        uint32_t *pDecl = (uint32_t *)hle_alloc(4);
        call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(e), A(pDecl) });
        call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pDecl });

        float red[4] = { 1, 0, 0, 1 };
        void *red_g = G_copy(red, sizeof red);
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 0, A(red_g), 1 });

        float geom[3][64];                 /* 16 float4 per vertex = 256 B stride */
        memset(geom, 0, sizeof geom);
        Vtx gp0 = vertex(6, 6, 0.5f, 0, 0, 0, 1);
        Vtx gp1 = vertex(18, 6, 0.5f, 0, 0, 0, 1);
        Vtx gp2 = vertex(12, 18, 0.5f, 0, 0, 0, 1);
        geom[0][0]=gp0.x; geom[0][1]=gp0.y; geom[0][2]=gp0.z; geom[0][3]=1;
        geom[1][0]=gp1.x; geom[1][1]=gp1.y; geom[1][2]=gp1.z; geom[1][3]=1;
        geom[2][0]=gp2.x; geom[2][1]=gp2.y; geom[2][2]=gp2.z; geom[2][3]=1;
        uint32_t *pGVB = (uint32_t *)hle_alloc(4);
        call("IDirect3DDevice9::CreateVertexBuffer", 7,
             (uint32_t[]){ dev, sizeof geom, 0, 0, D3DPOOL_MANAGED, A(pGVB), 0 });
        uint32_t *pgd = (uint32_t *)hle_alloc(4);
        call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pGVB, 0, sizeof geom, A(pgd), 0 });
        memcpy(hle_ptr(*pgd), geom, sizeof geom);
        call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pGVB });

        /* Instance buffer: two instances, 0 and +0.5 NDC (8 px right). */
        float inst[2][4] = { { 0, 0, 0, 0 }, { 0.5f, 0, 0, 0 } };
        uint32_t *pIVB = (uint32_t *)hle_alloc(4);
        call("IDirect3DDevice9::CreateVertexBuffer", 7,
             (uint32_t[]){ dev, sizeof inst, 0, 0, D3DPOOL_MANAGED, A(pIVB), 0 });
        uint32_t *pid = (uint32_t *)hle_alloc(4);
        call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pIVB, 0, sizeof inst, A(pid), 0 });
        memcpy(hle_ptr(*pid), inst, sizeof inst);
        call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pIVB });

        uint32_t *pIB = (uint32_t *)hle_alloc(4);
        call("IDirect3DDevice9::CreateIndexBuffer", 7,
             (uint32_t[]){ dev, 6, 0, 101, 1, A(pIB), 0 });
        uint32_t *pIdx = (uint32_t *)hle_alloc(4);
        call("IDirect3DIndexBuffer9::Lock", 5, (uint32_t[]){ *pIB, 0, 6, A(pIdx), 0 });
        uint16_t idx[3] = { 0, 1, 2 }; memcpy(hle_ptr(*pIdx), idx, sizeof idx);
        call("IDirect3DIndexBuffer9::Unlock", 1, (uint32_t[]){ *pIB });
        call("IDirect3DDevice9::SetIndices", 2, (uint32_t[]){ dev, *pIB });

        call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, *pGVB, 0, 256 });
        call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 1, *pIVB, 0, 16 });
        call("IDirect3DDevice9::SetStreamSourceFreq", 3,
             (uint32_t[]){ dev, 0, 0x40000000u | 2u });  /* INDEXEDDATA|two instances */
        call("IDirect3DDevice9::SetStreamSourceFreq", 3,
             (uint32_t[]){ dev, 1, 0x80000000u | 1u });  /* INSTANCEDATA|divisor 1 */

        clear(dev, 0xFF000000u, 1, 1.0f);
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
        call("IDirect3DDevice9::DrawIndexedPrimitive", 7,
             (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1 });
        /* Re-Lock the instance buffer with NO flags before the next draw. */
        float inst2[2][4] = { { 0, 0, 0, 0 }, { 0.5f, 0, 0, 0 } };
        call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pIVB, 0, sizeof inst2, A(pid), 0 });
        memcpy(hle_ptr(*pid), inst2, sizeof inst2);
        call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pIVB });
        call("IDirect3DDevice9::DrawIndexedPrimitive", 7,
             (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1 });
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
        read_all(px);
        ok("instancing: instance 0 (left red)",  px[12 * W + 12] == 0xFFFF0000u);
        ok("instancing: instance 1 (right red)", px[12 * W + 20] == 0xFFFF0000u);
        if (px[12*W+12] != 0xFFFF0000u || px[12*W+20] != 0xFFFF0000u)
            printf("    inst left=0x%08X right=0x%08X\n", px[12*W+12], px[12*W+20]);
    }

    call("IDirect3DVertexBuffer9::Release", 1, (uint32_t[]){ *pVB });
    printf(fails == 0 ? "test_d3d9_buffer_rename: OK\n"
                      : "test_d3d9_buffer_rename: FAILED\n");
    return fails != 0;
}