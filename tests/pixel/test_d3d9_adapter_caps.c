/* Test the IDirect3D9 adapter/caps fixes:
 * - Direct3DCreate9 validates SDKVersion
 * - RegisterSoftwareDevice rejects NULL
 * - GetAdapterModeCount/EnumAdapterModes only allow display formats
 * - CheckDeviceFormat validates AdapterFormat
 * - GetDeviceCaps/CreateDevice reject non-HAL device types
 * - GetAdapterIdentifier handles Flags and sets VendorId/DeviceId
 */
#define RECOMP_GENERATED_CODE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { {0,0} };
const uint32_t recomp_dispatch_count = 0;
static int fails;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);

    /* ---- Direct3DCreate9 SDKVersion validation ---- */
    uint32_t d3d9_bad = call("Direct3DCreate9", 1, (uint32_t[]){ 0 });
    ok("Direct3DCreate9(0) returns NULL", d3d9_bad == 0);
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ D3D_SDK_VERSION });
    ok("Direct3DCreate9(32) returns object", d3d9 != 0);

    ok("Direct3DCreate9(32 | D3D_DEBUG_INFO bit) returns object",
       call("Direct3DCreate9", 1, (uint32_t[]){ 0x80000020u }) != 0);
    ok("Direct3DCreate9(31, D3D9b) returns object",
       call("Direct3DCreate9", 1, (uint32_t[]){ 31 }) != 0);
    ok("Direct3DCreate9(31 | debug bit) returns object",
       call("Direct3DCreate9", 1, (uint32_t[]){ 0x8000001Fu }) != 0);
    ok("Direct3DCreate9(33) returns NULL",
       call("Direct3DCreate9", 1, (uint32_t[]){ 33 }) == 0);

    /* ---- RegisterSoftwareDevice NULL check ---- */
    ok("RegisterSoftwareDevice(NULL) -> INVALIDCALL",
       call("IDirect3D9::RegisterSoftwareDevice", 2, (uint32_t[]){ d3d9, 0 }) == D3DERR_INVALIDCALL);

    /* ---- GetAdapterModeCount: only display formats (X8R8G8B8, A8R8G8B8) ---- */
    ok("GetAdapterModeCount(X8R8G8B8) == 4",
       call("IDirect3D9::GetAdapterModeCount", 3, (uint32_t[]){ d3d9, 0, D3DFMT_X8R8G8B8 }) == 4);
    ok("GetAdapterModeCount(A8R8G8B8) == 4",
       call("IDirect3D9::GetAdapterModeCount", 3, (uint32_t[]){ d3d9, 0, D3DFMT_A8R8G8B8 }) == 4);
    ok("GetAdapterModeCount(DXT1) == 0 (not a display format)",
       call("IDirect3D9::GetAdapterModeCount", 3, (uint32_t[]){ d3d9, 0, D3DFMT_DXT1 }) == 0);
    ok("GetAdapterModeCount(L8) == 0 (not a display format)",
       call("IDirect3D9::GetAdapterModeCount", 3, (uint32_t[]){ d3d9, 0, D3DFMT_L8 }) == 0);
    ok("GetAdapterModeCount(UNKNOWN) == 0",
       call("IDirect3D9::GetAdapterModeCount", 3, (uint32_t[]){ d3d9, 0, D3DFMT_UNKNOWN }) == 0);

    /* ---- EnumAdapterModes: rejects D3DFMT_UNKNOWN ---- */
    D3DDISPLAYMODE *dm = (D3DDISPLAYMODE *)hle_alloc(sizeof(*dm));
    ok("EnumAdapterModes(UNKNOWN) -> INVALIDCALL",
       call("IDirect3D9::EnumAdapterModes", 5, (uint32_t[]){ d3d9, 0, D3DFMT_UNKNOWN, 0, A(dm) }) == D3DERR_INVALIDCALL);
    ok("EnumAdapterModes(DXT1) -> NOTAVAILABLE",
       call("IDirect3D9::EnumAdapterModes", 5, (uint32_t[]){ d3d9, 0, D3DFMT_DXT1, 0, A(dm) }) == D3DERR_NOTAVAILABLE);
    ok("EnumAdapterModes(X8R8G8B8, 0) -> OK",
       call("IDirect3D9::EnumAdapterModes", 5, (uint32_t[]){ d3d9, 0, D3DFMT_X8R8G8B8, 0, A(dm) }) == D3D_OK);
    ok("EnumAdapterModes(X8R8G8B8, 3) -> OK (last mode)",
       call("IDirect3D9::EnumAdapterModes", 5, (uint32_t[]){ d3d9, 0, D3DFMT_X8R8G8B8, 3, A(dm) }) == D3D_OK);
    ok("EnumAdapterModes(X8R8G8B8, 4) -> INVALIDCALL (out of range)",
       call("IDirect3D9::EnumAdapterModes", 5, (uint32_t[]){ d3d9, 0, D3DFMT_X8R8G8B8, 4, A(dm) }) == D3DERR_INVALIDCALL);

    /* ---- CheckDeviceFormat: validates AdapterFormat ---- */
    uint32_t a_fmt[7] = { d3d9, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, D3DUSAGE_RENDERTARGET, D3DRTYPE_SURFACE, D3DFMT_A8R8G8B8 };
    ok("CheckDeviceFormat(valid AdapterFormat) -> OK",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3D_OK);
    a_fmt[3] = D3DFMT_UNKNOWN;
    ok("CheckDeviceFormat(UNKNOWN AdapterFormat) -> NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[3] = D3DFMT_DXT1;
    ok("CheckDeviceFormat(DXT1 AdapterFormat) -> NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[3] = D3DFMT_R5G6B5;
    ok("CheckDeviceFormat(R5G6B5 AdapterFormat) -> NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);

    /* ---- GetDeviceCaps: rejects non-HAL device type ---- */
    D3DCAPS9 *caps = (D3DCAPS9 *)hle_alloc(sizeof(*caps));
    ok("GetDeviceCaps(HAL) -> OK",
       call("IDirect3D9::GetDeviceCaps", 4, (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, A(caps) }) == D3D_OK);
    ok("GetDeviceCaps(REF) -> NOTAVAILABLE",
       call("IDirect3D9::GetDeviceCaps", 4, (uint32_t[]){ d3d9, 0, D3DDEVTYPE_REF, A(caps) }) == D3DERR_NOTAVAILABLE);
    ok("GetDeviceCaps(SW) -> NOTAVAILABLE",
       call("IDirect3D9::GetDeviceCaps", 4, (uint32_t[]){ d3d9, 0, D3DDEVTYPE_SW, A(caps) }) == D3DERR_NOTAVAILABLE);
    ok("GetDeviceCaps(invalid) -> NOTAVAILABLE",
       call("IDirect3D9::GetDeviceCaps", 4, (uint32_t[]){ d3d9, 0, 99, A(caps) }) == D3DERR_NOTAVAILABLE);

    /* ---- CreateDevice: rejects non-HAL device type ---- */
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = 640; pp->BackBufferHeight = 480;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1; pp->Windowed = 1;
    uint32_t *pd = (uint32_t *)hle_alloc(4);
    ok("CreateDevice(HAL) -> OK",
       call("IDirect3D9::CreateDevice", 7,
            (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, 0, A(pp), A(pd) }) == D3D_OK && *pd);
    *pd = 0;
    ok("CreateDevice(REF) -> NOTAVAILABLE",
       call("IDirect3D9::CreateDevice", 7,
            (uint32_t[]){ d3d9, 0, D3DDEVTYPE_REF, 0, 0, A(pp), A(pd) }) == D3DERR_NOTAVAILABLE);
    *pd = 0;
    ok("CreateDevice(SW) -> NOTAVAILABLE",
       call("IDirect3D9::CreateDevice", 7,
            (uint32_t[]){ d3d9, 0, D3DDEVTYPE_SW, 0, 0, A(pp), A(pd) }) == D3DERR_NOTAVAILABLE);

    /* ---- GetAdapterIdentifier: handles Flags and sets VendorId/DeviceId ---- */
    D3DADAPTER_IDENTIFIER9 *id = (D3DADAPTER_IDENTIFIER9 *)hle_alloc(sizeof(*id));
    memset(id, 0, sizeof(*id));
    ok("GetAdapterIdentifier(0, 0) -> OK",
       call("IDirect3D9::GetAdapterIdentifier", 4, (uint32_t[]){ d3d9, 0, 0, A(id) }) == D3D_OK);
    ok("VendorId is Apple (0x106B)", id->VendorId == 0x106B);
    ok("DeviceId is non-zero", id->DeviceId != 0);
    ok("WHQLLevel is 0 without flag", id->WHQLLevel == 0);
    ok("DeviceIdentifier GUID is set", id->DeviceIdentifier[0] != 0 || id->DeviceIdentifier[1] != 0);

    memset(id, 0, sizeof(*id));
    ok("GetAdapterIdentifier(0, D3DENUM_WHQL_LEVEL) -> OK",
       call("IDirect3D9::GetAdapterIdentifier", 4, (uint32_t[]){ d3d9, 0, D3DENUM_WHQL_LEVEL, A(id) }) == D3D_OK);
    ok("WHQLLevel is 0 with flag (not WHQL certified)", id->WHQLLevel == 0);
    ok("VendorId still set with flag", id->VendorId == 0x106B);

    memset(id, 0, sizeof(*id));
    ok("GetAdapterIdentifier(bad adapter) -> INVALIDCALL",
       call("IDirect3D9::GetAdapterIdentifier", 4, (uint32_t[]){ d3d9, 1, 0, A(id) }) == D3DERR_INVALIDCALL);
    ok("GetAdapterIdentifier(NULL pOut) -> INVALIDCALL",
       call("IDirect3D9::GetAdapterIdentifier", 4, (uint32_t[]){ d3d9, 0, 0, 0 }) == D3DERR_INVALIDCALL);

    /* ---- IDirect3D9::QueryInterface checks the IID ---- */
    static const uint8_t iid_d3d9[16] = { 0xCA,0xCB,0xBD,0x81, 0xD4,0x64, 0x6D,0x42,
                                          0xAE,0x8D, 0xAD,0x01,0x47,0xF4,0x27,0x5C };
    uint8_t *iid = (uint8_t *)hle_alloc(16);
    uint32_t *out = (uint32_t *)hle_alloc(4);
    memcpy(iid, iid_d3d9, 16);
    ok("QueryInterface(IID_IDirect3D9) -> OK",
       call("IDirect3D9::QueryInterface", 3, (uint32_t[]){ d3d9, A(iid), A(out) }) == D3D_OK && *out == d3d9);
    memset(iid, 0x5A, 16);
    *out = 1;
    ok("QueryInterface(foreign IID) -> E_NOINTERFACE, NULL",
       call("IDirect3D9::QueryInterface", 3, (uint32_t[]){ d3d9, A(iid), A(out) }) == 0x80004002u && *out == 0);

    printf(fails == 0 ? "test_d3d9_adapter_caps: OK\n" : "test_d3d9_adapter_caps: FAILED\n");
    return fails != 0;
}