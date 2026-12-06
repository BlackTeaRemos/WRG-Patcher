#pragma once

#include "../../contracts/NativeMemoryStreamContract.h"
#include <windows.h>
#include <array>
#include <cstdint>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <exception>

namespace wrg::ndf {

class NativeMemoryStream {
public:
    static std::unique_ptr<NativeMemoryStream> Create(
        const NativeMemoryStreamContract& contract, std::span<const uint8_t> bytes) {
        if (bytes.empty() || bytes.size() > 128u * 1024u * 1024u) {
            throw std::runtime_error("NDF memory stream exceeds the admission extent");
        }
        if (!__Supports(contract)) {
            throw std::runtime_error("Native memory stream ABI differs from the verified revision");
        }

        auto stream = std::unique_ptr<NativeMemoryStream>(new NativeMemoryStream(contract));
        using Allocate = void* (__cdecl*)(uint32_t);
        using Construct = void* (__thiscall*)(void*, uint32_t);
        void* storage = reinterpret_cast<Allocate>(contract.allocateAddress)(contract.objectBytes);
        if (!storage) {
            throw std::bad_alloc();
        }

        void* object = reinterpret_cast<Construct>(contract.constructAddress)(storage, 0);
        if (object != storage || *reinterpret_cast<uintptr_t*>(object) != contract.vtableAddress) {
            std::terminate();
        }
        auto* reference = reinterpret_cast<uint32_t*>(
            static_cast<uint8_t*>(object) + contract.referenceOffset);
        if (*reference != 1u) {
            std::terminate();
        }
        *reference += 2;
        stream->_object = object;

        using Write = void* (__thiscall*)(void*, const void*, uint32_t);
        using Seek = int (__thiscall*)(void*, uint32_t);
        reinterpret_cast<Write>(contract.writeAddress)(object, bytes.data(), static_cast<uint32_t>(bytes.size()));
        reinterpret_cast<Seek>(contract.seekAddress)(object, 0);
        return stream;
    }

    ~NativeMemoryStream() noexcept {
        if (!_object) {
            return;
        }
        auto* field = reinterpret_cast<uint32_t*>(
            static_cast<uint8_t*>(_object) + _contract.referenceOffset);
        auto* count = (*field & 1u) ? field : reinterpret_cast<uint32_t*>(*field);
        if (!count || *count < 2u) {
            std::terminate();
        }
        *count -= 2;
        if (*count < 2u) {
            using Release = char (__cdecl*)(void*, uint8_t*);
            reinterpret_cast<Release>(_contract.releaseAddress)(_object, reinterpret_cast<uint8_t*>(field));
        }
    }

    NativeMemoryStream(const NativeMemoryStream&) = delete;
    NativeMemoryStream& operator=(const NativeMemoryStream&) = delete;

    uintptr_t Argument() noexcept {
        return reinterpret_cast<uintptr_t>(&_object);
    }

private:
    explicit NativeMemoryStream(const NativeMemoryStreamContract& contract) noexcept : _contract(contract) {
    }

    template<std::size_t Count>
    static bool __Matches(uintptr_t address, const std::array<uint8_t, Count>& expected) noexcept {
        std::array<uint8_t, Count> actual{};
        SIZE_T received = 0;
        return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
            actual.data(), actual.size(), &received) && received == actual.size() && actual == expected;
    }

    static bool __Supports(const NativeMemoryStreamContract& contract) noexcept {
        static_assert(sizeof(uintptr_t) == 4);
        if (!__Matches(contract.allocateAddress, contract.allocatePrologue)
            || !__Matches(contract.constructAddress, contract.constructPrologue)
            || !__Matches(contract.writeAddress, contract.writePrologue)
            || !__Matches(contract.seekAddress, contract.seekPrologue)
            || !__Matches(contract.releaseAddress, contract.releasePrologue)) {
            return false;
        }
        std::array<uintptr_t, 8> vtable{};
        SIZE_T received = 0;
        return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(contract.vtableAddress),
            vtable.data(), sizeof(vtable), &received) && received == sizeof(vtable)
            && vtable[4] == contract.seekAddress && vtable[7] == contract.writeAddress;
    }

    const NativeMemoryStreamContract& _contract;
    void* _object = nullptr;
};

}
