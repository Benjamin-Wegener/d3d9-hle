/*
 * d3d9_state_cache_selftest.c - redundant-state fast path at the device layer.
 *
 * All state changes go through the real HLE dispatch. A mock GPU counts the
 * backend pushes, and a strong hle_d3d9_metal_set_sampler_state() counts the
 * direct sampler pushes (the .m backend is not linked into selftests).
 * Checks: identical values are skipped, Get* still returns them, a StateBlock
 * Apply restores bulk-changed state and refreshes the backend sampler state.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_internal.h"

static int fails;
static void ok(const char *what, int cond) {
    if (!cond) { printf("FAIL %s\n", what); fails++; }
}
static uint32_t call(const char *name, int n, const uint32_t *a) {
    return hle_call_guest(hle_resolve(name), n, a);
}
#define A(p) hle_va(p)

/* Public D3D9 enum values used here (not exported by the HLE headers). */
#define RS_CULLMODE      22u
#define RS_ZWRITEENABLE  14u
#define RS_SRCBLEND      19u
#define TSS_COLOROP       1u

static int g_sampler_pushes, g_sampler_texture_pushes;
/* The real Metal backend uses ONE global sampler and ignores the stage:
  * the last value per type wins. The mock does exactly that so the tests
  * judge the value and not just the number of pushes. */
static uint32_t g_backend_samp[16];
void hle_d3d9_metal_set_sampler_state(uint32_t stage, uint32_t type, uint32_t value) {
    (void)stage;
    if (type < 16) g_backend_samp[type] = value;
    g_sampler_pushes++;
}

static int mock_active(void) { return 1; }
static int mock_enable(void) { return 0; }
static int mock_init(uint32_t w, uint32_t h) { (void)w; (void)h; return 0; }
static void mock_shutdown(void) {}
static int mock_begin(void) { return 0; }
static int mock_end(void) { return 0; }
static int mock_clear(uint32_t f, uint32_t c, float z, uint32_t s) {
    (void)f; (void)c; (void)z; (void)s; return 0;
}
static int mock_present(void) { return 0; }
static void *mock_tex(uint32_t w, uint32_t h, uint32_t f, int c, uint32_t levels) {
    (void)w; (void)h; (void)f; (void)c; (void)levels; return (void *)1;
}
static void mock_tex_destroy(void *p) { (void)p; }
static void mock_tex_upload(void *t, int f, int l, const void *b, uint32_t r) {
    (void)t; (void)f; (void)l; (void)b; (void)r;
}
static void *mock_buf(uint32_t s, int i) { (void)s; (void)i; return (void *)2; }
static void mock_buf_destroy(void *p) { (void)p; }
static void mock_buf_upload(void *b, uint32_t o, const void *d, uint32_t s) {
    (void)b; (void)o; (void)d; (void)s;
}
static void *mock_pipe(const char *v, const char *p) { (void)v; (void)p; return (void *)3; }
static void mock_pipe_destroy(void *p) { (void)p; }
static int mock_draw(int t, uint32_t s, uint32_t c, void *p, void *v, uint32_t st) {
    (void)t; (void)s; (void)c; (void)p; (void)v; (void)st; return 0;
}
static void mock_set_rt(void *rt) { (void)rt; }
static void *mock_create_rt(uint32_t w, uint32_t h) { (void)w; (void)h; return (void *)4; }
static void mock_destroy_rt(void *rt) { (void)rt; }
static void mock_set_tex(void *tex) { (void)tex; }
static void mock_set_sampler(uint32_t stage, void *tex) {
    (void)stage; (void)tex; g_sampler_texture_pushes++;
}
static void mock_set_rs(uint32_t blend, uint32_t src, uint32_t dst, uint32_t ze,
                        uint32_t zw, uint32_t zf, uint32_t cm, uint32_t sc,
                        const int32_t rect[4], uint32_t cwm) {
    (void)cwm;
    (void)blend; (void)src; (void)dst; (void)ze; (void)zw; (void)zf;
    (void)cm; (void)sc; (void)rect;
}
static void mock_set_decl(const D3DVERTEXELEMENT9 *e, uint32_t n) { (void)e; (void)n; }
static void mock_set_consts(const float *vsf, const int32_t *vsi, const uint32_t *vsb,
                            const float *psf, const int32_t *psi, const uint32_t *psb) {
    (void)vsf; (void)vsi; (void)vsb; (void)psf; (void)psi; (void)psb;
}
static const d3d9_gpu_ops_t g_mock_gpu = {
    "state-cache-mock", mock_active, mock_enable, mock_init, mock_shutdown,
    mock_begin, mock_end, mock_clear, mock_present,
    mock_tex, mock_tex_destroy, mock_tex_upload,
    mock_buf, mock_buf_destroy, mock_buf_upload,
    mock_pipe, mock_pipe_destroy, mock_draw,
    mock_set_rt, mock_create_rt, mock_destroy_rt, mock_set_tex,
    NULL, NULL, NULL, mock_set_rs,
    mock_set_decl, mock_set_consts, mock_set_sampler
};

static void set_rs(uint32_t dev, uint32_t state, uint32_t val) {
    uint32_t a[3] = { dev, state, val };
    call("IDirect3DDevice9::SetRenderState", 3, a);
}
static uint32_t get_rs(uint32_t dev, uint32_t state) {
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0xDEADBEEFu;
    call("IDirect3DDevice9::GetRenderState", 3,
         (uint32_t[]){ dev, state, A(p) });
    uint32_t v = *p;
    hle_free(p);
    return v;
}
static void set_tss(uint32_t dev, uint32_t stage, uint32_t type, uint32_t val) {
    uint32_t a[4] = { dev, stage, type, val };
    call("IDirect3DDevice9::SetTextureStageState", 4, a);
}
static uint32_t get_tss(uint32_t dev, uint32_t stage, uint32_t type) {
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0xDEADBEEFu;
    call("IDirect3DDevice9::GetTextureStageState", 4,
         (uint32_t[]){ dev, stage, type, A(p) });
    uint32_t v = *p;
    hle_free(p);
    return v;
}
static void set_samp(uint32_t dev, uint32_t stage, uint32_t type, uint32_t val) {
    uint32_t a[4] = { dev, stage, type, val };
    call("IDirect3DDevice9::SetSamplerState", 4, a);
}
static uint32_t get_samp(uint32_t dev, uint32_t stage, uint32_t type) {
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0xDEADBEEFu;
    call("IDirect3DDevice9::GetSamplerState", 4,
         (uint32_t[]){ dev, stage, type, A(p) });
    uint32_t v = *p;
    hle_free(p);
    return v;
}
static void set_tex(uint32_t dev, uint32_t stage, uint32_t tex) {
    uint32_t a[3] = { dev, stage, tex };
    call("IDirect3DDevice9::SetTexture", 3, a);
}

const recomp_dispatch_entry_t recomp_dispatch_table[1];
const uint32_t recomp_dispatch_count = 0;

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    const d3d9_gpu_ops_t *prev = hle_d3d9_gpu;
    hle_d3d9_set_gpu(&g_mock_gpu);

    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    ok("Direct3DCreate9", d3d9 != 0);
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = 32; pp->BackBufferHeight = 32;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    pp->Windowed = 1;
    uint32_t *pDev = (uint32_t *)hle_alloc(4); *pDev = 0;
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0x1001, 0x44, A(pp), A(pDev) }) == D3D_OK && *pDev);
    uint32_t dev = *pDev;
    if (!dev) { hle_d3d9_set_gpu(prev); return 1; }

    d3d9_state_cache_reset();
    g_sampler_pushes = g_sampler_texture_pushes = 0;
    /* Three render states (values different from the device defaults), one TSS,
     * one sampler state and one texture, each repeated with the identical value.
     * Only the first call may write. */
    set_rs(dev, RS_CULLMODE, 1); set_rs(dev, RS_CULLMODE, 1);
    set_rs(dev, RS_ZWRITEENABLE, 0); set_rs(dev, RS_ZWRITEENABLE, 0);
    set_rs(dev, RS_SRCBLEND, 5); set_rs(dev, RS_SRCBLEND, 5);
    set_tss(dev, 0, TSS_COLOROP, 1); set_tss(dev, 0, TSS_COLOROP, 1);
    set_samp(dev, 0, 6, 2); set_samp(dev, 0, 6, 2);
    /* A real texture object: the first SetTexture binds it, the duplicate must
     * not touch the GPU backend again. */
    uint32_t *pTex = (uint32_t *)hle_alloc(4); *pTex = 0;
    call("IDirect3DDevice9::CreateTexture", 9, (uint32_t[]) {
        dev, 4u, 4u, 1u, 0u, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, A(pTex), 0u });
    uint32_t tex = *pTex;
    ok("CreateTexture", tex != 0);
    set_tex(dev, 0, tex); set_tex(dev, 0, tex);
    const d3d9_state_cache_counters_t *c = d3d9_state_cache_counters();
    ok("render-state duplicates skipped", c->rs_written == 3 && c->rs_skipped == 3);
    ok("texture-stage duplicates skipped", c->tss_written == 1 && c->tss_skipped == 1);
    ok("sampler duplicates counted (backend still pushed)",
       c->samp_written == 1 && c->samp_skipped == 1);
    ok("texture duplicates skipped", c->tex_written == 1 && c->tex_skipped == 1);
    ok("backend sampler state pushed on every call", g_sampler_pushes == 2);
    ok("backend got the sampler value, not just a push", g_backend_samp[6] == 2);
    ok("backend texture binding skipped on duplicate", g_sampler_texture_pushes == 1);
    ok("GetRenderState unchanged", get_rs(dev, RS_CULLMODE) == 1 &&
       get_rs(dev, RS_SRCBLEND) == 5);
    ok("GetTextureStageState unchanged", get_tss(dev, 0, TSS_COLOROP) == 1);
    ok("GetSamplerState unchanged", get_samp(dev, 0, 6) == 2);

    /* StateBlock::Apply writes the device arrays directly. It must not touch
      * the global Metal sampler: the last value from SetSamplerState has to
      * stay (same behaviour as the baseline). The value-checking mock would
      * show any bulk push of
      * all stages at once. */
    uint32_t *pSB = (uint32_t *)hle_alloc(4); *pSB = 0;
    ok("CreateStateBlock(ALL)", call("IDirect3DDevice9::CreateStateBlock", 3,
        (uint32_t[]){ dev, D3DSBT_ALL, A(pSB) }) == D3D_OK && *pSB);
    uint32_t sb = *pSB;
    set_samp(dev, 0, 6, 2);   /* MINFILTER=LINEAR, in the backend too */
    set_rs(dev, RS_CULLMODE, 2);
    ok("changed values visible", get_samp(dev, 0, 6) == 2 && get_rs(dev, RS_CULLMODE) == 2);
    ok("backend sampler now LINEAR", g_backend_samp[6] == 2);
    int before_push = g_sampler_pushes;
    ok("StateBlock::Apply", call("IDirect3DStateBlock9::Apply", 1, (uint32_t[]){ sb }) == D3D_OK);
    ok("StateBlock restored sampler state", get_samp(dev, 0, 6) == 2);
    ok("StateBlock restored render state", get_rs(dev, RS_CULLMODE) == 1);
    ok("StateBlock does not push sampler states", g_sampler_pushes == before_push);
    ok("backend keeps last SetSamplerState value after Apply", g_backend_samp[6] == 2);
    ok("StateBlock::Release", call("IDirect3DStateBlock9::Release", 1, (uint32_t[]){ sb }) == 0);
    if (tex) call("IDirect3DTexture9::Release", 1, (uint32_t[]){ tex });

    call("IDirect3DDevice9::Release", 1, (uint32_t[]){ dev });
    call("IDirect3D9::Release", 1, (uint32_t[]){ d3d9 });
    hle_d3d9_set_gpu(prev);
    printf(fails ? "d3d9_state_cache_selftest: FAILED\n" : "d3d9_state_cache_selftest: OK\n");
    return fails != 0;
}
