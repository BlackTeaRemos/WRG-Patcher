#pragma once

#include "../manifest/MetadataFile.h"
#include "../../json/JsonReader.h"
#include <algorithm>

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
        while (reader.NextMember(first, name)) {
            if (name == "delivery") {
                if (deliverySeen) {
                    throw std::runtime_error("Duplicate mod delivery field");
                }
                deliverySeen = true;
                delivery = reader.ReadString();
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

private:
    bool _stockRevision = false;
    std::string _publishedReport;
    Delivery _delivery = Delivery::Replace;
    bool _dependent = false;
    std::wstring _tierDirectory;
};

}
