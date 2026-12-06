#include "internal.h"
#include "wp_util.h"
#include "IsModFolderName.h"
#include "nations/NationFeature.h"
#include "nations/NationFeatureExport.h"
#include "ndf/runtime/Exports.h"
#include "bootstrap/EntrypointBootstrap.h"
#include "extensions/TrustedExtensionLoader.h"
#include "diagnostics/PackOpenDiagnostics.h"
#include "ndf/compatibility/native_pack/VirtualFileHooks.h"
#include <format>
#include <string>

wchar_t g_modsroot[MAX_PATH];
wchar_t g_gamedir[MAX_PATH];
wchar_t g_logpath[MAX_PATH];
wchar_t g_mods[WRG_MAX_MODS][128];
int     g_nmods = 0;
CRITICAL_SECTION g_lock;

CreateFileW_t  realCFW;
CreateFileA_t  realCFA;
CloseHandle_t  realCloseHandle;
ReadFile_t     realReadFile;

void wrg_log(const wchar_t *tag, const wchar_t *subjectPath, const wchar_t *targetPath) {
    FILE *file = _wfopen(g_logpath, L"a, ccs=UTF-8");
    if (!file) {
        return;
    }
    std::wstring line = targetPath ? std::format(L"{} {} -> {}\n", tag, subjectPath, targetPath)
                                   : std::format(L"{} {}\n", tag, subjectPath);
    fputws(line.c_str(), file);
    fclose(file);
}

static void add_mod(const wchar_t *modName) {
    if (g_nmods >= WRG_MAX_MODS || !IsModFolderName(modName)) {
        return;
    }
    for (int modIndex = 0; modIndex < g_nmods; ++modIndex) {
        if (_wcsicmp(g_mods[modIndex], modName) == 0) {
            return;
        }
    }
    wcsncpy(g_mods[g_nmods], modName, 127);
    g_mods[g_nmods][127] = 0;
    g_nmods++;
}

static void load_order_from_file(void) {
    wchar_t loadOrderPath[MAX_PATH];
    _snwprintf(loadOrderPath, MAX_PATH, L"%ls\\load_order.txt", g_modsroot);
    char *fileBytes = wp::read_file_text(loadOrderPath);
    if (!fileBytes) {
        return;
    }
    char *textStart = fileBytes;
    if (strlen(fileBytes) >= 3 && (unsigned char)textStart[0]==0xEF && (unsigned char)textStart[1]==0xBB && (unsigned char)textStart[2]==0xBF) {
        textStart += 3;
    }
    int wideCharCount = MultiByteToWideChar(CP_UTF8, 0, textStart, -1, NULL, 0);
    if (wideCharCount <= 0) {
        free(fileBytes);
        return;
    }
    wchar_t *wideText = (wchar_t*)malloc((size_t)wideCharCount * sizeof(wchar_t));
    if (!wideText) {
        free(fileBytes);
        return;
    }
    int converted = MultiByteToWideChar(CP_UTF8, 0, textStart, -1, wideText, wideCharCount);
    free(fileBytes);
    if (converted != wideCharCount) {
        free(wideText);
        return;
    }
    wchar_t *lineStart = wideText;
    for (wchar_t *cursor = wideText; ; cursor++) {
        if (*cursor == L'\n' || *cursor == 0) {
            wchar_t savedChar = *cursor;
            *cursor = 0;
            wchar_t *trimmed = lineStart;
            while (*trimmed==L' '||*trimmed==L'\t'||*trimmed==L'\r') {
                trimmed++;
            }
            size_t trimmedLen = wcslen(trimmed);
            while (trimmedLen>0 && (trimmed[trimmedLen-1]==L' '||trimmed[trimmedLen-1]==L'\t'||trimmed[trimmedLen-1]==L'\r')) {
                trimmed[--trimmedLen]=0;
            }
            if (trimmed[0] && trimmed[0] != L'#') {
                add_mod(trimmed);
            }
            if (savedChar == 0) {
                break;
            }
            lineStart = cursor + 1;
        }
    }
    free(wideText);
}

static volatile LONG g_game_loaded = 0;
static volatile LONG g_startup_ready = 0;

static void dispatch_game_loaded(const wchar_t* name) {
    if (InterlockedCompareExchange(&g_startup_ready, 0, 0) && wrg_path_wants(name)
        && InterlockedExchange(&g_game_loaded, 1) == 0) {
        wrg_plugins_dispatch(WRG_EV_GAME_LOADED, NULL);
    }
}

// Failed opens, bounded so a probing loader cannot flood the log. The engine
// aborts with "corrupt installation" when a file it expects is absent, and the
// last MISS before that abort names it.
static volatile LONG g_miss_logged = 0;

void wrg_log_miss(const wchar_t *name) {
    if (InterlockedIncrement(&g_miss_logged) > WRG_MAX_MISS_LOG) {
        return;
    }
    DWORD error = GetLastError();
    if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
        return;
    }
    wrg_log(L"MISS", name, NULL);
}

static HANDLE open_layered_route(LPCWSTR path, DWORD access, DWORD share,
                                 LPSECURITY_ATTRIBUTES attributes, DWORD disposition,
                                 DWORD flags, HANDLE templateFile) {
    constexpr DWORD mutation = GENERIC_WRITE | GENERIC_ALL | DELETE | WRITE_DAC |
        WRITE_OWNER | FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA |
        FILE_WRITE_ATTRIBUTES | MAXIMUM_ALLOWED;
    if (disposition != OPEN_EXISTING || (access & mutation) ||
        (flags & FILE_FLAG_DELETE_ON_CLOSE)) {
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    if (auto source = wrg::ndf::Runtime::Instance().VirtualSource(path)) {
        return wrg::ndf::VirtualFileHandles::Open(std::move(source), path, flags,
            attributes && attributes->bInheritHandle);
    }
    return realCFW(path, access, share | FILE_SHARE_READ, attributes, disposition, flags, templateFile);
}

static HANDLE WINAPI myCFW(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES secAttrs,
                           DWORD creationDisposition, DWORD flagsAndAttributes, HANDLE templateFile) {
    dispatch_game_loaded(name);
    wchar_t composedPath[MAX_PATH];
    if (wrg_layered_resolve(name, composedPath)) {
        HANDLE handle = open_layered_route(composedPath, access, share, secAttrs, creationDisposition, flagsAndAttributes, templateFile);
        DWORD openError = GetLastError();
        return PackOpenDiagnostics::Report(name, composedPath, L"COMPOSED-OPEN", handle, openError);
    }
    if (wrg_path_wants(name)) {
        const wchar_t *overlayTail = wrg_overlay_tail_for(name);
        if (overlayTail) {
            HANDLE handle = realCFW(name, access, share, secAttrs, creationDisposition, flagsAndAttributes, templateFile);
            DWORD openError = GetLastError();
            if (handle != INVALID_HANDLE_VALUE) {
                wrg_track_add(handle, overlayTail);
                wrg_track_set_path(handle, name);
            }
            return PackOpenDiagnostics::Report(name, name, L"OVERLAY-OPEN", handle, openError);
        }
        wchar_t redirectPath[MAX_PATH];
        if (wrg_redirect_resolve(name, redirectPath)) {
            HANDLE handle = realCFW(redirectPath, access, share, secAttrs, creationDisposition, flagsAndAttributes, templateFile);
            DWORD openError = GetLastError();
            return PackOpenDiagnostics::Report(name, redirectPath, L"REDIRECT", handle, openError);
        }
    }
    HANDLE handle = realCFW(name, access, share, secAttrs, creationDisposition, flagsAndAttributes, templateFile);
    DWORD openError = GetLastError();
    if (wrg_path_wants(name)) {
        return PackOpenDiagnostics::Report(name, name, L"STOCK-OPEN", handle, openError);
    }
    if (handle == INVALID_HANDLE_VALUE && creationDisposition == OPEN_EXISTING) {
        SetLastError(openError);
        wrg_log_miss(name);
    }
    SetLastError(openError);
    return handle;
}

static HANDLE WINAPI myCFA(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES secAttrs,
                           DWORD creationDisposition, DWORD flagsAndAttributes, HANDLE templateFile) {
    wchar_t wideName[MAX_PATH];
    bool converted = name && MultiByteToWideChar(CP_ACP, 0, name, -1, wideName, MAX_PATH) != 0;
    if (converted) {
        dispatch_game_loaded(wideName);
        wchar_t composedPath[MAX_PATH];
        if (wrg_layered_resolve(wideName, composedPath)) {
            HANDLE handle = open_layered_route(composedPath, access, share, secAttrs, creationDisposition, flagsAndAttributes, templateFile);
            DWORD openError = GetLastError();
            return PackOpenDiagnostics::Report(wideName, composedPath, L"COMPOSED-OPEN(A)", handle, openError);
        }
    }
    if (converted && wrg_path_wants(wideName)) {
        const wchar_t *overlayTail = wrg_overlay_tail_for(wideName);
        if (overlayTail) {
            HANDLE handle = realCFA(name, access, share, secAttrs, creationDisposition, flagsAndAttributes, templateFile);
            DWORD openError = GetLastError();
            if (handle != INVALID_HANDLE_VALUE) {
                wrg_track_add(handle, overlayTail);
                wrg_track_set_path(handle, wideName);
            }
            return PackOpenDiagnostics::Report(wideName, wideName, L"OVERLAY-OPEN(A)", handle, openError);
        }
        wchar_t redirectPath[MAX_PATH];
        if (wrg_redirect_resolve(wideName, redirectPath)) {
            HANDLE handle = realCFW(redirectPath, access, share, secAttrs, creationDisposition, flagsAndAttributes, templateFile);
            DWORD openError = GetLastError();
            return PackOpenDiagnostics::Report(wideName, redirectPath, L"REDIRECT(A)", handle, openError);
        }
    }
    HANDLE handle = realCFA(name, access, share, secAttrs, creationDisposition, flagsAndAttributes, templateFile);
    DWORD openError = GetLastError();
    if (converted && wrg_path_wants(wideName)) {
        return PackOpenDiagnostics::Report(wideName, wideName, L"STOCK-OPEN(A)", handle, openError);
    }
    if (handle == INVALID_HANDLE_VALUE && creationDisposition == OPEN_EXISTING && converted) {
        SetLastError(openError);
        wrg_log_miss(wideName);
    }
    SetLastError(openError);
    return handle;
}

static BOOL WINAPI myCloseHandle(HANDLE handle) {
    if (wrg_layered_active()) {
        return wrg::ndf::VirtualFileHooks::Close(handle);
    }
    wp::CritLock lock(g_lock);
    const BOOL closed = realCloseHandle(handle);
    const DWORD error = GetLastError();
    if (closed) {
        wrg_track_remove(handle);
    }
    SetLastError(error);
    return closed;
}

void WrgInitializeCore() {
    InitializeCriticalSection(&g_lock);

    GetModuleFileNameW(NULL, g_gamedir, MAX_PATH);
    wchar_t *slash = wcsrchr(g_gamedir, L'\\');
    if (slash) {
        *slash = 0;
    }
    _snwprintf(g_modsroot, MAX_PATH, L"%ls\\mods", g_gamedir);
    _snwprintf(g_logpath,  MAX_PATH, L"%ls\\patcher.log", g_modsroot);
    CreateDirectoryW(g_modsroot, NULL);
    FILE *logFile = _wfopen(g_logpath, L"w, ccs=UTF-8");
    if (logFile) {
        fclose(logFile);
    }

    load_order_from_file();
    if (g_nmods == 0) {
        wrg_revision_read_base();
        wrg_ndf_prepare();
        wrg::ndf::Runtime::Instance().PublishClassification();
        wrg_log(L"BYPASS", g_modsroot, L"no enabled mods; hooks and plugins disabled");
        return;
    }

    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    realCFW         = reinterpret_cast<CreateFileW_t>(GetProcAddress(kernel32, "CreateFileW"));
    realCFA         = reinterpret_cast<CreateFileA_t>(GetProcAddress(kernel32, "CreateFileA"));
    realCloseHandle = reinterpret_cast<CloseHandle_t>(GetProcAddress(kernel32, "CloseHandle"));
    realReadFile    = reinterpret_cast<ReadFile_t>(GetProcAddress(kernel32, "ReadFile"));

    wrg_revision_read_base();
    wrg_version_init();
    wrg_ndf_prepare();
    TrustedExtensionLoader::PrepareEnabled();
    if (!NationFeature::Initialize()) {
        if (TrustedExtensionLoader::Required() || wrg_layered_active()) {
            throw std::runtime_error("The patcher could not prepare required native features");
        }
        return;
    }
    wrg::ndf::Runtime::Instance().PublishClassification();
    if (!wrg_layered_active()) {
        wrg_version_anchor_init();
    }
    wrg_tier_resolve_all(wrg_revision_base());
    wrg_revision_init();
    if (!wrg_layered_active()) {
        TrustedExtensionLoader::LoadPrepared();
    }

    if (!wrg_layered_active()) {
        wrg_overlay_load_from_mods();
        wrg_manifest_load_all();
    }

    if (wrg_layered_active()) {
        wrg::ndf::VirtualFileHooks::Install();
    }
    int cfwHookCount         = wrg_hook_all("CreateFileW", reinterpret_cast<void*>(myCFW));
    int cfaHookCount         = wrg_hook_all("CreateFileA", reinterpret_cast<void*>(myCFA));
    int closeHandleHookCount = wrg_hook_all("CloseHandle", reinterpret_cast<void*>(myCloseHandle));
    wrg_install_loadlib_rehook();
    if (!wrg_layered_active()) {
        wrg_install_read_hooks();
    }
    wrg_install_mapdir_hooks();      // mod map packs without game-tree writes
    if (wrg_layered_active()) {
        wrg_require_layered_hooks();
        TrustedExtensionLoader::LoadPrepared();
        wrg_require_layered_hooks();
    }

    InterlockedExchange(&g_startup_ready, 1);
    wrg_ipc_start();

    wchar_t info[256];
    _snwprintf(info, 256, L"ver=%hs mods=%d CFW=%d CFA=%d Close=%d patches=%d",
               wrg_version_tag(), g_nmods, cfwHookCount, cfaHookCount, closeHandleHookCount, wrg_has_patches());
    wrg_log(L"LOADED", g_modsroot, info);
}

#include "bootstrap/InitializeAfterLoader.inl"
#include "bootstrap/EntrypointThunk.inl"

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        return reserved != nullptr && EntrypointBootstrap::Install();
    }
    return TRUE;
}
