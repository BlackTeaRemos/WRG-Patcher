#ifndef WRG_NDF_NATIVE_HOOKS_H
#define WRG_NDF_NATIVE_HOOKS_H

#include "wrg_patcher.h"
#include "RuntimeApi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WRG_NDF_NATIVE_HOOKS_ABI_V1 0x00010000u

typedef void (__fastcall* WrgNdfNativeLoadHookV1)(uintptr_t destination,
    uintptr_t reserved, uintptr_t stream, int source, uint32_t flags);
typedef uintptr_t (__stdcall* WrgNdfNativeClassHookV1)(uintptr_t token);

typedef struct WrgNdfNativeHooksV1 {
    uint32_t structureSize;
    uint32_t abiVersion;
    WrgNdfNativeLoadHookV1 load;
    WrgNdfNativeClassHookV1 resolveClass;
} WrgNdfNativeHooksV1;

typedef struct WrgNdfNativeOriginalsV1 {
    uint32_t structureSize;
    void* load;
    void* resolveClass;
} WrgNdfNativeOriginalsV1;

typedef WrgResult (__cdecl* WrgNdfInstallNativeHooksV1Fn)(const WrgApi* host,
    const WrgNdfNativeHooksV1* hooks, WrgNdfNativeOriginalsV1* originals);

typedef int (__cdecl* WrgNdfSelectLoadDocumentV1Fn)(uintptr_t destination, int source,
    const WrgNdfWideSpan* family, const WrgNdfWideSpan* member);


#ifdef __cplusplus
}
#endif
#endif
