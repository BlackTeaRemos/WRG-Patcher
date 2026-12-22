#include "internal.h"
#include "wp_util.h"
#include "append/AppendTierPackPath.h"
#include "ndf/runtime/Runtime.h"
#include <limits>

typedef struct {
    wchar_t modName[128];  // the mod that owns this tier
    wchar_t parent[32];    // revision this tier layers over
    wchar_t id[32];        // this tier's revision directory name
    wchar_t dir[MAX_PATH]; // mods\<mod>\<id>
} Tier;

static Tier g_tier[WRG_MAX_TIERS];
static int g_ntier = 0;

void wrg_ndf_prepare(void) noexcept(false) {
    wrg::ndf::Runtime::Instance().Prepare(g_gamedir, g_modsroot, g_mods, g_nmods);
}

int wrg_layered_active(void) {
    return wrg::ndf::Runtime::Instance().Active();
}

static int tier_dir_of_mod(const wchar_t *modDir, wchar_t *out) {
    wchar_t pattern[MAX_PATH];
    int written = _snwprintf(pattern, MAX_PATH, L"%ls\\*", modDir);
    if (written < 0 || written >= MAX_PATH) {
        return 0;
    }
    WIN32_FIND_DATAW data;
    HANDLE handle = FindFirstFileW(pattern, &data);
    if (handle == INVALID_HANDLE_VALUE) {
        return 0;
    }
    int found = 0;
    do {
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            continue;
        }
        if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) {
            continue;
        }
        if (data.cFileName[0] == L'.') {
            continue; // .cache and friends are not pack directories
        }
        wchar_t candidate[MAX_PATH];
        written = _snwprintf(candidate, MAX_PATH, L"%ls\\%ls\\NDF_Win.dat", modDir, data.cFileName);
        if (written < 0 || written >= MAX_PATH) {
            continue;
        }
        if (GetFileAttributesW(candidate) == INVALID_FILE_ATTRIBUTES) {
            continue; // no pack roster here: not the tier directory
        }
        written = _snwprintf(out, MAX_PATH, L"%ls\\%ls", modDir, data.cFileName);
        if (written < 0 || written >= MAX_PATH) {
            continue;
        }
        found = 1;
        break;
    } while (FindNextFileW(handle, &data));
    FindClose(handle);
    return found;
}

unsigned int wrg_mods_pin_revision(void) {
    static const wchar_t *MANIFEST_NAMES[] = {L"mod.json", L"wrd_mod.json"};
    for (int modIndex = 0; modIndex < g_nmods; ++modIndex) {
        for (int nameIndex = 0; nameIndex < 2; ++nameIndex) {
            wchar_t manifestPath[MAX_PATH];
            int written = _snwprintf(manifestPath, MAX_PATH, L"%ls\\%ls\\%ls", g_modsroot, g_mods[modIndex],
                                     MANIFEST_NAMES[nameIndex]);
            if (written < 0 || written >= MAX_PATH) {
                continue;
            }
            char *text = wp::read_file_text(manifestPath);
            if (!text) {
                continue;
            }
            unsigned int pinned = 0;
            const char *found = strstr(text, "\"pin_revision\"");
            if (found) {
                const char *cursor = found + strlen("\"pin_revision\"");
                while (*cursor == ' ' || *cursor == ':' || *cursor == '\t' || *cursor == '"') {
                    cursor++;
                }
                while (*cursor >= '0' && *cursor <= '9') {
                    pinned = pinned * 10 + (unsigned int)(*cursor - '0');
                    cursor++;
                }
            }
            free(text);
            if (pinned != 0) {
                wrg_log(L"REVISION-PIN-MOD", g_mods[modIndex], NULL);
                return pinned;
            }
        }
    }
    return 0;
}

#include "append/TierResolution.h"

int wrg_tier_count(void) {
    wp::CritLock lock(g_lock);
    return g_ntier;
}

int wrg_tier_children_of(const wchar_t *parent, const wchar_t **out, int capacity) {
    if (!parent || !out || capacity <= 0) {
        return 0;
    }
    int found = 0;
    wp::CritLock lock(g_lock);
    for (int index = 0; index < g_ntier && found < capacity; ++index) {
        if (_wcsicmp(g_tier[index].parent, parent) == 0) {
            out[found++] = g_tier[index].id;
        }
    }
    return found;
}

int wrg_tier_all(const wchar_t **out, int capacity) {
    if (!out || capacity <= 0) {
        return 0;
    }
    int found = 0;
    wp::CritLock lock(g_lock);
    for (int index = 0; index < g_ntier && found < capacity; ++index) {
        out[found++] = g_tier[index].id;
    }
    return found;
}

int wrg_tier_dir_by_id(const wchar_t *id, wchar_t *out) {
    if (!id || !out) {
        return 0;
    }
    wp::CritLock lock(g_lock);
    for (int index = 0; index < g_ntier; ++index) {
        if (_wcsicmp(g_tier[index].id, id) == 0) {
            wp::copy_truncated(out, g_tier[index].dir, MAX_PATH);
            return 1;
        }
    }
    return 0;
}

static int tier_path_parts(const wchar_t *name, wchar_t *id, wchar_t *leaf, wchar_t (*appendParent)[32] = nullptr) {
    if (!name || wcslen(name) >= MAX_PATH) {
        return 0;
    }
    wchar_t normalized[MAX_PATH];
    wp::copy_truncated(normalized, name, MAX_PATH);
    wp::normalize_separators(normalized);
    if (wrg::ndf::Runtime::Instance().Active() && !wrg::ndf::Runtime::Instance().DataPath(name)) {
        return 0;
    }
    wchar_t *leafSlash = wcsrchr(normalized, L'\\');
    if (!leafSlash || !leafSlash[1]) {
        return 0;
    }
    wp::copy_truncated(leaf, leafSlash + 1, MAX_PATH);
    *leafSlash = 0;
    wchar_t *idSlash = wcsrchr(normalized, L'\\');
    const wchar_t *value = idSlash ? idSlash + 1 : normalized;
    if (wcslen(value) >= 32) {
        return 0;
    }
    wp::copy_truncated(id, value, 32);
    if (appendParent) {
        if (!idSlash) {
            return 0;
        }
        *idSlash = 0;
        if (!AppendTierPackPath::ReadParent(normalized, leaf, *appendParent)) {
            return 0;
        }
    }
    return 1;
}

static int layered_tier_index(const std::wstring &directory, bool *linked = nullptr) {
    constexpr wchar_t root[] = L"Data\\WarGame\\PC\\";
    if (_wcsnicmp(directory.c_str(), root, _countof(root) - 1) != 0) {
        return -1;
    }
    const auto tail = directory.substr(_countof(root) - 1);
    for (int index = 0; index < g_ntier; ++index) {
        if (_wcsicmp(tail.c_str(), g_tier[index].id) == 0) {
            if (linked) {
                *linked = false;
            }
            return index;
        }
        const auto nested = std::wstring(g_tier[index].parent) + L"\\" + g_tier[index].id;
        if (_wcsicmp(tail.c_str(), nested.c_str()) == 0) {
            if (linked) {
                *linked = true;
            }
            return index;
        }
    }
    return -1;
}

int wrg_layered_resolve(const wchar_t *name, wchar_t *out) {
    auto &runtime = wrg::ndf::Runtime::Instance();
    if (!runtime.Active() || !out) {
        return 0;
    }
    if (runtime.ResolveTarget(name, out)) {
        return 1;
    }
    std::wstring relative;
    if (!runtime.RelativePath(name, relative)) {
        return 0;
    }
    const auto slash = relative.find_last_of(L'\\');
    if (slash == std::wstring::npos) {
        return 0;
    }
    const auto leaf = relative.substr(slash + 1);
    const auto directory = relative.substr(0, slash);
    wp::CritLock lock(g_lock);
    bool linked = false;
    const int index = layered_tier_index(directory, &linked);
    if (index < 0) {
        return 0;
    }
    const bool main = _wcsicmp(leaf.c_str(), L"NDF_Win.dat") == 0;
    if (main == linked) {
        return 0;
    }
    return runtime.Resolve(g_tier[index].dir, leaf.c_str(), index == g_ntier - 1, out);
}

int wrg_virtual_file_attributes(const wchar_t *path, WIN32_FILE_ATTRIBUTE_DATA *info) {
    if (!info) {
        return 0;
    }
    auto source = wrg::ndf::Runtime::Instance().VirtualSource(path);
    if (!source) {
        return 0;
    }
    *info = {};
    info->dwFileAttributes = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE;
    info->nFileSizeLow = source->Length();
    return 1;
}

int wrg_layered_relative_path(const wchar_t *name, wchar_t *out) {
    auto &runtime = wrg::ndf::Runtime::Instance();
    std::wstring relative;
    if (!runtime.Active() || !out || !runtime.RelativePath(name, relative)) {
        return 0;
    }
    wp::copy_truncated(out, relative.c_str(), MAX_PATH);
    return 1;
}

int wrg_layered_data_path(const wchar_t *name) {
    return wrg::ndf::Runtime::Instance().Active() && wrg::ndf::Runtime::Instance().DataPath(name);
}

int wrg_layered_tier_directory(const wchar_t *name, wchar_t *out) {
    auto &runtime = wrg::ndf::Runtime::Instance();
    std::wstring relative;
    if (!runtime.Active() || !runtime.RelativePath(name, relative)) {
        return 0;
    }
    wp::CritLock lock(g_lock);
    const int index = layered_tier_index(relative);
    if (index < 0) {
        return 0;
    }
    if (out) {
        wp::copy_truncated(out, g_tier[index].dir, MAX_PATH);
    }
    return 1;
}

int wrg_layered_directory(const wchar_t *name) {
    return wrg_layered_tier_directory(name, nullptr) || wrg::ndf::Runtime::Instance().Directory(name);
}

int wrg_layered_directory_entries(const wchar_t *name, wchar_t (*names)[MAX_PATH], int capacity) {
    return wrg::ndf::Runtime::Instance().Entries(name, names, capacity);
}

int wrg_layered_pack_names(const wchar_t *id, const wchar_t **out, int capacity) {
    if (!wrg::ndf::Runtime::Instance().Active() || !id) {
        return 0;
    }
    wp::CritLock lock(g_lock);
    for (int index = 0; index < g_ntier; ++index) {
        if (_wcsicmp(g_tier[index].id, id) == 0) {
            return wrg::ndf::Runtime::Instance().Names(g_tier[index].dir, index == g_ntier - 1, out, capacity);
        }
    }
    return 0;
}

int wrg_tier_resolve_open(const wchar_t *name, wchar_t *out) {
    if (!out) {
        return 0;
    }
    if (wrg_layered_active()) {
        return wrg_layered_resolve(name, out);
    }
    wchar_t id[32], leaf[MAX_PATH], appendParent[32]{};
    if (!tier_path_parts(name, id, leaf, &appendParent)) {
        return 0;
    }
    wchar_t tierDir[MAX_PATH];
    const bool foundTier =
        appendParent[0] ? wrg_tier_dir_of(appendParent, id, tierDir) : wrg_tier_dir_by_id(id, tierDir);
    if (!foundTier) {
        return 0;
    }
    int written = _snwprintf(out, MAX_PATH, L"%ls\\%ls", tierDir, leaf);
    if (written < 0 || written >= MAX_PATH) {
        return 0;
    }
    using Attributes = DWORD(WINAPI *)(LPCWSTR);
    auto attributes =
        reinterpret_cast<Attributes>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetFileAttributesW"));
    DWORD value = attributes(out);
    return value != INVALID_FILE_ATTRIBUTES && !(value & FILE_ATTRIBUTE_DIRECTORY);
}

int wrg_tier_dir_of(const wchar_t *parent, const wchar_t *id, wchar_t *out) {
    if (!parent || !id || !out) {
        return 0;
    }
    wp::CritLock lock(g_lock);
    for (int index = 0; index < g_ntier; ++index) {
        if (_wcsicmp(g_tier[index].parent, parent) == 0 && _wcsicmp(g_tier[index].id, id) == 0) {
            wp::copy_truncated(out, g_tier[index].dir, MAX_PATH);
            return 1;
        }
    }
    return 0;
}
