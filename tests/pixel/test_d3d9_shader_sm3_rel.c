/* SM3 relative addressing pixel tests on real Metal.
 * Expected colours are computed from the public D3D9 rules and the constants
 * we set, never from the translator's output. Every program checks that the
 * translation itself succeeded before it can report PASS; a silent translator
 * failure would leave the clear colour on screen and make the test fail.
 *
 * Token encoding: length field = number of operand tokens (bits 24..27),
 * source modifiers in bits 24..27 with swizzle 0xE4 in bits 16..23, relative
 * addressing in bit 13 followed by the address-register token. */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"
#include "d3d9_shader.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { {0,0} };
const uint32_t recomp_dispatch_count = 0;
static int fails;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)
#define W 32
#define H 32
#define REG(t,n) ((((uint32_t)(t)&7u)<<28u)|((((uint32_t)(t)>>3u)&3u)<<11u)|(uint32_t)(n))
#define DST(t,n) (0x80000000u|REG(t,n)|(0xFu<<16u))
#define SRC(t,n) (REG(t,n)|(0xE4u<<16u))
#define REL(t,n) (SRC(t,n)|(1u<<13u))
#define END 0x0000FFFFu

static void *G_copy(const void *s, size_t n) { void *p = hle_alloc((uint32_t)n); memcpy(p, s, n); return p; }
static uint32_t pixel(void) { uint32_t p = 0; hle_d3d9_metal_read_pixels(8, 8, 1, 1, &p, 4); return p; }
static void expect(const char *w, uint32_t want) {
    uint32_t got = pixel();
    ok(w, got == want);
    if (got != want) printf("    got 0x%08X want 0x%08X\n", got, want);
}
static void setvc(uint32_t dev, uint32_t reg, const float *v) {
    call("IDirect3DDevice9::SetVertexShaderConstantF", 4,
         (uint32_t[]){ dev, reg, A(G_copy(v, 16)), 1u });
}
static void clear_draw(uint32_t dev) {
    uint32_t z; float one = 1.0f; memcpy(&z, &one, 4);
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 3, 0xFF000000u, z, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 4, 0, 2 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
}

/* The pixel shader only forwards the vertex shader's oT0 (seen as v0). */
static uint32_t make_ps(uint32_t dev, const char *name) {
    uint32_t toks[] = { 0xFFFF0300u,
        0x02000001u, DST(8,0), SRC(1,9), END };
    char msl[32768], err[256], msg[160];
    snprintf(msg, sizeof msg, "%s (PS translated)", name);
    ok(msg, d3d9_translate_shader_to_msl(toks, sizeof toks / sizeof toks[0], 1,
                                         msl, sizeof msl, err, sizeof err) == 0);
    uint32_t *g = (uint32_t *)hle_alloc(sizeof toks);
    memcpy(g, toks, sizeof toks);
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0;
    snprintf(msg, sizeof msg, "%s (CreatePixelShader)", name);
    ok(msg, call("IDirect3DDevice9::CreatePixelShader", 3,
                 (uint32_t[]){ dev, A(g), A(p) }) == 0u && *p);
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, *p });
    return *p;
}
static void make_vs(uint32_t dev, const char *name, const uint32_t *toks, unsigned n) {
    char msl[32768], err[256], msg[160];
    snprintf(msg, sizeof msg, "%s (VS translated)", name);
    ok(msg, d3d9_translate_shader_to_msl(toks, n, 0, msl, sizeof msl, err, sizeof err) == 0);
    uint32_t *g = (uint32_t *)hle_alloc(n * 4);
    memcpy(g, toks, n * 4);
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0;
    snprintf(msg, sizeof msg, "%s (CreateVertexShader)", name);
    ok(msg, call("IDirect3DDevice9::CreateVertexShader", 3,
                 (uint32_t[]){ dev, A(g), A(p) }) == 0u && *p);
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, *p });
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { ok("Metal backend", 0); return 1; }
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    pp->Windowed = 1;
    uint32_t *pd = (uint32_t *)hle_alloc(4); *pd = 0;
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING,
                      A(pp), A(pd) }) == 0u && *pd);
    if (!*pd) return 1;
    uint32_t dev = *pd;
    make_ps(dev, "forward v0");

    /* Fullscreen quad with the translated ABI: 16 float4 (256 B) per vertex. */
    const uint32_t stride = 256;
    uint32_t bytes = 6 * stride;
    uint32_t *pvb = (uint32_t *)hle_alloc(4); *pvb = 0;
    ok("CreateVertexBuffer", call("IDirect3DDevice9::CreateVertexBuffer", 7,
        (uint32_t[]){ dev, bytes, 0, 0, 1, A(pvb), 0 }) == 0u && *pvb);
    uint32_t *ppd = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pvb, 0, bytes, A(ppd), 0 });
    const float quad[6][2] = { {-1,1},{1,1},{-1,-1},{-1,-1},{1,1},{1,-1} };
    uint8_t *base = (uint8_t *)hle_ptr(*ppd);
    for (unsigned i = 0; i < 6; i++) {
        float *v = (float *)(base + i * stride);
        v[0] = quad[i][0]; v[1] = quad[i][1]; v[2] = 0.5f; v[3] = 1.0f;
    }
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pvb });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, *pvb, 0, stride });
    /* POSITION + TEXCOORD0..7, as in the other SM3 tests; v9 is the
     * TEXCOORD7 varying used to forward the vertex result to the PS. */
    uint8_t *decl = (uint8_t *)hle_alloc(11 * 8);
    memset(decl, 0, 11 * 8);
    for (unsigned i = 0; i < 10; i++) {
        uint8_t *e = decl + i * 8;
        ((uint16_t *)e)[1] = (uint16_t)(i * 16);
        e[4] = 3; e[6] = (uint8_t)(i < 8 ? 0 : 5);
    }
    uint8_t *de = decl + 10 * 8;
    ((uint16_t *)de)[0] = 0xFF; de[4] = 17;
    uint32_t *pdecl = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(decl), A(pdecl) });
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pdecl });

    /* 1. mova rounds 1.6 to 2: c[a0.x+1] -> c[3] = green. */
    {
        float c0[4] = { 1.6f, 0, 0, 1 }, green[4] = { 0, 1, 0, 1 };
        setvc(dev, 0, c0);
        setvc(dev, 3, green);
        uint32_t vs[] = { 0xFFFE0300u,
            0x02000001u, DST(4,0), SRC(1,0),  /* mov oPos, v0 */
            0x0200002Eu, DST(3,0), SRC(2,0),          /* mova a0, c0.x (1.6 -> 2) */
            0x03000001u, DST(6,9), REL(2,1), REG(3,0), /* mov oT0, c[a0.x+1] -> c[3] */
            END };
        make_vs(dev, "mova positive", vs, sizeof vs / sizeof vs[0]);
        clear_draw(dev);
        expect("mova 1.6 -> a0.x=2 -> c[3] green", 0xFF00FF00u);
    }

    /* 2. mova rounds -1.6 to -2: a0 is negative but the final index
     * c[a0.x+4] = c[2] stays inside the constant bank -> blue. */
    {
        float c0[4] = { -1.6f, 0, 0, 1 }, blue[4] = { 0, 0, 1, 1 };
        setvc(dev, 0, c0);
        setvc(dev, 2, blue);
        uint32_t vs[] = { 0xFFFE0300u,
            0x02000001u, DST(4,0), SRC(1,0),  /* mov oPos, v0 */
            0x0200002Eu, DST(3,0), SRC(2,0),          /* mova a0, c0.x (-1.6 -> -2) */
            0x03000001u, DST(6,9), REL(2,4), REG(3,0), /* mov oT0, c[a0.x+4] -> c[2] */
            END };
        make_vs(dev, "mova negative", vs, sizeof vs / sizeof vs[0]);
        clear_draw(dev);
        expect("mova -1.6 -> a0.x=-2 -> c[2] blue", 0xFF0000FFu);
    }

    /* 3. loop aL with c[aL+2]: two iterations add 0.25 + 0.75 = 1.0 green.
     * defi i0 supplies count, initial aL and step. */
    {
        float c2[4] = { 0, 0.25f, 0, 1 }, c3[4] = { 0, 0.75f, 0, 1 };
        setvc(dev, 2, c2);
        setvc(dev, 3, c3);
        uint32_t vs[] = { 0xFFFE0300u,
            0x02000001u, DST(4,0), SRC(1,0),  /* mov oPos, v0 */
            0x00000030u | (5u << 24u), REG(7,0), 2, 0, 1, 0, /* defi i0, 2,0,1,0 */
            0x02000001u, DST(0,0), SRC(2,4),       /* mov r0, c4 (the zero constant) */
            0x0200001Bu, REG(15,0), SRC(7,0),      /* loop aL0, i0 */
            0x04000002u, DST(0,0), SRC(0,0), REL(2,2), REG(15,0), /* add r0,r0,c[aL0+2] */
            0x0000001Du,                           /* endloop */
            0x02000001u, DST(6,9), SRC(0,0), END }; /* mov oT0, r0 */
        make_vs(dev, "loop aL rel", vs, sizeof vs / sizeof vs[0]);
        clear_draw(dev);
        expect("loop aL: c[2]+c[3] = green", 0xFF00FF00u);
    }

    /* 4. Last valid constant: mova 0 -> a0.x=0, c[a0.x+255] = c[255] magenta. */
    {
        float c0[4] = { 0, 0, 0, 1 }, magenta[4] = { 1, 0, 1, 1 };
        setvc(dev, 0, c0);
        setvc(dev, 255, magenta);
        uint32_t vs[] = { 0xFFFE0300u,
            0x02000001u, DST(4,0), SRC(1,0),  /* mov oPos, v0 */
            0x0200002Eu, DST(3,0), SRC(2,0),
            0x03000001u, DST(6,9), REL(2,255), REG(3,0),
            END };
        make_vs(dev, "last constant", vs, sizeof vs / sizeof vs[0]);
        clear_draw(dev);
        expect("c[255] via a0 -> magenta", 0xFFFF00FFu);
    }

    printf(fails == 0 ? "test_d3d9_shader_sm3_rel: OK\n"
                      : "test_d3d9_shader_sm3_rel: FAILED\n");
    return fails != 0;
}
