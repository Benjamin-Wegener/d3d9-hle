// TEST: needs=vkd3d
/* fx-technik-annotationen: the effect with annotated/duplicated techniques,
 * mixed-case keywords and strings containing ';', '>' and '{' must load with
 * D3DXCreateEffect AND draw through the real Metal backend. All three
 * techniques stay (duplicate names are separate objects), GetTechniqueByName
 * returns the first, and the annotated pass compiles into a working shader.
 * TEST: needs=vkd3d. No game content. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"
#include "d3dx9_effect_hle.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)
#define PX(x, y) pixels[(y) * 32 + (x)]

static char *read_file(const char *path, uint32_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = (char *)malloc((size_t)n + 1);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    b[n] = 0; fclose(f); *len = (uint32_t)n; return b;
}

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    win32hle_register(win32hle_d3d9fx);

    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = 32; pp->BackBufferHeight = 32;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1; pp->Windowed = 1;
    uint32_t *pDev = (uint32_t *)hle_alloc(4);
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING,
                      A(pp), A(pDev) }) == D3D_OK && *pDev);
    uint32_t dev = *pDev;
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 7 /* ZENABLE */, 0 });

    /* A known 2x2 texture: PS is tex2D(S, uv) with no colour changes. */
    uint32_t *pTex = (uint32_t *)hle_alloc(4);
    ok("CreateTexture", call("IDirect3DDevice9::CreateTexture", 9,
        (uint32_t[]){ dev, 2, 2, 1, 0, D3DFMT_A8R8G8B8, 1, A(pTex), 0 }) == D3D_OK && *pTex);
    uint32_t tex = *pTex;
    D3DLOCKED_RECT *lr = (D3DLOCKED_RECT *)hle_alloc(8);
    call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ tex, 0, A(lr), 0, 0 });
    uint32_t *t = (uint32_t *)hle_ptr(lr->pBits);
    t[0] = 0xFFFF0000u; t[1] = 0xFF00FF00u; t[2] = 0xFF0000FFu; t[3] = 0xFFFFFF00u;
    call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ tex, 0 });

    /* Full-screen quad, POSITION + TEXCOORD0 in one 16-float vertex. */
    const float pos[6][2] = { { -1,1 }, { 1,1 }, { -1,-1 }, { -1,-1 }, { 1,1 }, { 1,-1 } };
    float *verts = (float *)hle_alloc(sizeof(float) * 6 * 16 * 4);
    memset(verts, 0, sizeof(float) * 6 * 16 * 4);
    for (int i = 0; i < 6; i++) {
        float *q = verts + i * 16 * 4;
        q[0] = pos[i][0]; q[1] = pos[i][1]; q[2] = 0.5f; q[3] = 1.0f;
        q[4] = pos[i][0] > 0 ? 1.0f : 0.0f;
        q[5] = pos[i][1] > 0 ? 0.0f : 1.0f;
    }
    uint32_t bytes = (uint32_t)(sizeof(float) * 6 * 16 * 4);
    uint32_t *pVB = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer", 7, (uint32_t[]){ dev, bytes, 0, 0, 1, A(pVB), 0 });
    uint32_t *pData = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pVB, 0, bytes, A(pData), 0 });
    memcpy(hle_ptr(*pData), verts, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, *pVB, 0, bytes / 6 });
    void *decl = hle_alloc(24);
    uint8_t *db = (uint8_t *)decl;
    memset(db, 0, 24);
    db[4] = 3;
    db[8+2] = 16; db[8+4] = 1; db[8+6] = 5;
    db[16] = 0xFF; db[16+4] = 17;
    uint32_t *pDecl = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(decl), A(pDecl) });
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pDecl });

    uint32_t len = 0;
    char *text = read_file("fxprobe/13_technique_annotations.fx", &len);
    if (!text) { fprintf(stderr, "cannot read fxprobe/13_technique_annotations.fx\n"); return 2; }
    void *src = hle_alloc(len + 1); memcpy(src, text, len + 1); free(text);
    uint32_t *pFX = (uint32_t *)hle_alloc(4), *pErr = (uint32_t *)hle_alloc(4);
    *pFX = 0; *pErr = 0;
    uint32_t hr = call("D3DXCreateEffect", 9,
        (uint32_t[]){ dev, A(src), len, 0, 0, 0, 0, A(pFX), A(pErr) });
    if (hr != D3D_OK && *pErr) printf("    compiler: %s\n", (const char *)hle_ptr(*pErr));
    ok("D3DXCreateEffect(annotated techniques)", hr == D3D_OK && *pFX);
    if (hr != D3D_OK || !*pFX) return 1;
    uint32_t effect = *pFX;

    uint32_t commits = 0;
    uint32_t stats = hle_d3d9fx_effect_stats(effect, &commits);
    ok("all three techniques preserved (two share a name)", (stats >> 16) == 3);
    void *n1 = hle_alloc(64);
    memcpy(n1, "Ambient_Sprites_VS11_PS11", 26);
    ok("GetTechniqueByName(duplicate name) != 0",
       call("ID3DXEffect::GetTechniqueByName", 2, (uint32_t[]){ effect, A(n1) }) != 0);
    void *n2 = hle_alloc(8); memcpy(n2, "OTHER", 6);
    ok("GetTechniqueByName(Technique9 OTHER) != 0",
       call("ID3DXEffect::GetTechniqueByName", 2, (uint32_t[]){ effect, A(n2) }) != 0);

    void *nTex = hle_alloc(8); memcpy(nTex, "Tex", 4);
    uint32_t texparam = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ effect, 0, A(nTex) });
    ok("effect texture parameter found", texparam != 0);
    ok("SetTexture(Tex)", call("ID3DXEffect::SetTexture", 3,
        (uint32_t[]){ effect, texparam, tex }) == D3D_OK);

    uint32_t pixels[32 * 32];
    uint32_t *pn = (uint32_t *)hle_alloc(4); *pn = 0;
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, 0, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("ID3DXEffect::Begin", 3, (uint32_t[]){ effect, A(pn), 0 });
    call("ID3DXEffect::BeginPass", 2, (uint32_t[]){ effect, 0 });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 2 });
    call("ID3DXEffect::EndPass", 1, (uint32_t[]){ effect });
    call("ID3DXEffect::End", 1, (uint32_t[]){ effect });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    ok("annotated technique executed one pass", *pn == 1);
    ok("Metal readback", hle_d3d9_metal_read_pixels(0, 0, 32, 32, pixels, 32 * 4) == 0);
    printf("    pixels TL=%08X TR=%08X BL=%08X BR=%08X\n",
           PX(8,8), PX(24,8), PX(8,24), PX(24,24));
    /* The annotated technique's vs_1_1/ps_2_0 shaders must have compiled and
     * drawn: the sampler has an annotation with ";" and ">" in a string. */
    ok("pass with annotated technique draws the textured quad",
       PX(8,8) == 0xFFFF0000u && PX(24,8) == 0xFF00FF00u &&
       PX(8,24) == 0xFF0000FFu && PX(24,24) == 0xFFFFFF00u);

    printf(fails == 0 ? "test_d3d9_fx_technique_annotations: OK\n"
                      : "test_d3d9_fx_technique_annotations: FAILED\n");
    return fails != 0;
}
