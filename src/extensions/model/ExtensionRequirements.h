#pragma once
#include "../files/LockedPath.h"
#include "../../json/JsonReader.h"
#include "../ExtensionContract.h"
#include <set>

/** Reads extension dependencies from the existing enabled mod manifest. */
class ExtensionRequirements {
public:
    static bool Read(const LockedPath& directory) {
        const auto path = directory.FinalPath() + L"\\mod.json";
        if (!LockedPath::Exists(path)) {
            return false;
        }
        LockedPath manifest(path, false);
        manifest.RequireInside(directory);
        const auto bytes = manifest.Read(16 * 1024 * 1024);
        const std::string text(bytes.begin(), bytes.end());
        JsonReader reader(text);
        reader.Expect('{');
        bool first = true;
        bool found = false;
        bool required = false;
        std::string member;
        while (reader.NextMember(first, member)) {
            if (member != "required_extensions") {
                reader.SkipValue(1);
                continue;
            }
            if (found) {
                throw std::runtime_error("Duplicate required_extensions in mod.json");
            }
            found = true;
            reader.Expect('[');
            bool firstDependency = true;
            std::set<std::string> dependencies;
            while (reader.NextElement(firstDependency)) {
                const auto dependency = reader.ReadString();
                if (dependency != ExtensionContract::ID || !dependencies.insert(dependency).second) {
                    throw std::runtime_error("Unknown or duplicate extension dependency in mod.json");
                }
                required = true;
            }
        }
        reader.Finish();
        return required;
    }

private:
    ExtensionRequirements() = delete;
};
