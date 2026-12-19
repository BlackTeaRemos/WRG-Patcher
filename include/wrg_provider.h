#pragma once
#include <stdint.h>

#define WGRD_RUNTIME_ABI_V1 0x00010000u
#define WGRD_PROVIDER_ENTRY_V1 "WgrdProviderInitV1"

struct WgrdRuntimeApiV1;

typedef int32_t (__cdecl* WgrdRuntimeQueryV1)(
    uint32_t requestedVersion,
    const struct WgrdRuntimeApiV1** result);

typedef int32_t (__cdecl* WgrdProviderEntryV1)(
    const struct WgrdRuntimeApiV1* runtime);
