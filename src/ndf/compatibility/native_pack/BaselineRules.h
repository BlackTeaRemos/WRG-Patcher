#pragma once

namespace wrg::ndf {

inline std::string EffectiveBaseline::Trim(std::string value) {
    const auto begin = value.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return {};
    }
    const auto end = value.find_last_not_of(" \t\r\n");
    value = value.substr(begin, end - begin + 1);
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
        value = value.substr(1, value.size() - 2);
    }
    return value;
}

inline void EffectiveBaseline::RejectLegacy(const LockedPath &root) const {
    const auto overlayDirectory = _root + L"\\overlays";
    if (LockedPath::Exists(overlayDirectory)) {
        const LockedPath directory(overlayDirectory, true);
        directory.RequireInside(root);
        for (const auto &entry : std::filesystem::directory_iterator(overlayDirectory)) {
            if (!Equal(entry.path().extension().wstring(), L".ovl")) {
                continue;
            }
            const ArchiveFile file(entry.path().wstring());
            file.RequireInside(directory);
            if (file.Length() >= 4 && composition::ByteReader(file.Read(0, 4)).Word() != 0) {
                throw std::runtime_error("Layered baseline cannot include legacy byte overlays");
            }
        }
    }
    const auto manifestPath = _root + L"\\patcher.toml";
    if (!LockedPath::Exists(manifestPath)) {
        return;
    }
    const ArchiveFile file(manifestPath);
    file.RequireInside(root);
    if (file.Length() > 1024 * 1024) {
        throw std::runtime_error("Baseline patcher manifest exceeds the input limit");
    }
    const auto bytes = file.Read(0, file.Length());
    std::istringstream lines(std::string(bytes.begin(), bytes.end()));
    std::string required;
    std::string block;
    std::string tail;
    std::string source;
    bool position = false;
    bool gateChecked = false;
    bool gate = true;
    auto check = [&]() {
        if (gate && !tail.empty() && !source.empty() && (block == "redirect" || (block == "overlay" && position))) {
            throw std::runtime_error("Layered baseline cannot include legacy patcher redirects or byte overlays");
        }
    };
    std::string line;
    while (std::getline(lines, line)) {
        line = Trim(std::move(line));
        if (line.empty() || line.front() == '#') {
            continue;
        }
        if (line.front() == '[') {
            if (!gateChecked) {
                gateChecked = true;
                gate = wrg_version_matches(required.c_str()) != 0;
            }
            check();
            block = line.starts_with("[[redirect]]")  ? "redirect"
                    : line.starts_with("[[overlay]]") ? "overlay"
                                                      : "";
            tail.clear();
            source.clear();
            position = false;
            continue;
        }
        const auto separator = line.find('=');
        if (separator == std::string::npos) {
            continue;
        }
        const auto key = Trim(line.substr(0, separator));
        const auto value = Trim(line.substr(separator + 1));
        if (!gateChecked && block.empty() && key == "requires_version") {
            required = value;
        } else if (key == "tail") {
            tail = value;
        } else if (key == "file") {
            source = value;
        } else if (key == "offset" || (key == "inner" && !value.empty())) {
            position = true;
        }
    }
    check();
}

}
