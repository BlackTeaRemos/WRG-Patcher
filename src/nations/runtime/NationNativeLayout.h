#pragma once

#include "../../internal.h"
#include "../../bootstrap/GameExecutable.h"
#include <array>
#include <cstdint>
#include <cstring>

class NationNativeLayout {
public:
    static constexpr std::uintptr_t IMAGE_BASE = 0x400000;
    static constexpr std::uintptr_t COUNTRY_RESOLVER = 0xA67F40;
    static constexpr std::uintptr_t STRING_RESOLVE = 0x502540;
    static constexpr std::uintptr_t STRING_EQUALS = 0x4FCD50;
    static constexpr std::uintptr_t VOICE_RESIZE_CALL = 0xA646BA;
    static constexpr std::uintptr_t VOICE_RESIZE = 0xA691C0;
    static constexpr std::uintptr_t VOICE_LOOKUP = 0xA6485F;
    static constexpr std::uintptr_t COUNTRY_TABLE = 0x1DB0F30;
    static constexpr unsigned int VOICE_TYPES = 43;
    static constexpr unsigned int VOICE_ACTIONS = 24;

    static BYTE* Address(std::uintptr_t address) {
        if (GameExecutable::Epic()) {
            static constexpr std::array<std::array<std::uintptr_t, 2>, 15> entries{{
                {COUNTRY_RESOLVER, 0xA6BCD0},
                {STRING_RESOLVE, 0x5028A0},
                {STRING_EQUALS, 0x4FD0B0},
                {VOICE_RESIZE_CALL - 8, 0xA68442},
                {VOICE_RESIZE_CALL, 0xA6844A},
                {VOICE_RESIZE, 0xA6CF50},
                {VOICE_LOOKUP, 0xA685EF},
                {COUNTRY_TABLE, 0x1DC0EA8},
                {0xA646F1, 0xA68481},
                {0xA64701, 0xA68491},
                {0xA6486B, 0xA685FB},
                {0x12CD10E, 0x12CAB4E},
                {0x12CD156, 0x12CAB96},
                {0x12CD111, 0x12CAB51},
                {0x12CD159, 0x12CAB99},
            }};
            for (const auto& [steam, epic] : entries) {
                if (address == steam) {
                    return reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr)) + epic - IMAGE_BASE;
                }
            }
            return nullptr;
        }
        return reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr)) + address - IMAGE_BASE;
    }

    /** Refuse other executable layouts and hooks that have changed a patch site. */
    static bool Matches() {
        const bool epic = GameExecutable::Epic();
        if (std::strcmp(wrg_version_tag(), epic ? "1cb5600-f6c727ab" : "1ca4400-6f9dca58") != 0) {
            return false;
        }
        const auto* header = reinterpret_cast<const IMAGE_DOS_HEADER*>(GetModuleHandleW(nullptr));
        const auto* portable = reinterpret_cast<const IMAGE_NT_HEADERS32*>(
            reinterpret_cast<const BYTE*>(header) + header->e_lfanew);
        if (!epic && (portable->FileHeader.Machine != IMAGE_FILE_MACHINE_I386
            || portable->OptionalHeader.SizeOfImage != 0x1E68000
            || portable->FileHeader.TimeDateStamp != 1725971169)) {
            return false;
        }
        const std::array<BYTE, 12> steamPrologue = {0x56, 0x8D, 0x4C, 0x24, 0x08,
            0xE8, 0xF6, 0xA5, 0xA9, 0xFF, 0x8B, 0xF0};
        const std::array<BYTE, 12> epicPrologue = {0x56, 0x8D, 0x4C, 0x24, 0x08,
            0xE8, 0xC6, 0x6B, 0xA9, 0xFF, 0x8B, 0xF0};
        const auto& prologue = epic ? epicPrologue : steamPrologue;
        const std::array<BYTE, 19> allocation = {0x8D, 0x4B, 0x20, 0x68, 0xB8, 0x5C, 0, 0,
            0xE8, 1, 0x4B, 0, 0, 0x8B, 0x43, 0x18, 0x8B, 0x4B, 0x1C};
        const std::array<BYTE, 12> resize = {0x83, 0xEC, 0x1C, 0x53, 0x55, 0x8B,
            0x6C, 0x24, 0x28, 0x56, 0x8B, 0xF1};
        const std::array<BYTE, 10> voiceIndices = {0x66, 0x8B, 0x45, 0x28,
            0x8B, 0x7D, 0x30, 0x8B, 0x75, 0x2C};
        const std::array<BYTE, 8> voiceInsertion = {0xE8, 0x3A, 0x38, 0, 0, 0x6B, 0xC0, 0x2B};
        const std::array<BYTE, 5> voiceLookup = {0xE8, 0xDC, 0x36, 0, 0};
        const std::array<BYTE, 3> stride = {0x6B, 0xC0, 0x2B};
        if (std::memcmp(Address(COUNTRY_RESOLVER), prologue.data(), prologue.size()) != 0
            || std::memcmp(Address(VOICE_RESIZE_CALL - 8), allocation.data(), allocation.size()) != 0
            || std::memcmp(Address(VOICE_RESIZE), resize.data(), resize.size()) != 0
            || std::memcmp(Address(0xA646F1), voiceIndices.data(), voiceIndices.size()) != 0
            || std::memcmp(Address(0xA64701), voiceInsertion.data(), voiceInsertion.size()) != 0
            || std::memcmp(Address(VOICE_LOOKUP), voiceLookup.data(), voiceLookup.size()) != 0
            || std::memcmp(Address(0xA6486B), stride.data(), stride.size()) != 0) {
            return false;
        }
        const std::array<BYTE, 3> indexedPush = {0xFF, 0x34, 0x85};
        for (std::uintptr_t instruction : {0x12CD10Eu, 0x12CD156u}) {
            std::uintptr_t pointer = 0;
            std::memcpy(&pointer, Address(instruction) + 3, sizeof(pointer));
            if (std::memcmp(Address(instruction), indexedPush.data(), indexedPush.size()) != 0
                || pointer != reinterpret_cast<std::uintptr_t>(Address(COUNTRY_TABLE))) {
                return false;
            }
        }
        return true;
    }
};
