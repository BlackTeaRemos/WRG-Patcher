// Mod-provided map packs served without touching the game tree.
//
// The engine discovers authored maps two ways: existence probes on the
// pack path (GetFileAttributes) and directory enumeration of
// Maps\WarGame\PC (FindFirstFile family). CreateFileW opens are already
// covered by the redirect table's mods-tail fallback, so this module adds
// the remaining two surfaces: attribute probes fall through to the
// resolved mod file, and enumerations of the Maps directory have each
// active mod's extra .dat names injected after the real listing.

#include "internal.h"
#include "wp_util.h"
#include <shlwapi.h>
#include <string>
#include <vector>
#include <map>
#include <memory>
#include <algorithm>
#include <stdexcept>
#pragma comment(lib, "shlwapi.lib")

typedef struct {
    HANDLE real;
    int realDrained;
    int ansi;
    std::size_t next;
    int onlyDirectories;
    int directories;
    std::vector<std::wstring> names;
    wchar_t dir[MAX_PATH];
    wchar_t sub[MAX_PATH];
} MapFind;

static std::map<HANDLE, std::unique_ptr<MapFind>> g_finds;

typedef DWORD  (WINAPI *GetFileAttributesW_t)(LPCWSTR);
typedef DWORD  (WINAPI *GetFileAttributesA_t)(LPCSTR);
typedef BOOL   (WINAPI *GetFileAttributesExW_t)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
typedef BOOL   (WINAPI *GetFileAttributesExA_t)(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
typedef HANDLE (WINAPI *FindFirstFileW_t)(LPCWSTR, LPWIN32_FIND_DATAW);
typedef HANDLE (WINAPI *FindFirstFileA_t)(LPCSTR, LPWIN32_FIND_DATAA);
typedef HANDLE (WINAPI *FindFirstFileExW_t)(LPCWSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
typedef HANDLE (WINAPI *FindFirstFileExA_t)(LPCSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
typedef BOOL   (WINAPI *FindNextFileW_t)(HANDLE, LPWIN32_FIND_DATAW);
typedef BOOL   (WINAPI *FindNextFileA_t)(HANDLE, LPWIN32_FIND_DATAA);
typedef BOOL   (WINAPI *FindClose_t)(HANDLE);

static GetFileAttributesW_t   realGFAW;
static GetFileAttributesA_t   realGFAA;
static GetFileAttributesExW_t realGFAEW;

static bool resolved_attributes(const wchar_t* path, WIN32_FILE_ATTRIBUTE_DATA* info) {
    return wrg_virtual_file_attributes(path, info)
        || realGFAEW(path, GetFileExInfoStandard, info) != FALSE;
}
static GetFileAttributesExA_t realGFAEA;
static FindFirstFileW_t       realFFFW;
static FindFirstFileA_t       realFFFA;
static FindFirstFileExW_t     realFFFEW;
static FindFirstFileExA_t     realFFFEA;
static FindNextFileW_t        realFNFW;
static FindNextFileA_t        realFNFA;
static FindClose_t            realFC;

// A find handle opened through the ANSI surface serves ANSI records.
#define WRG_FIND_ANSI 1

#define WRG_INJECT_MAP       0   // mod-provided map packs
#define WRG_INJECT_TIER_DIR  1   // tier directories, into their parent's listing
#define WRG_INJECT_TIER_PACK 2   // the packs a tier itself holds

static void find_data_narrow(const WIN32_FIND_DATAW *wide, LPWIN32_FIND_DATAA narrow) {
    memset(narrow, 0, sizeof(*narrow));
    narrow->dwFileAttributes = wide->dwFileAttributes;
    narrow->ftCreationTime = wide->ftCreationTime;
    narrow->ftLastAccessTime = wide->ftLastAccessTime;
    narrow->ftLastWriteTime = wide->ftLastWriteTime;
    narrow->nFileSizeHigh = wide->nFileSizeHigh;
    narrow->nFileSizeLow = wide->nFileSizeLow;
    WideCharToMultiByte(CP_ACP, 0, wide->cFileName, -1, narrow->cFileName, MAX_PATH, NULL, NULL);
}

static const wchar_t *find_insensitive(const wchar_t *haystack, const wchar_t *needle) {
    size_t needleLen = wcslen(needle);
    for (const wchar_t *cursor = haystack; *cursor; ++cursor) {
        if (_wcsnicmp(cursor, needle, needleLen) == 0) {
            return cursor;
        }
    }
    return NULL;
}

// The game-relative sub path of an enumeration we serve, or 0.
static int mapdir_pattern_split(const wchar_t *pattern, wchar_t *sub, wchar_t *spec,
                                int *directories) {
    if (!pattern || wcslen(pattern) >= MAX_PATH) {
        return 0;
    }
    wchar_t normalized[MAX_PATH];
    wp::copy_truncated(normalized, pattern, MAX_PATH);
    wp::normalize_separators(normalized);
    wchar_t *lastSlash = wcsrchr(normalized, L'\\');
    if (!lastSlash) {
        return 0;
    }
    *lastSlash = 0;
    if (wrg_layered_active()) {
        if (!wrg_layered_relative_path(normalized, sub)) {
            return 0;
        }
        const auto under = [](const wchar_t* path, const wchar_t* root) {
            const auto length = wcslen(root);
            return wcslen(path) >= length && _wcsnicmp(path, root, length) == 0
                && (path[length] == L'\0' || path[length] == L'\\');
        };
        if (under(sub, L"Maps\\WarGame\\PC")) {
            *directories = 0;
        } else if (under(sub, L"Data\\WarGame\\PC")) {
            *directories = 1;
        } else if ((under(sub, L"Data") || under(sub, L"Maps")) && wrg_layered_directory(normalized)) {
            *directories = 0;
        } else {
            return 0;
        }
        wp::copy_truncated(spec, lastSlash + 1, MAX_PATH);
        return 1;
    }
    // Absolute patterns carry "...\Maps\..."; a relative pattern (the game's
    // working directory IS the install dir) starts with "Maps\" outright.
    const wchar_t *marker = find_insensitive(normalized, L"\\Maps\\");
    if (marker) {
        marker += 1;
    } else if (_wcsnicmp(normalized, L"Maps\\", 5) == 0) {
        marker = normalized;
    }
    if (marker) {
        *directories = 0;
        wp::copy_truncated(sub, marker, MAX_PATH);
        wp::copy_truncated(spec, lastSlash + 1, MAX_PATH);
        return 1;
    }
    marker = find_insensitive(normalized, L"\\Data\\");
    if (marker) {
        marker += 1;
    } else if (_wcsnicmp(normalized, L"Data\\", 5) == 0) {
        marker = normalized;
    } else {
        return 0;
    }
    *directories = 1;
    wp::copy_truncated(sub, marker, MAX_PATH);
    wp::copy_truncated(spec, lastSlash + 1, MAX_PATH);
    return 1;
}

static const wchar_t *mapdir_parent_revision(const wchar_t *sub) {
    const wchar_t *lastSlash = wcsrchr(sub, L'\\');
    return lastSlash ? lastSlash + 1 : sub;
}

static std::wstring mapdir_game_path(const wchar_t* relative) {
    return std::wstring(g_gamedir) + L"\\" + relative;
}

static int mapdir_tier_directory(const wchar_t *sub, wchar_t *out) {
    if (wrg_layered_active()) {
        return wrg_layered_tier_directory(mapdir_game_path(sub).c_str(), out);
    }
    const wchar_t *lastSlash = wcsrchr(sub, L'\\');
    if (!lastSlash) {
        return 0;
    }
    const wchar_t *leaf = lastSlash + 1;
    wchar_t head[MAX_PATH];
    wp::copy_truncated(head, sub, MAX_PATH);
    head[lastSlash - sub] = 0;
    const wchar_t *parentSlash = wcsrchr(head, L'\\');
    const wchar_t *parent = parentSlash ? parentSlash + 1 : head;
    if (wrg_tier_dir_of(parent, leaf, out)) {
        return 1;
    }

    return wrg_tier_dir_by_id(leaf, out);
}

static void mapdir_add_name(MapFind* find, const wchar_t* name, const wchar_t* spec) {
    if (PathMatchSpecW(name, spec) && std::none_of(find->names.begin(), find->names.end(),
        [&](const auto& old) { return _wcsicmp(old.c_str(), name) == 0; })) {
        find->names.emplace_back(name);
    }
}

static void mapdir_collect_composed(MapFind* find, const wchar_t* sub, const wchar_t* spec, int includeExisting = 0) {
    const int count = wrg_layered_directory_entries(mapdir_game_path(sub).c_str(), nullptr, 0);
    if (count <= 0) {
        return;
    }
    std::unique_ptr<wchar_t[][MAX_PATH]> names(new wchar_t[count][MAX_PATH]);
    if (wrg_layered_directory_entries(mapdir_game_path(sub).c_str(), names.get(), count) != count) {
        throw std::logic_error("Layered directory inventory changed after startup");
    }
    for (int index = 0; index < count; ++index) {
        wchar_t gamePath[MAX_PATH];
        int written = _snwprintf(gamePath, MAX_PATH, L"%ls\\%ls\\%ls", g_gamedir, sub, names[index]);
        if (written >= 0 && written < MAX_PATH && (includeExisting || realGFAW(gamePath) == INVALID_FILE_ATTRIBUTES)) {
            mapdir_add_name(find, names[index], spec);
        }
    }
}

static void mapdir_collect_tier_packs(MapFind *find, const wchar_t *tierDir,
                                      const wchar_t *sub, const wchar_t *spec) {
    find->names.clear();
    wp::copy_truncated(find->sub, sub, MAX_PATH);
    wp::copy_truncated(find->dir, tierDir, MAX_PATH);
    mapdir_collect_composed(find, sub, spec, 1);
    const wchar_t* id = mapdir_parent_revision(sub);
    const bool layered = wrg_layered_active() != 0;
    if (layered) {
        const int count = wrg_layered_pack_names(id, nullptr, 0);
        std::vector<const wchar_t*> names(count);
        if (wrg_layered_pack_names(id, names.data(), count) != count) {
            throw std::logic_error("Layered tier inventory changed after startup");
        }
        for (const auto* name : names) {
            wchar_t virtualPath[MAX_PATH], resolved[MAX_PATH];
            const int length = _snwprintf(virtualPath, MAX_PATH, L"%ls\\%ls", sub, name);
            if (length >= 0 && length < MAX_PATH && wrg_layered_resolve(mapdir_game_path(virtualPath).c_str(), resolved)) {
                mapdir_add_name(find, name, spec);
            }
        }
    }
    const wchar_t* children[WRG_MAX_TIERS];
    const int childCount = wrg_tier_children_of(id, children, WRG_MAX_TIERS);
    for (int index = 0; index < childCount; ++index) {
        wchar_t virtualPath[MAX_PATH];
        const int length = _snwprintf(virtualPath, MAX_PATH, L"%ls\\%ls", sub, children[index]);
        if (!layered || (length >= 0 && length < MAX_PATH && wrg_layered_directory(mapdir_game_path(virtualPath).c_str()))) {
            mapdir_add_name(find, children[index], spec);
        }
    }
    if (layered) {
        return;
    }
    wchar_t searchPattern[MAX_PATH];
    const int written = _snwprintf(searchPattern, MAX_PATH, L"%ls\\*", tierDir);
    if (written < 0 || written >= MAX_PATH) {
        return;
    }
    WIN32_FIND_DATAW data;
    HANDLE handle = realFFFW(searchPattern, &data);
    if (handle == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        }
        wchar_t virtualPath[MAX_PATH], resolved[MAX_PATH];
        const int length = _snwprintf(virtualPath, MAX_PATH, L"%ls\\%ls", sub, data.cFileName);
        if (length >= 0 && length < MAX_PATH && wrg_tier_resolve_open(virtualPath, resolved)) {
            mapdir_add_name(find, data.cFileName, spec);
        }
    } while (realFNFW(handle, &data));
    realFC(handle);
}

static int mapdir_layered_tier(const wchar_t* sub, int directories) {
    wchar_t tierDir[MAX_PATH];
    return directories && wrg_layered_active() && mapdir_tier_directory(sub, tierDir);
}

static void mapdir_collect_tiers(MapFind *find, const wchar_t *sub, const wchar_t *spec) {
    find->names.clear();
    wp::copy_truncated(find->sub, sub, MAX_PATH);
    mapdir_collect_composed(find, sub, spec);
    const wchar_t *parent = mapdir_parent_revision(sub);
    const wchar_t *children[WRG_MAX_TIERS];
    int childCount = wrg_tier_children_of(parent, children, WRG_MAX_TIERS);

    if (childCount == 0 && _wcsicmp(parent, L"PC") == 0) {
        childCount = wrg_tier_all(children, WRG_MAX_TIERS);
    }
    for (int childIndex = 0; childIndex < childCount; ++childIndex) {
        if (!PathMatchSpecW(children[childIndex], spec)) {
            continue;
        }
        wchar_t gamePath[MAX_PATH];
        int written = _snwprintf(gamePath, MAX_PATH, L"%ls\\%ls\\%ls",
                                 g_gamedir, sub, children[childIndex]);
        if (written < 0 || written >= MAX_PATH) {
            continue;
        }
        if (realGFAW(gamePath) != INVALID_FILE_ATTRIBUTES) {
            continue;   // the game carries this revision; the real listing serves it
        }
        if (wrg_layered_active()) {
            wchar_t virtualPath[MAX_PATH];
            const int length = _snwprintf(virtualPath, MAX_PATH, L"%ls\\%ls", sub, children[childIndex]);
            if (length < 0 || length >= MAX_PATH || !wrg_layered_directory(mapdir_game_path(virtualPath).c_str())) {
                continue;
            }
        }
        mapdir_add_name(find, children[childIndex], spec);
    }
}

// Fill `find` with every mod-provided name under `sub` matching `spec`
// that the real game directory does not carry.
static void mapdir_collect(MapFind *find, const wchar_t *sub, const wchar_t *spec) {
    find->names.clear();
    wp::copy_truncated(find->sub, sub, MAX_PATH);
    mapdir_collect_composed(find, sub, spec);
    if (wrg_layered_active()) {
        return;
    }
    for (int modIndex = 0; modIndex < g_nmods; ++modIndex) {
        wchar_t modDir[MAX_PATH];
        _snwprintf(modDir, MAX_PATH, L"%ls\\%ls", g_modsroot, g_mods[modIndex]);
        wchar_t searchPattern[MAX_PATH];
        int written = _snwprintf(searchPattern, MAX_PATH, L"%ls\\%ls\\*", modDir, sub);
        if (written < 0 || written >= MAX_PATH) {
            continue;
        }
        WIN32_FIND_DATAW data;
        HANDLE handle = realFFFW(searchPattern, &data);
        if (handle == INVALID_HANDLE_VALUE) {
            continue;
        }
        do {
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                continue;
            }
            if (!PathMatchSpecW(data.cFileName, spec)) {
                continue;
            }
            wchar_t gamePath[MAX_PATH];
            written = _snwprintf(gamePath, MAX_PATH, L"%ls\\%ls\\%ls", g_gamedir, sub, data.cFileName);
            if (written < 0 || written >= MAX_PATH) {
                continue;
            }
            if (realGFAW(gamePath) != INVALID_FILE_ATTRIBUTES) {
                continue;   // the game carries it; the real listing serves it
            }
            mapdir_add_name(find, data.cFileName, spec);
            wp::copy_truncated(find->dir, modDir, MAX_PATH);
        } while (realFNFW(handle, &data));
        realFC(handle);
    }
}

// Produce the injected entry at `find->next` into `out`. 0 when drained.
static int mapdir_serve(MapFind *find, LPWIN32_FIND_DATAW out) {
    while (find->next < find->names.size()) {
        const wchar_t *name = find->names[find->next++].c_str();
        wchar_t fullPath[MAX_PATH];
        int written;
        int directory = 0;
        wchar_t virtualPath[MAX_PATH];
        written = _snwprintf(virtualPath, MAX_PATH, L"%ls\\%ls", find->sub, name);
        if (written < 0 || written >= MAX_PATH) {
            continue;
        }
        if (wrg_layered_resolve(mapdir_game_path(virtualPath).c_str(), fullPath)) {
            written = 0;
        } else if (wrg_layered_directory(mapdir_game_path(virtualPath).c_str())) {
            directory = 1;
            written = 0;
        } else if (wrg_layered_active()) {
            continue;
        } else if (find->directories == WRG_INJECT_TIER_DIR) {
            const wchar_t *parent = mapdir_parent_revision(find->sub);
            if (!wrg_tier_dir_of(parent, name, fullPath)
                && !(_wcsicmp(parent, L"PC") == 0 && wrg_tier_dir_by_id(name, fullPath))) {
                continue;
            }
            directory = 1;
            written = 0;
        } else if (find->directories == WRG_INJECT_TIER_PACK) {
            directory = wrg_tier_dir_of(mapdir_parent_revision(find->sub), name, fullPath);
            written = 0;
            if (!directory) {
                wchar_t virtualPath[MAX_PATH];
                written = _snwprintf(virtualPath, MAX_PATH, L"%ls\\%ls", find->sub, name);
                if (written < 0 || written >= MAX_PATH || !wrg_tier_resolve_open(virtualPath, fullPath)) {
                    continue;
                }
            }
        } else if (wrg_redirect_resolve(virtualPath, fullPath)) {
            written = 0;
        } else {
            written = _snwprintf(fullPath, MAX_PATH, L"%ls\\%ls\\%ls", find->dir, find->sub, name);
        }
        if (written < 0 || written >= MAX_PATH || (find->onlyDirectories && !directory)) {
            continue;
        }
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (directory && wrg_layered_active()) {
            attributes.dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY;
        } else if (!resolved_attributes(fullPath, &attributes)) {
            continue;
        }
        memset(out, 0, sizeof(*out));
        out->dwFileAttributes = attributes.dwFileAttributes;
        out->ftCreationTime = attributes.ftCreationTime;
        out->ftLastAccessTime = attributes.ftLastAccessTime;
        out->ftLastWriteTime = attributes.ftLastWriteTime;
        out->nFileSizeHigh = attributes.nFileSizeHigh;
        out->nFileSizeLow = attributes.nFileSizeLow;
        wp::copy_truncated(out->cFileName, name, MAX_PATH);
        wrg_log(L"MAPDIR-INJECT", name, NULL);
        return 1;
    }
    return 0;
}

static MapFind *mapfind_lookup(HANDLE handle) {
    const auto found = g_finds.find(handle);
    return found == g_finds.end() ? nullptr : found->second.get();
}

static HANDLE mapfind_wrap(HANDLE real, const wchar_t *sub, const wchar_t *spec, int ansi,
                           int directories, int onlyDirectories = 0) {
    try {
        auto find = std::make_unique<MapFind>();
        find->real = real;
        find->realDrained = (real == INVALID_HANDLE_VALUE);
        find->ansi = ansi;
        find->directories = directories;
        find->onlyDirectories = onlyDirectories;
        if (directories) {
            wchar_t tierDir[MAX_PATH];
            if (mapdir_tier_directory(sub, tierDir)) {
                find->directories = WRG_INJECT_TIER_PACK;
                mapdir_collect_tier_packs(find.get(), tierDir, sub, spec);
            } else {
                find->directories = WRG_INJECT_TIER_DIR;
                mapdir_collect_tiers(find.get(), sub, spec);
            }
        } else {
            mapdir_collect(find.get(), sub, spec);
        }
        if (find->names.empty() && (!wrg_layered_active() || real == INVALID_HANDLE_VALUE)) {
            if (directories) {
                wrg_log(L"TIER-SCAN-EMPTY", sub, spec);
            }
            if (real == INVALID_HANDLE_VALUE) {
                SetLastError(ERROR_FILE_NOT_FOUND);
            }
            return real;
        }
        wrg_log(directories ? L"TIER-SCAN" : L"MAPDIR-SCAN", sub, spec);
        wp::CritLock lock(g_lock);
        const HANDLE handle = reinterpret_cast<HANDLE>(find.get());
        g_finds.emplace(handle, std::move(find));
        return handle;
    } catch (...) {
        if (!wrg_layered_active()) {
            return real;
        }
        if (real != INVALID_HANDLE_VALUE) {
            realFC(real);
        }
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
}

static bool mapdir_find_attributes(MapFind* find, const wchar_t* name, WIN32_FILE_ATTRIBUTE_DATA* info) {
    wchar_t virtualPath[MAX_PATH], resolved[MAX_PATH];
    int written = _snwprintf(virtualPath, MAX_PATH, L"%ls\\%ls", find->sub, name);
    if (written < 0 || written >= MAX_PATH) {
        return false;
    }
    if (wrg_layered_resolve(mapdir_game_path(virtualPath).c_str(), resolved)) {
        return resolved_attributes(resolved, info);
    }
    if (wrg_layered_directory(mapdir_game_path(virtualPath).c_str())) {
        *info = {};
        info->dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY;
        return true;
    }
    return false;
}

static void mapdir_override_w(MapFind* find, WIN32_FIND_DATAW* data) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (mapdir_find_attributes(find, data->cFileName, &info)) {
        data->dwFileAttributes = info.dwFileAttributes;
        data->ftCreationTime = info.ftCreationTime;
        data->ftLastAccessTime = info.ftLastAccessTime;
        data->ftLastWriteTime = info.ftLastWriteTime;
        data->nFileSizeHigh = info.nFileSizeHigh;
        data->nFileSizeLow = info.nFileSizeLow;
    }
}

static void mapdir_override_a(MapFind* find, WIN32_FIND_DATAA* data) {
    wchar_t name[MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (MultiByteToWideChar(CP_ACP, 0, data->cFileName, -1, name, MAX_PATH)
        && mapdir_find_attributes(find, name, &info)) {
        data->dwFileAttributes = info.dwFileAttributes;
        data->ftCreationTime = info.ftCreationTime;
        data->ftLastAccessTime = info.ftLastAccessTime;
        data->ftLastWriteTime = info.ftLastWriteTime;
        data->nFileSizeHigh = info.nFileSizeHigh;
        data->nFileSizeLow = info.nFileSizeLow;
    }
}

static HANDLE WINAPI myFFFW(LPCWSTR pattern, LPWIN32_FIND_DATAW data) {
    wchar_t sub[MAX_PATH], spec[MAX_PATH];
    int directories = 0;
    if (!mapdir_pattern_split(pattern, sub, spec, &directories)) {
        return realFFFW(pattern, data);
    }
    HANDLE real = mapdir_layered_tier(sub, directories) ? INVALID_HANDLE_VALUE : realFFFW(pattern, data);
    HANDLE wrapped = mapfind_wrap(real, sub, spec, 0, directories);
    if (wrapped == real || wrapped == INVALID_HANDLE_VALUE) {
        return wrapped;
    }
    MapFind *find = (MapFind*)wrapped;
    if (find->realDrained && !mapdir_serve(find, data)) {
        // real empty and nothing injectable after all: unwind
        wp::CritLock lock(g_lock);
        g_finds.erase(wrapped);
        SetLastError(ERROR_FILE_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
    if (!find->realDrained) {
        mapdir_override_w(find, data);
    }
    return wrapped;   // real's first entry already in `data` when not drained
}

static HANDLE WINAPI myFFFEW(LPCWSTR pattern, FINDEX_INFO_LEVELS level, LPVOID data,
                             FINDEX_SEARCH_OPS op, LPVOID filter, DWORD flags) {
    wchar_t sub[MAX_PATH], spec[MAX_PATH];
    int directories = 0;
    if (!mapdir_pattern_split(pattern, sub, spec, &directories) || level == FindExInfoMaxInfoLevel) {
        return realFFFEW(pattern, level, data, op, filter, flags);
    }
    HANDLE real = mapdir_layered_tier(sub, directories) ? INVALID_HANDLE_VALUE
        : realFFFEW(pattern, level, data, op, filter, flags);
    HANDLE wrapped = mapfind_wrap(real, sub, spec, 0, directories, op == FindExSearchLimitToDirectories);
    if (wrapped == real || wrapped == INVALID_HANDLE_VALUE) {
        return wrapped;
    }
    MapFind *find = (MapFind*)wrapped;
    if (find->realDrained && !mapdir_serve(find, (LPWIN32_FIND_DATAW)data)) {
        wp::CritLock lock(g_lock);
        g_finds.erase(wrapped);
        SetLastError(ERROR_FILE_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
    if (!find->realDrained) {
        mapdir_override_w(find, static_cast<WIN32_FIND_DATAW*>(data));
    }
    return wrapped;
}

static BOOL WINAPI myFNFW(HANDLE handle, LPWIN32_FIND_DATAW data) {
    wp::CritLock lock(g_lock);
    MapFind *find = mapfind_lookup(handle);
    if (!find) {
        return realFNFW(handle, data);
    }
    if (!find->realDrained) {
        if (realFNFW(find->real, data)) {
            mapdir_override_w(find, data);
            return TRUE;
        }
        find->realDrained = 1;
    }
    if (mapdir_serve(find, data)) {
        return TRUE;
    }
    SetLastError(ERROR_NO_MORE_FILES);
    return FALSE;
}

static HANDLE WINAPI myFFFA(LPCSTR pattern, LPWIN32_FIND_DATAA data) {
    wchar_t widePattern[MAX_PATH];
    if (!pattern || !MultiByteToWideChar(CP_ACP, 0, pattern, -1, widePattern, MAX_PATH)) {
        return realFFFA(pattern, data);
    }
    wchar_t sub[MAX_PATH], spec[MAX_PATH];
    int directories = 0;
    if (!mapdir_pattern_split(widePattern, sub, spec, &directories)) {
        return realFFFA(pattern, data);
    }
    HANDLE real = mapdir_layered_tier(sub, directories) ? INVALID_HANDLE_VALUE : realFFFA(pattern, data);
    HANDLE wrapped = mapfind_wrap(real, sub, spec, WRG_FIND_ANSI, directories);
    if (wrapped == real || wrapped == INVALID_HANDLE_VALUE) {
        return wrapped;
    }
    MapFind *find = (MapFind*)wrapped;
    if (find->realDrained) {
        WIN32_FIND_DATAW wide;
        if (!mapdir_serve(find, &wide)) {
            wp::CritLock lock(g_lock);
            g_finds.erase(wrapped);
            SetLastError(ERROR_FILE_NOT_FOUND);
            return INVALID_HANDLE_VALUE;
        }
        find_data_narrow(&wide, data);
    }
    if (!find->realDrained) {
        mapdir_override_a(find, data);
    }
    return wrapped;
}

static HANDLE WINAPI myFFFEA(LPCSTR pattern, FINDEX_INFO_LEVELS level, LPVOID data,
                             FINDEX_SEARCH_OPS op, LPVOID filter, DWORD flags) {
    wchar_t widePattern[MAX_PATH];
    if (!pattern || !MultiByteToWideChar(CP_ACP, 0, pattern, -1, widePattern, MAX_PATH)) {
        return realFFFEA(pattern, level, data, op, filter, flags);
    }
    wchar_t sub[MAX_PATH], spec[MAX_PATH];
    int directories = 0;
    if (!mapdir_pattern_split(widePattern, sub, spec, &directories) || level == FindExInfoMaxInfoLevel) {
        return realFFFEA(pattern, level, data, op, filter, flags);
    }
    HANDLE real = mapdir_layered_tier(sub, directories) ? INVALID_HANDLE_VALUE
        : realFFFEA(pattern, level, data, op, filter, flags);
    HANDLE wrapped = mapfind_wrap(real, sub, spec, WRG_FIND_ANSI, directories, op == FindExSearchLimitToDirectories);
    if (wrapped == real || wrapped == INVALID_HANDLE_VALUE) {
        return wrapped;
    }
    MapFind *find = (MapFind*)wrapped;
    if (find->realDrained) {
        WIN32_FIND_DATAW wide;
        if (!mapdir_serve(find, &wide)) {
            wp::CritLock lock(g_lock);
            g_finds.erase(wrapped);
            SetLastError(ERROR_FILE_NOT_FOUND);
            return INVALID_HANDLE_VALUE;
        }
        find_data_narrow(&wide, (LPWIN32_FIND_DATAA)data);
    }
    if (!find->realDrained) {
        mapdir_override_a(find, static_cast<WIN32_FIND_DATAA*>(data));
    }
    return wrapped;
}

static BOOL WINAPI myFNFA(HANDLE handle, LPWIN32_FIND_DATAA data) {
    wp::CritLock lock(g_lock);
    MapFind *find = mapfind_lookup(handle);
    if (!find) {
        return realFNFA(handle, data);
    }
    if (!find->realDrained) {
        if (realFNFA(find->real, data)) {
            mapdir_override_a(find, data);
            return TRUE;
        }
        find->realDrained = 1;
    }
    WIN32_FIND_DATAW wide;
    if (mapdir_serve(find, &wide)) {
        find_data_narrow(&wide, data);
        return TRUE;
    }
    SetLastError(ERROR_NO_MORE_FILES);
    return FALSE;
}

static BOOL WINAPI myFC(HANDLE handle) {
    wp::CritLock lock(g_lock);
    const auto found = g_finds.find(handle);
    if (found == g_finds.end()) {
        return realFC(handle);
    }
    auto find = std::move(found->second);
    g_finds.erase(found);
    return find->real == INVALID_HANDLE_VALUE ? TRUE : realFC(find->real);
}

static int mapdir_layered_attributes(const wchar_t* name, WIN32_FILE_ATTRIBUTE_DATA* info) {
    if (!wrg_layered_active() || !name || !info || wcslen(name) >= MAX_PATH) {
        return -1;
    }
    wchar_t resolved[MAX_PATH];
    if (wrg_tier_resolve_open(name, resolved)) {
        return resolved_attributes(resolved, info) ? 1 : 0;
    }
    if (wrg_layered_directory(name)) {
        memset(info, 0, sizeof(*info));
        info->dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY;
        return 1;
    }
    return -1;
}

static DWORD WINAPI myGFAW(LPCWSTR name) {
    WIN32_FILE_ATTRIBUTE_DATA composed{};
    int served = mapdir_layered_attributes(name, &composed);
    if (served >= 0) {
        return served ? composed.dwFileAttributes : INVALID_FILE_ATTRIBUTES;
    }
    DWORD attributes = realGFAW(name);
    if (attributes == INVALID_FILE_ATTRIBUTES && wrg_path_wants(name)) {
        wchar_t resolved[MAX_PATH];
        if (wrg_redirect_resolve(name, resolved)) {
            DWORD viaMod = realGFAW(resolved);
            if (viaMod != INVALID_FILE_ATTRIBUTES) {
                wrg_log(L"ATTR-SERVE", name, resolved);
            }
            return viaMod;
        }
        wrg_log_miss(name);
    }
    return attributes;
}

static DWORD WINAPI myGFAA(LPCSTR name) {
    wchar_t converted[MAX_PATH];
    if (name && MultiByteToWideChar(CP_ACP, 0, name, -1, converted, MAX_PATH)) {
        WIN32_FILE_ATTRIBUTE_DATA composed{};
        int served = mapdir_layered_attributes(converted, &composed);
        if (served >= 0) {
            return served ? composed.dwFileAttributes : INVALID_FILE_ATTRIBUTES;
        }
    }
    DWORD attributes = realGFAA(name);
    if (attributes == INVALID_FILE_ATTRIBUTES && name) {
        wchar_t wideName[MAX_PATH];
        if (MultiByteToWideChar(CP_ACP, 0, name, -1, wideName, MAX_PATH) && wrg_path_wants(wideName)) {
            wchar_t resolved[MAX_PATH];
            if (wrg_redirect_resolve(wideName, resolved)) {
                return realGFAW(resolved);
            }
        }
    }
    return attributes;
}

static BOOL WINAPI myGFAEA(LPCSTR name, GET_FILEEX_INFO_LEVELS level, LPVOID info) {
    wchar_t converted[MAX_PATH];
    if (level == GetFileExInfoStandard && name
        && MultiByteToWideChar(CP_ACP, 0, name, -1, converted, MAX_PATH)) {
        int served = mapdir_layered_attributes(converted, static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(info));
        if (served >= 0) {
            return served ? TRUE : FALSE;
        }
    }
    BOOL ok = realGFAEA(name, level, info);
    if (!ok && name) {
        wchar_t wideName[MAX_PATH];
        if (MultiByteToWideChar(CP_ACP, 0, name, -1, wideName, MAX_PATH) && wrg_path_wants(wideName)) {
            wchar_t resolved[MAX_PATH];
            if (wrg_redirect_resolve(wideName, resolved)) {
                return realGFAEW(resolved, level, info);
            }
        }
    }
    return ok;
}

static BOOL WINAPI myGFAEW(LPCWSTR name, GET_FILEEX_INFO_LEVELS level, LPVOID info) {
    if (level == GetFileExInfoStandard) {
        int served = mapdir_layered_attributes(name, static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(info));
        if (served >= 0) {
            return served ? TRUE : FALSE;
        }
    }
    BOOL ok = realGFAEW(name, level, info);
    if (!ok && wrg_path_wants(name)) {
        wchar_t resolved[MAX_PATH];
        if (wrg_redirect_resolve(name, resolved)) {
            return realGFAEW(resolved, level, info);
        }
    }
    return ok;
}

void wrg_install_mapdir_hooks(void) {
    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    realGFAW  = (GetFileAttributesW_t)  GetProcAddress(kernel32, "GetFileAttributesW");
    realGFAA  = (GetFileAttributesA_t)  GetProcAddress(kernel32, "GetFileAttributesA");
    realGFAEW = (GetFileAttributesExW_t)GetProcAddress(kernel32, "GetFileAttributesExW");
    realGFAEA = (GetFileAttributesExA_t)GetProcAddress(kernel32, "GetFileAttributesExA");
    realFFFW  = (FindFirstFileW_t)      GetProcAddress(kernel32, "FindFirstFileW");
    realFFFA  = (FindFirstFileA_t)      GetProcAddress(kernel32, "FindFirstFileA");
    realFFFEW = (FindFirstFileExW_t)    GetProcAddress(kernel32, "FindFirstFileExW");
    realFFFEA = (FindFirstFileExA_t)    GetProcAddress(kernel32, "FindFirstFileExA");
    realFNFW  = (FindNextFileW_t)       GetProcAddress(kernel32, "FindNextFileW");
    realFNFA  = (FindNextFileA_t)       GetProcAddress(kernel32, "FindNextFileA");
    realFC    = (FindClose_t)           GetProcAddress(kernel32, "FindClose");
    int foundW = wrg_hook_all("FindFirstFileW",  (void*)myFFFW);
    int foundA = wrg_hook_all("FindFirstFileA",  (void*)myFFFA);
    wrg_hook_all("GetFileAttributesW",   (void*)myGFAW);
    wrg_hook_all("GetFileAttributesA",   (void*)myGFAA);
    wrg_hook_all("GetFileAttributesExW", (void*)myGFAEW);
    wrg_hook_all("GetFileAttributesExA", (void*)myGFAEA);
    wrg_hook_all("FindFirstFileExW",     (void*)myFFFEW);
    wrg_hook_all("FindFirstFileExA",     (void*)myFFFEA);
    wrg_hook_all("FindNextFileW",        (void*)myFNFW);
    wrg_hook_all("FindNextFileA",        (void*)myFNFA);
    wrg_hook_all("FindClose",            (void*)myFC);
    wchar_t info[64];
    _snwprintf(info, 64, L"FFF W=%d A=%d", foundW, foundA);
    wrg_log(L"MAPDIR-HOOKS", info, NULL);
}
