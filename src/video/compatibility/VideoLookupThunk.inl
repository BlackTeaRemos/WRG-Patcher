#include "ResolvePinnedVideoKey.inl"

extern "C" __declspec(naked) void __cdecl WrgPinnedVideoLookupThunk() {
    __asm {
        push esi
        push dword ptr [esp + 12]
        push dword ptr [esp + 12]
        call WrgResolvePinnedVideoKey
        add esp, 12
        ret
    }
}
