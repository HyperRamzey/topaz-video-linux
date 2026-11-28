/*
 * nvrtc PE side: export table plumbing for the NVRTC bridge.
 *
 * The generated stubs marshal their arguments and call nvrtc_bridge_invoke(),
 * which forwards them to the unix side that dlopens the host libnvrtc.
 */
#include <stdint.h>
#include <string.h>

#include "windows.h"
#include "nvrtc_bridge_abi.h"

#include "nvrtc_bridge.h"

#include "wine/unixlib.h"

uint64_t nvrtc_bridge_invoke( const char *name, const uint64_t *args, uint32_t nargs )
{
    struct nvrtc_bridge_params params;
    uint32_t i;

    if (nargs > NVRTC_BRIDGE_MAX_ARGS) return NVRTC_BRIDGE_ERROR_INVALID_VALUE;

    params.name  = name;
    params.nargs = nargs;
    params.error = 0;
    params.result = 0;
    for (i = 0; i < NVRTC_BRIDGE_MAX_ARGS; i++)
        params.args[i] = (i < nargs) ? args[i] : 0;

    if (__wine_init_unix_call()) return NVRTC_BRIDGE_ERROR_NOT_FOUND;
    if (WINE_UNIX_CALL( NVRTC_BRIDGE_INVOKE, &params )) return NVRTC_BRIDGE_ERROR_NOT_FOUND;
    if (params.error) return NVRTC_BRIDGE_ERROR_NOT_FOUND;

    return params.result;
}

BOOL WINAPI DllMain( HINSTANCE instance, DWORD reason, void *reserved )
{
    (void)reserved;

    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls( instance );
        __wine_init_unix_call();
    }
    return TRUE;
}
