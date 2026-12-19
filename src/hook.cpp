// IAT import-hook engine + LoadLibrary re-hook

#include "internal.h"
#include "wp_util.h"
#include <tlhelp32.h>
#include <stdexcept>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdint>
#include <atomic>
#include <memory>
#include <cstring>
#include <span>
#include <type_traits>
#include "ndf/compatibility/native_pack/VirtualFileHooks.h"
#include "bootstrap/StartupFailure.h"

// installed hooks, replayed on LoadLibrary
struct HookRec {
    std::string func;
    void* repl;
    std::vector<FARPROC> originals;
};
static std::vector<HookRec>& hooks() {
    static auto* records = new std::vector<HookRec>;
    return *records;
}

static std::uint64_t hookGeneration = 0;

static bool core_filesystem_hook(const char* name);

static std::atomic<std::shared_ptr<const std::vector<HookRec>>>& dynamic_hooks() {
    static auto* snapshot = new std::atomic<std::shared_ptr<const std::vector<HookRec>>>();
    return *snapshot;
}

static std::vector<FARPROC> system_exports(const char* name) {
    std::vector<FARPROC> addresses;
    for (const auto* library : {L"kernel32.dll", L"kernelbase.dll", L"ntdll.dll"}) {
        if (const auto module = GetModuleHandleW(library)) {
            if (const auto address = GetProcAddress(module, name);
                address && std::find(addresses.begin(), addresses.end(), address) == addresses.end()) {
                addresses.push_back(address);
            }
        }
    }
    return addresses;
}

static bool system_provider(const char* name) noexcept {
    return name && (_stricmp(name, "kernel32.dll") == 0
        || _stricmp(name, "kernelbase.dll") == 0 || _stricmp(name, "ntdll.dll") == 0
        || _strnicmp(name, "api-ms-win-", 11) == 0 || _strnicmp(name, "ext-ms-win-", 11) == 0);
}

static int excluded(HMODULE mod) {
    char name[MAX_PATH];
    if (!GetModuleFileNameA(mod, name, MAX_PATH)) {
        return 1;
    }
    const char *baseName = strrchr(name, '\\');
    baseName = baseName ? baseName + 1 : name;
    if (_strnicmp(baseName, "api-ms-win", 10) == 0) {
        return 1;
    }
    // skip CreateFileW implementers: kernel32->apiset->kernelbase import chain -> infinite recursion if patched
    static const char *sys[] = {"kernel32.dll","kernelbase.dll","ntdll.dll",
        "version.dll","sechost.dll","kernel.appcore.dll", NULL};
    for (int index = 0; sys[index]; index++) {
        if (_stricmp(baseName, sys[index]) == 0) {
            return 1;
        }
    }
    return 0;
}

struct HookCoverage {
    unsigned int imports = 0;
    unsigned int installed = 0;
    bool complete = true;
    std::string failedModule;
};

struct ImportImage {
    BYTE* base;
    std::size_t size;

    template<typename T>
    T* At(std::uint64_t rva) const noexcept {
        if (rva >= size || sizeof(T) > size - rva) { return nullptr; }
        return reinterpret_cast<T*>(base + static_cast<std::size_t>(rva));
    }

    const char* Name(std::uint64_t rva) const noexcept {
        auto* first = At<char>(rva);
        if (!first || !std::memchr(first, 0, size - static_cast<std::size_t>(rva))) { return nullptr; }
        return first;
    }
};

static bool matches_address(DWORD_PTR value, void* replacement,
                            const std::vector<FARPROC>& originals) noexcept {
    return value == reinterpret_cast<DWORD_PTR>(replacement)
        || std::any_of(originals.begin(), originals.end(), [&](FARPROC original) {
            return value == reinterpret_cast<DWORD_PTR>(original);
        });
}

static int patch_slot(IMAGE_THUNK_DATA* slot, void* replacement, HookCoverage* coverage) {
    if (coverage) { ++coverage->imports; }
    if (slot->u1.Function == reinterpret_cast<DWORD_PTR>(replacement)) {
        if (coverage) { ++coverage->installed; }
        return 0;
    }
    wp::VProtectGuard guard(&slot->u1.Function, sizeof(void*), PAGE_READWRITE);
    if (!guard) { return 0; }
    slot->u1.Function = reinterpret_cast<DWORD_PTR>(replacement);
    if (coverage && slot->u1.Function == reinterpret_cast<DWORD_PTR>(replacement)) {
        ++coverage->installed;
    }
    return 1;
}

static int patch_thunks(const ImportImage& image, const char* provider,
                        std::uint32_t namesRva, std::uint32_t slotsRva,
                        std::uint32_t unloadRva, bool delayed, const char* func,
                        void* replacement, const std::vector<FARPROC>& originals,
                        HookCoverage* coverage) {
    const bool core = !originals.empty();
    const bool system = system_provider(provider);
    int patched = 0;
    if (!slotsRva) {
        if (coverage && system) { coverage->complete = false; }
        return 0;
    }
    if (delayed && !core) { return 0; }
    if (delayed && system && !namesRva) {
        if (coverage) { coverage->complete = false; }
        return 0;
    }
    if (!namesRva && !core) { return 0; }
    HMODULE providerModule = nullptr;
    bool providerChecked = false;
    for (std::uint64_t offset = 0;; offset += sizeof(IMAGE_THUNK_DATA)) {
        auto* slot = image.At<IMAGE_THUNK_DATA>(std::uint64_t{slotsRva} + offset);
        auto* name = namesRva ? image.At<IMAGE_THUNK_DATA>(std::uint64_t{namesRva} + offset) : nullptr;
        if (!slot || (namesRva && !name)) {
            if (coverage && system) { coverage->complete = false; }
            break;
        }
        const auto identity = name ? name->u1.AddressOfData : slot->u1.Function;
        if (!identity) { break; }
        bool match = core && matches_address(slot->u1.Function, replacement, originals);
        if (name && (identity & IMAGE_ORDINAL_FLAG32)) {
            if (!match && core && delayed && system) {
                if (!providerChecked) {
                    providerModule = GetModuleHandleA(provider);
                    providerChecked = true;
                }
                auto address = providerModule
                    ? GetProcAddress(providerModule, MAKEINTRESOURCEA(IMAGE_ORDINAL32(identity)))
                    : nullptr;
                if (address) {
                    match = matches_address(reinterpret_cast<DWORD_PTR>(address), replacement, originals);
                }
            }
        } else if (name) {
            const auto* imported = image.Name(std::uint64_t{identity} + offsetof(IMAGE_IMPORT_BY_NAME, Name));
            if (!imported) {
                if (coverage && system) { coverage->complete = false; }
                continue;
            }
            if (std::strcmp(imported, func) == 0 && (!core || system || match)) {
                match = true;
            }
        }
        if (!match) { continue; }
        patched += patch_slot(slot, replacement, coverage);
        if (delayed && unloadRva) {
            auto* unload = image.At<IMAGE_THUNK_DATA>(std::uint64_t{unloadRva} + offset);
            if (!unload) {
                if (coverage) { coverage->complete = false; }
            } else {
                patched += patch_slot(unload, replacement, coverage);
            }
        }
    }
    return patched;
}

struct DelayImport {
    DWORD attributes, dllName, module, iat, names, bound, unload, timestamp;
};

static int hook_module(HMODULE mod, const char* func, void* repl,
                       const std::vector<FARPROC>& originals, HookCoverage* coverage = nullptr) {
    if (!mod) { return 0; }
    auto* base = reinterpret_cast<BYTE*>(mod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) { return 0; }
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) { return 0; }
    const ImportImage image{base, nt->OptionalHeader.SizeOfImage};
    int patched = 0;
    const auto ordinary = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (ordinary.VirtualAddress) {
        const auto limit = std::uint64_t{ordinary.VirtualAddress} + ordinary.Size;
        for (std::uint64_t rva = ordinary.VirtualAddress;
                rva + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= limit; rva += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
            auto* imp = image.At<IMAGE_IMPORT_DESCRIPTOR>(rva);
            if (!imp) {
                if (coverage) { coverage->complete = false; }
                break;
            }
            if (!imp->Name) { break; }
            const auto* provider = image.Name(imp->Name);
            if (!provider) {
                if (coverage) { coverage->complete = false; }
                continue;
            }
            patched += patch_thunks(image, provider, imp->OriginalFirstThunk, imp->FirstThunk,
                0, false, func, repl, originals, coverage);
        }
    }

    if (originals.empty()) { return patched; }
    const auto delay = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (!delay.VirtualAddress) { return patched; }
    const auto limit = std::uint64_t{delay.VirtualAddress} + delay.Size;
    for (std::uint64_t rva = delay.VirtualAddress; rva + sizeof(DelayImport) <= limit; rva += sizeof(DelayImport)) {
        auto* descriptor = image.At<DelayImport>(rva);
        if (!descriptor) {
            if (coverage) { coverage->complete = false; }
            break;
        }
        if (!descriptor->dllName) { break; }
        const auto toRva = [&](DWORD value) -> std::uint32_t {
            if (!value || (descriptor->attributes & 1u)) { return value; }
            const auto address = static_cast<uintptr_t>(value);
            const auto start = reinterpret_cast<uintptr_t>(image.base);
            return address >= start && address - start < image.size
                ? static_cast<std::uint32_t>(address - start) : 0;
        };
        const auto* provider = image.Name(toRva(descriptor->dllName));
        if (!provider) {
            if (coverage) { coverage->complete = false; }
            continue;
        }
        if (!system_provider(provider)) { continue; }
        if (!(descriptor->attributes & 1u)) {
            if (coverage) { coverage->complete = false; }
            continue;
        }
        patched += patch_thunks(image, provider, toRva(descriptor->names), toRva(descriptor->iat),
            toRva(descriptor->unload), true, func, repl, originals, coverage);
    }
    return patched;
}

typedef BOOL (WINAPI *EnumProcessModules_t)(HANDLE, HMODULE*, DWORD, LPDWORD);

static int HookModules(std::span<HookRec> requests, std::span<HookCoverage> coverage = {},
                       bool* missedModule = nullptr) {
    if (!coverage.empty() && coverage.size() != requests.size()) {
        throw std::logic_error("Hook coverage does not match the requested batch");
    }
    const bool layered = wrg_layered_active() != 0;
    std::vector<bool> required(requests.size(), false);
    for (std::size_t index = 0; index < requests.size(); ++index) {
        auto& request = requests[index];
        const bool core = layered && core_filesystem_hook(request.func.c_str());
        request.originals = core ? system_exports(request.func.c_str()) : std::vector<FARPROC>{};
        required[index] = core && !coverage.empty();
        if (required[index] && request.originals.empty()) {
            coverage[index].complete = false;
        }
    }
    const auto fail = [&] {
        for (std::size_t index = 0; index < requests.size(); ++index) {
            if (required[index]) { coverage[index].complete = false; }
        }
    };
    const auto patch = [&](HMODULE module) {
        if (!module || excluded(module)) { return 0; }
        int patched = 0;
        for (std::size_t index = 0; index < requests.size(); ++index) {
            const auto& request = requests[index];
            HookCoverage moduleCoverage;
            patched += hook_module(module, request.func.c_str(), request.repl, request.originals,
                required[index] ? &moduleCoverage : nullptr);
            if (!required[index]) { continue; }
            auto& result = coverage[index];
            result.imports += moduleCoverage.imports;
            result.installed += moduleCoverage.installed;
            if (!moduleCoverage.complete || moduleCoverage.installed != moduleCoverage.imports) {
                result.complete = false;
                if (result.failedModule.empty()) {
                    char moduleName[MAX_PATH]{};
                    GetModuleFileNameA(module, moduleName, MAX_PATH);
                    moduleName[MAX_PATH - 1] = '\0';
                    result.failedModule = moduleName;
                }
            }
        }
        return patched;
    };

    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    EnumProcessModules_t epm =
        reinterpret_cast<EnumProcessModules_t>(GetProcAddress(k32, "K32EnumProcessModules"));
    if (!epm) {
        fail();
        return patch(GetModuleHandleW(nullptr));
    }
    std::vector<HMODULE> modules(512);
    DWORD needed = 0;
    for (int attempt = 0;; ++attempt) {
        const auto capacity = static_cast<DWORD>(modules.size() * sizeof(HMODULE));
        if (!epm(GetCurrentProcess(), modules.data(), capacity, &needed)) {
            fail();
            return 0;
        }
        if (needed <= capacity) { break; }
        if (attempt >= 3 || needed / sizeof(HMODULE) > 16384) {
            fail();
            return 0;
        }
        modules.resize(needed / sizeof(HMODULE) + 64);
    }
    int total = 0;
    using ModuleLease = std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)>;
    for (std::size_t index = 0; index < needed / sizeof(HMODULE); ++index) {
        HMODULE held = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(modules[index]), &held)) {
            if (missedModule && std::find(required.begin(), required.end(), true) != required.end()) {
                *missedModule = true;
            }
            fail();
            continue;
        }
        ModuleLease lease(held, &FreeLibrary);
        total += patch(lease.get());
    }
    return total;
}

struct HookScan {
    std::vector<HookRec> records;
    std::vector<HookCoverage> coverage;
};

static HookScan ScanRegisteredHooks(bool coreOnly) {
    constexpr int MAXIMUM_ATTEMPTS = 4;
    for (int attempt = 0; attempt < MAXIMUM_ATTEMPTS; ++attempt) {
        const auto generation = hookGeneration;
        HookScan scan;
        for (const auto& record : hooks()) {
            if (!coreOnly || core_filesystem_hook(record.func.c_str())) {
                scan.records.push_back(record);
            }
        }
        scan.coverage.resize(scan.records.size());
        bool missedModule = false;
        HookModules(scan.records, scan.coverage, &missedModule);
        if (missedModule) {
            if (attempt + 1 == MAXIMUM_ATTEMPTS) {
                throw std::runtime_error("Layered IAT coverage could not retain all enumerated modules after repeated scans");
            }
            continue;
        }
        if (generation == hookGeneration) {
            return scan;
        }
    }
    throw std::runtime_error("Hook registration changed repeatedly during module scanning");
}

static bool core_filesystem_hook(const char* name);

int wrg_hook_all(const char *func, void *repl) {
    if (!func || !repl) {
        return 0;
    }
    wp::CritLock lock(g_lock);
    bool known = false;
    for (auto& record : hooks()) {
        if (record.func == func) {
            if (wrg_layered_active() && core_filesystem_hook(func) && record.repl != repl) {
                return 0;
            }
            if (record.repl != repl) {
                record.repl = repl;
                ++hookGeneration;
            }
            known = true;
            break;
        }
    }
    if (!known) {
        hooks().push_back({func, repl,
            wrg_layered_active() && core_filesystem_hook(func) ? system_exports(func) : std::vector<FARPROC>{}});
        ++hookGeneration;
    }
    if (wrg_layered_active() && core_filesystem_hook(func)) {
        dynamic_hooks().store(std::make_shared<const std::vector<HookRec>>(hooks()),
            std::memory_order_release);
    }
    const auto generation = hookGeneration;
    HookRec request{func, repl, {}};
    const int patched = HookModules(std::span(&request, 1));
    if (generation != hookGeneration) {
        wrg_rehook_known();
    }
    return patched;
}

static bool core_filesystem_hook(const char* name) {
    return strcmp(name, "CreateFileW") == 0 || strcmp(name, "CreateFileA") == 0
        || strcmp(name, "CloseHandle") == 0
        || strcmp(name, "GetProcAddress") == 0
        || strncmp(name, "GetFileAttributes", 17) == 0
        || strncmp(name, "FindFirstFile", 13) == 0
        || strncmp(name, "FindNextFile", 12) == 0
        || strcmp(name, "FindClose") == 0
        || strncmp(name, "LoadLibrary", 11) == 0
        || wrg::ndf::VirtualFileHooks::Owns(name);
}

static void require_coverage(const char* name, const HookCoverage& coverage) {
    if (!coverage.complete || coverage.installed != coverage.imports) {
        auto message = std::string("Incomplete layered IAT coverage: ") + name;
        if (!coverage.failedModule.empty()) {
            message += " in " + coverage.failedModule;
        }
        message += " (installed=" + std::to_string(coverage.installed)
            + ", imports=" + std::to_string(coverage.imports) + ")";
        throw std::runtime_error(message);
    }
}

void wrg_require_layered_hooks(void) noexcept(false) {
    if (!wrg_layered_active()) {
        return;
    }
    wp::CritLock lock(g_lock);
    unsigned int opens = 0, first = 0, next = 0, close = 0;
    unsigned int reads = 0, sizes = 0, completionPorts = 0;
    const auto scan = ScanRegisteredHooks(true);
    for (std::size_t index = 0; index < scan.records.size(); ++index) {
        const auto* name = scan.records[index].func.c_str();
        const auto& coverage = scan.coverage[index];
        require_coverage(name, coverage);
        if (strncmp(name, "CreateFile", 10) == 0) { opens += coverage.imports; }
        if (strncmp(name, "FindFirstFile", 13) == 0) { first += coverage.imports; }
        if (strncmp(name, "FindNextFile", 12) == 0) { next += coverage.imports; }
        if (strcmp(name, "FindClose") == 0) { close += coverage.imports; }
        if (strcmp(name, "ReadFile") == 0 || strcmp(name, "NtReadFile") == 0) { reads += coverage.imports; }
        if (strcmp(name, "CreateIoCompletionPort") == 0) { completionPorts += coverage.imports; }
        if (strncmp(name, "GetFileSize", 11) == 0 || strcmp(name, "NtQueryInformationFile") == 0
            || strncmp(name, "GetFileInformationByHandle", 26) == 0) { sizes += coverage.imports; }
    }
    if (!opens || !first || !next || !close || !reads || !sizes || !completionPorts) {
        throw std::runtime_error("Layered startup could not establish all filesystem hook surfaces");
    }
}

void wrg_rehook_known(void) {
    if (StartupFailure::IsStopping()) {
        return;
    }
    try {
        wp::CritLock lock(g_lock);   // serialize concurrent IAT-page toggles
        const auto scan = ScanRegisteredHooks(false);
        for (std::size_t index = 0; index < scan.records.size(); ++index) {
            const auto* name = scan.records[index].func.c_str();
            if (wrg_layered_active() && core_filesystem_hook(name)) {
                require_coverage(name, scan.coverage[index]);
            }
        }
    } catch (const std::exception& error) {
        StartupFailure::Stop(error.what());
    }
}

static FARPROC WINAPI myGetProcAddress(HMODULE module, LPCSTR name) {
    const auto address = GetProcAddress(module, name);
    const auto error = GetLastError();
    if (const auto snapshot = dynamic_hooks().load(std::memory_order_acquire); address && snapshot) {
        for (const auto& hook : *snapshot) {
            if (!hook.originals.empty() &&
                std::find(hook.originals.begin(), hook.originals.end(), address) != hook.originals.end()) {
                SetLastError(error);
                return reinterpret_cast<FARPROC>(hook.repl);
            }
        }
    }
    SetLastError(error);
    return address;
}

// LoadLibrary re-hook: new module's IAT is unpatched, re-run all known hooks
typedef HMODULE (WINAPI *LoadLibraryW_t)(LPCWSTR);
typedef HMODULE (WINAPI *LoadLibraryA_t)(LPCSTR);
typedef HMODULE (WINAPI *LoadLibraryExW_t)(LPCWSTR, HANDLE, DWORD);
typedef HMODULE (WINAPI *LoadLibraryExA_t)(LPCSTR, HANDLE, DWORD);
static LoadLibraryW_t   realLLW;
static LoadLibraryA_t   realLLA;
static LoadLibraryExW_t realLLEW;
static LoadLibraryExA_t realLLEA;

static HMODULE WINAPI myLLW(LPCWSTR libraryName) {
    HMODULE handle = realLLW(libraryName);
    const DWORD error = GetLastError();
    if (handle) {
        wrg_rehook_known();
    }
    SetLastError(error);
    return handle;
}

static HMODULE WINAPI myLLA(LPCSTR libraryName) {
    HMODULE handle = realLLA(libraryName);
    const DWORD error = GetLastError();
    if (handle) {
        wrg_rehook_known();
    }
    SetLastError(error);
    return handle;
}

static HMODULE WINAPI myLLEW(LPCWSTR libraryName, HANDLE fileHandle, DWORD flags) {
    HMODULE handle = realLLEW(libraryName,fileHandle,flags);
    const DWORD error = GetLastError();
    if (handle) {
        wrg_rehook_known();
    }
    SetLastError(error);
    return handle;
}

static HMODULE WINAPI myLLEA(LPCSTR libraryName, HANDLE fileHandle, DWORD flags) {
    HMODULE handle = realLLEA(libraryName,fileHandle,flags);
    const DWORD error = GetLastError();
    if (handle) {
        wrg_rehook_known();
    }
    SetLastError(error);
    return handle;
}

void wrg_install_loadlib_rehook(void) {
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    realLLW  = (LoadLibraryW_t)  GetProcAddress(k32, "LoadLibraryW");
    realLLA  = (LoadLibraryA_t)  GetProcAddress(k32, "LoadLibraryA");
    realLLEW = (LoadLibraryExW_t)GetProcAddress(k32, "LoadLibraryExW");
    realLLEA = (LoadLibraryExA_t)GetProcAddress(k32, "LoadLibraryExA");
    wrg_hook_all("LoadLibraryW",  (void*)myLLW);
    wrg_hook_all("LoadLibraryA",  (void*)myLLA);
    wrg_hook_all("LoadLibraryExW",(void*)myLLEW);
    wrg_hook_all("LoadLibraryExA",(void*)myLLEA);
    if (wrg_layered_active()) {
        wrg_hook_all("GetProcAddress", reinterpret_cast<void*>(myGetProcAddress));
    }
}
