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
    int modIndex;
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

void wrg_tier_resolve_all(unsigned int baseRevision) noexcept(false) {
    wp::CritLock lock(g_lock);
    g_ntier = 0;
    unsigned int parent = baseRevision;
    auto &runtime = wrg::ndf::Runtime::Instance();
    const bool layered = runtime.Active();
    if (runtime.StockRevision()) {
        if (!baseRevision || runtime.BaselineIndex() >= 0 || runtime.BaselineRevision() != baseRevision) {
            throw std::runtime_error("Stock-compatible layers require the exact pristine baseline");
        }
        wrg_log(L"TIER-STOCK", g_modsroot, L"simulation-equivalent layers use admitted stock archive routes");
        return;
    }
    const bool appendTier = layered && runtime.BaselineIndex() >= 0 &&
                            runtime.Mode(runtime.BaselineIndex()) == wrg::mods::Delivery::Append &&
                            *runtime.TierDirectory(runtime.BaselineIndex());
    const int tierCount = layered ? runtime.TierCount() : g_nmods;
    if (layered && (!baseRevision || runtime.LayerCount() <= 0 || tierCount > WRG_MAX_TIERS ||
                    tierCount != runtime.LayerCount() + (appendTier ? 1 : 0))) {
        throw std::runtime_error("Invalid layered tier count or base revision");
    }
    if (layered && baseRevision > (std::numeric_limits<unsigned int>::max)() - static_cast<unsigned int>(tierCount)) {
        throw std::runtime_error("Layered mod revision range overflows");
    }
    if (layered && runtime.BaselineRevision() != baseRevision + (appendTier ? 1u : 0u)) {
        throw std::runtime_error("Effective baseline revision differs from its admitted tier chain");
    }
    for (int position = 0; position < tierCount && g_ntier < WRG_MAX_TIERS; ++position) {
        int modIndex = position;
        if (layered) {
            modIndex = appendTier && position == 0
                           ? runtime.BaselineIndex()
                           : runtime.LayerIndices().at(static_cast<std::size_t>(position - (appendTier ? 1 : 0)));
        }
        wchar_t modDir[MAX_PATH];
        int written = _snwprintf(modDir, MAX_PATH, L"%ls\\%ls", g_modsroot, g_mods[modIndex]);
        if (written < 0 || written >= MAX_PATH) {
            if (layered) {
                throw std::runtime_error("Layered tier directory exceeds the native path limit");
            }
            continue;
        }
        if (!layered && runtime.Mode(modIndex) != wrg::mods::Delivery::Append) {
            continue; // ships in place; not every mod owns a revision
        }
        wrg_log(L"TIER-OWNER", g_mods[modIndex], NULL);
        Tier *tier = &g_tier[g_ntier];
        if (layered) {
            const auto *path = runtime.TierDirectory(modIndex);
            if (!path || !*path || wcslen(path) >= MAX_PATH) {
                throw std::runtime_error("Layered native tier path exceeds the native path limit");
            }
            wp::copy_truncated(tier->dir, path, MAX_PATH);
        } else if (!tier_dir_of_mod(modDir, tier->dir)) {
            wrg_log(L"TIER-NO-PACKS", g_mods[modIndex], NULL);
            continue;
        }
        tier->modIndex = modIndex;
        wp::copy_truncated(tier->modName, g_mods[modIndex], 128);
        _snwprintf(tier->parent, 32, L"%u", parent);
        _snwprintf(tier->id, 32, L"%u", parent + 1);
        if (layered) {
            wrg::ndf::Runtime::Instance().RejectTierCollision(tier->parent, tier->id);
            const std::wstring root = std::wstring(g_gamedir) + L"\\Data\\WarGame\\PC\\";
            const std::wstring flat = root + tier->id;
            const std::wstring linked = root + tier->parent + L"\\" + tier->id;
            if (GetFileAttributesW(flat.c_str()) != INVALID_FILE_ATTRIBUTES ||
                GetFileAttributesW(linked.c_str()) != INVALID_FILE_ATTRIBUTES) {
                throw std::runtime_error("Synthetic layered revision collides with stock game content");
            }
        }
        g_ntier++;
        wchar_t detail[128];
        _snwprintf(detail, 128, L"%ls over %ls -> %ls", g_mods[modIndex], tier->parent, tier->id);
        wrg_log(L"TIER-ADD", tier->dir, detail);
        parent = parent + 1;
    }
    if (layered && (g_ntier != tierCount ||
                    parent != runtime.BaselineRevision() + static_cast<unsigned int>(runtime.LayerCount()))) {
        throw std::runtime_error("Not all admitted baseline and layer tiers received their revisions");
    }
}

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
    return runtime.Resolve(g_tier[index].modIndex, leaf.c_str(), index == g_ntier - 1, out);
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
            return wrg::ndf::Runtime::Instance().Names(g_tier[index].modIndex, index == g_ntier - 1, out, capacity);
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
