#pragma once

#include "VideoDictionaryAliases.h"
#include "../../internal.h"
#include "../../wp_util.h"
#include <limits>
#include <memory>

extern "C" void __cdecl WrgPinnedVideoLookupThunk();

namespace wrg::video {

class PinnedVideoCompatibility final {
public:
    static void Initialize() {
        const auto declaredRevision = wrg_revision_declared();
        if (wrg_layered_active() || wrg_revision_base() != SUPPORTED_REVISION
            || !declaredRevision || declaredRevision >= SUPPORTED_REVISION) {
            return;
        }
        if (!__SupportsExecutable()) {
            wrg_log(L"PINNED-VIDEO-UNSUPPORTED", g_gamedir, L"Executable differs from the verified 213716 build");
            return;
        }

        auto aliases = std::make_unique<VideoDictionaryAliases>(g_gamedir);
        auto* callSite = reinterpret_cast<void*>(LOOKUP_CALL_ADDRESS);
        if (std::memcmp(callSite, LOOKUP_CALL_BYTES.data(), LOOKUP_CALL_BYTES.size()) != 0) {
            throw std::runtime_error("Pinned video lookup call was already changed");
        }
        auto replacement = LOOKUP_CALL_BYTES;
        const std::uint32_t displacement = reinterpret_cast<std::uintptr_t>(&WrgPinnedVideoLookupThunk)
            - (LOOKUP_CALL_ADDRESS + replacement.size());
        std::memcpy(replacement.data() + 1, &displacement, sizeof(displacement));

        _aliases = std::move(aliases);
        if (!wp::patch_bytes(callSite, replacement)) {
            _aliases.reset();
            throw std::runtime_error("Cannot install pinned video dictionary compatibility");
        }
        wrg_log(L"PINNED-VIDEO", g_gamedir, L"Stock 213716 WebM dictionary aliases enabled");
    }

    static std::uint8_t* ResolveVideoKey(std::uint8_t* output, const void* gamePath, const void* dictionary) {
        using BuildKey = std::uint8_t* (__cdecl*)(std::uint8_t*, const void*);
        auto* result = reinterpret_cast<BuildKey>(BUILD_KEY_ADDRESS)(output, gamePath);
        if (!dictionary || !_aliases) {
            return result;
        }

        const auto* object = static_cast<const std::uint8_t*>(dictionary);
        const std::uint8_t* entries = nullptr;
        std::uint32_t count = 0;
        std::memcpy(&entries, object + DICTIONARY_ENTRIES_OFFSET, sizeof(entries));
        std::memcpy(&count, object + DICTIONARY_COUNT_OFFSET, sizeof(count));
        if (entries && count <= (std::numeric_limits<std::size_t>::max)() / VideoDictionaryAliases::ENTRY_BYTES) {
            _aliases->UseLegacyKeyIfNeeded(
                std::span<std::uint8_t, VideoDictionaryAliases::KEY_BYTES>(output, VideoDictionaryAliases::KEY_BYTES),
                std::span<const std::uint8_t>(entries, count * VideoDictionaryAliases::ENTRY_BYTES));
        }
        return result;
    }

private:
    static_assert(sizeof(std::uintptr_t) == 4);
    static constexpr unsigned int SUPPORTED_REVISION = 213716;
    static constexpr std::uintptr_t IMAGE_BASE = 0x00400000;
    static constexpr std::uintptr_t LOOKUP_CALL_ADDRESS = 0x00808255;
    static constexpr std::uintptr_t BUILD_KEY_ADDRESS = 0x00542820;
    static constexpr std::size_t DICTIONARY_ENTRIES_OFFSET = 0x28;
    static constexpr std::size_t DICTIONARY_COUNT_OFFSET = 0x2c;
    static constexpr std::array<std::uint8_t, 5> LOOKUP_CALL_BYTES{0xe8, 0xc6, 0xa5, 0xd3, 0xff};
    static constexpr std::string_view EXECUTABLE_SHA256 =
        "65CC620F29B5D3DFEDD692AE4AEEC4BFC4B3C920FB59E958D578804E75A329BA";

    static bool __SupportsExecutable() {
        if (reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) != IMAGE_BASE) {
            return false;
        }
        wchar_t path[MAX_PATH]{};
        const auto length = GetModuleFileNameW(nullptr, path, MAX_PATH);
        if (!length || length >= MAX_PATH) {
            return false;
        }
        const LockedPath executable(path, false);
        return Sha256::Hex(Sha256::Digest(executable.Read(64 * 1024 * 1024))) == EXECUTABLE_SHA256;
    }

    inline static std::unique_ptr<const VideoDictionaryAliases> _aliases;
};

}
