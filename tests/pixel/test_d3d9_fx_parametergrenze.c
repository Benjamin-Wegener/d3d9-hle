/* fx-parametergrenze: load a synthetic effect with ~500 parameters, 64 sampled
 * textures, 20 techniques and annotations on everything. Every parameter must
 * be reachable with GetParameterByName after D3DXCreateEffect. No game content.
 * TEST: needs=vkd3d */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3dx9_effect_hle.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)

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

    uint32_t len = 0;
    char *text = read_file("fxprobe/12_many_params.fx", &len);
    if (!text) { fprintf(stderr, "cannot read fxprobe/12_many_params.fx\n"); return 2; }
    void *src = hle_alloc(len + 1); memcpy(src, text, len + 1); free(text);
    uint32_t *pFX = (uint32_t *)hle_alloc(4), *pErr = (uint32_t *)hle_alloc(4);
    *pFX = 0; *pErr = 0;
    uint32_t hr = call("D3DXCreateEffect", 9,
        (uint32_t[]){ dev, A(src), len, 0, 0, 0, 0, A(pFX), A(pErr) });
    if (hr != D3D_OK && *pErr) printf("    compiler: %s\n", (const char *)hle_ptr(*pErr));
    ok("D3DXCreateEffect(501 parameters)", hr == D3D_OK && *pFX);
    if (hr != D3D_OK || !*pFX) return 1;
    uint32_t effect = *pFX;

    int missing = 0;
    char name[64];
    for (int i = 0; i < 364; i++) {
        snprintf(name, sizeof name, "g_p%d", i);
        void *g = hle_alloc(strlen(name) + 1); memcpy(g, name, strlen(name) + 1);
        if (!call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ effect, 0, A(g) })) missing++;
    }
    for (int i = 0; i < 8; i++) {
        snprintf(name, sizeof name, "g_m%d", i);
        void *g = hle_alloc(strlen(name) + 1); memcpy(g, name, strlen(name) + 1);
        if (!call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ effect, 0, A(g) })) missing++;
    }
    for (int i = 0; i < 64; i++) {
        snprintf(name, sizeof name, "Tex%d", i);
        void *g = hle_alloc(strlen(name) + 1); memcpy(g, name, strlen(name) + 1);
        if (!call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ effect, 0, A(g) })) missing++;
    }
    for (int i = 0; i < 64; i++) {
        snprintf(name, sizeof name, "S%d", i);
        void *g = hle_alloc(strlen(name) + 1); memcpy(g, name, strlen(name) + 1);
        if (!call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ effect, 0, A(g) })) missing++;
    }
    ok("all 501 parameters found by GetParameterByName", missing == 0);
    if (missing) printf("    missing: %d\n", missing);

    printf(fails == 0 ? "test_d3d9_fx_parametergrenze: OK\n"
                      : "test_d3d9_fx_parametergrenze: FAILED\n");
    return fails != 0;
}
