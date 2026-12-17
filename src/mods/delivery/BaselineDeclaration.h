#pragma once

#include "../../json/JsonReader.h"
#include "../../ndf/composition/wire/ByteWriter.h"
#include "../../ndf/compatibility/native_pack/OverlayFormat.h"
#include "../../extensions/trust/Sha256.h"
#include <map>
#include <optional>
#include <set>
#include <tuple>

namespace wrg::mods {

struct BaselineDeclaration {
    using Digest = std::array<std::uint8_t, 32>;

    struct Parent {
        std::string modId;
        std::string delivery;
        Digest fingerprint{};
        std::uint32_t formatVersion = 0;
        std::vector<std::string> dependencies;
        std::optional<Digest> baselineId;
    };

    struct Document {
        std::string container;
        std::string documentPath;
        Digest digest{};
        Digest identityDigest{};
    };

    std::uint32_t contractVersion = 1;
    std::string gameRevision;
    std::vector<Parent> parents;
    std::vector<Document> documents;

    static Digest ParseDigest(const std::string &text) {
        constexpr std::string_view HEX = "0123456789abcdef";
        if (text.size() != 64 || text.find_first_not_of(HEX) != std::string::npos) {
            throw std::runtime_error("Baseline fingerprint must be a lowercase SHA-256 digest");
        }
        Digest result{};
        for (std::size_t index = 0; index < result.size(); ++index) {
            result[index] = static_cast<std::uint8_t>((HEX.find(text[index * 2]) << 4) | HEX.find(text[index * 2 + 1]));
        }
        return result;
    }

    static std::string Hex(const Digest &digest) {
        auto text = Sha256::Hex(digest);
        for (auto &value : text) {
            if (value >= 'A' && value <= 'F') {
                value = static_cast<char>(value + 'a' - 'A');
            }
        }
        return text;
    }

    static BaselineDeclaration Read(JsonReader &reader) {
        BaselineDeclaration result;
        reader.Expect('{');
        std::set<std::string> fields;
        std::string field;
        bool first = true;
        while (reader.NextMember(first, field)) {
            Require(fields.insert(field).second, "Duplicate baseline declaration field");
            if (field == "contractVersion") {
                result.contractVersion = reader.ReadByte();
            } else if (field == "gameRevision") {
                result.gameRevision = reader.ReadString();
            } else if (field == "parents") {
                reader.Expect('[');
                bool firstParent = true;
                while (reader.NextElement(firstParent)) {
                    Require(result.parents.size() < 256, "Baseline parent count exceeds the contract limit");
                    result.parents.push_back(ReadParent(reader));
                }
            } else if (field == "documents") {
                reader.Expect('[');
                bool firstDocument = true;
                while (reader.NextElement(firstDocument)) {
                    result.documents.push_back(ReadDocument(reader));
                }
            } else {
                throw std::runtime_error("Unsupported baseline declaration field: " + field);
            }
        }
        Require(fields.size() == 4 && result.contractVersion == 1, "Unsupported or incomplete baseline contract");
        result.Validate();
        return result;
    }

    Digest Identity() const {
        Validate();
        ndf::composition::ByteWriter writer;
        writer.RawText(std::string_view("WGRD-BASELINE\0", 14));
        writer.Word(contractVersion);
        writer.Text(gameRevision);
        writer.Word(ndf::composition::ByteWriter::Size(parents.size()));
        for (const auto &parent : parents) {
            writer.Text(parent.modId);
            writer.Byte(parent.delivery == "append" ? 1 : parent.delivery == "replace" ? 2 : 3);
            writer.Bytes(parent.fingerprint);
            writer.Word(parent.formatVersion);
            writer.Word(ndf::composition::ByteWriter::Size(parent.dependencies.size()));
            for (const auto &dependency : parent.dependencies) {
                writer.Text(dependency);
            }
            writer.Byte(parent.baselineId.has_value() ? 1 : 0);
            if (parent.baselineId) {
                writer.Bytes(*parent.baselineId);
            }
        }
        writer.Word(ndf::composition::ByteWriter::Size(documents.size()));
        for (const auto &document : documents) {
            writer.Text(document.container);
            writer.Text(document.documentPath);
            writer.Bytes(document.digest);
            writer.Bytes(document.identityDigest);
        }
        return Sha256::Digest(std::move(writer).Finish());
    }

    const Document *Find(const std::string &container, const std::string &member) const {
        const auto key = std::tie(container, member);
        const auto found =
            std::lower_bound(documents.begin(), documents.end(), key, [](const Document &document, const auto &target) {
                return std::tie(document.container, document.documentPath) < target;
            });
        return found != documents.end() && std::tie(found->container, found->documentPath) == key ? &*found : nullptr;
    }

    void Validate() const {
        Require(contractVersion == 1 && !gameRevision.empty(), "Unsupported baseline composition contract");
        std::set<std::string> ids;
        for (std::size_t index = 0; index < parents.size(); ++index) {
            const auto &parent = parents[index];
            Require(!parent.modId.empty() && ids.insert(parent.modId).second,
                    "Duplicate or missing baseline mod identity");
            const bool physical = parent.delivery == "append" || parent.delivery == "replace";
            Require(physical || parent.delivery == "layered", "Unsupported baseline delivery method");
            Require(!physical || (index == 0 && parent.formatVersion == 0), "Multiple or misplaced physical baselines");
            Require(physical || parent.formatVersion == ndf::overlay::INDEPENDENT || parent.formatVersion == ndf::overlay::DEPENDENT,
                    "Unsupported dependent mod format");
            Require(parent.dependencies.size() <= index, "Baseline dependency is missing, cyclic or out of order");
            for (std::size_t dependency = 0; dependency < parent.dependencies.size(); ++dependency) {
                Require(parent.dependencies[dependency] == parents[dependency].modId,
                        "Baseline dependency ordering conflicts with the exact parent prefix");
            }
            Require(parent.formatVersion == ndf::overlay::DEPENDENT ? parent.baselineId.has_value() : !parent.baselineId.has_value(),
                    "Dependent parent is missing its exact baseline identity");
            Require(parent.formatVersion == ndf::overlay::DEPENDENT || parent.dependencies.empty(),
                    "Independent parent declares dependent ordering");
        }
        std::optional<std::pair<std::string, std::string>> previous;
        for (const auto &document : documents) {
            ValidatePath(document.container);
            ValidatePath(document.documentPath);
            const auto key = std::make_pair(document.container, document.documentPath);
            Require(!previous || *previous < key, "Baseline documents must have unique canonical order");
            previous = key;
        }
    }

private:
    static void Require(bool condition, const char *message) {
        if (!condition) {
            throw std::runtime_error(message);
        }
    }

    static void ValidatePath(const std::string &path) {
        Require(!path.empty() && path.front() != '/' && path.find_first_of("\\:") == std::string::npos,
                "Baseline document path is not canonical");
        std::size_t first = 0;
        while (first < path.size()) {
            const auto end = path.find('/', first);
            const auto part = path.substr(first, end == std::string::npos ? end : end - first);
            Require(!part.empty() && part != "." && part != "..", "Baseline document path has a relative component");
            first = end == std::string::npos ? path.size() : end + 1;
        }
        Require(path.back() != '/' && std::none_of(path.begin(), path.end(),
                                                   [](unsigned char value) { return value >= 'A' && value <= 'Z'; }),
                "Baseline document path is not lowercase canonical content");
    }

    static Parent ReadParent(JsonReader &reader) {
        Parent parent;
        std::set<std::string> fields;
        std::string field;
        bool first = true;
        reader.Expect('{');
        while (reader.NextMember(first, field)) {
            Require(fields.insert(field).second, "Duplicate parent declaration field");
            if (field == "modId") {
                parent.modId = reader.ReadString();
            } else if (field == "delivery") {
                parent.delivery = reader.ReadString();
            } else if (field == "fingerprint") {
                parent.fingerprint = ParseDigest(reader.ReadString());
            } else if (field == "formatVersion") {
                parent.formatVersion = reader.ReadByte();
            } else if (field == "dependencies") {
                reader.Expect('[');
                bool firstDependency = true;
                while (reader.NextElement(firstDependency)) {
                    parent.dependencies.push_back(reader.ReadString());
                }
            } else if (field == "baselineId") {
                if (reader.ValueKind() == 'n') {
                    reader.ReadNull();
                } else {
                    parent.baselineId = ParseDigest(reader.ReadString());
                }
            } else {
                throw std::runtime_error("Unsupported baseline parent field: " + field);
            }
        }
        Require(fields.contains("modId") && fields.contains("delivery") && fields.contains("fingerprint") &&
                    fields.contains("formatVersion") && fields.contains("dependencies"),
                "Incomplete baseline parent declaration");
        return parent;
    }

    static Document ReadDocument(JsonReader &reader) {
        Document document;
        std::set<std::string> fields;
        std::string field;
        bool first = true;
        reader.Expect('{');
        while (reader.NextMember(first, field)) {
            Require(fields.insert(field).second, "Duplicate effective document field");
            if (field == "container") {
                document.container = reader.ReadString();
            } else if (field == "documentPath") {
                document.documentPath = reader.ReadString();
            } else if (field == "digest") {
                document.digest = ParseDigest(reader.ReadString());
            } else if (field == "identityDigest") {
                document.identityDigest = ParseDigest(reader.ReadString());
            } else {
                throw std::runtime_error("Unsupported effective document field: " + field);
            }
        }
        Require(fields.size() == 4, "Incomplete effective document identity");
        return document;
    }
};

}
