#pragma once

#include "../composition/wire/DocumentReader.h"
#include "../../extensions/trust/Sha256.h"
#include "../../json/JsonReader.h"
#include "ndf/RuntimeApi.h"

namespace wrg::ndf {

class RuntimeAdmission final {
public:
    static std::string Plan(const WrgNdfByteSpan* documents, std::size_t count, const WrgNdfByteSpan* resident) {
        if (!documents || !count || count > 32) {
            throw std::runtime_error("Invalid NDF admission batch");
        }
        Identities identities;
        if (resident) {
            __Resident(__Span(*resident, 16 * 1024 * 1024), identities);
        }
        std::vector<Metadata> metadata;
        std::uint64_t size = 0;
        for (std::size_t index = 0; index < count; ++index) {
            auto bytes = __Span(documents[index], 128 * 1024 * 1024);
            size += bytes.size();
            if (size > 256ull * 1024 * 1024) {
                throw std::runtime_error("NDF admission batch exceeds its memory limit");
            }
            auto document = __Inspect(bytes);
            for (const auto& name : document.exports) {
                if (!identities.exports.emplace(name, index).second) {
                    throw std::runtime_error("NDF admission export already has a binding");
                }
            }
            for (const auto& guid : document.descriptors) {
                if (!identities.descriptors.insert(guid).second) {
                    throw std::runtime_error("NDF admission descriptor GUID collision");
                }
            }
            metadata.push_back(std::move(document));
        }
        auto order = __Order(metadata, identities);
        return __Json(metadata, order);
    }

private:
    using Name = composition::PortableValue::Name;
    using Guid = std::array<std::uint8_t, 16>;

    struct Identities {
        std::map<Name, std::optional<std::size_t>> exports;
        std::set<Guid> descriptors;
    };

    struct Metadata {
        std::array<std::uint8_t, 32> digest;
        std::vector<std::string> classes;
        std::set<Name> imports;
        std::set<Name> exports;
        std::set<Guid> descriptors;
        std::size_t roots;
        std::size_t objects;
    };

    static std::span<const std::uint8_t> __Span(const WrgNdfByteSpan& span, std::size_t limit) {
        if (!span.data || !span.size || span.size > limit) {
            throw std::runtime_error("Invalid NDF admission byte span");
        }
        return {span.data, span.size};
    }

    static void __Name(const Name& name) {
        if (name.empty() || std::any_of(name.begin(), name.end(), [](const auto& component) {
                return component.empty() || component.find('\0') != std::string::npos;
            })) {
            throw std::runtime_error("Invalid NDF admission reference name");
        }
    }

    static void __Resident(std::span<const std::uint8_t> bytes, Identities& identities) {
        JsonReader reader({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
        reader.Expect('{');
        bool first = true;
        std::set<std::string> fields;
        std::string field;
        while (reader.NextMember(first, field)) {
            if ((field != "exports" && field != "descriptors") || !fields.insert(field).second) {
                throw std::runtime_error("Invalid NDF resident identity field");
            }
            reader.Expect('[');
            bool firstEntry = true;
            while (reader.NextElement(firstEntry)) {
                reader.Expect('[');
                bool firstPart = true;
                if (field == "exports") {
                    Name name;
                    while (reader.NextElement(firstPart)) {
                        name.push_back(reader.ReadString());
                    }
                    __Name(name);
                    if (!identities.exports.emplace(std::move(name), std::nullopt).second) {
                        throw std::runtime_error("Duplicate NDF resident export identity");
                    }
                } else {
                    Guid guid{};
                    std::size_t position = 0;
                    while (reader.NextElement(firstPart)) {
                        if (position >= guid.size()) {
                            throw std::runtime_error("Invalid NDF resident GUID extent");
                        }
                        guid[position++] = reader.ReadByte();
                    }
                    if (position != guid.size() || guid == Guid{} || !identities.descriptors.insert(guid).second) {
                        throw std::runtime_error("Invalid or duplicate NDF resident GUID");
                    }
                }
            }
        }
        reader.Finish();
        if (fields.size() != 2) {
            throw std::runtime_error("Incomplete NDF resident identity snapshot");
        }
    }

    static Metadata __Inspect(std::span<const std::uint8_t> bytes) {
        auto document = composition::DocumentReader::Read(bytes);
        for (const char* tag : {"CLAS", "PROP", "STRG", "TRAN", "IMPR", "EXPR", "TOPO", "CHNK", "OBJE"}) {
            if (std::find(document.native.sectionOrder.begin(), document.native.sectionOrder.end(), tag)
                == document.native.sectionOrder.end()) {
                throw std::runtime_error("NDF admission document is missing section " + std::string(tag));
            }
        }
        composition::ByteReader chunk(document.originalChunk);
        std::uint32_t count = 0;
        while (chunk.Remaining()) {
            auto next = chunk.Word();
            if (next < count || next > document.objects.size()) {
                throw std::runtime_error("Invalid NDF admission chunk order");
            }
            count = next;
        }
        if (count != document.objects.size() || document.originalRootCount != document.topology.size()) {
            throw std::runtime_error("Invalid NDF admission object or root roster");
        }
        for (const auto* table : {&document.originalClasses, &document.originalTokens}) {
            for (const auto& item : *table) {
                if (item.empty() || item.size() > 260 || item.find('\0') != std::string::npos) {
                    throw std::runtime_error("Invalid NDF admission table text");
                }
            }
        }
        Metadata output{Sha256::Digest(bytes), std::move(document.originalClasses), {}, {}, {},
            document.topology.size(), document.objects.size()};
        for (const auto& entry : document.originalImports) {
            __Name(entry.second);
            if (entry.first != output.imports.size() || !output.imports.insert(entry.second).second) {
                throw std::runtime_error("Invalid NDF admission import slot or name");
            }
        }
        for (const auto& entry : document.exports) {
            __Name(entry.first);
            output.exports.insert(entry.first);
        }
        for (const auto& object : document.objects) {
            for (const auto& [key, value] : object.second.properties) {
                if (key.second == "DescriptorId" && value.type == 0x1a) {
                    Guid guid{};
                    std::copy_n(value.bytes.begin(), guid.size(), guid.begin());
                    if (guid == Guid{} || !output.descriptors.insert(guid).second) {
                        throw std::runtime_error("Invalid or duplicate NDF admission descriptor GUID");
                    }
                }
            }
        }
        return output;
    }

    static std::vector<std::size_t> __Order(const std::vector<Metadata>& documents, const Identities& identities) {
        std::vector<std::set<std::size_t>> incoming(documents.size());
        std::vector<std::vector<std::size_t>> outgoing(documents.size());
        std::set<std::size_t> ready;
        for (std::size_t index = 0; index < documents.size(); ++index) {
            for (const auto& name : documents[index].imports) {
                auto owner = identities.exports.find(name);
                if (owner == identities.exports.end() || owner->second == index) {
                    throw std::runtime_error("Unresolved or self-referential eager NDF import");
                }
                if (owner->second && incoming[index].insert(*owner->second).second) {
                    outgoing[*owner->second].push_back(index);
                }
            }
            if (incoming[index].empty()) {
                ready.insert(index);
            }
        }
        std::vector<std::size_t> order;
        while (!ready.empty()) {
            auto index = *ready.begin();
            ready.erase(ready.begin());
            order.push_back(index);
            for (const auto dependent : outgoing[index]) {
                incoming[dependent].erase(index);
                if (incoming[dependent].empty()) {
                    ready.insert(dependent);
                }
            }
        }
        if (order.size() != documents.size()) {
            throw std::runtime_error("Cyclic eager NDF imports cannot be admitted");
        }
        return order;
    }

    static void __String(std::string& output, std::string_view text) {
        output.push_back('"');
        for (unsigned char value : text) {
            if (value == '"' || value == '\\') {
                output.push_back('\\');
                output.push_back(static_cast<char>(value));
            } else if (value < 32) {
                constexpr char HEX[] = "0123456789abcdef";
                output.append("\\u00");
                output.push_back(HEX[value >> 4]);
                output.push_back(HEX[value & 15]);
            } else {
                output.push_back(static_cast<char>(value));
            }
        }
        output.push_back('"');
    }

    template<typename Values, typename Write>
    static void __Array(std::string& output, const Values& values, Write&& write) {
        output.push_back('[');
        bool first = true;
        for (const auto& value : values) {
            if (!first) {
                output.push_back(',');
            }
            first = false;
            write(output, value);
        }
        output.push_back(']');
    }

    static std::string __Json(const std::vector<Metadata>& documents, const std::vector<std::size_t>& order) {
        auto number = [](auto& target, auto value) { target += std::to_string(value); };
        auto name = [](auto& target, const auto& value) { __Array(target, value, __String); };
        std::string output = "{\"order\":";
        __Array(output, order, number);
        output += ",\"documents\":";
        __Array(output, documents, [&](auto& target, const auto& document) {
            target += "{\"digest\":";
            __Array(target, document.digest, number);
            target += ",\"classes\":";
            __Array(target, document.classes, __String);
            target += ",\"imports\":";
            __Array(target, document.imports, name);
            target += ",\"exports\":";
            __Array(target, document.exports, name);
            target += ",\"descriptors\":";
            __Array(target, document.descriptors, [&](auto& inner, const auto& guid) { __Array(inner, guid, number); });
            target += ",\"roots\":" + std::to_string(document.roots);
            target += ",\"objects\":" + std::to_string(document.objects) + "}";
        });
        output.push_back('}');
        return output;
    }
};

}
