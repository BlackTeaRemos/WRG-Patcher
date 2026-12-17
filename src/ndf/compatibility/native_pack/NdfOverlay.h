#pragma once

#include "ArchiveFile.h"
#include "LayerPath.h"
#include "OverlayFormat.h"
#include "OverlayRecord.h"

namespace wrg::ndf {

class NdfOverlay final {
public:
    std::string baseline;
    std::vector<OverlayRecord> records;

    explicit NdfOverlay(const ArchiveFile &archive, const std::string &owner, bool dependent) {
        const auto headerBytes = archive.Read(0, overlay::HEADER_BYTES);
        composition::ByteReader header(headerBytes);
        if (header.Text(overlay::MAGIC.size()) != overlay::MAGIC) {
            throw std::runtime_error("Unsupported NDAF signature");
        }
        const auto indexStart = header.Word();
        if (indexStart < overlay::HEADER_BYTES || indexStart > archive.Length() ||
            archive.Length() - indexStart > overlay::MAX_INDEX_BYTES) {
            throw std::runtime_error("Invalid NDAF index extent");
        }
        const auto indexBytes = archive.Read(indexStart, archive.Length() - indexStart);
        composition::ByteReader index(indexBytes);
        if (index.Word() != (dependent ? overlay::DEPENDENT : overlay::INDEPENDENT)) {
            throw std::runtime_error("Incompatible NDAF package format");
        }
        if (__Text(index) != owner) {
            throw std::runtime_error("NDAF layer identity mismatch");
        }
        baseline = LayerPath::Relative(__Text(index));
        const auto count = index.Count(20);
        if (count > overlay::MAX_RECORDS) {
            throw std::runtime_error("Too many NDAF records");
        }
        records.reserve(count);
        auto offset = overlay::HEADER_BYTES;
        for (std::size_t position = 0; position < count; ++position) {
            auto family = LayerPath::Family(__Text(index));
            auto member = LayerPath::Member(__Text(index));
            auto carrier = __Text(index);
            if (!carrier.empty()) {
                carrier = LayerPath::Relative(std::move(carrier));
            } else if (family.find('/') == std::string::npos) {
                throw std::runtime_error("Missing NDAF carrier");
            }
            const auto payloadSize = index.Word();
            const auto provenanceSize = index.Word();
            if (!payloadSize || provenanceSize < 32 || provenanceSize > overlay::MAX_RECORD_BYTES ||
                payloadSize > overlay::MAX_RECORD_BYTES - provenanceSize ||
                payloadSize + provenanceSize > indexStart - offset) {
                throw std::runtime_error("Invalid NDAF record extent");
            }
            records.push_back({std::move(family), std::move(member), std::move(carrier),
                               offset, payloadSize, provenanceSize});
            offset += payloadSize + provenanceSize;
        }
        index.Finish();
        if (offset != indexStart) {
            throw std::runtime_error("Unclaimed NDAF payload bytes");
        }
    }

private:
    static std::string __Text(composition::ByteReader &index) {
        const auto length = index.Word();
        if (length > 4096) {
            throw std::runtime_error("NDAF text exceeds the input limit");
        }
        auto text = index.Text(length);
        if (text.find('\\') != std::string::npos) {
            throw std::runtime_error("Noncanonical NDAF path");
        }
        return text;
    }
};

}
