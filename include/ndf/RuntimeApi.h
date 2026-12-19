#ifndef WRG_NDF_RUNTIME_H
#define WRG_NDF_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WrgNdfWideSpan {
    const wchar_t* data;
    size_t size;
} WrgNdfWideSpan;

typedef struct WrgNdfByteSpan {
    const uint8_t* data;
    size_t size;
} WrgNdfByteSpan;

typedef struct WrgNdfBuffer {
    uint8_t* data;
    size_t size;
} WrgNdfBuffer;

typedef int (__cdecl* WrgNdfResolveDocumentV1Fn)(const WrgNdfByteSpan* baseline,
    const WrgNdfByteSpan* layers, size_t count, WrgNdfBuffer* output);
typedef void (__cdecl* WrgNdfReleaseBufferV1Fn)(WrgNdfBuffer buffer);

enum WrgNdfStatus {
    WRG_NDF_OK = 0,
    WRG_NDF_ERROR = 1,
    WRG_NDF_NOT_FOUND = 2
};
typedef int (__cdecl* WrgNdfPlanAdmissionV1Fn)(const WrgNdfByteSpan* documents,
    size_t count, const WrgNdfByteSpan* resident, WrgNdfBuffer* output);
typedef int (__cdecl* WrgNdfReadDocumentV1Fn)(const WrgNdfWideSpan* pack,
    const WrgNdfWideSpan* member, WrgNdfBuffer* output);

// Single enabled mod SDK report only
typedef int (__cdecl* WrgNdfReadClassificationV1Fn)(WrgNdfBuffer* output);
int __cdecl WrgNdfReadClassificationV1(WrgNdfBuffer* output);

int __cdecl WrgNdfReadDocumentV1(const WrgNdfWideSpan* pack,
    const WrgNdfWideSpan* member, WrgNdfBuffer* output);
int __cdecl WrgNdfResolveDocumentV1(const WrgNdfByteSpan* baseline,
    const WrgNdfByteSpan* layers, size_t count, WrgNdfBuffer* output);
void __cdecl WrgNdfReleaseBufferV1(WrgNdfBuffer buffer);
int __cdecl WrgNdfPlanAdmissionV1(const WrgNdfByteSpan* documents,
    size_t count, const WrgNdfByteSpan* resident, WrgNdfBuffer* output);

#ifdef __cplusplus
}
#endif
#endif
