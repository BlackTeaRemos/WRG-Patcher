#pragma once
#include <array>
#include <cstddef>

class ExtensionContract {
public:
    inline static constexpr char ID[] = "blacktearemos.extensions";
    inline static constexpr wchar_t DLL_FILE[] = L"blacktearemos_extensions.dll";
    inline static constexpr char PACKAGE_MAGIC[] = "WRG-EXTENSION-V2";
    inline static constexpr std::size_t FOOTER_BYTES = 32;
    inline static constexpr std::size_t SIGNATURE_BYTES = 64;
    inline static constexpr std::size_t MAX_MANIFEST_BYTES = 4096;
    inline static constexpr std::size_t MAX_IMAGE_BYTES = 128 * 1024 * 1024;
    inline static constexpr std::size_t MAX_PACKAGE_BYTES = MAX_IMAGE_BYTES
        + MAX_MANIFEST_BYTES + SIGNATURE_BYTES + FOOTER_BYTES;
    inline static constexpr std::array<const char*, 5> EXPORTS{{
        "WrgPluginInit", "WrgExtensionDescribe", "WgrdNdfGetApiV1", "WgrdActionGetApiV2", "WgrdAiGetApiV1"
    }};

private:
    ExtensionContract() = delete;
};
