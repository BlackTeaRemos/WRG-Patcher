#pragma once
#include <stdint.h>

/** Fixed-size release description, queried before runtime initialization. */
typedef struct WrgExtensionRelease {
    uint32_t contractVersion;
    uint32_t gameRevision;
    char version[32];
    char changes[256];
} WrgExtensionRelease;

typedef int (__cdecl* WrgExtensionDescribeFn)(uint32_t descriptionBytes, WrgExtensionRelease* description);
