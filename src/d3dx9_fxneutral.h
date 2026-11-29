/*
 * d3dx9_fxneutral.h - line-preserving FX -> HLSL neutraliser shared by the
 * runtime effect compiler paths (D3DXCreateEffect / CompileEffect /
 * CompileShader).
 *
 * The HLSL compiler must see the WHOLE preprocessed translation unit, not just
 * one function: globals (including float4 arrays), structs, typedefs, static
 * const values and sampler declarations are referenced from shader bodies.
 * FX-only syntax is blanked out, preserving newlines and byte positions so
 * compiler diagnostics keep their original line numbers.
 */
#ifndef WIN32HLE_D3DX9_FXNEUTRAL_H
#define WIN32HLE_D3DX9_FXNEUTRAL_H

#include <stddef.h>

/* Returns a malloc'd, NUL-terminated neutralised copy of pp[0..len), or NULL
 * on allocation failure. Caller frees. */
char *d3dx9_fx_neutralize(const char *pp, size_t len);

/* Physical line in the preprocessed unit -> original file and line, built
 * from the #line markers the preprocessor emits. Used to translate vkd3d's
 * physical-line diagnostics back to the file the author wrote. */
typedef struct { char file[256]; int line; } d3dx9_linemap_t;
#define D3DX9_FX_MAX_LINES 8192
/* Writes at most max entries; returns the number of physical lines mapped. */
int d3dx9_fx_linemap(const char *pp, size_t len, const char *defname,
                    d3dx9_linemap_t *out, int max);
/* Replace "<source>:<phys>:" with "<original file>:<original line>:" in a
 * compiler message. Returns a malloc'd copy (caller frees). */
char *d3dx9_fx_remap_message(const char *msg, const char *source,
                             const d3dx9_linemap_t *map, int n);

#endif /* WIN32HLE_D3DX9_FXNEUTRAL_H */
