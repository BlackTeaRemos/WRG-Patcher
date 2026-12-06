#pragma once

#include "../hooks/NativeHookBroker.h"
#include "RuntimeAdmission.h"
#include <intrin.h>

#pragma intrinsic(_ReturnAddress)
#pragma comment(linker, "/EXPORT:WrgNdfInstallNativeHooksV1=_WrgNdfInstallNativeHooksV1")
extern "C" WrgResult __cdecl WrgNdfInstallNativeHooksV1(const WrgApi* host,
    const WrgNdfNativeHooksV1* hooks, WrgNdfNativeOriginalsV1* originals) {
    return wrg::ndf::NativeHookBroker::Install(host, hooks, originals);
}

#pragma comment(linker, "/EXPORT:WrgNdfSelectLoadDocumentV1=_WrgNdfSelectLoadDocumentV1")
extern "C" __declspec(noinline) int __cdecl WrgNdfSelectLoadDocumentV1(uintptr_t destination, int source,
    const WrgNdfWideSpan* family, const WrgNdfWideSpan* member) {
    return wrg::ndf::NativeHookBroker::SelectCurrentDocument(_ReturnAddress(), destination, source, family, member);
}

#pragma comment(linker, "/EXPORT:WrgInProcessNdfRuntimeV1=_WrgInProcessNdfRuntimeV1")
extern "C" unsigned int __cdecl WrgInProcessNdfRuntimeV1() {
    return 1;
}

#pragma comment(linker, "/EXPORT:WrgNdfReadDocumentV1=_WrgNdfReadDocumentV1")
extern "C" int __cdecl WrgNdfReadDocumentV1(const WrgNdfWideSpan* pack, const WrgNdfWideSpan* member,
    WrgNdfBuffer* output) {
    return wrg::ndf::Runtime::Instance().ReadDocument(pack, member, output);
}

#pragma comment(linker, "/EXPORT:WrgNdfReleaseBufferV1=_WrgNdfReleaseBufferV1")
extern "C" void __cdecl WrgNdfReleaseBufferV1(WrgNdfBuffer buffer) {
    wrg::ndf::RuntimeBuffer::Release(buffer);
}

#pragma comment(linker, "/EXPORT:WrgNdfResolveDocumentV1=_WrgNdfResolveDocumentV1")
extern "C" int __cdecl WrgNdfResolveDocumentV1(const WrgNdfByteSpan* baseline, const WrgNdfByteSpan* layers,
    size_t count, WrgNdfBuffer* output) {
    using namespace wrg::ndf;
    if (!output) {
        return WRG_NDF_ERROR;
    }
    *output = {};
    try {
        constexpr std::size_t MAXIMUM_BYTES = 512u * 1024u * 1024u;
        if (count > 32 || (count && !layers) || (baseline && (!baseline->data || !baseline->size
            || baseline->size > MAXIMUM_BYTES))) {
            throw std::runtime_error("Invalid NDF layer or baseline input");
        }
        std::optional<std::vector<std::uint8_t>> pristine;
        if (baseline) {
            pristine.emplace(baseline->data, baseline->data + baseline->size);
        }
        std::vector<composition::LayerDelta> deltas;
        std::size_t total = 0;
        for (std::size_t index = 0; index < count; ++index) {
            const auto& layer = layers[index];
            if (!layer.data || !layer.size || layer.size > MAXIMUM_BYTES - total) {
                throw std::runtime_error("Invalid NDF layer input extent");
            }
            total += layer.size;
            deltas.push_back(composition::LayerDeltaReader::Decode({layer.data, layer.size}));
        }
        auto bytes = composition::DocumentResolver::Resolve(std::move(pristine), deltas);
        return RuntimeBuffer::Write(*output, WRG_NDF_OK, bytes);
    } catch (const std::exception& error) {
        return RuntimeBuffer::Error(*output, error.what());
    } catch (...) {
        return RuntimeBuffer::Error(*output, "Native NDF resolution failed");
    }
}

#pragma comment(linker, "/EXPORT:WrgNdfPlanAdmissionV1=_WrgNdfPlanAdmissionV1")
extern "C" int __cdecl WrgNdfPlanAdmissionV1(const WrgNdfByteSpan* documents, size_t count,
    const WrgNdfByteSpan* resident, WrgNdfBuffer* output) {
    using namespace wrg::ndf;
    if (!output) {
        return WRG_NDF_ERROR;
    }
    *output = {};
    try {
        auto plan = RuntimeAdmission::Plan(documents, count, resident);
        return RuntimeBuffer::Write(*output, WRG_NDF_OK,
            {reinterpret_cast<const std::uint8_t*>(plan.data()), plan.size()});
    } catch (const std::exception& error) {
        return RuntimeBuffer::Error(*output, error.what());
    } catch (...) {
        return RuntimeBuffer::Error(*output, "Native NDF admission planning failed");
    }
}

#pragma comment(linker, "/EXPORT:WrgNdfReadClassificationV1=_WrgNdfReadClassificationV1")
extern "C" int __cdecl WrgNdfReadClassificationV1(WrgNdfBuffer* output) {
    return wrg::ndf::Runtime::Instance().ReadClassification(output);
}
