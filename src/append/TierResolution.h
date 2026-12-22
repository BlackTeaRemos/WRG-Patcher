#pragma once

void wrg_tier_resolve_all(unsigned int baseRevision) noexcept(false) {
    wp::CritLock lock(g_lock);
    g_ntier = 0;
    const auto &runtime = wrg::ndf::Runtime::Instance();
    const bool layered = runtime.Active();
    if (runtime.StockRevision()) {
        if (!baseRevision || runtime.BaselineIndex() >= 0 || runtime.BaselineRevision() != baseRevision) {
            throw std::runtime_error("Stock-compatible layers require the exact pristine baseline");
        }
        wrg_log(L"TIER-STOCK", g_modsroot, L"simulation-equivalent layers use admitted stock archive routes");
        return;
    }

    std::vector<std::pair<int, std::wstring>> chain;
    const auto append = [&](int index) {
        const auto &directories = runtime.TierDirectories(index);
        if (!directories.empty()) {
            for (const auto &path : directories) {
                chain.emplace_back(index, path);
            }
            return;
        }
        if (layered) {
            if (!runtime.BaselineDirectory().empty()) {
                chain.emplace_back(index, runtime.BaselineDirectory());
            }
            return;
        }
        const auto mod = std::wstring(g_modsroot) + L"\\" + g_mods[index];
        wchar_t directory[MAX_PATH];
        if (tier_dir_of_mod(mod.c_str(), directory)) {
            chain.emplace_back(index, directory);
        } else {
            wrg_log(L"TIER-NO-PACKS", g_mods[index], nullptr);
        }
    };
    const auto baseline = runtime.BaselineIndex();
    if (baseline >= 0 && runtime.Mode(baseline) == wrg::mods::Delivery::Append) {
        append(baseline);
    }
    if (layered) {
        if (!baseRevision || runtime.LayerCount() <= 0 ||
            chain.size() != static_cast<std::size_t>(runtime.BaselineTierCount()) ||
            runtime.BaselineRevision() != baseRevision + static_cast<unsigned int>(chain.size())) {
            throw std::runtime_error("Invalid append baseline revision chain");
        }
        for (const int index : runtime.LayerIndices()) {
            append(index);
        }
        if (runtime.CompositionTier()) {
            const int index = runtime.LayerIndices().back();
            chain.emplace_back(index, runtime.TierDirectories(index).back());
        }
        if (chain.size() != static_cast<std::size_t>(runtime.TierCount())) {
            throw std::runtime_error("Incomplete layered revision chain");
        }
    }
    if ((!baseRevision && chain.size() > 1) || chain.size() > WRG_MAX_TIERS ||
        chain.size() > (std::numeric_limits<unsigned int>::max)() - baseRevision) {
        throw std::runtime_error("Native revision chain exceeds the available range");
    }
    unsigned int parent = baseRevision;
    for (const auto &[index, path] : chain) {
        if (path.empty() || path.size() >= MAX_PATH) {
            throw std::runtime_error("Native tier path exceeds the native path limit");
        }
        wrg_log(L"TIER-OWNER", g_mods[index], nullptr);
        auto &tier = g_tier[g_ntier];
        wp::copy_truncated(tier.dir, path.c_str(), MAX_PATH);
        wp::copy_truncated(tier.modName, g_mods[index], 128);
        _snwprintf(tier.parent, 32, L"%u", parent);
        _snwprintf(tier.id, 32, L"%u", parent + 1);
        if (layered || chain.size() > 1) {
            runtime.RejectTierCollision(tier.parent, tier.id);
            const auto root = std::wstring(g_gamedir) + L"\\Data\\WarGame\\PC\\";
            const auto flat = root + tier.id;
            const auto linked = root + tier.parent + L"\\" + tier.id;
            if (GetFileAttributesW(flat.c_str()) != INVALID_FILE_ATTRIBUTES ||
                GetFileAttributesW(linked.c_str()) != INVALID_FILE_ATTRIBUTES) {
                throw std::runtime_error("Synthetic revision collides with stock content");
            }
        }
        ++g_ntier;
        ++parent;
        wchar_t detail[128];
        _snwprintf(detail, 128, L"%ls over %ls -> %ls", g_mods[index], tier.parent, tier.id);
        wrg_log(L"TIER-ADD", tier.dir, detail);
    }
}
