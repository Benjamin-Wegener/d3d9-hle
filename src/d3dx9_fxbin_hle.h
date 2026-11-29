#ifndef D3DX9_FXBIN_HLE_H
#define D3DX9_FXBIN_HLE_H

#include "win32hle.h"
#include "d3dx9_effect_hle.h"

/* D3DX9 compiled-effect container, reconstructed from the shipped d3dx9_34.dll
 * parser (D3DXCreateEffectEx -> FUN_00544a19 and its record readers). This is an
 * independent implementation derived from observed behaviour, not copied code.
 *
 * All fields are little-endian DWORDs; offsets are BYTE offsets into the CTAB
 * blob. Strings there are NUL-terminated ASCII.
 *
 *   [0] token = 0xFEFF0901
 *   [1] ctab_size in bytes, followed by ceil(ctab_size/4) DWORDs of CTAB data
 *   [..] param_count, technique_count, object_count, group_count
 *
 *   param[param_count]:
 *       name, semantic, type_flags, annotation_count
 *       annotation[annotation_count]: name, value
 *   technique[technique_count]:
 *       name, annotation_count, pass_count
 *       annotation[annotation_count]: name, value
 *       pass[pass_count]:
 *           name, annotation_count, state_count
 *           annotation[annotation_count]: name, value
 *           state[state_count]: state_type, value_type, name, value   (4 DWORDs)
 *
 * The XNA4 wrapper token carries a DWORD offset to the payload. Object and
 * group records are not needed for technique/pass discovery and are skipped.
 */
#define D3DXFX_TOKEN        0xFEFF0901u
#define D3DXFX_TOKEN_XNA4   0xBCF00BCFu
#define D3DXFX_NAME_LEN     64

/* state_type packs the state family and stage without changing the four-DWORD
 * record layout: low byte = state code, next byte = stage, next byte = kind
 * (0 D3DRS, 1 D3DSAMP, 2 D3DTSS, 3 SetTexture), high byte bit 7 = global.
 * Legacy blobs with state_type < 256 remain plain D3DRS render states. */
#define D3DXFX_ST_GLOBAL   0x80u
#define D3DXFX_ST_KIND     0xFFu
#define D3DXFX_ST_STAGE    0xFFu
#define D3DXFX_ST_STATE    0xFFu
#define D3DXFX_ST(kind, stage, state, global) \
    (((uint32_t)((global) ? D3DXFX_ST_GLOBAL : 0u) << 24) | \
     ((uint32_t)(kind) << 16) | ((uint32_t)(stage) << 8) | (uint32_t)(state))

/* Parameter flags in the type_flags field of a parameter record (the public
 * blob has room for them; old blobs carry 0 and keep the default float type). */
#define D3DXFX_PT_FLOAT    1u
#define D3DXFX_PT_VECTOR   2u
#define D3DXFX_PT_TEXTURE  3u
#define D3DXFX_PT_INT      4u
#define D3DXFX_PT_BOOL     5u
#define D3DXFX_PT_MATRIX   6u   /* floatRxC, row-major D3DXMATRIX; default identity */

typedef struct {
    uint32_t state;
    uint32_t value;
    uint32_t ref_off;    /* ctab offset of a <parameter> name, 0 = constant */
    uint32_t kind;       /* 0 D3DRS, 1 D3DSAMP, 2 D3DTSS, 3 SetTexture */
    uint32_t stage;
    int16_t  tech, pass; /* -1/-1 for effect-global sampler states */
} fxbin_state_t;

typedef struct {
    char name[D3DXFX_NAME_LEN];
    /* Byte offsets into the original blob for embedded VS/PS bytecode (0 = none). */
    uint32_t vs_off;
    uint32_t vs_len;
    uint32_t ps_off;
    uint32_t ps_len;
    fxbin_state_t *states;
    uint32_t nstates;
} fxbin_pass_t;

typedef struct {
    char name[D3DXFX_NAME_LEN];
    fxbin_pass_t *passes;
    uint32_t npass;
    uint32_t nannot;
    char (*annot_name)[D3DXFX_NAME_LEN];
    char (*annot_val)[256];
} fxbin_tech_t;

typedef struct {
    char (*param)[D3DXFX_NAME_LEN];
    uint32_t *param_flags;
    uint32_t nparam;
    fxbin_tech_t *techs;
    uint32_t ntech;
    const uint8_t *blob;
    uint32_t blob_size;
    const uint8_t *ctab;         /* CTAB start inside the blob */
    uint32_t ctab_size;
} fxbin_desc_t;

/* 1 on a well-formed blob whose offsets stay inside the buffer. */
int      hle_d3d9fxbin_parse(const uint8_t *data, uint32_t size, fxbin_desc_t *out);
void     hle_d3d9fxbin_free(fxbin_desc_t *desc);
uint32_t hle_d3d9fx_effect_from_desc(uint32_t pool, const fxbin_desc_t *desc);
extern const win32hle_shim win32hle_d3d9fxbin[];

#endif /* D3DX9_FXBIN_HLE_H */
