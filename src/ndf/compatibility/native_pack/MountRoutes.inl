    std::shared_ptr<const VirtualFile> VirtualSource(const wchar_t *path) const {
        if (path) {
            if (_stockRevision) {
                for (const auto &pack : _stockPacks) {
                    if (_wcsicmp(pack.path.c_str(), path) == 0) {
                        return pack.file;
                    }
                }
            }
            if (_emptyFile && _wcsicmp(_emptyPath.c_str(), path) == 0) {
                return _emptyFile;
            }
            for (const auto &pack : _packs) {
                if (_wcsicmp(pack.path.c_str(), path) == 0) {
                    return pack.file;
                }
            }
            for (const auto &artifact : _runtime) {
                if (_wcsicmp(artifact.path.c_str(), path) == 0) {
                    return artifact.file;
                }
            }
        }
        return {};
    }

    bool Resolve(const wchar_t *directory, const wchar_t *name, bool highest, wchar_t *out) const {
        if (!name || !out) {
            return false;
        }
        for (const auto &pack : _packs) {
            if (__TierVisible(pack, highest) && _wcsicmp(name, pack.name.c_str()) == 0) {
                wp::copy_truncated(out, pack.path.c_str(), MAX_PATH);
                return true;
            }
        }
        if (directory) {
            for (const auto &pack : _native) {
                if (_wcsicmp(directory, pack.directory.c_str()) == 0 && _wcsicmp(name, pack.name.c_str()) == 0) {
                    wp::copy_truncated(out, pack.path.c_str(), MAX_PATH);
                    return true;
                }
            }
            if (_emptyFile && std::any_of(_linkedRoster.begin(), _linkedRoster.end(),
                                          [&](const auto &family) { return _wcsicmp(family.c_str(), name) == 0; })) {
                wp::copy_truncated(out, _emptyPath.c_str(), MAX_PATH);
                return true;
            }
        }
        return false;
    }

    int Names(const wchar_t *directory, bool highest, const wchar_t **out, int capacity) const {
        std::vector<const wchar_t *> names;
        auto append = [&](const std::wstring &name) {
            if (std::none_of(names.begin(), names.end(),
                             [&](const auto *old) { return _wcsicmp(old, name.c_str()) == 0; })) {
                names.push_back(name.c_str());
            }
        };
        for (const auto &pack : _packs) {
            if (__TierVisible(pack, highest)) {
                append(pack.name);
            }
        }
        for (const auto &pack : _native) {
            if (directory && _wcsicmp(directory, pack.directory.c_str()) == 0) {
                append(pack.name);
            }
        }
        if (directory) {
            for (const auto &family : _linkedRoster) {
                append(family);
            }
        }
        return __CopyNames(names, out, capacity);
    }

    bool ResolveRuntime(const wchar_t *mod, const wchar_t *name, wchar_t *out) const {
        for (const auto &artifact : _runtime) {
            if (_wcsicmp(artifact.mod.c_str(), mod) == 0 && _wcsicmp(artifact.name.c_str(), name) == 0) {
                wp::copy_truncated(out, artifact.path.c_str(), MAX_PATH);
                return true;
            }
        }
        return false;
    }

    bool ResolveTarget(const std::wstring &relative, wchar_t *out) const {
        if (_stockRevision) {
            for (const auto &pack : _stockPacks) {
                if (__Equal(pack.name, relative)) {
                    wp::copy_truncated(out, pack.path.c_str(), MAX_PATH);
                    return true;
                }
            }
        }
        for (const auto &pack : _packs) {
            if (pack.name.find(L'\\') != std::wstring::npos && __Equal(pack.name, relative)) {
                wp::copy_truncated(out, pack.path.c_str(), MAX_PATH);
                return true;
            }
        }
        for (const auto &route : _targets) {
            if (__Equal(route.name, relative)) {
                wp::copy_truncated(out, route.path.c_str(), MAX_PATH);
                return true;
            }
        }
        return false;
    }
