#include <cstdint>

extern "C" {
    std::uintptr_t WrgBootstrapEntryPoint = 0;
}
extern "C" void __cdecl WrgInitializeAfterLoader();

extern "C" __declspec(naked) void WrgEntrypointThunk() {
    __asm {
        pushfd
        pushad
        mov eax, esp
        sub esp, 528
        and esp, -16
        mov [esp + 512], eax
        fxsave [esp]
        cld
        call WrgInitializeAfterLoader
        fxrstor [esp]
        mov esp, [esp + 512]
        popad
        popfd
        jmp dword ptr [WrgBootstrapEntryPoint]
    }
}
