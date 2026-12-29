static void __stdcall VoiceGrowth(uintptr_t cell, uintptr_t descriptor) {
    using Native = void (__thiscall*)(uintptr_t);
    HeapIntegrity::Check(HeapIntegrity::Boundary::VoiceGrowth, "voice-vector-growth-enter", descriptor, cell);
    reinterpret_cast<Native>(GameExecutable::Epic() ? 0x006AEA30u : 0x006AE460u)(cell);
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

inline bool NativeHookBroker::InstallIntegrityBoundaries(const NativeBuildContract& build) noexcept {
    if (!HeapIntegrity::Enabled()) {
        return true;
    }
    if (_postLoadOriginal) {
        return true;
    }
    if (!build.HasSharedLayout()) {
        return false;
    }
    const uintptr_t POST_LOAD = build.IsEpic() ? 0x00556FF0u : 0x005568E0u;
    const uintptr_t VOICE_INIT = build.IsEpic() ? 0x00A68430u : 0x00A646A0u;
    const uintptr_t VOICE_GROW_CALL = build.IsEpic() ? 0x00A684BDu : 0x00A6472Du;
    constexpr std::array<uint8_t, 5> postBytes{0x55, 0x8B, 0xEC, 0x6A, 0xFF};
    constexpr std::array<uint8_t, 5> voiceBytes{0x83, 0xEC, 0x10, 0x53, 0x55};
    constexpr std::array<uint8_t, 5> steamGrowth{0xE8, 0x2E, 0x9D, 0xC4, 0xFF};
    constexpr std::array<uint8_t, 5> epicGrowth{0xE8, 0x6E, 0x65, 0xC4, 0xFF};
    const auto& growBytes = build.IsEpic() ? epicGrowth : steamGrowth;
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

inline void __fastcall NativeHookBroker::PostLoad(uintptr_t object, uintptr_t, uintptr_t context) {
    using Native = void (__thiscall*)(uintptr_t, uintptr_t);
    HeapIntegrity::Check(HeapIntegrity::Boundary::Descriptor, "post-load-enter", object, context);
    reinterpret_cast<Native>(_postLoadOriginal)(object, context);
    HeapIntegrity::Check(HeapIntegrity::Boundary::Descriptor, "post-load-return", object, context);
}

inline void __fastcall NativeHookBroker::VoiceInit(uintptr_t object, uintptr_t, uintptr_t context) {
    using Native = void (__thiscall*)(uintptr_t, uintptr_t);
    HeapIntegrity::Check(HeapIntegrity::Boundary::VoiceInit, "voice-init-enter", object, context);
    reinterpret_cast<Native>(_voiceInitOriginal)(object, context);
    HeapIntegrity::Check(HeapIntegrity::Boundary::VoiceInit, "voice-init-return", object, context);
}
