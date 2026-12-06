#pragma once

#include "../../internal.h"
#include "../../wp_util.h"
#include "ndf/NativeHooks.h"
#include "../contracts/NativeBuildContract.h"
#include <array>
#include <cstring>
#include <stdexcept>
#include <atomic>
#include "../materialization/stream/NativeMemoryStream.h"
#include "../runtime/Runtime.h"
#include "../diagnostics/HeapIntegrity.h"
#include "../diagnostics/NativeCheckedHeap.h"

namespace wrg::ndf {

static void __stdcall VoiceGrowth(uintptr_t cell, uintptr_t descriptor) {
    using Native = void (__thiscall*)(uintptr_t);
    HeapIntegrity::Check(HeapIntegrity::Boundary::VoiceGrowth, "voice-vector-growth-enter", descriptor, cell);
    reinterpret_cast<Native>(0x006AE460u)(cell);
    HeapIntegrity::Check(HeapIntegrity::Boundary::VoiceGrowth, "voice-vector-growth-return", descriptor, cell);
}

static void __declspec(naked) VoiceGrowthBridge() {
    __asm {
        push ebp
        push ecx
        call VoiceGrowth
        ret
    }
}

class NativeHookBroker {
public:
    class RegistrationScope {
    public:
        RegistrationScope(HMODULE provider, std::string_view gameHash) {
            if (_authorizedProvider) {
                throw std::logic_error("Nested NDF native hook registration");
            }
            if (const auto* build = NativeBuildContract::Find(
                gameHash, reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)))) {
                _authorizedBuild = build;
                _authorizedProvider = provider;
                _authorizedPristine = OriginalEntriesMatch(*build);
            }
        }
        RegistrationScope(const RegistrationScope&) = delete;
        RegistrationScope& operator=(const RegistrationScope&) = delete;
        ~RegistrationScope() {
            _authorizedProvider = nullptr;
            _authorizedBuild = nullptr;
            _authorizedPristine = false;
        }
    };

    static WrgResult ValidateCore(std::string_view gameHash) noexcept {
        const auto* build = NativeBuildContract::Find(
            gameHash, reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)));
        if (!build) {
            return WRG_ERR_VERSION;
        }
        if (!HeapIntegrity::Prepare()) {
            return WRG_ERR;
        }
        HeapIntegrity::Check(HeapIntegrity::Boundary::Extension, "before-extension-initialization");
        if (!OriginalEntriesMatch(*build) || !NativeCheckedHeap::Install(*build)) {
            return WRG_ERR_RANGE;
        }
        return WRG_OK;
    }

    static WrgResult CompleteCore(std::string_view gameHash) noexcept {
        const auto* build = NativeBuildContract::Find(
            gameHash, reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)));
        if (!build) {
            return WRG_ERR_VERSION;
        }
        if (_legacyBuild) {
            return WRG_ERR;
        }
        HeapIntegrity::Check(HeapIntegrity::Boundary::Extension, "after-extension-initialization");
        if (_installedBuild || !_authorizedProvider || OriginalEntriesMatch(*build)) {
            const auto result = EnsureCore(gameHash);
            return result == WRG_OK && !InstallIntegrityBoundaries(*build) ? WRG_ERR_RANGE : result;
        }
        if (_authorizedBuild != build || !_authorizedPristine || _providerLoad || _providerResolver
            || _loadsStarted.load(std::memory_order_acquire)) {
            return WRG_ERR_RANGE;
        }
        uintptr_t load = 0;
        uintptr_t resolver = 0;
        if (!ReadProviderJump(build->loadAddress, build->loadPrologue, load)
            || !ReadProviderJump(build->classAddress, build->classPrologue, resolver)
            || load == resolver) {
            return WRG_ERR_RANGE;
        }
        HMODULE pinned = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(load), &pinned) || pinned != _authorizedProvider) {
            return WRG_ERR;
        }
        if (!AdoptLegacy(*build, load, resolver)) {
            return WRG_ERR_RANGE;
        }
        return InstallIntegrityBoundaries(*build) ? WRG_OK : WRG_ERR_RANGE;
    }

    static bool LegacyActive() noexcept { return _legacyBuild != nullptr; }

    static WrgResult EnsureCore(std::string_view gameHash) noexcept {
        const auto* build = NativeBuildContract::Find(
            gameHash, reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)));
        if (!build || _legacyBuild || (_installedBuild && _installedBuild != build)) {
            return WRG_ERR_VERSION;
        }
        if (_installedBuild) {
            return _coreStatus;
        }
        PreparedHook load(build->loadAddress, build->loadPrologue, reinterpret_cast<const void*>(&DispatchLoad));
        PreparedHook resolver(build->classAddress, build->classPrologue, reinterpret_cast<const void*>(&DispatchClass));
        if (!load.Prepare() || !resolver.Prepare()) {
            return WRG_ERR_RANGE;
        }
        wp::VProtectGuard loadProtection(reinterpret_cast<void*>(build->loadAddress), build->loadPrologue.size(),
            PAGE_EXECUTE_READWRITE);
        wp::VProtectGuard resolverProtection(reinterpret_cast<void*>(build->classAddress), build->classPrologue.size(),
            PAGE_EXECUTE_READWRITE);
        if (!loadProtection || !resolverProtection || !load.Matches() || !resolver.Matches()) {
            return WRG_ERR_RANGE;
        }

        _originalLoad = load.Publish();
        _originalResolver = resolver.Publish();
        _installedBuild = build;
        load.Apply();
        resolver.Apply();
        if (!FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(build->loadAddress), build->loadPrologue.size())
            || !FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(build->classAddress), build->classPrologue.size())) {
            return WRG_ERR;
        }
        _coreStatus = WRG_OK;
        return WRG_OK;
    }

    static WrgResult Install(const WrgApi* host, const WrgNdfNativeHooksV1* hooks,
                             WrgNdfNativeOriginalsV1* originals) noexcept {
        if (!_authorizedProvider || !_authorizedBuild || host != wrg_api() || !hooks || !originals
            || hooks->structureSize != sizeof(*hooks) || originals->structureSize != sizeof(*originals)
            || hooks->abiVersion != WRG_NDF_NATIVE_HOOKS_ABI_V1 || !hooks->load || !hooks->resolveClass) {
            return WRG_ERR_VERSION;
        }
        originals->load = nullptr;
        originals->resolveClass = nullptr;
        if (_providerLoad || _loadsStarted.load(std::memory_order_acquire)
            || !OwnedCallback(reinterpret_cast<const void*>(hooks->load))
            || !OwnedCallback(reinterpret_cast<const void*>(hooks->resolveClass))) {
            return WRG_ERR;
        }
        const auto status = EnsureCore(_authorizedBuild->executableSha256);
        if (status != WRG_OK) {
            return status;
        }
        HMODULE pinned = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(hooks->load), &pinned) || pinned != _authorizedProvider) {
            return WRG_ERR;
        }
        originals->load = reinterpret_cast<void*>(&InvokeOriginalLoad);
        originals->resolveClass = reinterpret_cast<void*>(&ResolveOriginalClass);
        _providerModule = pinned;
        _providerResolver = hooks->resolveClass;
        _providerLoad = hooks->load;
        return WRG_OK;
    }

    static int SelectCurrentDocument(const void* caller, uintptr_t destination, int source,
                                     const WrgNdfWideSpan* family, const WrgNdfWideSpan* member) noexcept {
        HMODULE owner = nullptr;
        if (!_currentLoad || !_installedBuild || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
            | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(caller), &owner) || owner != _providerModule) {
            return WRG_NDF_ERROR;
        }
        auto& frame = *_currentLoad;
        if (frame.invoked) {
            return WRG_NDF_ERROR;
        }
        if (frame.selected || frame.failed || frame.flags != 0
            || destination != frame.destination || source != frame.source || !family || !member) {
            frame.failed = true;
            return WRG_NDF_ERROR;
        }
        frame.selected = true;
        try {
            const auto bytes = Runtime::Instance().Document(family, member);
            if (!bytes) {
                return WRG_NDF_NOT_FOUND;
            }
            frame.replacement = NativeMemoryStream::Create(_installedBuild->stream, **bytes);
            return WRG_NDF_OK;
        } catch (...) {
            frame.failed = true;
            return WRG_NDF_ERROR;
        }
    }

private:
    template<std::size_t Length>
    static bool MatchesOriginal(uintptr_t address, const std::array<uint8_t, Length>& expected) noexcept {
        std::array<uint8_t, Length> actual{};
        SIZE_T received = 0;
        return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address),
            actual.data(), actual.size(), &received) && received == actual.size() && actual == expected;
    }

    static bool OriginalEntriesMatch(const NativeBuildContract& build) noexcept {
        return MatchesOriginal(build.loadAddress, build.loadPrologue)
            && MatchesOriginal(build.classAddress, build.classPrologue);
    }

    template<std::size_t Length>
    static bool ReadProviderJump(uintptr_t address, const std::array<uint8_t, Length>&,
                                 uintptr_t& target) noexcept {
        static_assert(Length >= 5 && sizeof(uintptr_t) == sizeof(uint32_t));
        std::array<uint8_t, Length> actual{};
        SIZE_T received = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address),
            actual.data(), actual.size(), &received) || received != actual.size() || actual[0] != 0xE9) {
            return false;
        }
        for (std::size_t index = 5; index < Length; ++index) {
            if (actual[index] != 0x90) {
                return false;
            }
        }
        uint32_t displacement = 0;
        std::memcpy(&displacement, actual.data() + 1, sizeof(displacement));
        target = address + 5 + displacement;
        if (!OwnedCallback(reinterpret_cast<const void*>(target))) {
            return false;
        }
        MEMORY_BASIC_INFORMATION memory{};
        if (VirtualQuery(reinterpret_cast<const void*>(target), &memory, sizeof(memory)) != sizeof(memory)
            || memory.AllocationBase != _authorizedProvider || memory.State != MEM_COMMIT || memory.Type != MEM_IMAGE
            || (memory.Protect & PAGE_GUARD)) {
            return false;
        }
        const DWORD protection = memory.Protect & 0xffu;
        return protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ
            || protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
    }

    struct LoadFrame {
        LoadFrame(uintptr_t owner, uintptr_t input, int name, uint32_t options) noexcept
            : previous(_currentLoad), destination(owner), stream(input), source(name), flags(options) {
            _currentLoad = this;
        }
        ~LoadFrame() noexcept { _currentLoad = previous; }
        LoadFrame(const LoadFrame&) = delete;
        LoadFrame& operator=(const LoadFrame&) = delete;

        LoadFrame* previous;
        uintptr_t destination;
        uintptr_t stream;
        int source;
        uint32_t flags;
        bool invoked = false;
        bool selected = false;
        bool failed = false;
        std::unique_ptr<NativeMemoryStream> replacement;
    };

    static void __fastcall DispatchLoad(uintptr_t destination, uintptr_t reserved,
                                         uintptr_t stream, int source, uint32_t flags) {
        _loadsStarted.store(true, std::memory_order_release);
        HeapIntegrity::DocumentScope document(destination, stream, source);
        HeapIntegrity::Check(HeapIntegrity::Boundary::Document, "broker-load-enter");
        LoadFrame frame(destination, stream, source, flags);
        if (_providerLoad) {
            _providerLoad(destination, reserved, stream, source, flags);
            HeapIntegrity::Check(HeapIntegrity::Boundary::Document, "broker-provider-return");
        } else {
            InvokeOriginalLoad(destination, reserved, stream, source, flags);
        }
        if (!frame.invoked) {
            throw std::logic_error("NDF schema provider did not invoke the native loader");
        }
        if (frame.failed) {
            throw std::runtime_error("NDF document input selection failed");
        }
    }

    static uintptr_t __stdcall DispatchClass(uintptr_t token) {
        if (_providerResolver) {
            return _providerResolver(token);
        }
        return ResolveOriginalClass(token);
    }

    static uintptr_t __stdcall ResolveOriginalClass(uintptr_t token) {
        return reinterpret_cast<WrgNdfNativeClassHookV1>(_originalResolver)(token);
    }

    static void __fastcall InvokeOriginalLoad(uintptr_t destination, uintptr_t,
                                               uintptr_t stream, int source, uint32_t flags) {
        if (!_currentLoad || _currentLoad->invoked || _currentLoad->destination != destination
            || _currentLoad->stream != stream || _currentLoad->source != source
            || _currentLoad->flags != flags) {
            throw std::logic_error("NDF original load is outside its native invocation");
        }
        auto& frame = *_currentLoad;
        if (frame.failed) {
            throw std::runtime_error("NDF document input selection failed");
        }
        if (frame.replacement) {
            stream = frame.replacement->Argument();
        }
        frame.invoked = true;
        using Load = void (__thiscall*)(uintptr_t, uintptr_t, int, uint32_t);
        const PreparationMetrics::Scope stage(L"native-loader");
        HeapIntegrity::Check(HeapIntegrity::Boundary::Document, "native-deserialization-enter");
        reinterpret_cast<Load>(_originalLoad)(destination, stream, source, flags);
        HeapIntegrity::Check(HeapIntegrity::Boundary::Document, "native-deserialization-return");
    }

    template<std::size_t Length>
    class PreparedHook {
    public:
        PreparedHook(uintptr_t address, const std::array<uint8_t, Length>& expected,
                     const void* callback) noexcept
            : _address(address), _expected(expected), _callback(reinterpret_cast<uintptr_t>(callback)) {}
        ~PreparedHook() {
            if (_allocation && !_published) {
                VirtualFree(_allocation, 0, MEM_RELEASE);
            }
        }
        PreparedHook(const PreparedHook&) = delete;
        PreparedHook& operator=(const PreparedHook&) = delete;

        bool Matches() const noexcept {
            return MatchesOriginal(_address, _expected);
        }
        bool Prepare() noexcept {
            static_assert(sizeof(uintptr_t) == sizeof(uint32_t), "Native NDF hooks require x86");
            static_assert(Length >= 5);
            if (!Matches()) {
                return false;
            }
            _allocation = static_cast<uint8_t*>(VirtualAlloc(nullptr, Length + 5,
                MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
            if (!_allocation) {
                return false;
            }
            std::memcpy(_allocation, _expected.data(), Length);
            Jump(_allocation + Length, reinterpret_cast<uintptr_t>(_allocation) + Length, _address + Length);
            _patch.fill(0x90);
            Jump(_patch.data(), _address, _callback);
            DWORD previous = 0;
            return VirtualProtect(_allocation, Length + 5, PAGE_EXECUTE_READ, &previous)
                && FlushInstructionCache(GetCurrentProcess(), _allocation, Length + 5);
        }
        void* Publish() noexcept {
            _published = true;
            return _allocation;
        }
        void Apply() noexcept {
            std::memcpy(reinterpret_cast<void*>(_address), _patch.data(), Length);
        }

    private:
        static void Jump(uint8_t* bytes, uintptr_t origin, uintptr_t target) noexcept {
            bytes[0] = 0xE9;
            const uint32_t relative = static_cast<uint32_t>(target - (origin + 5));
            std::memcpy(bytes + 1, &relative, sizeof(relative));
        }
        uintptr_t _address;
        std::array<uint8_t, Length> _expected;
        uintptr_t _callback;
        uint8_t* _allocation = nullptr;
        std::array<uint8_t, Length> _patch{};
        bool _published = false;
    };

    static bool AdoptLegacy(const NativeBuildContract& build, uintptr_t load, uintptr_t resolver) noexcept {
        wp::VProtectGuard loadProtection(reinterpret_cast<void*>(build.loadAddress), build.loadPrologue.size(),
            PAGE_EXECUTE_READWRITE);
        wp::VProtectGuard classProtection(reinterpret_cast<void*>(build.classAddress), build.classPrologue.size(),
            PAGE_EXECUTE_READWRITE);
        uintptr_t currentLoad = 0;
        uintptr_t currentClass = 0;
        if (!loadProtection || !classProtection
            || !ReadProviderJump(build.loadAddress, build.loadPrologue, currentLoad)
            || !ReadProviderJump(build.classAddress, build.classPrologue, currentClass)
            || currentLoad != load || currentClass != resolver) {
            return false;
        }
        _legacyLoad = reinterpret_cast<WrgNdfNativeLoadHookV1>(load);
        _legacyResolver = reinterpret_cast<WrgNdfNativeClassHookV1>(resolver);
        _legacyBuild = &build;
        if (!WriteBranch(build.loadAddress, build.loadPrologue.size(), 0xE9,
                reinterpret_cast<uintptr_t>(&DispatchLegacyLoad))
            || !WriteBranch(build.classAddress, build.classPrologue.size(), 0xE9,
                reinterpret_cast<uintptr_t>(&DispatchLegacyClass))) {
            return false;
        }
        wrg_log(L"NDF-BROKER-ADOPTED", L"legacy provider", L"supervised native load and class entry points");
        return true;
    }

    static void __fastcall DispatchLegacyLoad(uintptr_t destination, uintptr_t reserved,
                                              uintptr_t stream, int source, uint32_t flags) {
        _loadsStarted.store(true, std::memory_order_release);
        HeapIntegrity::DocumentScope document(destination, stream, source);
        HeapIntegrity::Check(HeapIntegrity::Boundary::Document, "legacy-load-enter");
        _legacyLoad(destination, reserved, stream, source, flags);
        HeapIntegrity::Check(HeapIntegrity::Boundary::Document, "legacy-load-and-observers-return");
    }

    static uintptr_t __stdcall DispatchLegacyClass(uintptr_t token) {
        return _legacyResolver(token);
    }

    static bool WriteBranch(uintptr_t address, size_t length, uint8_t opcode, uintptr_t target) noexcept {
        if (length < 5) { return false; }
        auto* bytes = reinterpret_cast<uint8_t*>(address);
        const auto displacement = static_cast<uint32_t>(target - (address + 5));
        bytes[0] = opcode;
        std::memcpy(bytes + 1, &displacement, sizeof(displacement));
        std::memset(bytes + 5, 0x90, length - 5);
        return FlushInstructionCache(GetCurrentProcess(), bytes, length) != FALSE;
    }

    static bool InstallIntegrityBoundaries(const NativeBuildContract& build) noexcept {
        if (!HeapIntegrity::Enabled()) { return true; }
        if (_postLoadOriginal) { return true; }
        if (build.loadAddress != revision_131545::LoadAddress
            || build.executableSha256 != revision_131545::ExecutableSha256) {
            return false;
        }
        constexpr uintptr_t POST_LOAD = 0x005568E0u;
        constexpr uintptr_t VOICE_INIT = 0x00A646A0u;
        constexpr uintptr_t VOICE_GROW_CALL = 0x00A6472Du;
        constexpr std::array<uint8_t, 5> postBytes{0x55, 0x8B, 0xEC, 0x6A, 0xFF};
        constexpr std::array<uint8_t, 5> voiceBytes{0x83, 0xEC, 0x10, 0x53, 0x55};
        constexpr std::array<uint8_t, 5> growBytes{0xE8, 0x2E, 0x9D, 0xC4, 0xFF};
        PreparedHook post(POST_LOAD, postBytes, reinterpret_cast<const void*>(&PostLoad));
        PreparedHook voice(VOICE_INIT, voiceBytes, reinterpret_cast<const void*>(&VoiceInit));
        if (!post.Prepare() || !voice.Prepare() || !MatchesOriginal(VOICE_GROW_CALL, growBytes)) {
            return false;
        }
        wp::VProtectGuard postProtection(reinterpret_cast<void*>(POST_LOAD), postBytes.size(), PAGE_EXECUTE_READWRITE);
        wp::VProtectGuard voiceProtection(reinterpret_cast<void*>(VOICE_INIT), voiceBytes.size(), PAGE_EXECUTE_READWRITE);
        wp::VProtectGuard growProtection(reinterpret_cast<void*>(VOICE_GROW_CALL), growBytes.size(), PAGE_EXECUTE_READWRITE);
        if (!postProtection || !voiceProtection || !growProtection || !post.Matches() || !voice.Matches()
            || !MatchesOriginal(VOICE_GROW_CALL, growBytes)) {
            return false;
        }
        _postLoadOriginal = post.Publish();
        _voiceInitOriginal = voice.Publish();
        post.Apply();
        voice.Apply();
        return FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(POST_LOAD), postBytes.size())
            && FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(VOICE_INIT), voiceBytes.size())
            && WriteBranch(VOICE_GROW_CALL, growBytes.size(), 0xE8, reinterpret_cast<uintptr_t>(&VoiceGrowthBridge));
    }

    static void __fastcall PostLoad(uintptr_t object, uintptr_t, uintptr_t context) {
        using Native = void (__thiscall*)(uintptr_t, uintptr_t);
        HeapIntegrity::Check(HeapIntegrity::Boundary::Descriptor, "post-load-enter", object, context);
        reinterpret_cast<Native>(_postLoadOriginal)(object, context);
        HeapIntegrity::Check(HeapIntegrity::Boundary::Descriptor, "post-load-return", object, context);
    }

    static void __fastcall VoiceInit(uintptr_t object, uintptr_t, uintptr_t context) {
        using Native = void (__thiscall*)(uintptr_t, uintptr_t);
        HeapIntegrity::Check(HeapIntegrity::Boundary::VoiceInit, "voice-init-enter", object, context);
        reinterpret_cast<Native>(_voiceInitOriginal)(object, context);
        HeapIntegrity::Check(HeapIntegrity::Boundary::VoiceInit, "voice-init-return", object, context);
    }

    static bool OwnedCallback(const void* callback) noexcept {
        HMODULE owner = nullptr;
        return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
            | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(callback), &owner)
            && owner == _authorizedProvider;
    }
    inline static thread_local LoadFrame* _currentLoad = nullptr;
    inline static void* _originalLoad = nullptr;
    inline static void* _originalResolver = nullptr;
    inline static WrgNdfNativeClassHookV1 _providerResolver = nullptr;
    inline static std::atomic<bool> _loadsStarted{false};
    inline static WrgNdfNativeLoadHookV1 _providerLoad = nullptr;
    inline static HMODULE _providerModule = nullptr;
    inline static thread_local HMODULE _authorizedProvider = nullptr;
    inline static thread_local const NativeBuildContract* _authorizedBuild = nullptr;
    inline static thread_local bool _authorizedPristine = false;
    inline static const NativeBuildContract* _legacyBuild = nullptr;
    inline static WrgNdfNativeLoadHookV1 _legacyLoad = nullptr;
    inline static WrgNdfNativeClassHookV1 _legacyResolver = nullptr;
    inline static void* _postLoadOriginal = nullptr;
    inline static void* _voiceInitOriginal = nullptr;
    inline static const NativeBuildContract* _installedBuild = nullptr;
    inline static WrgResult _coreStatus = WRG_ERR;
};

}
