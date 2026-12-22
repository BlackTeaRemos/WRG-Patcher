#pragma once

#include "../manifest/MetadataFile.h"
#include "../../json/JsonReader.h"
#include "../../internal.h"
#include <algorithm>
#include <vector>

namespace wrg::mods {

enum class Delivery { Replace, Append, Layered };

class Manifest {
public:
    static Manifest Read(const std::wstring &modDirectory) {
        std::wstring path = MetadataFile::Path(modDirectory + L"\\mod.json");
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            path = MetadataFile::Path(modDirectory + L"\\wrd_mod.json");
            if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
                return {};
            }
        }
        std::string text = MetadataFile::Read(path);
        Manifest result;
        bool revisionSeen = false;
        JsonReader reader(text);
        reader.Expect('{');
        bool first = true;
        bool deliverySeen = false;
        bool tierSeen = false;
        bool dependent = false;
        std::string name;
        std::string delivery;
        std::string tier;
        std::string packs;
        while (reader.NextMember(first, name)) {
            if (name == "delivery") {
                if (deliverySeen) {
                    throw std::runtime_error("Duplicate mod delivery field");
                }
                deliverySeen = true;
                delivery = reader.ReadString();
            } else if (name == "packs" && reader.ValueKind() == '[') {
                if (!packs.empty()) {
                    throw std::runtime_error("Duplicate native pack list");
                }
                packs = reader.ReadRawValue();
            } else if (name == "tiers") {
                if (!result._tierDirectories.empty()) {
                    throw std::runtime_error("Duplicate mod tier list");
                }
                result.__ReadTiers(reader, modDirectory);
            } else if (name == "tier") {
                if (tierSeen) {
                    throw std::runtime_error("Duplicate mod tier field");
                }
                tierSeen = true;
                tier = reader.ReadString();
            } else if (name == "stock_revision") {
                if (revisionSeen) {
                    throw std::runtime_error("Duplicate stock revision flag");
                }
                revisionSeen = true;
                result._stockRevision = reader.ReadBoolean();
            } else if (name == "classification" && reader.ValueKind() == '{') {
                result._publishedReport = reader.ReadRawValue();
            } else if (name == "baseline" && reader.ValueKind() != 'n') {
                dependent = true;
                reader.SkipValue();
            } else {
                reader.SkipValue();
            }
        }
        reader.Finish();
        if (!result._tierDirectories.empty()) {
            if ((delivery != "append" && delivery != "layered") || tier.empty() ||
                tier.find_first_not_of("0123456789") != std::string::npos ||
                result._tierDirectories.back() != MetadataFile::Path(modDirectory + L"\\" + MetadataFile::Wide(tier))) {
                throw std::runtime_error("Revision chain requires a matching terminal tier");
            }
            result.__ValidateTiers(delivery == "append");
            result.__ValidateInventory(modDirectory, packs, delivery == "append");
        }
        if (delivery.empty() || delivery == "replace" || delivery == "append") {
            result._dependent = dependent;
            result._delivery = delivery == "append" ? Delivery::Append : Delivery::Replace;
            return result;
        }
        if (delivery != "layered") {
            throw std::runtime_error("Unsupported mod delivery format");
        }
        if (path.ends_with(L"\\wrd_mod.json")) {
            throw std::runtime_error("Layered mods require mod.json");
        }
        if (tier.empty() || tier.size() > 31 ||
            !std::all_of(tier.begin(), tier.end(), [](char value) { return value >= '0' && value <= '9'; })) {
            throw std::runtime_error("Layered mods require a numeric tier directory");
        }
        result._dependent = dependent;
        result._delivery = Delivery::Layered;
        result._tierDirectory = MetadataFile::Path(modDirectory + L"\\" + MetadataFile::Wide(tier));
        if (result._tierDirectories.empty()) {
            result._tierDirectories.push_back(result._tierDirectory);
        }
        DWORD attributes = GetFileAttributesW(result._tierDirectory.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            throw std::runtime_error("Layered mod tier is not a directory");
        }
        return result;
    }

    bool StockRevision() const {
        return _stockRevision;
    }

    const std::string &PublishedReport() const {
        return _publishedReport;
    }

    bool Dependent() const { return _dependent; }

    Delivery Mode() const { return _delivery; }

    bool Layered() const { return _delivery == Delivery::Layered; }

    const std::wstring &TierDirectory() const { return _tierDirectory; }

    const std::vector<std::wstring> &TierDirectories() const {
        return _tierDirectories;
    }

private:
    void __ReadTiers(JsonReader &reader, const std::wstring &directory) {
        reader.Expect('[');
        bool first = true;
        unsigned long previous = 0;
        while (reader.NextElement(first)) {
            const auto name = reader.ReadString();
            if (name.empty() || name.size() > 10 || name.front() == '0' ||
                name.find_first_not_of("0123456789") != std::string::npos ||
                (name.size() == 10 && name > "4294967295") || _tierDirectories.size() >= WRG_MAX_TIERS) {
                throw std::runtime_error("Invalid revision directory or excessive tier count");
            }
            const auto revision = std::stoul(name);
            if (revision <= previous) {
                throw std::runtime_error("Expected ascending native revisions");
            }
            previous = revision;
            _tierDirectories.push_back(MetadataFile::Path(directory + L"\\" + MetadataFile::Wide(name)));
        }
        if (_tierDirectories.size() < 2) {
            throw std::runtime_error("Expected multiple native revisions");
        }
    }

    void __ValidateTiers(bool append) const {
        for (const auto &directory : _tierDirectories) {
            const bool tip = directory == _tierDirectories.back();
            const auto attributes = GetFileAttributesW(directory.c_str());
            if (!append && tip && attributes == INVALID_FILE_ATTRIBUTES &&
                GetLastError() == ERROR_FILE_NOT_FOUND) {
                continue;
            }
            if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                throw std::runtime_error("Missing or redirected native tier");
            }
            if (!append) {
                continue;
            }
            const auto ndf = MetadataFile::Path(directory + L"\\NDF_Win.dat");
            const auto file = GetFileAttributesW(ndf.c_str());
            if (tip != (file != INVALID_FILE_ATTRIBUTES) ||
                (tip && (file & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))) {
                throw std::runtime_error("Only the terminal append tier must contain the complete NDF archive");
            }
        }
    }

    void __ValidateInventory(const std::wstring &root, const std::string &packs, bool append) const {
        JsonReader reader(packs);
        reader.Expect('[');
        bool first = true;
        std::vector<bool> populated(_tierDirectories.size());
        while (reader.NextElement(first)) {
            const auto path = reader.ReadString();
            const auto slash = path.find('/');
            if (slash == std::string::npos || path.substr(0, slash).find_first_not_of("0123456789") != std::string::npos) {
                continue;
            }
            const auto leaf = path.substr(slash + 1);
            if (leaf.size() <= 4 || leaf.find_first_of("/\\:*?\"<>|") != std::string::npos || !leaf.ends_with(".dat")) {
                throw std::runtime_error("Invalid tier pack leaf");
            }
            const auto directory = MetadataFile::Path(root + L"\\" + MetadataFile::Wide(path.substr(0, slash)));
            const auto found = std::find(_tierDirectories.begin(), _tierDirectories.end(), directory);
            if (found == _tierDirectories.end()) {
                throw std::runtime_error("Pack belongs to an undeclared revision");
            }
            const auto filename = MetadataFile::Path(directory + L"\\" + MetadataFile::Wide(leaf));
            const auto attributes = GetFileAttributesW(filename.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES ||
                (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
                throw std::runtime_error("Missing or redirected revision pack");
            }
            populated[static_cast<std::size_t>(found - _tierDirectories.begin())] = true;
        }
        reader.Finish();
        if (!append) {
            populated.back() = true;
        }
        if (std::find(populated.begin(), populated.end(), false) != populated.end()) {
            throw std::runtime_error("Empty declared revision");
        }
    }

    std::vector<std::wstring> _tierDirectories;
    bool _stockRevision = false;
    std::string _publishedReport;
    Delivery _delivery = Delivery::Replace;
    bool _dependent = false;
    std::wstring _tierDirectory;
};

}
