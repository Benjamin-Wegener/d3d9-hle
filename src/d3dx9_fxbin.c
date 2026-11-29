/*
 * d3dx9_fxbin.c - parser for compiled D3D9 effect containers and the
 * D3DXCreateEffectFromMemory entry point. The byte layout is the one observed
 * in the shipped d3dx9_34.dll parser; see d3dx9_fxbin_hle.h.
 *
 * Untrusted input: every word, offset, count and string is bounded against
 * the buffer before use. No code from another runtime was copied.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "d3dx9_fxbin_hle.h"
#include "d3dx9_effect_hle.h"

#define D3DERR_INVALIDCALL 0x8876086Cu
#define FX_MAX_CTAB        (16u << 20)
#define FX_MAX_ANNOT       65536u
#define FX_MAX_STATE       65536u
#define FX_MAX_COUNT       65536u

typedef struct { const uint8_t *d; uint32_t n, w; } reader_t;

static int word(reader_t *r, uint32_t *out) {
    uint32_t o = r->w * 4u;
    if (r->w > (r->n >> 2) || o > r->n - 4u) return 0;
    const uint8_t *p = r->d + o;
    *out = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    r->w++;
    return 1;
}
static int skip(reader_t *r, uint32_t n) {
    if (n > 0x3FFFFFFFu || r->w > (0x3FFFFFFFu - n)) return 0;
    uint32_t end = r->w + n;
    if (end > (r->n >> 2)) return 0;
    r->w = end;
    return 1;
}

/* A name is a byte offset into the CTAB blob; offset 0 is its first string. */
static const char *ctab_name(const uint8_t *ctab, uint32_t size, uint32_t off) {
    if (off >= size) return 0;
    const char *s = (const char *)ctab + off;
    if (!memchr(s, 0, (size_t)(size - off))) return 0;
    return s;
}

/* Consume annotation_count pairs of DWORDs, validating them on the way. */
static int skip_annots(reader_t *r, const uint8_t *ctab, uint32_t csize, uint32_t count) {
    if (count > FX_MAX_ANNOT) return 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t name, value;
        if (!word(r, &name) || !word(r, &value)) return 0;
        if (!ctab_name(ctab, csize, name)) return 0;
    }
    return 1;
}

int hle_d3d9fxbin_parse(const uint8_t *d, uint32_t n, fxbin_desc_t *out) {
    reader_t r;
    uint32_t token, csize, nparam, ntech, nobj, ngrp;
    const uint8_t *ctab;
    if (!d || !out || n < 24u) return 0;
    memset(out, 0, sizeof *out);
    out->blob = d;
    out->blob_size = n;
    r.d = d, r.n = n, r.w = 0;

    if (!word(&r, &token)) return 0;
    if (token == D3DXFX_TOKEN_XNA4) {               /* XNA 4 wrapper */
        uint32_t off;
        if (!word(&r, &off) || off < 8u || (off & 3u) || off > n - 8u) return 0;
        r.d += off, r.n -= off, r.w = 0;
        if (!word(&r, &token)) return 0;
    }
    if (token != D3DXFX_TOKEN) return 0;
    if (!word(&r, &csize) || csize > FX_MAX_CTAB || csize > r.n) return 0;
    ctab = r.d + r.w * 4u;                          /* CTAB starts at the current DWORD */
    out->ctab = ctab;
    out->ctab_size = csize;
    if (!skip(&r, (csize + 3u) >> 2)) return 0;
    if (!word(&r, &nparam) || !word(&r, &ntech) || !word(&r, &nobj) || !word(&r, &ngrp)) return 0;
    if (nparam > FX_MAX_COUNT || ntech > FX_MAX_COUNT || nobj > FX_MAX_COUNT || ngrp > FX_MAX_COUNT) return 0;

    /* Parameters: name, semantic, type flags, annotation count. */
    if (nparam) {
        out->param = calloc(nparam, sizeof *out->param);
        out->param_flags = calloc(nparam, sizeof *out->param_flags);
        if (!out->param || !out->param_flags) { hle_d3d9fxbin_free(out); return 0; }
    }
    for (uint32_t i = 0; i < nparam; i++) {
        uint32_t name, semantic, flags, annot;
        if (!word(&r, &name) || !word(&r, &semantic) || !word(&r, &flags) || !word(&r, &annot)) { hle_d3d9fxbin_free(out); return 0; }
        const char *s = ctab_name(ctab, csize, name);
        if (!s) { hle_d3d9fxbin_free(out); return 0; }
        uint32_t pi = out->nparam++;
        snprintf(out->param[pi], D3DXFX_NAME_LEN, "%s", s);
        out->param_flags[pi] = flags;
        if (!skip_annots(&r, ctab, csize, annot)) { hle_d3d9fxbin_free(out); return 0; }
    }
    /* Techniques: name, annotation count, pass count, then their passes. */
    if (ntech) {
        out->techs = calloc(ntech, sizeof *out->techs);
        if (!out->techs) { hle_d3d9fxbin_free(out); return 0; }
    }
    for (uint32_t t = 0; t < ntech; t++) {
        uint32_t name, annot, npass;
        if (!word(&r, &name) || !word(&r, &annot) || !word(&r, &npass)) { hle_d3d9fxbin_free(out); return 0; }
        const char *s = ctab_name(ctab, csize, name);
        if (!s) { hle_d3d9fxbin_free(out); return 0; }
        fxbin_tech_t *tt = &out->techs[out->ntech++];
        snprintf(tt->name, D3DXFX_NAME_LEN, "%s", s);
        if (npass > FX_MAX_COUNT) { hle_d3d9fxbin_free(out); return 0; }
        if (annot > FX_MAX_ANNOT) { hle_d3d9fxbin_free(out); return 0; }
        if (annot) {
            tt->annot_name = calloc(annot, sizeof *tt->annot_name);
            tt->annot_val  = calloc(annot, sizeof *tt->annot_val);
            if (!tt->annot_name || !tt->annot_val) { hle_d3d9fxbin_free(out); return 0; }
        }
        for (uint32_t ai = 0; ai < annot; ai++) {
            uint32_t aname = 0, avalue = 0;
            if (!word(&r, &aname) || !word(&r, &avalue)) { hle_d3d9fxbin_free(out); return 0; }
            const char *ans = ctab_name(ctab, csize, aname);
            if (!ans) { hle_d3d9fxbin_free(out); return 0; }
            const char *avs = avalue ? ctab_name(ctab, csize, avalue) : NULL;
            snprintf(tt->annot_name[tt->nannot], D3DXFX_NAME_LEN, "%s", ans);
            snprintf(tt->annot_val[tt->nannot], 256, "%s", avs ? avs : "");
            tt->nannot++;
        }
        if (npass) {
            tt->passes = calloc(npass, sizeof *tt->passes);
            if (!tt->passes) { hle_d3d9fxbin_free(out); return 0; }
        }
        for (uint32_t p = 0; p < npass; p++) {
            uint32_t pname, pannot, nstate;
            if (!word(&r, &pname) || !word(&r, &pannot) || !word(&r, &nstate)) { hle_d3d9fxbin_free(out); return 0; }
            const char *ps = ctab_name(ctab, csize, pname);
            if (!ps) { hle_d3d9fxbin_free(out); return 0; }
            fxbin_pass_t *pp = &tt->passes[tt->npass++];
            snprintf(pp->name, D3DXFX_NAME_LEN, "%s", ps);
            if (!skip_annots(&r, ctab, csize, pannot)) { hle_d3d9fxbin_free(out); return 0; }
            if (nstate > FX_MAX_STATE) { hle_d3d9fxbin_free(out); return 0; }
            uint32_t cap_states = 0;
            for (uint32_t k = 0; k < nstate; k++) {
                uint32_t stype, vtype, sname, svalue;
                if (!word(&r, &stype) || !word(&r, &vtype) || !word(&r, &sname) || !word(&r, &svalue)) { hle_d3d9fxbin_free(out); return 0; }
                /* An untrusted CTAB may be shorter than 8 or 4 bytes: never
                 * let the subtraction wrap and make a huge offset look valid.
                 * A state that claims a CTAB blob must stay inside it, or the
                 * whole container is rejected instead of being silently
                 * accepted without the shader/state (no false OK). */
                if (stype == 0x92u || stype == 0x93u) {
                    if (vtype == 0u) continue;       /* no embedded shader */
                    if (csize < 8u || svalue > csize - 8u) { hle_d3d9fxbin_free(out); return 0; }
                    const uint8_t *sp = ctab + svalue;
                    uint32_t slen = (uint32_t)sp[0] | ((uint32_t)sp[1] << 8) |
                                    ((uint32_t)sp[2] << 16) | ((uint32_t)sp[3] << 24);
                    if (slen < 8u || (slen & 3u) != 0u || slen > csize - svalue - 4u) { hle_d3d9fxbin_free(out); return 0; }
                    uint32_t ver = (uint32_t)sp[4] | ((uint32_t)sp[5] << 8) |
                                   ((uint32_t)sp[6] << 16) | ((uint32_t)sp[7] << 24);
                    if (stype == 0x92u && (ver & 0xFFFF0000u) == 0xFFFE0000u) {
                        pp->vs_off = (uint32_t)(sp + 4 - d);
                        pp->vs_len = slen;
                    } else if (stype == 0x93u && (ver & 0xFFFF0000u) == 0xFFFF0000u) {
                        pp->ps_off = (uint32_t)(sp + 4 - d);
                        pp->ps_len = slen;
                    }
                } else if ((stype & 0x00FFFFFFu) != 0u) {
                    uint32_t kind, stage, state;
                    int global = 0;
                    if (stype < 256u) {
                        kind = 0; stage = 0; state = stype;      /* legacy D3DRS record */
                    } else {
                        uint32_t high = stype >> 24;
                        if (high & ~(uint32_t)D3DXFX_ST_GLOBAL) { hle_d3d9fxbin_free(out); return 0; }
                        global = (high & D3DXFX_ST_GLOBAL) != 0u;
                        kind = (stype >> 16) & 0xFFu;
                        stage = (stype >> 8) & 0xFFu;
                        state = stype & 0xFFu;
                        /* SetTexture has no D3DTSS state code; its low byte is 0. */
                        if (kind > 4u || (!state && kind != 3u && kind != 4u)) { hle_d3d9fxbin_free(out); return 0; }
                    }
                    uint32_t val = svalue, ref = 0;
                    if (vtype == 0xFFFFFFFFu) {
                        /* parameter reference: svalue is a NUL-terminated ctab
                         * string offset; the whole name must stay in the CTAB. */
                        if (!ctab_name(ctab, csize, svalue)) { hle_d3d9fxbin_free(out); return 0; }
                        ref = svalue;
                        val = 0;
                    } else if (vtype != 0u) {
                        if (csize < 4u || svalue > csize - 4u) { hle_d3d9fxbin_free(out); return 0; }
                        const uint8_t *vp = ctab + svalue;
                        val = (uint32_t)vp[0] | ((uint32_t)vp[1] << 8) |
                              ((uint32_t)vp[2] << 16) | ((uint32_t)vp[3] << 24);
                    }
                    if (pp->nstates >= cap_states) {
                        uint32_t nc = cap_states ? cap_states * 2u : 16u;
                        fxbin_state_t *np = realloc(pp->states, nc * sizeof *np);
                        if (!np) { hle_d3d9fxbin_free(out); return 0; }
                        pp->states = np;
                        cap_states = nc;
                    }
                    fxbin_state_t *ds = &pp->states[pp->nstates++];
                    ds->state = state; ds->value = val; ds->ref_off = ref;
                    ds->kind = kind; ds->stage = stage;
                    ds->tech = global ? (int16_t)-1 : (int16_t)t;
                    ds->pass = global ? (int16_t)-1 : (int16_t)p;
                } else {
                }
            }
        }
    }
    return 1;
}

void hle_d3d9fxbin_free(fxbin_desc_t *desc) {
    if (!desc) return;
    free(desc->param);
    free(desc->param_flags);
    if (desc->techs) {
        for (uint32_t t = 0; t < desc->ntech; t++) {
            if (desc->techs[t].passes) {
                for (uint32_t p = 0; p < desc->techs[t].npass; p++)
                    free(desc->techs[t].passes[p].states);
                free(desc->techs[t].passes);
            }
            free(desc->techs[t].annot_name);
            free(desc->techs[t].annot_val);
        }
        free(desc->techs);
    }
    memset(desc, 0, sizeof *desc);
}

uint32_t hle_d3d9fx_effect_from_desc(uint32_t pool, const fxbin_desc_t *desc) {
    uint32_t effect;
    if (!desc) return 0;
    effect = hle_d3d9fx_effect_new(pool);
    if (!effect) return 0;
    static const float zero[4] = { 0, 0, 0, 0 };
    /* A matrix parameter without an initialiser is the neutral transform.
     * The blob records only its class, not a default, so seed the identity. */
    static const float ident[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };
    for (uint32_t p = 0; p < desc->nparam; p++) {
        uint32_t h = hle_d3d9fx_pool_param(pool, desc->param[p], 1);
        if (!h) continue;
        switch (desc->param_flags[p]) {
        case D3DXFX_PT_MATRIX:  hle_d3d9fx_param_set_matrix(h, ident); break;
        case D3DXFX_PT_VECTOR:  hle_d3d9fx_param_set_vector(h, zero); break;
        case D3DXFX_PT_TEXTURE: hle_d3d9fx_param_set_texture(h, 0); break;
        case D3DXFX_PT_INT:
        case D3DXFX_PT_BOOL:
        case D3DXFX_PT_FLOAT:
        default:                hle_d3d9fx_param_set_float(h, 0.0f); break;
        }
    }
    for (uint32_t t = 0; t < desc->ntech; t++) {
        const fxbin_tech_t *tt = &desc->techs[t];
        const char **passes = tt->npass ? calloc(tt->npass, sizeof *passes) : NULL;
        uint32_t *vs_va = tt->npass ? calloc(tt->npass, sizeof *vs_va) : NULL;
        uint32_t *ps_va = tt->npass ? calloc(tt->npass, sizeof *ps_va) : NULL;
        int has_shaders = 0;
        for (uint32_t k = 0; k < tt->npass; k++) {
            const fxbin_pass_t *pp = &tt->passes[k];
            passes[k] = pp->name;
            if (desc->blob && pp->vs_off && pp->vs_len >= 8u &&
                pp->vs_off + pp->vs_len <= desc->blob_size) {
                void *mem = hle_alloc(pp->vs_len);
                if (mem) {
                    memcpy(mem, desc->blob + pp->vs_off, pp->vs_len);
                    vs_va[k] = hle_va(mem);
                    has_shaders = 1;
                }
            }
            if (desc->blob && pp->ps_off && pp->ps_len >= 8u &&
                pp->ps_off + pp->ps_len <= desc->blob_size) {
                void *mem = hle_alloc(pp->ps_len);
                if (mem) {
                    memcpy(mem, desc->blob + pp->ps_off, pp->ps_len);
                    ps_va[k] = hle_va(mem);
                    has_shaders = 1;
                }
            }
        }
        if (has_shaders)
            hle_d3d9fx_effect_add_tech_full(effect, tt->name, passes, (int)tt->npass, vs_va, ps_va);
        else
            hle_d3d9fx_effect_add_tech(effect, tt->name, passes, (int)tt->npass);
        for (uint32_t ai = 0; ai < tt->nannot; ai++)
            hle_d3d9fx_tech_add_annot(effect, (int)t, tt->annot_name[ai], tt->annot_val[ai]);
        free(passes); free(vs_va); free(ps_va);
        for (uint32_t k = 0; k < tt->npass; k++) {
            const fxbin_pass_t *pp = &tt->passes[k];
            for (uint32_t s = 0; s < pp->nstates; s++) {
                const fxbin_state_t *ds = &pp->states[s];
                if (ds->ref_off && desc->ctab && ds->ref_off < desc->ctab_size) {
                    hle_d3d9fx_effect_add_state_ref(effect, ds->kind, ds->stage,
                        ds->state, (const char *)(desc->ctab + ds->ref_off),
                        ds->tech, ds->pass);
                } else {
                    hle_d3d9fx_effect_add_state(effect, ds->kind, ds->stage,
                        ds->state, ds->value, ds->tech, ds->pass);
                }
            }
        }
    }
    return effect;
}

static void f_create_from_memory(void) {            /* D3DXCreateEffectFromMemory: 8 args */
    uint32_t data = A32(0), size = A32(1), pool = A32(5), out = A32(6);
    uint32_t r = D3DERR_INVALIDCALL;
    if (data && size && out) {
        fxbin_desc_t desc;
        if (hle_d3d9fxbin_parse((const uint8_t *)hle_ptr(data), size, &desc)) {
            uint32_t effect = hle_d3d9fx_effect_from_desc(pool, &desc);
            if (effect) { MEM32(out) = effect, r = 0u; }
            hle_d3d9fxbin_free(&desc);
        }
    }
    RET(r, 8);
}

const win32hle_shim win32hle_d3d9fxbin[] = {
    { "D3DXCreateEffectFromMemory", f_create_from_memory },
    { 0, 0 }
};
