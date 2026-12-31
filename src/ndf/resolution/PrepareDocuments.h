#pragma once

namespace wrg::ndf {

inline std::uint64_t DocumentRepository::DecodedBytes(const std::shared_ptr<const ArchiveReader> &archive, const std::string &key) {
    if (!archive) {
        return 0;
    }
    const auto found = archive->Entries().find(key);
    if (found == archive->Entries().end()) {
        return 0;
    }
    std::array<std::uint8_t, 44> prefix{};
    auto bytes = std::span(prefix).first((std::min)(found->second.size, std::uint32_t{44}));
    archive->ReadRange(found->second, 0, bytes);
    return composition::DocumentCompression::DecodedSize(bytes, found->second.size);
}

inline std::uint64_t DocumentRepository::WorkingBytes(const Source &source, const std::string &key) {
    std::uint64_t bytes = 64ull * 1024 * 1024 + 24 * DecodedBytes(source.pristine, key);
    if (MemberDigest(source.pristine, key) != MemberDigest(source.effective, key)) {
        bytes += 24 * DecodedBytes(source.effective, key);
    }
    for (const auto &layer : source.layers) {
        bytes += 8ull * layer.payloadSize + layer.provenanceSize;
    }
    return bytes;
}

inline void DocumentRepository::Prepare(const std::string &family) {
    const PreparationMetrics::Scope stage(L"document-preparation");
    std::vector<std::pair<Key, std::shared_ptr<Source>>> routes;
    std::vector<std::uint64_t> costs;
    for (const auto &[key, source] : _entries) {
        if (key.first != family || source->encoded || source->prepared) {
            continue;
        }
        routes.emplace_back(key, source);
        costs.push_back(WorkingBytes(*source, key.second));
    }
    std::vector<std::vector<std::string>> failures(routes.size());
    for (std::size_t first = 0; first < routes.size();) {
        const auto budget = PreparationWorkers::Budget();
        std::size_t count = 1;
        auto estimate = costs[first];
        while (count < 4 && first + count < routes.size() && estimate <= budget &&
               costs[first + count] <= budget - estimate) {
            estimate += costs[first + count++];
        }
        PreparationWorkers::Run(std::span(costs).subspan(first, count), [&](std::size_t index) {
            const auto &[key, source] = routes[first + index];
            try {
                source->prepared = ResolveSource(key, *source);
                if (source->prepared->encoded.empty()) {
                    throw std::runtime_error("Empty composed NDF document");
                }
            } catch (const std::bad_alloc &) {
                source->prepared.reset();
                MEMORYSTATUSEX memory{};
                memory.dwLength = sizeof(memory);
                std::string detail = "NDF preparation exhausted process memory";
                if (GlobalMemoryStatusEx(&memory)) {
                    detail += " - free virtual bytes " + std::to_string(memory.ullAvailVirtual);
                }
                throw std::runtime_error(detail + " | " + SourceContext(key, *source));
            } catch (const composition::CompositionConflict &error) {
                auto &details = failures[first + index];
                details.reserve(error.Details().size());
                const auto context = SourceContext(key, *source);
                for (const auto &detail : error.Details()) {
                    details.push_back(detail + " | " + context);
                }
                source->prepared.reset();
            } catch (const std::exception &error) {
                failures[first + index].push_back(std::string(error.what()) + " | " + SourceContext(key, *source));
                source->prepared.reset();
            }
        });
        for (std::size_t index = first; index < first + count; ++index) {
            const auto &[key, source] = routes[index];
            if (!failures[index].empty()) {
                continue;
            }
            auto &prepared = *source->prepared;
            const auto remaining = MAXIMUM_RESIDENT_BYTES - _residentBytes;
            if (prepared.encoded.size() <= remaining && prepared.encoded.capacity() > remaining) {
                Bytes compact(prepared.encoded.begin(), prepared.encoded.end());
                prepared.encoded.swap(compact);
            }
            if (prepared.encoded.empty() || prepared.encoded.capacity() > remaining) {
                source->prepared.reset();
                throw std::runtime_error("Changed NDF allocations exceed the 512 MiB session residency budget | " +
                                         SourceContext(key, *source));
            }
            _residentBytes += prepared.encoded.capacity();
        }
        first += count;
    }
    std::vector<std::string> conflicts;
    for (auto &details : failures) {
        for (auto &detail : details) {
            CompositionDiagnostic(detail);
            conflicts.push_back(std::move(detail));
        }
    }
    if (!conflicts.empty()) {
        throw composition::CompositionConflict(std::move(conflicts));
    }
}

}
