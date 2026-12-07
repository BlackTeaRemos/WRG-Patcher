#pragma once

#include "../../json/JsonReader.h"
#include "../compatibility/native_pack/LayerPath.h"
#include <map>
#include <set>

namespace wrg::ndf::classification {

class PublicationClaim final {
public:
    static PublicationClaim Read(std::string_view json) {
        PublicationClaim claim;
        try {
            JsonReader reader(json);
            reader.Expect('{');
            bool first = true;
            std::string field;
            while (reader.NextMember(first, field)) {
                if (field != "classification") {
                    reader.SkipValue();
                    continue;
                }
                if (claim._present) {
                    throw std::runtime_error("Duplicate classification assertion");
                }
                claim._present = true;
                claim.Parse(reader);
            }
            reader.Finish();
        } catch (const std::exception &) {
            claim._valid = false;
        }
        return claim;
    }

    bool Present() const { return _present; }
    bool Valid() const { return _valid; }
    const std::string &Result() const { return _result; }
    const std::map<std::string, std::string> &Inputs() const { return _inputs; }

private:
    void Parse(JsonReader &reader) {
        reader.Expect('{');
        bool first = true;
        std::string field;
        std::set<std::string> fields;
        bool schema = false, policy = false;
        while (reader.NextMember(first, field)) {
            if (!fields.insert(field).second) {
                throw std::runtime_error("Duplicate classification field");
            }
            if (field == "schema") {
                schema = reader.ReadByte() == 1;
            } else if (field == "policy") {
                policy = reader.ReadString() == "wgrd-gameplay-v3";
            } else if (field == "result") {
                _result = reader.ReadString();
            } else if (field == "inputs") {
                reader.Expect('[');
                bool firstInput = true;
                while (reader.NextElement(firstInput)) {
                    if (_inputs.size() >= 65536) {
                        throw std::runtime_error("Classification input limit exceeded");
                    }
                    reader.Expect('{');
                    bool firstPart = true;
                    std::string part, path, digest;
                    std::set<std::string> parts;
                    while (reader.NextMember(firstPart, part)) {
                        if (!parts.insert(part).second) {
                            throw std::runtime_error("Duplicate classification input field");
                        }
                        if (part == "path") {
                            path = LayerPath::Lower(LayerPath::Relative(reader.ReadString()));
                        } else if (part == "sha256") {
                            digest = LayerPath::Lower(reader.ReadString());
                        } else {
                            reader.SkipValue();
                        }
                    }
                    if (path.empty() || digest.size() != 64 ||
                        digest.find_first_not_of("0123456789abcdef") != std::string::npos ||
                        !_inputs.emplace(std::move(path), std::move(digest)).second) {
                        throw std::runtime_error("Invalid classification input binding");
                    }
                }
            } else {
                reader.SkipValue();
            }
        }
        _valid = schema && policy &&
                 (_result == "gameplay" || _result == "presentation" || _result == "mixed" || _result == "unknown");
    }

    bool _present = false;
    bool _valid = false;
    std::string _result;
    std::map<std::string, std::string> _inputs;
};

}
