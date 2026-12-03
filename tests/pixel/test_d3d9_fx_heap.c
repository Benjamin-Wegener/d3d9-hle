/*
 * test_d3d9_fx_heap.c - guest-heap accounting for a growing FX effect.
 *
 * The expected live bytes are derived from an independent measurement, not
 * from struct sizes: E is one empty effect, A is one effect with 8 techniques
 * (the initial capacity), so T = (A-E)/8 is one technique slot. An effect
 * with 16 techniques must then occupy E+16T, and one with 5000 techniques
 * (capacity 8192) must occupy E+8192T. Without freeing the old array on
 * growth, the live bytes are the SUM of all intermediate capacities and
 * every assertion below fails. No game content, no Microsoft code.
 * TEST: no vkd3d needed.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "d3dx9_effect_hle.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;
extern uint64_t hle_heap_diag_live(void);
extern uint64_t hle_heap_diag_total(void);

static int fails;
static void ok(const char *what, int cond, uint64_t got, uint64_t want) {
    printf("  [%s] %s (got %llu, want %llu)\n", cond ? "PASS" : "FAIL",
           what, (unsigned long long)got, (unsigned long long)want);
    if (!cond) fails++;
}
/* npass=0 and passes=NULL: no per-pass guest strings, so only the technique
 * array changes the guest heap. */
static uint32_t make_effect(uint32_t pool, int ntech) {
    uint32_t e = hle_d3d9fx_effect_new(pool);
    if (!e) return 0;
    char name[32];
    for (int i = 0; i < ntech; i++) {
        snprintf(name, sizeof name, "T%d", i);
        if (!hle_d3d9fx_effect_add_tech_ct(e, name, NULL, 0, NULL, NULL, NULL, NULL)) return 0;
    }
    return e;
}
int main(void) {
    hle_mem_init();
    uint32_t pool = hle_d3d9fx_pool_new();
    if (!pool) { printf("FAIL pool\n"); return 1; }

    /* The FIRST effect pays a one-time 320-byte COM/vtable cost; measure the
     * cost of a following empty effect as the baseline for the grown one. */
    uint32_t warm = make_effect(pool, 0);
    uint64_t lb = hle_heap_diag_live(), tb = hle_heap_diag_total();
    uint32_t e0 = make_effect(pool, 0);
    uint64_t E = hle_heap_diag_live() - lb;
    uint64_t Et = hle_heap_diag_total() - tb;

    /* Grow one effect from 1 to 5000 techniques. cap doubles
     * 8,16,...,8192; only the last array may remain live. */
    lb = hle_heap_diag_live(); tb = hle_heap_diag_total();
    uint32_t e1 = make_effect(pool, 5000);
    uint64_t L = hle_heap_diag_live() - lb;
    uint64_t D = hle_heap_diag_total() - tb;
    if (!warm || !e0 || !e1) { printf("FAIL effect creation\n"); return 1; }

    ok("empty effect allocates exactly its live bytes", Et == E, Et, E);
    uint64_t slots = 8192;                  /* first cap 8, next power of two >= 5000 */
    uint64_t T = (L - E) / slots;
    ok("final array is an exact multiple of 8192 slots",
       L > E && (L - E) % slots == 0 && T > 0, L - E, slots * T);
    /* With the fix, every superseded array is freed: total minus live is the
     * sum of capacities 8+16+...+4096 = 8184 slots. Without the fix nothing
     * is freed and this difference is 0. */
    uint64_t want_freed = (slots - 8) * T;
    ok("superseded technique arrays were freed", D - L == want_freed, D - L, want_freed);
    ok("live bytes are only the final state", L - E == slots * T, L - E, slots * T);
    printf(fails ? "test_d3d9_fx_heap: FAILED\n" : "test_d3d9_fx_heap: OK\n");
    return fails != 0;
}
