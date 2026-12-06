#pragma once

#include "../../../mods/manifest/MetadataFile.h"
#include <algorithm>

namespace wrg::ndf {

class LayerPath final {
public:
    static std::string Lower(std::string text) {
        for (auto& value : text) {
            if (value >= 'A' && value <= 'Z') {
                value = static_cast<char>(value + 'a' - 'A');
            }
        }
        return text;
    }

    static std::string Relative(std::string text) {
        std::replace(text.begin(), text.end(), '\\', '/');
        if (text.empty() || text.size() > 4096) {
            throw std::runtime_error("Invalid layered package path length");
        }
        std::size_t start = 0;
        do {
            auto stop = text.find('/', start);
            auto part = std::string_view(text).substr(start, stop - start);
            if (part.empty() || part == "." || part == ".." || part.ends_with('.') || part.ends_with(' ')
                || std::any_of(part.begin(), part.end(), [](unsigned char character) {
                    return character < 32 || std::string_view(":*?\"<>|").find(character) != std::string_view::npos;
                })) {
                throw std::runtime_error("Invalid layered package path component");
            }
            if (stop == std::string::npos) {
                break;
            }
            start = stop + 1;
        } while (true);
        return text;
    }

    static std::string Member(std::string text) {
        text = Relative(std::move(text));
        std::replace(text.begin(), text.end(), '/', '\\');
        return text;
    }

    static std::string Family(std::string text) {
        auto family = Lower(Relative(std::move(text)));
        if (family == "ndf_win.dat") {
            return "NDF_Win.dat";
        }
        if (family == "data.dat") {
            return "Data.dat";
        }
        if (family == "datamap.dat") {
            return "DataMap.dat";
        }
        if ((family.starts_with("maps/wargame/pc/") || family.starts_with("data/wargame/pc/"))
            && family.ends_with(".dat")) {
            return family;
        }
        if (family == "zz_win.dat") {
            return "ZZ_Win.dat";
        }
        if (family.starts_with("zz_") && family.ends_with(".dat") && family.size() > 7
            && std::all_of(family.begin() + 3, family.end() - 4, [](char value) {
                return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'z') || value == '_';
            })) {
            return "ZZ_" + family.substr(3);
        }
        if (family.find('/') == std::string::npos && family.ends_with(".dat")) {
            return family;
        }
        throw std::runtime_error("Unsupported layered NDF archive family");
    }

    static std::string InventoryFamily(const std::string& path, const std::string& tier) {
        const auto relative = Relative(path);
        const auto prefix = tier + "/";
        if (relative.starts_with(prefix)) {
            auto leaf = relative.substr(prefix.size());
            if (leaf.find('/') != std::string::npos) {
                throw std::runtime_error("Layered tier pack must be a leaf");
            }
            return Family(std::move(leaf));
        }
        auto family = Family(relative);
        if (family.find('/') == std::string::npos) {
            throw std::runtime_error("Layered pack is outside its declared tier or game content root");
        }
        return family;
    }

    static std::wstring Child(const std::wstring& directory, const std::string& name) {
        return wrg::mods::MetadataFile::Path(directory + L"\\" + wrg::mods::MetadataFile::Wide(Member(name)));
    }
};

}
