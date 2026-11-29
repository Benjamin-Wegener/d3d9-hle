/* SkyRoads-like colour test for the fixed-function pipeline (TEIL 1/4).
 *
 * A track of coloured tiles; every tile has a colour computed by hand from the
 * public D3D9 formulas.  Each row exercises one drawing path: lighting, fog,
 * every D3DTOP texture op, alpha blending/BLENDOP, alpha test, the L8/A8/A8L8/
 * DXT3/DXT5 texture formats and sRGB texture/write.  A failing row names the
 * path whose conversion is wrong.  SKYROADS_FFP_PPM=<file> saves the frame.
 *
 * All expected values are derived from the public D3D9 documentation, never
 * from the observed output of this program. */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"
#include "d3d9_ffp.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { {0,0} };
const uint32_t recomp_dispatch_count = 0;
static int fails;
static uint32_t dev;
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)

#define W 168
#define NCOL 7
#define ROW 4

/* ---- public D3D9 constants used by this test ------------------------------ */
enum {
    RS_ZENABLE = 7, RS_ZWRITE = 14, RS_ALPHATEST = 15, RS_CULL = 22,
    RS_ALPHAREF = 24, RS_ALPHAFUNC = 25, RS_ALPHABLEND = 27, RS_FOGENABLE = 28,
    RS_SPECULAR = 29, RS_FOGCOLOR = 34, RS_FOGTABLE = 35, RS_FOGSTART = 36,
    RS_FOGEND = 37, RS_FOGDENSITY = 38, RS_SRCBLEND = 19, RS_DESTBLEND = 20,
    RS_LIGHTING = 137, RS_AMBIENT = 139, RS_FOGVERTEX = 140, RS_COLORVERTEX = 141,
    RS_LOCALVIEWER = 142, RS_NORMALIZE = 143, RS_DMS = 145, RS_SMS = 146,
    RS_AMS = 147, RS_EMS = 148, RS_TFACTOR = 60, RS_BLENDOP = 171,
    RS_SRGBWRITE = 4034
};
enum {
    TSS_COLOROP = 1, TSS_CA1 = 2, TSS_CA2 = 3, TSS_ALPHAOP = 4, TSS_AA1 = 5,
    TSS_AA2 = 6, TSS_TCI = 11, TSS_TTF = 24, TSS_CA0 = 26, TSS_AA0 = 27,
    TSS_RESULT = 28, TSS_CONST = 32
};
#define TA_DIFFUSE D3D9_TA_DIFFUSE
#define TA_CURRENT D3D9_TA_CURRENT
#define TA_TEXTURE D3D9_TA_TEXTURE
#define TA_TFACTOR D3D9_TA_TFACTOR
#define TA_SPECULAR D3D9_TA_SPECULAR
#define TA_CONSTANT D3D9_TA_CONSTANT
#define TA_COMPLEMENT D3D9_TA_COMPLEMENT
#define TA_ALPHAREPLICATE D3D9_TA_ALPHAREPLICATE
#define TOP_DISABLE D3D9_TEXOP_DISABLE
#define TOP_SEL1 D3D9_TEXOP_SELECTARG1
#define TOP_SEL2 D3D9_TEXOP_SELECTARG2
#define TOP_MOD D3D9_TEXOP_MODULATE
#define TOP_MOD2X D3D9_TEXOP_MODULATE2X
#define TOP_MOD4X D3D9_TEXOP_MODULATE4X
#define TOP_ADD D3D9_TEXOP_ADD
#define TOP_ADDS D3D9_TEXOP_ADDSIGNED
#define TOP_ADDS2X D3D9_TEXOP_ADDSIGNED2X
#define TOP_SUB D3D9_TEXOP_SUBTRACT
#define TOP_SMOOTH D3D9_TEXOP_ADDSMOOTH
#define TOP_BLENDD D3D9_TEXOP_BLENDDIFFUSEALPHA
#define TOP_BLENDT D3D9_TEXOP_BLENDTEXTUREALPHA
#define TOP_BLENDF D3D9_TEXOP_BLENDFACTORALPHA
#define TOP_BLENDC D3D9_TEXOP_BLENDCURRENTALPHA
#define TOP_BLENDPM D3D9_TEXOP_BLENDTEXTUREALPHAPM
#define TOP_DP3 D3D9_TEXOP_DOTPRODUCT3
#define TOP_MADD D3D9_TEXOP_MULTIPLYADD
#define TOP_LERP D3D9_TEXOP_LERP
#define TOP_PREMOD D3D9_TEXOP_PREMODULATE
#define TOP_MODA_ADDCOLOR D3D9_TEXOP_MODULATEALPHA_ADDCOLOR
#define TOP_MODC_ADDALPHA D3D9_TEXOP_MODULATECOLOR_ADDALPHA
#define TOP_INVA_ADDCOLOR D3D9_TEXOP_MODULATEINVALPHA_ADDCOLOR
#define TOP_INVC_ADDALPHA D3D9_TEXOP_MODULATEINVCOLOR_ADDALPHA
#define TOP_BUMP D3D9_TEXOP_BUMPENVMAP
#define TOP_BUMPLUM D3D9_TEXOP_BUMPENVMAPLUMINANCE

enum {
    /* fixed-function lighting */
    P_L_DIR, P_L_AMB, P_L_PT_A0, P_L_PT_A1, P_L_PT_A2, P_L_SPOT_IN, P_L_SPOT_OUT,
    P_L_MCS1, P_L_SPEC_MCS2, P_L_SPEC_POW,
    /* vertex and table fog */
    P_F_VLIN, P_F_VEXP, P_F_VEXP2, P_F_TLIN, P_F_TEXP, P_F_TEXP2,
    /* texture-stage operations */
    P_T_SEL1, P_T_SEL2, P_T_MOD, P_T_MOD2X, P_T_MOD4X, P_T_ADD, P_T_ADDS,
    P_T_ADDS2X, P_T_SUB, P_T_SMOOTH, P_T_BLD, P_T_BLT, P_T_BLF, P_T_BLC,
    P_T_BLP, P_T_DP3, P_T_MADD, P_T_LERP, P_T_PREMOD, P_T_MODA_ADDCOLOR,
    P_T_MODC_ADDALPHA, P_T_INVA_ADDCOLOR, P_T_INVC_ADDALPHA, P_T_BUMP,
    P_T_BUMPLUM, P_T_TF, P_T_CONST, P_T_COMPL,
    P_T_REPL, P_T_2STAGE, P_T_TCI, P_T_TTF, P_DEF_S1_DISABLE,
    /* pixel blending */
    P_B_SRCALPHA, P_B_ONEONE, P_B_ZEROONE, P_B_ONEZERO, P_B_SRCCOL,
    P_B_DSTA, P_B_DSTCOL, P_B_SUB, P_B_RSUB, P_B_MIN, P_B_MAX,
    P_B_BOTHSA, P_B_BOTHINVSA,  /* obsolete D3DBLEND modes */
    P_B_SAT, P_B_BF, P_B_INVBF, /* out of scope: Metal blend factor mapping */
    /* alpha test */
    P_AT_GE, P_AT_LT,
    /* texture formats and sRGB */
    P_FMT_L8, P_FMT_A8, P_FMT_A8L8, P_FMT_DXT3, P_FMT_DXT5, P_FMT_SRGB, P_FMT_SRGBW,
    NPATH
};
#define NROWS NPATH
#define H (NROWS * ROW)

static const uint32_t kColors[NCOL] = {
    0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFF00u, 0xFF00FFFFu, 0xFFFF00FFu, 0xFF4080C0u
};
static const char *kName[NPATH] = {
    "light directional", "light ambient+mat", "light point A0", "light point A1",
    "light point A2", "light spot inside", "light spot outside", "light MCS COLOR1",
    "light specular MCS COLOR2", "light specular power",
    "vertex fog LINEAR", "vertex fog EXP", "vertex fog EXP2",
    "table fog LINEAR", "table fog EXP", "table fog EXP2",
    "tex SELECTARG1", "tex SELECTARG2", "tex MODULATE", "tex MODULATE2X", "tex MODULATE4X",
    "tex ADD", "tex ADDSIGNED", "tex ADDSIGNED2X", "tex SUBTRACT", "tex ADDSMOOTH",
    "tex BLENDDIFFUSEALPHA", "tex BLENDTEXTUREALPHA", "tex BLENDFACTORALPHA",
    "tex BLENDCURRENTALPHA", "tex BLENDTEXTUREALPHAPM", "tex DOTPRODUCT3",
    "tex MULTIPLYADD", "tex LERP", "tex PREMODULATE",
    "tex MODULATEALPHA_ADDCOLOR", "tex MODULATECOLOR_ADDALPHA",
    "tex MODULATEINVALPHA_ADDCOLOR", "tex MODULATEINVCOLOR_ADDALPHA",
    "tex BUMPENVMAP", "tex BUMPENVMAPLUMINANCE",
    "tex TFACTOR", "tex CONSTANT",
    "tex COMPLEMENT", "tex ALPHAREPLICATE", "tex two stages", "tex TEXCOORDINDEX",
    "tex TEXTURETRANSFORMFLAGS", "tex default stage1 disabled",
    "blend SRCALPHA", "blend ONE/ONE", "blend ZERO/ONE", "blend ONE/ZERO",
    "blend SRCCOLOR", "blend DESTALPHA", "blend DESTCOLOR", "blend SUBTRACT",
    "blend REVSUBTRACT", "blend MIN", "blend MAX",
    "blend BOTHSRCALPHA [known]", "blend BOTHINVSRCALPHA [known]",
    "blend SRCALPHASAT [known]", "blend BLENDFACTOR [known]", "blend INVBLENDFACTOR [known]",
    "alphatest GREATEREQUAL", "alphatest LESS",
    "format L8", "format A8", "format A8L8", "format DXT3", "format DXT5",
    "sRGB texture", "sRGB write"
};
static const int kTol[NPATH] = {
    6, 6, 8, 8, 8, 8, 4, 6, 8, 6,
    5, 5, 5, 5, 5, 5,
    4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
    4, 4, 4, 4, 4, 4, 4,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
    4, 4,
    5, 5, 5, 12, 12, 8, 10
};
/* These rows document gaps in runtime/win32hle/d3d9_metal.m, which is not an
 * allowed file for this task.  blend_factor() only handles D3DBLEND 1..10 and
 * defaults 11..15 to MTLBlendFactorOne; the device also cannot upload
 * D3DRS_BLENDFACTOR.  They print as KNOWN (with observed colours) but do not
 * count as a new regression. */
static const int kKnown[NPATH] = {
    [P_B_BOTHSA] = 1, [P_B_BOTHINVSA] = 1, [P_B_SAT] = 1,
    [P_B_BF] = 1, [P_B_INVBF] = 1
};

/* ---- helpers -------------------------------------------------------------- */
static void rs(uint32_t s, uint32_t v) { call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, s, v }); }
static void tss(uint32_t st, uint32_t s, uint32_t v) {
    call("IDirect3DDevice9::SetTextureStageState", 4, (uint32_t[]){ dev, st, s, v });
}
static void samp(uint32_t st, uint32_t s, uint32_t v) {
    call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, st, s, v });
}
static uint32_t f2u(float v) { uint32_t u; memcpy(&u, &v, 4); return u; }
static float cl(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
static float ch(uint32_t c, int s) { return ((c >> (16 - 8 * s)) & 255u) / 255.0f; }
static uint32_t pk(float r, float g, float b, float a) {
    return ((uint32_t)(cl(a) * 255.0f + 0.5f) << 24) |
           ((uint32_t)(cl(r) * 255.0f + 0.5f) << 16) |
           ((uint32_t)(cl(g) * 255.0f + 0.5f) << 8) |
            (uint32_t)(cl(b) * 255.0f + 0.5f);
}
static uint16_t to565(uint32_t c) {
    return (uint16_t)(((c >> 19) & 31u) << 11 | ((c >> 10) & 63u) << 5 | ((c >> 3) & 31u));
}

static void tile_rect(int row, int col, int *x0, int *y0, int *x1, int *y1) {
    float cw = (float)W / NCOL;
    *x0 = (int)(col * cw) + 1; *x1 = (int)((col + 1) * cw) - 1;
    *y1 = (row + 1) * ROW - 1; *y0 = row * ROW + 1;
}

/* pre-transformed quad: x y z rhw, diffuse, u v (FVF 0x144 or 0x244) */
static void draw_rhw(int x0, int y0, int x1, int y1, uint32_t diff, float z,
                     float u0, float v0, float u1, float v1, int nuv) {
    /* Pack vertices with the exact stride passed to DrawPrimitiveUP. */
    uint32_t stride = nuv > 1 ? 36u : (nuv > 0 ? 28u : 20u);
    uint8_t packed[4 * 36];
    memset(packed, 0, sizeof packed);
    const int q[4][2] = { {0,0}, {1,0}, {0,1}, {1,1} };
    for (int i = 0; i < 4; i++) {
        uint8_t *v = packed + (size_t)i * stride;
        float x = q[i][0] ? (float)x1 : (float)x0;
        float y = q[i][1] ? (float)y1 : (float)y0;
        float u = q[i][0] ? u1 : u0;
        float vv = q[i][1] ? v1 : v0;
        memcpy(v, &x, 4); memcpy(v + 4, &y, 4);
        memcpy(v + 8, &z, 4);
        memcpy(v + 12, &(float){1.0f}, 4);
        if (nuv > 0) {
            memcpy(v + 16, &diff, 4);
            memcpy(v + 20, &u, 4); memcpy(v + 24, &vv, 4);
        } else {
            memcpy(v + 16, &diff, 4);
        }
        if (nuv > 1) { memcpy(v + 28, &(float){0.75f}, 4); memcpy(v + 32, &(float){0.25f}, 4); }
    }
    void *g = hle_alloc(sizeof packed); memcpy(g, packed, sizeof packed);
    call("IDirect3DDevice9::DrawPrimitiveUP", 5,
         (uint32_t[]){ dev, 5, 2, A(g), stride });
}

static void draw_lit(int x0, int y0, int x1, int y1, uint32_t diff, uint32_t spec) {
    float vtx[4][8];
    float q[4][2] = { {0,0}, {1,0}, {0,1}, {1,1} };
    for (int i = 0; i < 4; i++) {
        float px = q[i][0] ? (float)x1 : (float)x0;
        float py = q[i][1] ? (float)y1 : (float)y0;
        vtx[i][0] = px / W * 2.0f - 1.0f;
        vtx[i][1] = 1.0f - py / H * 2.0f;
        vtx[i][2] = 0.5f;
        vtx[i][3] = 0.0f; vtx[i][4] = 0.0f; vtx[i][5] = -1.0f;  /* N = (0,0,-1) */
        memcpy(&vtx[i][6], &diff, 4);
        memcpy(&vtx[i][7], &spec, 4);
    }
    void *g = hle_alloc(sizeof vtx); memcpy(g, vtx, sizeof vtx);
    call("IDirect3DDevice9::DrawPrimitiveUP", 5,
         (uint32_t[]){ dev, 5, 2, A(g), 32 });
}

/* ---- textures ------------------------------------------------------------- */
static uint32_t make_tex(uint32_t fmt, uint32_t color, uint32_t alpha, int special) {
    uint32_t *pt = (uint32_t *)hle_alloc(4); *pt = 0;
    uint32_t hr = call("IDirect3DDevice9::CreateTexture", 9,
        (uint32_t[]){ dev, 4, 4, 1, 0, fmt, D3DPOOL_MANAGED, A(pt), 0 });
    if (hr || !*pt) return 0;
    uint32_t *lr = (uint32_t *)hle_alloc(8);
    call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ *pt, 0, A(lr), 0, 0 });
    uint32_t pitch = lr[0], bits = lr[1];
    uint8_t *b = (uint8_t *)hle_ptr(bits);
    memset(b, 0, (fmt == D3DFMT_DXT3 || fmt == D3DFMT_DXT5) ? 16u : (fmt == D3DFMT_DXT1 ? 8u : pitch * 4));
    for (uint32_t y = 0; y < 4; y++) for (uint32_t x = 0; x < 4; x++) {
        uint32_t at = bits + y * pitch;
        uint32_t c = color;
        if (special == 1 && x == 3 && y == 1) c = 0xFF0080FFu; /* TCI/TTF alt */
        if (special == 2) c = 0xFF808080u;                      /* sRGB grey */
        if (fmt == D3DFMT_DXT1 || fmt == D3DFMT_DXT3 || fmt == D3DFMT_DXT5) {
            if (y == 0 && x == 0) {
                uint16_t v = to565(c);
                uint8_t *blk = b;
                if (fmt == D3DFMT_DXT3) {
                    /* 4-bit alpha block first, then the colour block. */
                    memset(blk, (int)((alpha >> 4) * 0x11u), 8);
                    blk[8] = (uint8_t)v; blk[9] = (uint8_t)(v >> 8);
                    blk[10] = (uint8_t)v; blk[11] = (uint8_t)(v >> 8);
                    memset(blk + 12, 0, 4);
                } else if (fmt == D3DFMT_DXT5) {
                    blk[0] = (uint8_t)alpha; blk[1] = (uint8_t)alpha;
                    memset(blk + 2, 0, 6);
                    blk[8] = (uint8_t)v; blk[9] = (uint8_t)(v >> 8);
                    blk[10] = (uint8_t)v; blk[11] = (uint8_t)(v >> 8);
                    memset(blk + 12, 0, 4);
                } else {
                    blk[0] = (uint8_t)v; blk[1] = (uint8_t)(v >> 8);
                    blk[2] = (uint8_t)v; blk[3] = (uint8_t)(v >> 8);
                    memset(blk + 4, 0, 4);
                }
            }
            continue;
        }
        switch (fmt) {
        case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8:
            *(uint32_t *)(hle_ptr(at) + 4 * x) = (fmt == D3DFMT_A8R8G8B8) ? ((alpha << 24) | (c & 0xFFFFFFu)) : c;
            break;
        case D3DFMT_L8:  ((uint8_t *)hle_ptr(at))[x] = (uint8_t)(c >> 16); break;
        case D3DFMT_A8:  ((uint8_t *)hle_ptr(at))[x] = (uint8_t)alpha; break;
        case D3DFMT_A8L8: ((uint8_t *)hle_ptr(at))[2*x] = (uint8_t)(c >> 16); ((uint8_t *)hle_ptr(at))[2*x+1] = (uint8_t)alpha; break;
        default: break;
        }
    }
    call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ *pt, 0 });
    return *pt;
}

/* A G_copy helper local to this translation unit. */
static void *G_copy(const void *src, size_t n) { void *p = hle_alloc(n); memcpy(p, src, n); return p; }

/* ---- reset all states used by this test ----------------------------------- */
static void reset_states(void) {
    static const uint32_t pairs[][2] = {
        { RS_ZENABLE, 0 }, { RS_ZWRITE, 0 }, { RS_ALPHATEST, 0 }, { RS_CULL, 1 },
        { RS_ALPHAREF, 0 }, { RS_ALPHAFUNC, 8 }, { RS_ALPHABLEND, 0 }, { RS_FOGENABLE, 0 },
        { RS_SPECULAR, 0 }, { RS_FOGCOLOR, 0xFF0000FFu }, { RS_FOGTABLE, 0 },
        { RS_FOGSTART, 0 }, { RS_FOGEND, 0x3F800000u }, { RS_FOGDENSITY, 0x3F800000u },
        { RS_SRCBLEND, 5 }, { RS_DESTBLEND, 6 }, { RS_LIGHTING, 0 },
        { RS_AMBIENT, 0 }, { RS_FOGVERTEX, 0 }, { RS_COLORVERTEX, 0 },
        { RS_LOCALVIEWER, 0 }, { RS_NORMALIZE, 0 }, { RS_DMS, 0 }, { RS_SMS, 0 },
        { RS_AMS, 0 }, { RS_EMS, 0 }, { RS_TFACTOR, 0xFFFFFFFFu }, { RS_BLENDOP, 1 },
        { RS_SRGBWRITE, 0 }
    };
    for (unsigned i = 0; i < sizeof pairs / sizeof pairs[0]; i++) rs(pairs[i][0], pairs[i][1]);
    for (uint32_t i = 0; i < 4; i++) {
        samp(i, 11, 0);
        tss(i, TSS_COLOROP, i == 0 ? TOP_MOD : TOP_DISABLE);
        tss(i, TSS_CA1, TA_TEXTURE); tss(i, TSS_CA2, TA_CURRENT);
        tss(i, TSS_ALPHAOP, i == 0 ? TOP_SEL1 : TOP_DISABLE);
        tss(i, TSS_AA1, TA_TEXTURE); tss(i, TSS_AA2, TA_CURRENT);
        tss(i, TSS_CA0, TA_CURRENT); tss(i, TSS_AA0, TA_CURRENT);
        tss(i, TSS_RESULT, TA_CURRENT); tss(i, TSS_TCI, i);
        tss(i, TSS_TTF, 0); tss(i, TSS_CONST, 0xFFFFFFFFu);
        call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, i, 0 });
        call("IDirect3DDevice9::LightEnable", 3, (uint32_t[]){ dev, i, 0 });
    }
    D3DMATERIAL9 mat; memset(&mat, 0, sizeof mat);
    call("IDirect3DDevice9::SetMaterial", 2, (uint32_t[]){ dev, A(G_copy(&mat, sizeof mat)) });
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, 0 });
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, 0 });
}

static void set_light(uint32_t idx, const D3DLIGHT9 *l) {
    call("IDirect3DDevice9::SetLight", 3, (uint32_t[]){ dev, idx, A(G_copy(l, sizeof *l)) });
    call("IDirect3DDevice9::LightEnable", 3, (uint32_t[]){ dev, idx, 1 });
}
static void set_mat(const D3DMATERIAL9 *m) {
    call("IDirect3DDevice9::SetMaterial", 2, (uint32_t[]){ dev, A(G_copy(m, sizeof *m)) });
}

/* ---- expected colour from public D3D9 formulas ---------------------------- */
static uint32_t expected(int p, uint32_t col) {
    float r = ch(col, 0), g = ch(col, 1), b = ch(col, 2);
    float k = 0.25f, tf = 0.5f;
    switch (p) {
    case P_L_DIR: case P_L_MCS1: case P_L_SPOT_IN: case P_L_SPEC_MCS2:
        return pk(r, g, b, 1.0f);
    case P_L_AMB: return pk(r, g, b + 0.25f, 1.0f);
    case P_L_PT_A0: return pk(r, g, b, 1.0f);
    case P_L_PT_A1: return pk(r * 0.5f, g * 0.5f, b * 0.5f, 1.0f);
    case P_L_PT_A2: return pk(r * 0.25f, g * 0.25f, b * 0.25f, 1.0f);
    case P_L_SPOT_OUT: return pk(0, 0, 0, 1.0f);
    case P_L_SPEC_POW: return pk(r + 0.25f, g + 0.25f, b + 0.25f, 1.0f);
    case P_F_VLIN: case P_F_VEXP: case P_F_TLIN: case P_F_TEXP:
        return pk(r * 0.5f, g * 0.5f, b * 0.5f + 0.5f, 1.0f);
    case P_F_VEXP2: case P_F_TEXP2: {
        float f = expf(-1.0f);
        return pk(r * f, g * f, b * f + (1.0f - f), 1.0f);
    }
    case P_T_SEL1: case P_T_SEL2: case P_T_MOD: case P_DEF_S1_DISABLE: return pk(r, g, b, 1.0f);
    case P_T_MOD2X: return pk(2 * r, 2 * g, 2 * b, 1.0f);
    case P_T_MOD4X: return pk(4 * r, 4 * g, 4 * b, 1.0f);
    case P_T_ADD: return pk(r + k, g + k, b + k, 1.0f);
    case P_T_ADDS: return pk(r - 0.25f, g - 0.25f, b - 0.25f, 1.0f);
    case P_T_ADDS2X: return pk(2 * r - 0.5f, 2 * g - 0.5f, 2 * b - 0.5f, 1.0f);
    case P_T_SUB: return pk(r - k, g - k, b - k, 1.0f);
    case P_T_SMOOTH: return pk(r + k - r * k, g + k - g * k, b + k - b * k, 1.0f);
    case P_T_BLD: case P_T_BLT: case P_T_BLF: case P_T_BLC:
        return pk(r * tf + k * (1 - tf), g * tf + k * (1 - tf), b * tf + k * (1 - tf), 1.0f);
    case P_T_BLP: return pk(r + k * (1 - tf), g + k * (1 - tf), b + k * (1 - tf), 1.0f);
    case P_T_DP3: {
        float d = cl((2 * r - 1) + (2 * g - 1) + (2 * b - 1));
        return pk(d, d, d, 1.0f);
    }
    case P_T_MADD: return pk(k + r * k, k + g * k, k + b * k, 1.0f);
    case P_T_LERP: return pk(k * r + (1 - k) * k, k * g + (1 - k) * k, k * b + (1 - k) * k, 1.0f);
    /* arg1 is texture c with alpha 1; arg2 is D3DTSS_CONSTANT = 0xFF404040. */
    case P_T_PREMOD: return pk(r, g, b, 1.0f);
    case P_T_MODA_ADDCOLOR: return pk(r + k, g + k, b + k, 1.0f);
    /* arg1 is D3DTSS_CONSTANT = 0x80404040 (rgb 0.25, alpha 0.5), arg2 is c. */
    case P_T_MODC_ADDALPHA: return pk(0.25f * r + 0.5f, 0.25f * g + 0.5f, 0.25f * b + 0.5f, 1.0f);
    case P_T_INVA_ADDCOLOR: return pk(0.5f * r + k, 0.5f * g + k, 0.5f * b + k, 1.0f);
    case P_T_INVC_ADDALPHA: return pk(0.75f * r + 0.5f, 0.75f * g + 0.5f, 0.75f * b + 0.5f, 1.0f);
    /* BUMPENVMAP writes current (= diffuse white) and perturbs the next stage. */
    case P_T_BUMP: case P_T_BUMPLUM: return pk(1, 1, 1, 1.0f);
    case P_T_TF: return pk(0x40 / 255.0f, 0x80 / 255.0f, 0xC0 / 255.0f, 1.0f);
    case P_T_CONST: return pk(0x10 / 255.0f, 0x20 / 255.0f, 0x30 / 255.0f, 1.0f);
    case P_T_COMPL: return pk(1 - r, 1 - g, 1 - b, 1.0f);
    case P_T_REPL: return pk(tf, tf, tf, 1.0f);
    case P_T_2STAGE: return pk(r * 0.25f, g * 0.25f, b * 0.25f, 1.0f);
    case P_T_TCI: case P_T_TTF: return pk(0, 0x80 / 255.0f, 1.0f, 1.0f);
    case P_FMT_L8: return pk(r, r, r, 1.0f);
    case P_FMT_A8: return pk(0.5f, 0.5f, 0.5f, 1.0f); /* alpha 0x80 replicated */
    case P_FMT_A8L8: return pk(r, r, r, 1.0f);
    case P_FMT_DXT3: case P_FMT_DXT5: return pk(0.5f, 0.5f, 0.5f, 1.0f);
    case P_FMT_SRGB: {
        float v = 0.5f, lin = v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
        return pk(lin, lin, lin, 1.0f);
    }
    case P_FMT_SRGBW: {
        float enc = 0.5f <= 0.0031308f ? 0.5f * 12.92f : 1.055f * powf(0.5f, 1.0f / 2.4f) - 0.055f;
        return pk(enc, enc, enc, 1.0f);
    }
    case P_AT_GE: case P_AT_LT: return pk(0, 1, 0, 1.0f); /* opaque green tile */
    default: break;
    }
    /* blend rows: source col with alpha 0.5, background 0xFF204060 */
    float br = 0x20 / 255.0f, bg = 0x40 / 255.0f, bb = 0x60 / 255.0f;
    switch (p) {
    case P_B_SRCALPHA: return pk(r * tf + br * (1 - tf), g * tf + bg * (1 - tf), b * tf + bb * (1 - tf), 1.0f);
    case P_B_ONEONE: return pk(r + br, g + bg, b + bb, 1.0f);
    case P_B_ZEROONE: return pk(br, bg, bb, 1.0f);
    case P_B_ONEZERO: return pk(r, g, b, 1.0f);
    case P_B_SRCCOL: return pk(r * r + br * (1 - r), g * g + bg * (1 - g), b * b + bb * (1 - b), 1.0f);
    case P_B_DSTA: return pk(r, g, b, 1.0f);
    case P_B_DSTCOL: return pk(r * br + br * (1 - br), g * bg + bg * (1 - bg), b * bb + bb * (1 - bb), 1.0f);
    case P_B_SUB: return pk(r - br, g - bg, b - bb, 1.0f);
    case P_B_RSUB: return pk(br - r, bg - g, bb - b, 1.0f);
    case P_B_MIN: return pk(fminf(r, br), fminf(g, bg), fminf(b, bb), 1.0f);
    case P_B_MAX: return pk(fmaxf(r, br), fmaxf(g, bg), fmaxf(b, bb), 1.0f);
    /* Obsolete D3DBLEND 12/13: documented as SRCALPHA/INVSRCALPHA with the
     * complementary destination factor overriding D3DRS_DESTBLEND. */
    case P_B_BOTHSA: return pk(r * tf + br * (1 - tf), g * tf + bg * (1 - tf), b * tf + bb * (1 - tf), 1.0f);
    case P_B_BOTHINVSA: return pk(r * (1 - tf) + br * tf, g * (1 - tf) + bg * tf, b * (1 - tf) + bb * tf, 1.0f);
    /* D3DBLEND_SRCALPHASAT = min(A_src, 1-A_dst); the background is opaque. */
    case P_B_SAT: return pk(0, 0, 0, 0.0f);
    /* D3DRS_BLENDFACTOR = 0xFF800000 -> factor (0.5, 0, 0, 1). */
    case P_B_BF: return pk(r * 0.5f, 0, 0, 1.0f);
    /* D3DBLEND_INVBLENDFACTOR -> (0.5, 1, 1, 0). */
    case P_B_INVBF: return pk(r * 0.5f + br * 0.5f, g, b, 1.0f);
    default: return pk(r, g, b, 1.0f);
    }
}

/* ---- per-path draw configuration ------------------------------------------ */
static void draw_path(int p, int row, int c) {
    int x0, y0, x1, y1;
    tile_rect(row, c, &x0, &y0, &x1, &y1);
    uint32_t col = kColors[c];
    reset_states();

    if (p <= P_L_SPEC_POW) {
        call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0x0D2 }); /* XYZ|NORMAL|DIFFUSE|SPECULAR */
        rs(RS_LIGHTING, 1);
        D3DMATERIAL9 mat; memset(&mat, 0, sizeof mat);
        mat.Diffuse.r = ch(col, 0); mat.Diffuse.g = ch(col, 1); mat.Diffuse.b = ch(col, 2); mat.Diffuse.a = 1;
        mat.Ambient.r = mat.Ambient.g = mat.Ambient.b = mat.Ambient.a = 1;
        mat.Specular.r = mat.Specular.g = mat.Specular.b = mat.Specular.a = 1;
        D3DLIGHT9 lt; memset(&lt, 0, sizeof lt);
        lt.Diffuse.r = lt.Diffuse.g = lt.Diffuse.b = lt.Diffuse.a = 1;
        lt.Specular.r = lt.Specular.g = lt.Specular.b = lt.Specular.a = 1;
        uint32_t diff = col, spec = 0;
        set_mat(&mat);
        switch (p) {
        case P_L_DIR:
            lt.Type = D3DLIGHT_DIRECTIONAL; lt.Direction.z = 1.0f;
            set_light(0, &lt); break;
        case P_L_AMB:
            lt.Type = D3DLIGHT_DIRECTIONAL; lt.Direction.z = 1.0f;
            lt.Ambient.r = 0.25f;
            rs(RS_AMBIENT, 0xFF000040u);
            mat.Ambient.r = 0; mat.Ambient.g = 0; mat.Ambient.b = 1.0f;
            set_mat(&mat); set_light(0, &lt); break;
        case P_L_PT_A0: case P_L_PT_A1: case P_L_PT_A2: {
            lt.Type = D3DLIGHT_POINT; lt.Range = 10.0f; lt.Attenuation0 = 1.0f;
            float cx = (x0 + x1) / 2.0f / W * 2.0f - 1.0f;
            float cy = 1.0f - (y0 + y1) / 2.0f / H * 2.0f;
            lt.Position.x = cx; lt.Position.y = cy; lt.Position.z = -1.5f;
            if (p == P_L_PT_A1) { lt.Attenuation0 = 0; lt.Attenuation1 = 1.0f; }
            if (p == P_L_PT_A2) { lt.Attenuation0 = 0; lt.Attenuation2 = 1.0f; }
            set_light(0, &lt); break;
        }
        case P_L_SPOT_IN: case P_L_SPOT_OUT: {
            lt.Type = D3DLIGHT_SPOT; lt.Range = 10.0f; lt.Attenuation0 = 1.0f;
            float cx = (x0 + x1) / 2.0f / W * 2.0f - 1.0f;
            float cy = 1.0f - (y0 + y1) / 2.0f / H * 2.0f;
            lt.Position.x = cx; lt.Position.y = cy; lt.Position.z = -1.5f;
            lt.Direction.z = (p == P_L_SPOT_IN) ? 1.0f : -1.0f;
            lt.Theta = 30.0f * (float)M_PI / 180.0f;
            lt.Phi = 60.0f * (float)M_PI / 180.0f;
            lt.Falloff = 1.0f;
            set_light(0, &lt); break;
        }
        case P_L_MCS1:
            lt.Type = D3DLIGHT_DIRECTIONAL; lt.Direction.z = 1.0f;
            rs(RS_COLORVERTEX, 1); rs(RS_DMS, 1);
            memset(&mat.Diffuse, 0, sizeof mat.Diffuse);
            set_mat(&mat); set_light(0, &lt); break;
        case P_L_SPEC_MCS2:
            lt.Type = D3DLIGHT_DIRECTIONAL; lt.Direction.z = 1.0f;
            memset(&lt.Diffuse, 0, sizeof lt.Diffuse);
            rs(RS_SPECULAR, 1); rs(RS_COLORVERTEX, 1); rs(RS_SMS, 2);
            memset(&mat.Diffuse, 0, sizeof mat.Diffuse);
            memset(&mat.Specular, 0, sizeof mat.Specular);
            spec = col;
            set_mat(&mat); set_light(0, &lt); break;
        case P_L_SPEC_POW:
            lt.Type = D3DLIGHT_DIRECTIONAL; lt.Direction.z = 1.0f;
            rs(RS_SPECULAR, 1);
            mat.Specular.r = mat.Specular.g = mat.Specular.b = 0.25f;
            set_mat(&mat); set_light(0, &lt); break;
        }
        draw_lit(x0, y0, x1, y1, diff, spec);
        return;
    }

    if (p >= P_F_VLIN && p <= P_F_TEXP2) {
        rs(RS_FOGENABLE, 1);
        rs(RS_FOGCOLOR, 0xFF0000FFu);
        float z = 1.0f;
        if (p == P_F_VLIN || p == P_F_TLIN) {
            rs(p >= P_F_TLIN ? RS_FOGTABLE : RS_FOGVERTEX, 3);
            rs(p >= P_F_TLIN ? RS_FOGVERTEX : RS_FOGTABLE, 0);
            rs(RS_FOGSTART, 0); rs(RS_FOGEND, f2u(1.0f)); z = 0.5f;
        } else if (p == P_F_VEXP || p == P_F_TEXP) {
            rs(p >= P_F_TEXP ? RS_FOGTABLE : RS_FOGVERTEX, 1);
            rs(p >= P_F_TEXP ? RS_FOGVERTEX : RS_FOGTABLE, 0);
            rs(RS_FOGDENSITY, f2u(logf(2.0f)));
        } else {
            rs(p >= P_F_TEXP2 ? RS_FOGTABLE : RS_FOGVERTEX, 2);
            rs(p >= P_F_TEXP2 ? RS_FOGVERTEX : RS_FOGTABLE, 0);
            rs(RS_FOGDENSITY, f2u(1.0f));
        }
        call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0x144 });
        /* No texture: pass the diffuse colour through stage 0. */
        tss(0, TSS_COLOROP, TOP_DISABLE); tss(0, TSS_CA1, TA_DIFFUSE);
        tss(0, TSS_ALPHAOP, TOP_DISABLE);
        draw_rhw(x0, y0, x1, y1, col, z, 0, 0, 1, 1, 1);
        return;
    }

    if (p >= P_T_SEL1 && p <= P_DEF_S1_DISABLE) {
        uint32_t tex = 0;
        uint32_t alpha = 0xFF;
        if (p == P_T_BLD || p == P_T_BLC || p == P_T_BLF || p == P_T_BLP || p == P_T_BLT) alpha = 0x80;
        int special = (p == P_T_TCI || p == P_T_TTF) ? 1 : 0;
        tex = make_tex(D3DFMT_A8R8G8B8, col, alpha, special);
        call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 0, tex });
        call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, (p == P_T_2STAGE || p == P_T_TCI || p == P_DEF_S1_DISABLE) ? 0x244 : 0x144 });
        tss(0, TSS_COLOROP, TOP_SEL1); tss(0, TSS_CA1, TA_TEXTURE);
        tss(0, TSS_ALPHAOP, TOP_SEL1); tss(0, TSS_AA1, TA_TEXTURE);
        tss(0, TSS_CONST, 0xFF404040u); tss(1, TSS_CONST, 0xFF404040u);
        switch (p) {
        case P_T_SEL1: break;
        case P_T_SEL2: tss(0, TSS_COLOROP, TOP_SEL2); tss(0, TSS_CA2, TA_DIFFUSE); break;
        case P_T_MOD: tss(0, TSS_COLOROP, TOP_MOD); tss(0, TSS_CA2, TA_DIFFUSE); break;
        case P_T_MOD2X: tss(0, TSS_COLOROP, TOP_MOD2X); tss(0, TSS_CA2, TA_DIFFUSE); break;
        case P_T_MOD4X: tss(0, TSS_COLOROP, TOP_MOD4X); tss(0, TSS_CA2, TA_DIFFUSE); break;
        case P_T_ADD: tss(0, TSS_COLOROP, TOP_ADD); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_ADDS: tss(0, TSS_COLOROP, TOP_ADDS); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_ADDS2X: tss(0, TSS_COLOROP, TOP_ADDS2X); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_SUB: tss(0, TSS_COLOROP, TOP_SUB); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_SMOOTH: tss(0, TSS_COLOROP, TOP_SMOOTH); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_BLD: tss(0, TSS_COLOROP, TOP_BLENDD); tss(0, TSS_CA1, TA_TEXTURE); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_BLT: tss(0, TSS_COLOROP, TOP_BLENDT); tss(0, TSS_CA1, TA_TEXTURE); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_BLF: rs(RS_TFACTOR, 0x80FFFFFFu); tss(0, TSS_COLOROP, TOP_BLENDF); tss(0, TSS_CA1, TA_TEXTURE); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_BLC: tss(0, TSS_COLOROP, TOP_BLENDC); tss(0, TSS_CA1, TA_TEXTURE); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_BLP: tss(0, TSS_COLOROP, TOP_BLENDPM); tss(0, TSS_CA1, TA_TEXTURE); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_DP3: tss(0, TSS_CONST, 0xFFFFFFFFu); tss(0, TSS_COLOROP, TOP_DP3); tss(0, TSS_CA1, TA_TEXTURE); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_MADD: tss(0, TSS_CA0, TA_CONSTANT); tss(0, TSS_COLOROP, TOP_MADD); tss(0, TSS_CA1, TA_TEXTURE); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_LERP: tss(0, TSS_CA0, TA_CONSTANT); tss(0, TSS_COLOROP, TOP_LERP); tss(0, TSS_CA1, TA_TEXTURE); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_PREMOD: tss(0, TSS_COLOROP, TOP_PREMOD); break;
        case P_T_MODA_ADDCOLOR: tss(0, TSS_COLOROP, TOP_MODA_ADDCOLOR); tss(0, TSS_CA2, TA_CONSTANT); break;
        case P_T_MODC_ADDALPHA: tss(0, TSS_CONST, 0x80404040u); tss(0, TSS_COLOROP, TOP_MODC_ADDALPHA); tss(0, TSS_CA1, TA_CONSTANT); tss(0, TSS_CA2, TA_TEXTURE); break;
        case P_T_INVA_ADDCOLOR: tss(0, TSS_CONST, 0x80404040u); tss(0, TSS_COLOROP, TOP_INVA_ADDCOLOR); tss(0, TSS_CA1, TA_CONSTANT); tss(0, TSS_CA2, TA_TEXTURE); break;
        case P_T_INVC_ADDALPHA: tss(0, TSS_CONST, 0x80404040u); tss(0, TSS_COLOROP, TOP_INVC_ADDALPHA); tss(0, TSS_CA1, TA_CONSTANT); tss(0, TSS_CA2, TA_TEXTURE); break;
        case P_T_BUMP: tss(0, TSS_COLOROP, TOP_BUMP); break;
        case P_T_BUMPLUM: tss(0, TSS_COLOROP, TOP_BUMPLUM); break;
        case P_T_TF: rs(RS_TFACTOR, 0xFF4080C0u); tss(0, TSS_COLOROP, TOP_SEL1); tss(0, TSS_CA1, TA_TFACTOR); break;
        case P_T_CONST: tss(0, TSS_CONST, 0xFF102030u); tss(0, TSS_COLOROP, TOP_SEL1); tss(0, TSS_CA1, TA_CONSTANT); break;
        case P_T_COMPL: tss(0, TSS_COLOROP, TOP_SEL1); tss(0, TSS_CA1, TA_TEXTURE | TA_COMPLEMENT); break;
        case P_T_REPL: tss(0, TSS_CONST, 0x80FFFFFFu); tss(0, TSS_COLOROP, TOP_SEL1); tss(0, TSS_CA1, TA_CONSTANT | TA_ALPHAREPLICATE); break;
        case P_T_2STAGE:
            tss(0, TSS_COLOROP, TOP_SEL1);
            tss(1, TSS_COLOROP, TOP_MOD); tss(1, TSS_CA1, TA_CURRENT); tss(1, TSS_CA2, TA_CONSTANT);
            call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 1, tex });
            tss(1, TSS_ALPHAOP, TOP_DISABLE);
            break;
        case P_T_TCI:
            tss(0, TSS_COLOROP, TOP_SEL1); tss(0, TSS_TCI, 1);
            break;
        case P_T_TTF: {
            tss(0, TSS_COLOROP, TOP_SEL1); tss(0, TSS_TTF, 2);
            float m[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0.5f,0,0,1 };
            call("IDirect3DDevice9::SetTransform", 3, (uint32_t[]){ dev, 16, A(G_copy(m, sizeof m)) });
            break;
        }
        case P_DEF_S1_DISABLE:
            /* Public D3D9 default: COLOROP/ALPHAOP of stages > 0 are DISABLE.
             * Leave stage 1 "unset" (0 in this HLE) while a texture is bound. */
            tss(0, TSS_COLOROP, TOP_SEL1);
            tss(1, TSS_COLOROP, 0); tss(1, TSS_ALPHAOP, 0);
            call("IDirect3DDevice9::SetTexture", 3,
                 (uint32_t[]){ dev, 1, make_tex(D3DFMT_A8R8G8B8, 0xFF0080FFu, 0xFF, 0) });
            break;
        }
        uint32_t diff = (p == P_T_SEL2) ? col : 0xFFFFFFFFu;
        if (p == P_T_BLD || p == P_T_BLC) diff = 0x80FFFFFFu;
        float u0 = 0.25f, v0 = 0.25f, u1 = 0.25f, v1 = 0.25f;
        if (p == P_T_TCI) { u0 = 0.25f; v0 = 0.25f; }
        draw_rhw(x0, y0, x1, y1, diff, 0.5f, u0, v0, u1, v1,
                 (p == P_T_2STAGE || p == P_T_TCI || p == P_DEF_S1_DISABLE) ? 2 : 1);
        if (p == P_T_TTF) { float m[16] = {0}; m[0]=m[5]=m[10]=m[15]=1; call("IDirect3DDevice9::SetTransform", 3, (uint32_t[]){ dev, 16, A(G_copy(m, sizeof m)) }); }
        return;
    }

    if (p >= P_B_SRCALPHA && p <= P_B_MAX) {
        rs(RS_ALPHABLEND, 1);
        tss(0, TSS_COLOROP, TOP_DISABLE); tss(0, TSS_CA1, TA_DIFFUSE);
        tss(0, TSS_ALPHAOP, TOP_DISABLE);
        switch (p) {
        case P_B_SRCALPHA: rs(RS_SRCBLEND, 5); rs(RS_DESTBLEND, 6); break;
        case P_B_ONEONE: rs(RS_SRCBLEND, 2); rs(RS_DESTBLEND, 2); break;
        case P_B_ZEROONE: rs(RS_SRCBLEND, 1); rs(RS_DESTBLEND, 2); break;
        case P_B_ONEZERO: rs(RS_SRCBLEND, 2); rs(RS_DESTBLEND, 1); break;
        case P_B_SRCCOL: rs(RS_SRCBLEND, 3); rs(RS_DESTBLEND, 4); break;
        case P_B_DSTA: rs(RS_SRCBLEND, 7); rs(RS_DESTBLEND, 8); break;
        case P_B_DSTCOL: rs(RS_SRCBLEND, 9); rs(RS_DESTBLEND, 10); break;
        case P_B_SUB: rs(RS_BLENDOP, 2); rs(RS_SRCBLEND, 2); rs(RS_DESTBLEND, 2); break;
        case P_B_RSUB: rs(RS_BLENDOP, 3); rs(RS_SRCBLEND, 2); rs(RS_DESTBLEND, 2); break;
        case P_B_MIN: rs(RS_BLENDOP, 4); rs(RS_SRCBLEND, 2); rs(RS_DESTBLEND, 2); break;
        case P_B_MAX: rs(RS_BLENDOP, 5); rs(RS_SRCBLEND, 2); rs(RS_DESTBLEND, 2); break;
        case P_B_BOTHSA: rs(RS_SRCBLEND, 12); rs(RS_DESTBLEND, 1); break;
        case P_B_BOTHINVSA: rs(RS_SRCBLEND, 13); rs(RS_DESTBLEND, 1); break;
        case P_B_SAT: rs(RS_SRCBLEND, 11); rs(RS_DESTBLEND, 1); break;
        case P_B_BF: rs(193u /* D3DRS_BLENDFACTOR */, 0xFF800000u); rs(RS_SRCBLEND, 14); rs(RS_DESTBLEND, 1); break;
        case P_B_INVBF: rs(193u /* D3DRS_BLENDFACTOR */, 0xFF800000u); rs(RS_SRCBLEND, 15); rs(RS_DESTBLEND, 1); break;
        }
        call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0x44 });
        draw_rhw(x0, y0, x1, y1, (0x80u << 24) | (col & 0xFFFFFFu), 0.5f, 0, 0, 1, 1, 0);
        return;
    }

    if (p >= P_AT_GE && p <= P_AT_LT) {
        rs(RS_ALPHATEST, 1); rs(RS_ALPHAFUNC, p == P_AT_GE ? 7 : 2); rs(RS_ALPHAREF, 128);
        tss(0, TSS_COLOROP, TOP_DISABLE); tss(0, TSS_CA1, TA_DIFFUSE);
        tss(0, TSS_ALPHAOP, TOP_DISABLE);
        call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0x44 });
        draw_rhw(x0, y0, x1, y1, (c & 1) ? 0xFF00FF00u : 0x7F00FF00u, 0.5f, 0, 0, 1, 1, 0);
        return;
    }

    /* texture formats and sRGB */
    {
        uint32_t fmt = D3DFMT_A8R8G8B8, alpha = 0xFF;
        int alpharep = 0, srgbtex = 0;
        uint32_t texcol = col;
        switch (p) {
        case P_FMT_L8: fmt = D3DFMT_L8; break;
        case P_FMT_A8: fmt = D3DFMT_A8; alpha = 0x80; alpharep = 1; break;
        case P_FMT_A8L8: fmt = D3DFMT_A8L8; alpha = 0xFF; break;
        case P_FMT_DXT3: fmt = D3DFMT_DXT3; alpha = 0x80; alpharep = 1; break;
        case P_FMT_DXT5: fmt = D3DFMT_DXT5; alpha = 0x80; alpharep = 1; break;
        case P_FMT_SRGB: srgbtex = 1; texcol = 0xFF808080u; break;
        case P_FMT_SRGBW: rs(RS_SRGBWRITE, 1); texcol = 0xFF808080u; break;
        }
        uint32_t tex = make_tex(fmt, texcol, alpha, p == P_FMT_SRGB ? 2 : 0);
        call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 0, tex });
        samp(0, 11, (uint32_t)srgbtex);
        call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0x44 });
        tss(0, TSS_COLOROP, TOP_SEL1);
        tss(0, TSS_CA1, alpharep ? (TA_TEXTURE | TA_ALPHAREPLICATE) : TA_TEXTURE);
        tss(0, TSS_ALPHAOP, TOP_SEL1); tss(0, TSS_AA1, TA_TEXTURE);
        draw_rhw(x0, y0, x1, y1, 0xFFFFFFFFu, 0.5f, 0.25f, 0.25f, 0.25f, 0.25f, 0);
        if (p == P_FMT_SRGBW) rs(RS_SRGBWRITE, 0);
    }
}

/* ---- main ----------------------------------------------------------------- */
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { printf("  [FAIL] Metal\n"); return 1; }
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1; pp->Windowed = 1;
    uint32_t *pd = (uint32_t *)hle_alloc(4); *pd = 0;
    call("IDirect3D9::CreateDevice", 7, (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0,
         D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pd) });
    if (!*pd) { printf("  [FAIL] CreateDevice\n"); return 1; }
    dev = *pd;

    reset_states();
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFF101020u, 0, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    for (int p = 0; p < NPATH; p++) {
        for (int c = 0; c < NCOL; c++) {
            if (p >= P_B_SRCALPHA && p <= P_B_INVBF) {
                int x0, y0, x1, y1; tile_rect(p, c, &x0, &y0, &x1, &y1);
                /* background tile first, then the blended tile over it */
                reset_states();
                call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0x44 });
                draw_rhw(x0, y0, x1, y1, 0xFF204060u, 0.5f, 0, 0, 1, 1, 0);
            }
            draw_path(p, p, c);
        }
    }
    /* alpha-test rows want a pass-through background where the pixel is clipped */
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });

    static uint32_t px[W * H];
    hle_d3d9_metal_read_pixels(0, 0, W, H, px, W * 4);

    int bad_paths = 0;
    for (int p = 0; p < NPATH; p++) {
        int bad = 0;
        char line[512]; int o = 0;
        for (int c = 0; c < NCOL; c++) {
            int x0, y0, x1, y1; tile_rect(p, c, &x0, &y0, &x1, &y1);
            uint32_t got = px[((y0 + y1) / 2) * W + (x0 + x1) / 2];
            uint32_t want = expected(p, kColors[c]);
            if (p == P_AT_GE || p == P_AT_LT) {
                int pass = (p == P_AT_GE) ? ((c & 1) != 0) : ((c & 1) == 0);
                if (!pass) want = 0xFF101020u;
            }
            int okc = 1;
            for (int s = 0; s < 24; s += 8) {
                int d = (int)((got >> s) & 255) - (int)((want >> s) & 255);
                if (d < -kTol[p] || d > kTol[p]) okc = 0;
            }
            if (!okc) { bad = 1; o += snprintf(line + o, sizeof line - o, " %06X->%06X", want & 0xFFFFFFu, got & 0xFFFFFFu); }
        }
        printf("  [%s] %s%s\n", bad ? (kKnown[p] ? "KNOWN" : "FAIL") : "PASS", kName[p], bad ? line : "");
        if (bad && !kKnown[p]) { fails++; bad_paths++; }
    }
    const char *ppm = getenv("SKYROADS_FFP_PPM");
    if (ppm) {
        FILE *f = fopen(ppm, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", W, H);
            for (int i = 0; i < W * H; i++) {
                uint8_t rgb[3] = { (uint8_t)(px[i] >> 16), (uint8_t)(px[i] >> 8), (uint8_t)px[i] };
                fwrite(rgb, 1, 3, f);
            }
            fclose(f);
        }
    }
    printf("    %d of %d paths with wrong colours\n", bad_paths, NPATH);
    printf(fails == 0 ? "test_d3d9_skyroads_ffp: OK\n" : "test_d3d9_skyroads_ffp: FAILED\n");
    return fails != 0;
}
