/*
 * test_d3d9_renderstates_defaults.c - public D3D9 default render-state values.
 *
 * A fresh device must answer GetRenderState with the documented public
 * defaults (not 0), Reset must restore them, D3DRS_SRGBWRITEENABLE (public 194)
 * must be stored/read through the ordinary render-state path, and a state
 * block captured by Begin/EndStateBlock must capture and restore it.
 * Expectations are taken from the public D3D9 semantics (d3d9types.h / MSDN),
 * fixed by hand: not read back from the implementation.
 */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails;
static void ok(const char *what, int cond) {
    printf("  [%s] %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) fails++;
}
static uint32_t call(const char *name, int n, const uint32_t *a) {
    return hle_call_guest(hle_resolve(name), n, a);
}
#define A(p) hle_va(p)
#define W 32
#define H 32

/* Public D3D9 state ids and enum values (d3d9types.h / MSDN). */
#define D3DRS_ZWRITEENABLE    14u
#define D3DRS_LASTPIXEL       16u
#define D3DRS_ZFUNC           23u
#define D3DRS_SRCBLEND        19u
#define D3DRS_DESTBLEND       20u
#define D3DRS_FOGEND          37u
#define D3DRS_FOGDENSITY      38u
#define D3DRS_STENCILFUNC     56u
#define D3DRS_STENCILMASK     58u
#define D3DRS_STENCILWRITEMASK 59u
#define D3DRS_LIGHTING        137u
#define D3DRS_COLORVERTEX     141u
#define D3DRS_LOCALVIEWER     142u
#define D3DRS_DIFFUSEMATERIALSOURCE   145u
#define D3DRS_SPECULARMATERIALSOURCE  146u
#define D3DRS_FILLMODE        8u
#define D3DRS_SHADEMODE       9u
#define D3DRS_MULTISAMPLEMASK 162u
#define D3DRS_SRCBLENDALPHA   207u
#define D3DRS_DESTBLENDALPHA  208u
#define D3DRS_BLENDOPALPHA    209u
#define D3DRS_CCW_STENCILFUNC 189u
#define D3DRS_BLENDOP         171u
#define D3DRS_SRGBWRITEENABLE 194u

static uint32_t get_rs(uint32_t dev, uint32_t state) {
    uint32_t *v = (uint32_t *)hle_alloc(4); *v = 0xdeadbeefu;
    call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, state, A(v) });
    return *v;
}

static uint32_t release_sb(uint32_t sb) {
    uint32_t a[1] = { sb };
    return call("IDirect3DStateBlock9::Release", 1, a);
}

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { printf("  [FAIL] Metal\n"); return 1; }
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    uint32_t *pDev = (uint32_t *)hle_alloc(4); *pDev = 0;
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0,
                      D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pDev) }) == D3D_OK && *pDev);
    uint32_t dev = *pDev;
    if (!dev) return 1;

    /* Public documented defaults of a fresh device (d3d9types.h / MSDN tables). */
    static const struct { uint32_t state, value; } defaults[] = {
        { 14u, 1u },          /* ZWRITEENABLE = TRUE */
        { 16u, 1u },          /* LASTPIXEL = TRUE */
        { 23u, 4u },          /* ZFUNC = D3DCMP_LESSEQUAL */
        { 19u, 2u },          /* SRCBLEND = D3DBLEND_ONE */
        { 20u, 1u },          /* DESTBLEND = D3DBLEND_ZERO */
        { 37u, 0x3f800000u }, /* FOGEND = 1.0f */
        { 38u, 0x3f800000u }, /* FOGDENSITY = 1.0f */
        { 56u, 8u },          /* STENCILFUNC = D3DCMP_ALWAYS */
        { 58u, 0xFFFFFFFFu }, /* STENCILMASK */
        { 59u, 0xFFFFFFFFu }, /* STENCILWRITEMASK */
        { 189u, 8u },         /* CCW_STENCILFUNC = D3DCMP_ALWAYS */
        { 137u, 1u },         /* LIGHTING = TRUE */
        { 141u, 1u },         /* COLORVERTEX = TRUE */
        { 142u, 1u },         /* LOCALVIEWER = TRUE */
        { 145u, 1u },         /* DIFFUSEMATERIALSOURCE = D3DMCS_COLOR1 */
        { 146u, 2u },         /* SPECULARMATERIALSOURCE = D3DMCS_COLOR2 */
        { 8u, 3u },           /* FILLMODE = D3DFILL_SOLID */
        { 9u, 2u },           /* SHADEMODE = D3DSHADE_GOURAUD */
        { 162u, 0xFFFFFFFFu }, /* MULTISAMPLEMASK */
        { 207u, 2u },         /* SRCBLENDALPHA = D3DBLEND_ONE */
        { 208u, 1u },         /* DESTBLENDALPHA = D3DBLEND_ZERO */
        { 209u, 1u },         /* BLENDOPALPHA = D3DBLENDOP_ADD */
        { 171u, 1u },         /* BLENDOP = D3DBLENDOP_ADD */
        { 168u, 0xFu },       /* COLORWRITEENABLE = all channels */
        { 22u, 3u },          /* CULLMODE = D3DCULL_CCW */
    };
    for (unsigned i = 0; i < sizeof defaults / sizeof defaults[0]; i++) {
        char msg[96];
        snprintf(msg, sizeof msg, "GetRenderState(%u) == default 0x%x", defaults[i].state, defaults[i].value);
        ok(msg, get_rs(dev, defaults[i].state) == defaults[i].value);
    }

    /* SRGBWRITEENABLE (public 194): stored and read through the ordinary path. */
    ok("SRGBWRITEENABLE default 0", get_rs(dev, D3DRS_SRGBWRITEENABLE) == 0u);
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_SRGBWRITEENABLE, 1u });
    ok("SRGBWRITEENABLE set -> get 1", get_rs(dev, D3DRS_SRGBWRITEENABLE) == 1u);
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_SRGBWRITEENABLE, 0u });
    ok("SRGBWRITEENABLE set -> get 0", get_rs(dev, D3DRS_SRGBWRITEENABLE) == 0u);

    /* State block capture/apply must transfer SRGBWRITEENABLE. */
    call("IDirect3DDevice9::BeginStateBlock", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_SRGBWRITEENABLE, 1u });
    uint32_t *pRec = (uint32_t *)hle_alloc(4); *pRec = 0;
    call("IDirect3DDevice9::EndStateBlock", 2, (uint32_t[]){ dev, A(pRec) });
    ok("EndStateBlock produces a block", *pRec != 0);
    uint32_t rec = *pRec;
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_SRGBWRITEENABLE, 0u });
    ok("srgb cleared before Apply", get_rs(dev, D3DRS_SRGBWRITEENABLE) == 0u);
    uint32_t aa[1] = { rec };
    call("IDirect3DStateBlock9::Apply", 1, aa);
    ok("Apply restores SRGBWRITEENABLE", get_rs(dev, D3DRS_SRGBWRITEENABLE) == 1u);
    release_sb(rec);

    /* Reset restores the public defaults. */
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_ZWRITEENABLE, 0u });
    ok("ZWRITEENABLE cleared before Reset", get_rs(dev, D3DRS_ZWRITEENABLE) == 0u);
    ok("Reset", call("IDirect3DDevice9::Reset", 2, (uint32_t[]){ dev, A(pp) }) == D3D_OK);
    ok("Reset restores ZWRITEENABLE default", get_rs(dev, D3DRS_ZWRITEENABLE) == 1u);
    ok("Reset restores SRGBWRITEENABLE default", get_rs(dev, D3DRS_SRGBWRITEENABLE) == 0u);
    ok("Reset restores BLENDOP default", get_rs(dev, D3DRS_BLENDOP) == 1u);

    call("IDirect3DDevice9::Release", 1, (uint32_t[]){ dev });
    call("IDirect3D9::Release", 1, (uint32_t[]){ d3d9 });
    hle_d3d9_metal_shutdown_device();
    printf(fails ? "test_d3d9_renderstates_defaults: FAILED\n" : "test_d3d9_renderstates_defaults: OK\n");
    return fails != 0;
}
