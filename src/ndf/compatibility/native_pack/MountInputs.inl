    void __Fingerprint(std::span<const std::uint8_t> bytes) {
        const auto size = composition::ByteWriter::Size(bytes.size());
        const std::array<std::uint8_t, 4> length{static_cast<std::uint8_t>(size), static_cast<std::uint8_t>(size >> 8),
                                                 static_cast<std::uint8_t>(size >> 16),
                                                 static_cast<std::uint8_t>(size >> 24)};
        _fingerprint.Update(length);
        if (!bytes.empty()) {
            _fingerprint.Update(bytes);
        }
    }

    void __Fingerprint(std::string_view text) {
        __Fingerprint(std::span(reinterpret_cast<const std::uint8_t *>(text.data()), text.size()));
    }

    const Input &__Archive(const std::wstring &path, const LockedPath &root) {
        if (auto found = _inputs.find(path); found != _inputs.end()) {
            return found->second;
        }
        auto archive = std::make_shared<ArchiveReader>(path, root);
        auto digest = archive->Digest();
        return _inputs.emplace(path, Input{std::move(archive), digest, path}).first->second;
    }

    const Input *__Stock(const std::string &path, const std::string &family) {
        const bool standalone = family.find('/') != std::string::npos;
        if (path.empty() && standalone) {
            return nullptr;
        }
        auto key = LayerPath::Lower(path);
        auto expected = LayerPath::Lower(family);
        if (standalone ? key != expected : (!key.starts_with("data/wargame/pc/") || !key.ends_with("/" + expected))) {
            throw std::runtime_error("Pristine carrier is outside the declared game content path: " + path);
        }
        const auto content = LayerPath::Child(
            _gameDirectory, standalone && expected.starts_with("maps/") ? "Maps/WarGame/PC" : "Data/WarGame/PC");
        const LockedPath stock(content, true);
        stock.RequireInside(_game);
        return &__Archive(LayerPath::Child(_gameDirectory, path), stock);
    }

    std::vector<std::uint8_t> __Read(const std::wstring &path, const LockedPath &root, std::uint32_t maximum) {
        const auto source = std::make_shared<ArchiveFile>(path);
        source->RequireInside(root);
        _leases.push_back(source);
        if (source->Length() > maximum) {
            throw std::runtime_error("Layered document or rules exceed the input limit");
        }
        auto bytes = source->Read(0, source->Length());
        const auto digest = Sha256::Digest(bytes);
        __Fingerprint(digest);
        return bytes;
    }

    static bool PrimaryTarget(const std::wstring &path) {
        const std::wstring prefix = L"Data\\WarGame\\PC\\";
        if (path.size() <= prefix.size() || _wcsnicmp(path.c_str(), prefix.c_str(), prefix.size()) != 0) {
            return false;
        }
        const auto tail = path.substr(prefix.size());
        const auto slash = tail.find(L'\\');
        return slash != std::wstring::npos && slash != 0 &&
               tail.substr(0, slash).find_first_not_of(L"0123456789") == std::wstring::npos &&
               _wcsicmp(tail.c_str() + slash + 1, L"NDF_Win.dat") == 0;
    }

    std::wstring RelativeGamePath(const std::wstring &path) const {
        const auto relative = std::filesystem::path(path).lexically_relative(_gameDirectory).wstring();
        LayerPath::Relative(wrg::mods::MetadataFile::Utf8(relative.c_str()));
        return relative;
    }

    std::pair<std::shared_ptr<const void>, Digest> Pin(const std::wstring &path) {
        if (auto found = _inputs.find(path); found != _inputs.end()) {
            return {found->second.archive, found->second.digest};
        }
        if (auto found = _auxiliary.find(path); found != _auxiliary.end()) {
            return {found->second.file, found->second.digest};
        }
        auto file = std::make_shared<ArchiveFile>(path);
        file->RequireInside(_game);
        if (_wcsicmp(std::filesystem::path(path).extension().c_str(), L".dat") == 0 && file->Length() >= 4) {
            const auto prefix = file->Read(0, 4);
            if (std::equal(prefix.begin(), prefix.end(), "edat")) {
                const auto &input = __Archive(path, _game);
                return {input.archive, input.digest};
            }
        }
        const auto digest = file->Digest();
        auto found = _auxiliary.emplace(path, Auxiliary{std::move(file), digest}).first;
        return {found->second.file, found->second.digest};
    }

    const Input *EffectiveDocument(const std::string &family, const std::string &key, const Input *pristine) {
        if (!_effective) {
            return pristine;
        }
        const auto paths = _effective->Archives(family);
        const bool complete = family == "NDF_Win.dat" || family.find('/') != std::string::npos;
        for (auto path = paths.rbegin(); path != paths.rend(); ++path) {
            const auto &input = __Archive(*path, _game);
            if (complete || input.archive->Entries().contains(key)) {
                __Fingerprint("effective-document");
                __Fingerprint(family);
                __Fingerprint(key);
                __Fingerprint(input.digest);
                return &input;
            }
        }
        __Fingerprint("absent-effective-document");
        __Fingerprint(family);
        __Fingerprint(key);
        return nullptr;
    }
