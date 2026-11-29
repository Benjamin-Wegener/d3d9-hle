#ifndef D3DX9_FXPP_H
#define D3DX9_FXPP_H

#include <stddef.h>
#include <stdint.h>

/* Preprocess FX/HLSL source before lexing/parsing:
 * - #include "..." / <...> via guest ID3DXInclude (Open=vt[0], Close=vt[1])
 *   or relative to base_dir when include_va == 0
 * - #define / #undef (object-like and function-like macros) + D3DXMACRO pDefines
 * - #if / #ifdef / #ifndef / #elif / #else / #endif with defined()
 * - #line / #pragma
 * Returns 0 on success (*out malloc'd, caller frees), -1 on error (err filled).
 */
int d3dx9_fxpp_preprocess(const char *src, size_t len, const char *src_name,
                          uint32_t macros_va, uint32_t include_va,
                          const char *base_dir,
                          char **out, size_t *out_len,
                          char *err, size_t err_max);

/* Host/offline variant (tools/fxprobe): no guest memory; defines are parallel
 * C-string arrays name[i]/value[i] (value may be NULL/""), includes resolved
 * from base_dir on the host filesystem. Same return contract. */
int d3dx9_fxpp_preprocess_host(const char *src, size_t len, const char *src_name,
                               const char *const *names, const char *const *vals,
                               int ndef, const char *base_dir,
                               char **out, size_t *out_len,
                               char *err, size_t err_max);

#endif /* D3DX9_FXPP_H */
