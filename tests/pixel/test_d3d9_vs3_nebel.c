/* SM3 fog: a vs_3_0 shader writes oFog and a ps_3_0 shader writes oC0.
 * Public D3D9 linear fog blends fogColor and the shader colour with
 * factor = (FOGEND - oFog) / (FOGEND - FOGSTART), clamped to [0,1].
 * Expected framebuffer colours are computed from those public values. */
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
static uint32_t dev;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)
#define W 32
#define H 32
#define REG(t,n) ((((uint32_t)(t)&7u)<<28u)|((((uint32_t)(t)>>3u)&3u)<<11u)|(uint32_t)(n))
#define DST(t,n) (0x80000000u|REG(t,n)|(0xFu<<16u))
#define SRC(t,n) (REG(t,n)|(0xE4u<<16u))
#define OP(o,n) (((uint32_t)(n)<<24u)|(uint32_t)(o))
#define END 0x0000FFFFu
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void *cp(const void *s, size_t n) { void *p = hle_alloc((uint32_t)n); memcpy(p, s, n); return p; }
static void setvc(float d) { float v[4] = { d, 0, 0, 1 };
    call("IDirect3DDevice9::SetVertexShaderConstantF", 4,
         (uint32_t[]){ dev, 0, A(cp(v, 16)), 1u }); }
static void setpc(void) { float v[4] = { 0, 1, 0, 1 };
    call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
         (uint32_t[]){ dev, 0, A(cp(v, 16)), 1u }); }
/* The translated pipeline reads FOG from buffer(5), which the Metal backend
 * fills from ffp_uniforms_payload_t. Feed the same values a D3D9 device would
 * derive from FOGCOLOR/FOGSTART/FOGEND. */
static void set_fog_uniforms(uint32_t color, float start, float end, float density, float dist) {
    ffp_uniforms_payload_t u;
    memset(&u, 0, sizeof u);
    u.fogColor[0] = ((color >> 16) & 0xFFu) / 255.0f;
    u.fogColor[1] = ((color >> 8) & 0xFFu) / 255.0f;
    u.fogColor[2] = (color & 0xFFu) / 255.0f;
    u.fogColor[3] = ((color >> 24) & 0xFFu) / 255.0f;
    u.fogStart = start; u.fogEnd = end; u.fogDensity = density; u._pad = dist;
    hle_d3d9_metal_set_ffp_uniforms(&u, sizeof u);
}
static uint32_t pixel(void) { uint32_t p = 0; hle_d3d9_metal_read_pixels(16, 16, 1, 1, &p, 4); return p; }
static void expect(const char *w, uint32_t want) {
    uint32_t got = pixel(); ok(w, got == want);
    if (got != want) printf("    got 0x%08X want 0x%08X\n", got, want);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { ok("Metal", 0); return 1; }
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
    dev = *pd;

    uint32_t vs[] = { 0xFFFE0300u,
        OP(1u,2), DST(4,0), SRC(1,0),      /* mov oPos, v0 */
        OP(1u,2), DST(4,1), SRC(2,0),      /* mov oFog, c0.x */
        END };
    uint32_t ps[] = { 0xFFFF0300u, OP(1u,2), DST(8,0), SRC(2,0), END };
    char msl[32768], err[256];
    ok("vs_3_0 translated", d3d9_translate_shader_to_msl(vs, sizeof vs/4, 0, msl, sizeof msl, err, sizeof err) == 0);
    ok("ps_3_0 translated", d3d9_translate_shader_to_msl(ps, sizeof ps/4, 1, msl, sizeof msl, err, sizeof err) == 0);
    ok("fog buffer declared", strstr(msl, "[[buffer(5)]]") != NULL);
    uint32_t *gv = (uint32_t *)hle_alloc(sizeof vs), *gpvs = (uint32_t *)hle_alloc(4);
    uint32_t *gps = (uint32_t *)hle_alloc(sizeof ps), *gpps = (uint32_t *)hle_alloc(4);
    memcpy(gv, vs, sizeof vs); memcpy(gps, ps, sizeof ps);
    ok("CreateVertexShader", call("IDirect3DDevice9::CreateVertexShader", 3,
       (uint32_t[]){ dev, A(gv), A(gpvs) }) == 0u && *gpvs);
    ok("CreatePixelShader", call("IDirect3DDevice9::CreatePixelShader", 3,
       (uint32_t[]){ dev, A(gps), A(gpps) }) == 0u && *gpps);
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, *gpvs });
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, *gpps });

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
    const float q[6][2] = { {-1,1},{1,1},{-1,-1},{-1,-1},{1,1},{1,-1} };
    const uint32_t stride = 256;
    uint32_t bytes = 6 * stride;
    uint32_t *pvb = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer", 7, (uint32_t[]){ dev, bytes, 0, 0, 1, A(pvb), 0 });
    uint32_t *pl = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pvb, 0, bytes, A(pl), 0 });
    float *verts = (float *)hle_ptr(*pl); memset(verts, 0, bytes);
    for (unsigned i = 0; i < 6; i++) { float *v = verts + i * 64; v[0] = q[i][0]; v[1] = q[i][1]; v[2] = 0.5f; v[3] = 1.0f; }
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pvb });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, *pvb, 0, stride });
    setpc();

    /* Fog disabled: the shader colour is untouched (green). */
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 28, 0u }); /* FOGENABLE */
    setvc(1.0f);
    uint32_t z; float one = 1.0f; memcpy(&z, &one, 4);
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 3, 0xFF000000u, z, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 4, 0, 2 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    expect("fog off -> shader green", 0xFF00FF00u);

    /* Linear fog: color blue (0x0000FF), start 0, end 2, oFog=1 gives
     * factor (2-1)/2 = 0.5 -> (0, 0.5, 0.5) -> 0xFF008080. */
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 28, 1u });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 35, 1u }); /* FOGTABLEMODE linear */
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 34, 0x000000FFu }); /* FOGCOLOR */
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 36, fb(0.0f) }); /* FOGSTART */
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 37, fb(2.0f) }); /* FOGEND */
    set_fog_uniforms(0x000000FFu, 0.0f, 2.0f, 0.0f, 1.0f);
    setvc(1.0f);
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 3, 0xFF000000u, z, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 4, 0, 2 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    expect("oFog=1 -> half-fogged green/blue", 0xFF008080u);

    /* oFog=2 is at FOGEND: factor 0 -> pure fog colour blue. */
    set_fog_uniforms(0x000000FFu, 0.0f, 2.0f, 0.0f, 2.0f);
    setvc(2.0f);
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 3, 0xFF000000u, z, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 4, 0, 2 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    expect("oFog=2 -> pure fog blue", 0xFF0000FFu);

    printf(fails == 0 ? "test_d3d9_vs3_nebel: OK\n" : "test_d3d9_vs3_nebel: FAILED\n");
    return fails != 0;
}
