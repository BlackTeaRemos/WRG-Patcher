#pragma once

#include "BaselineDeclaration.h"
#include "../manifest/MetadataFile.h"
#include "../../ndf/compatibility/native_pack/ArchiveFile.h"
#include <filesystem>
#include <memory>

namespace wrg::mods {

class BaselineArtifact final {
public:
    struct Captured {
        std::string modId;
        std::optional<std::string> physicalId;
        bool hasNdf = false;
        bool hasResources = false;
        std::set<std::string> declaredInputs;
        std::uint32_t format = 0;
        BaselineDeclaration::Digest fingerprint{};
        std::optional<BaselineDeclaration> baseline;
        std::vector<std::shared_ptr<const ndf::ArchiveFile>> inputs;
    };

    static Captured Capture(const std::wstring &directory, bool layered) {
        Captured result;
        const LockedPath root(directory, true);
        std::wstring metadata = directory + L"\\mod.json";
        if (!LockedPath::Exists(metadata)) {
            metadata = directory + L"\\wrd_mod.json";
        }
        std::string text = "{}";
        if (LockedPath::Exists(metadata)) {
            auto input = std::make_shared<ndf::ArchiveFile>(metadata);
            input->RequireInside(root);
            if (input->Length() > 1024 * 1024) {
                throw std::runtime_error("Baseline manifest exceeds the input limit");
            }
            const auto bytes = input->Read(0, input->Length());
            text.assign(bytes.begin(), bytes.end());
            result.inputs.push_back(std::move(input));
        }
        ReadMetadata(text, result);
        std::map<std::string, BaselineDeclaration::Digest> inventory;
        inventory.emplace("@manifest", ManifestDigest(text));
        for (const auto &entry : std::filesystem::recursive_directory_iterator(directory)) {
            const auto attributes = GetFileAttributesW(entry.path().c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                throw std::runtime_error("Baseline dependency contains an unavailable or redirected input");
            }
            if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
                continue;
            }
            const auto relative = entry.path().lexically_relative(directory).generic_wstring();
            const auto path = Lower(MetadataFile::Utf8(relative.c_str()));
            if (!RuntimeInput(path) && !result.declaredInputs.contains(path) &&
                (layered || !(path.ends_with(".dat") || path.ends_with(".spk")))) {
                continue;
            }
            auto input = std::make_shared<ndf::ArchiveFile>(entry.path().wstring());
            input->RequireInside(root);
            if (!inventory.emplace(path, input->Digest()).second) {
                throw std::runtime_error("Baseline dependency has ambiguous case-insensitive content paths");
            }
            result.inputs.push_back(std::move(input));
        }
        {
            for (const auto &required : result.declaredInputs) {
                if (!inventory.contains(required)) {
                    throw std::runtime_error("Missing declared dependency input: " + required);
                }
            }
        }
        ndf::composition::ByteWriter writer;
        writer.RawText(std::string_view("WGRD-MOD-INPUTS\0", 16));
        writer.Word(ndf::composition::ByteWriter::Size(inventory.size()));
        for (const auto &[path, digest] : inventory) {
            writer.Text(path);
            writer.Bytes(digest);
        }
        result.fingerprint = Sha256::Digest(std::move(writer).Finish());
        if (layered) {
            if (result.modId.empty() || (result.format != 1 && result.format != 2)) {
                throw std::runtime_error("Layered dependency has no supported stable NDF identity");
            }
            if (result.hasResources && result.format != 2) {
                throw std::runtime_error("Resource deltas require a dependent layered manifest");
            }
            if ((result.format == 2) != result.baseline.has_value()) {
                throw std::runtime_error("Dependent layer manifest and baseline contract disagree");
            }
        } else {
            if (result.baseline || result.hasNdf || result.hasResources) {
                throw std::runtime_error("Physical baseline cannot declare semantic layers");
            }
            result.modId = result.physicalId.value_or("artifact-" + BaselineDeclaration::Hex(result.fingerprint));
            result.format = 0;
        }
        if (result.modId.empty() || result.modId.size() > 128 ||
            !std::all_of(result.modId.begin(), result.modId.end(), [](char value) {
                return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
                       (value >= '0' && value <= '9') || value == '-' || value == '_' || value == '.';
            })) {
            throw std::runtime_error("Baseline dependency has an invalid stable identity");
        }
        return result;
    }

    static BaselineDeclaration::Digest ManifestDigest(const std::string &text) {
        static const std::set<std::string> selected{"baseline", "built_from_revision", "delivery", "nations", "ndf",
                                                    "packs",    "required_extensions", "tier"};
        std::map<std::string, std::vector<std::uint8_t>> projection;
        for (const auto &field : selected) {
            projection.emplace(field, std::vector<std::uint8_t>{0});
        }
        JsonReader reader(text);
        reader.Expect('{');
        bool first = true;
        std::string field;
        std::set<std::string> fields;
        while (reader.NextMember(first, field)) {
            if (!fields.insert(field).second) {
                throw std::runtime_error("Duplicate dependency manifest field");
            }
            if (selected.contains(field) || (field == "resources" && reader.ValueKind() != 'n')) {
                projection[field] = Canonical(reader, 0);
            } else {
                reader.SkipValue();
            }
        }
        reader.Finish();
        ndf::composition::ByteWriter writer;
        writer.Byte(5);
        writer.Word(ndf::composition::ByteWriter::Size(projection.size()));
        for (const auto &[name, value] : projection) {
            writer.Text(name);
            writer.Bytes(value);
        }
        return Sha256::Digest(std::move(writer).Finish());
    }

private:
    static std::string Lower(std::string value) {
        for (auto &character : value) {
            if (character >= 'A' && character <= 'Z') {
                character = static_cast<char>(character + 'a' - 'A');
            }
        }
        return value;
    }

    static bool RuntimeInput(const std::string &path) {
        return path == "blacktearemos_extensions.dll" || path == "patcher.toml" || path == "towselect.rules.bin" ||
               path == "interface.rules.bin" || path == "runtime-capabilities.wsd" || path == "native-rtti.runtime.wsd";
    }

    static std::vector<std::uint8_t> Canonical(JsonReader &reader, unsigned depth) {
        if (depth > 128) {
            throw std::runtime_error("Semantic manifest nesting exceeds its contract limit");
        }
        ndf::composition::ByteWriter writer;
        switch (reader.ValueKind()) {
        case 'n':
            reader.ReadNull();
            writer.Byte(0);
            break;
        case 't':
            reader.ReadBoolean();
            writer.Byte(1);
            writer.Byte(1);
            break;
        case 'f':
            reader.ReadBoolean();
            writer.Byte(1);
            writer.Byte(0);
            break;
        case '"':
            writer.Byte(3);
            writer.Text(reader.ReadString());
            break;
        case '[': {
            reader.Expect('[');
            bool first = true;
            std::vector<std::vector<std::uint8_t>> values;
            while (reader.NextElement(first)) {
                values.push_back(Canonical(reader, depth + 1));
            }
            writer.Byte(4);
            writer.Word(ndf::composition::ByteWriter::Size(values.size()));
            for (const auto &value : values) {
                writer.Bytes(value);
            }
            break;
        }
        case '{': {
            reader.Expect('{');
            bool first = true;
            std::string name;
            std::map<std::string, std::vector<std::uint8_t>> values;
            while (reader.NextMember(first, name)) {
                if (!values.emplace(name, Canonical(reader, depth + 1)).second) {
                    throw std::runtime_error("Duplicate semantic manifest object field");
                }
            }
            writer.Byte(5);
            writer.Word(ndf::composition::ByteWriter::Size(values.size()));
            for (const auto &[key, value] : values) {
                writer.Text(key);
                writer.Bytes(value);
            }
            break;
        }
        default:
            writer.Byte(2);
            writer.Text(reader.ReadInteger());
            break;
        }
        return std::move(writer).Finish();
    }

    static void AddInput(Captured &result, std::string path) {
        std::replace(path.begin(), path.end(), '\\', '/');
        if (path.empty() || path.front() == '/' || path.find(':') != std::string::npos) {
            throw std::runtime_error("Dependency input is not a relative artifact path");
        }
        std::size_t first = 0;
        while (first < path.size()) {
            const auto end = path.find('/', first);
            const auto part = path.substr(first, end == std::string::npos ? end : end - first);
            if (part.empty() || part == "." || part == "..") {
                throw std::runtime_error("Dependency input escapes its declared artifact");
            }
            first = end == std::string::npos ? path.size() : end + 1;
        }
        if (path.back() == '/' || !result.declaredInputs.insert(Lower(std::move(path))).second) {
            throw std::runtime_error("Duplicate or ambiguous declared dependency input");
        }
    }

    static void ReadMetadata(const std::string &text, Captured &result) {
        JsonReader reader(text);
        reader.Expect('{');
        bool first = true;
        std::string field;
        while (reader.NextMember(first, field)) {
            if (field == "layer_id" && reader.ValueKind() != 'n') {
                result.physicalId = reader.ReadString();
            } else if (field == "packs" && reader.ValueKind() != 'n') {
                reader.Expect('[');
                bool firstPack = true;
                while (reader.NextElement(firstPack)) {
                    AddInput(result, reader.ReadString());
                }
            } else if (field == "resources" && reader.ValueKind() != 'n') {
                result.hasResources = true;
                reader.Expect('{');
                bool firstResourceField = true;
                std::string resourceField;
                while (reader.NextMember(firstResourceField, resourceField)) {
                    if (resourceField == "entries") {
                        reader.Expect('[');
                        bool firstResource = true;
                        while (reader.NextElement(firstResource)) {
                            reader.Expect('{');
                            bool firstEntryField = true;
                            std::string entryField;
                            while (reader.NextMember(firstEntryField, entryField)) {
                                if (entryField == "delta") {
                                    AddInput(result, reader.ReadString());
                                } else {
                                    reader.SkipValue();
                                }
                            }
                        }
                    } else {
                        reader.SkipValue();
                    }
                }
            } else if (field == "baseline" && reader.ValueKind() != 'n') {
                result.baseline = BaselineDeclaration::Read(reader);
            } else if (field == "ndf" && reader.ValueKind() != 'n') {
                result.hasNdf = true;
                reader.Expect('{');
                bool firstNdf = true;
                std::string key;
                while (reader.NextMember(firstNdf, key)) {
                    if (key == "mod_id") {
                        result.modId = reader.ReadString();
                    } else if (key == "format") {
                        result.format = reader.ReadByte();
                    } else if (key == "documents") {
                        reader.Expect('[');
                        bool firstDocument = true;
                        while (reader.NextElement(firstDocument)) {
                            reader.Expect('{');
                            bool firstMember = true;
                            std::string member;
                            while (reader.NextMember(firstMember, member)) {
                                if (member == "delta") {
                                    AddInput(result, reader.ReadString());
                                } else {
                                    reader.SkipValue();
                                }
                            }
                        }
                    } else {
                        reader.SkipValue();
                    }
                }
            } else {
                reader.SkipValue();
            }
        }
        reader.Finish();
    }
};

}
