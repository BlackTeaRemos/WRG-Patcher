#pragma once

#include "Report.h"
#include "../composition/wire/ByteWriter.h"
#include <algorithm>
#include <array>
#include <optional>

namespace wrg::ndf::classification {

struct DocumentEvidence {
    using Digest = std::array<std::uint8_t, 32>;
    static constexpr std::uint32_t FORMAT_VERSION = 1;
    static constexpr std::uint32_t RULE_VERSION = 2;
    static constexpr std::uint32_t PROJECTION_VERSION = 2;
    static constexpr std::size_t MAXIMUM_BYTES = 16 * 1024 * 1024;

    struct Layer {
        std::string modId;
        Report report;
        Report strictReport;
    };

    std::uint32_t dependencies = 0;
    bool exactTopology = true;
    bool projectionResolved = true;
    std::optional<Digest> pristine, value, strictPristine, strictValue;
    Report report, strictReport;
    std::optional<ReportPair> baseline;
    std::vector<Layer> layers;

    std::vector<std::uint8_t> Encode() const {
        if (layers.size() > 32 || dependencies > 3) {
            throw std::runtime_error("Invalid document classification evidence");
        }
        composition::ByteWriter writer;
        writer.RawText(MAGIC);
        writer.Word(FORMAT_VERSION);
        writer.Word(RULE_VERSION);
        writer.Word(PROJECTION_VERSION);
        writer.Word(dependencies);
        writer.Word(exactTopology);
        writer.Word(projectionResolved);
        WriteDigest(writer, pristine);
        WriteDigest(writer, value);
        WriteDigest(writer, strictPristine);
        WriteDigest(writer, strictValue);
        WriteReport(writer, report);
        WriteReport(writer, strictReport);
        writer.Word(baseline.has_value());
        if (baseline) {
            WriteReport(writer, baseline->report);
            WriteReport(writer, baseline->strictReport);
        }
        writer.Word(composition::ByteWriter::Size(layers.size()));
        for (const auto &layer : layers) {
            writer.Text(layer.modId);
            WriteReport(writer, layer.report);
            WriteReport(writer, layer.strictReport);
        }
        if (writer.Position() > MAXIMUM_BYTES) {
            throw std::runtime_error("Document classification evidence exceeds its bound");
        }
        return std::move(writer).Finish();
    }

    static DocumentEvidence Decode(std::span<const std::uint8_t> bytes) {
        if (bytes.size() > MAXIMUM_BYTES) {
            throw std::runtime_error("Document classification evidence exceeds its bound");
        }
        composition::ByteReader reader(bytes);
        if (reader.Text(MAGIC.size()) != MAGIC || reader.Word() != FORMAT_VERSION || reader.Word() != RULE_VERSION ||
            reader.Word() != PROJECTION_VERSION) {
            throw std::runtime_error("Unsupported document classification evidence");
        }
        DocumentEvidence result;
        result.dependencies = reader.Word();
        result.exactTopology = ReadBoolean(reader);
        result.projectionResolved = ReadBoolean(reader);
        result.pristine = ReadDigest(reader);
        result.value = ReadDigest(reader);
        result.strictPristine = ReadDigest(reader);
        result.strictValue = ReadDigest(reader);
        result.report = ReadReport(reader);
        result.strictReport = ReadReport(reader);
        if (ReadBoolean(reader)) {
            result.baseline = ReportPair{};
            result.baseline->report = ReadReport(reader);
            result.baseline->strictReport = ReadReport(reader);
        }
        const auto count = reader.Count(84);
        if (count > 32) {
            throw std::runtime_error("Invalid document classification layer count");
        }
        result.layers.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
            Layer layer;
            layer.modId = reader.Text();
            layer.report = ReadReport(reader);
            layer.strictReport = ReadReport(reader);
            result.layers.push_back(std::move(layer));
        }
        reader.Finish();
        if (result.dependencies > 3 || result.pristine.has_value() != result.strictPristine.has_value() ||
            result.value.has_value() != result.strictValue.has_value() ||
            (result.projectionResolved && !result.value) ||
            (!result.projectionResolved && (result.value || result.pristine || result.dependencies != 3 ||
                                            !result.report.unknown || !result.strictReport.unknown))) {
            throw std::runtime_error("Inconsistent document classification evidence");
        }
        return result;
    }

private:
    static constexpr std::string_view MAGIC = "WRG-NDF-EVIDENCE";

    static bool ReadBoolean(composition::ByteReader &reader) {
        const auto value = reader.Word();
        if (value > 1) {
            throw std::runtime_error("Invalid classification boolean");
        }
        return value != 0;
    }

    static void WriteDigest(composition::ByteWriter &writer, const std::optional<Digest> &digest) {
        writer.Word(digest.has_value());
        if (digest) {
            writer.Bytes(*digest);
        }
    }

    static std::optional<Digest> ReadDigest(composition::ByteReader &reader) {
        if (!ReadBoolean(reader)) {
            return std::nullopt;
        }
        Digest digest{};
        const auto bytes = reader.Read(digest.size());
        std::copy(bytes.begin(), bytes.end(), digest.begin());
        return digest;
    }

    static void WriteReport(composition::ByteWriter &writer, const Report &report) {
        const std::uint32_t flags = report.gameplay | (report.presentation << 1) | (report.unknown << 2) |
                                    (report._simulationChanged << 3) | (report._simulationUnresolved << 4) |
                                    (report._competitiveChanged << 5) | (report._competitiveUnresolved << 6);
        writer.Word(flags);
        writer.LargeWord(report.omittedEvidence);
        writer.LargeWord(report.gameplayChanges);
        writer.LargeWord(report.presentationChanges);
        writer.LargeWord(report.unknownChanges);
        writer.Word(composition::ByteWriter::Size(report.evidence.size()));
        for (const auto &evidence : report.evidence) {
            writer.Text(evidence.objectClass);
            writer.Text(evidence.propertyOwner);
            writer.Text(evidence.propertyName);
            writer.Text(evidence.reason);
            writer.Word(evidence.objectIndex);
            writer.Word(static_cast<std::uint32_t>(evidence.impact));
        }
    }

    static Report ReadReport(composition::ByteReader &reader) {
        Report report;
        const auto flags = reader.Word();
        if (flags > 127) {
            throw std::runtime_error("Invalid classification report flags");
        }
        report.gameplay = (flags & 1) != 0;
        report.presentation = (flags & 2) != 0;
        report.unknown = (flags & 4) != 0;
        report._simulationChanged = (flags & 8) != 0;
        report._simulationUnresolved = (flags & 16) != 0;
        report._competitiveChanged = (flags & 32) != 0;
        report._competitiveUnresolved = (flags & 64) != 0;
        const auto omitted = reader.LargeWord();
        if (omitted > (std::numeric_limits<std::size_t>::max)()) {
            throw std::runtime_error("Classification report exceeds the native count limit");
        }
        report.omittedEvidence = static_cast<std::size_t>(omitted);
        report.gameplayChanges = reader.LargeWord();
        report.presentationChanges = reader.LargeWord();
        report.unknownChanges = reader.LargeWord();
        const auto count = reader.Count(24);
        if (count > Report::MAX_EVIDENCE || report.gameplay != (report.gameplayChanges != 0) ||
            report.presentation != (report.presentationChanges != 0) ||
            report.unknown != (report.unknownChanges != 0) || report._competitiveChanged != report.gameplay ||
            (report.unknown && !report._competitiveUnresolved) ||
            (report._competitiveUnresolved && !report.unknown && !report.presentation) ||
            (report._simulationChanged && !report._competitiveChanged) ||
            (report._simulationUnresolved && !report._competitiveUnresolved)) {
            throw std::runtime_error("Inconsistent classification report");
        }
        report.evidence.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
            Evidence evidence;
            evidence.objectClass = reader.Text();
            evidence.propertyOwner = reader.Text();
            evidence.propertyName = reader.Text();
            evidence.reason = reader.Text();
            evidence.objectIndex = reader.Word();
            const auto impact = reader.Word();
            if (impact > static_cast<std::uint32_t>(Outcome::Unknown)) {
                throw std::runtime_error("Invalid classification report outcome");
            }
            evidence.impact = static_cast<Outcome>(impact);
            report.evidence.push_back(std::move(evidence));
        }
        return report;
    }
};

}
