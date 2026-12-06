#pragma once

#include "model/BaselineIdentity.h"
#include "model/CompositionConflict.h"
#include "model/LayerComposer.h"
#include "wire/compression/DocumentCompression.h"
#include "wire/DocumentReader.h"
#include "wire/DocumentWriter.h"
#include "wire/DocumentEmissionValidation.h"
#include "wire/LayerDeltaReader.h"
#include "../compatibility/native_pack/LayerPath.h"
#include "../diagnostics/PreparationMetrics.h"
#include "../../extensions/trust/Sha256.h"
#include <functional>

namespace wrg::ndf::composition {

class DocumentResolver final {
public:
    using Bytes = std::vector<std::uint8_t>;
    using Observer = std::function<void(const Document *, const Document *, const Document &,
                                        const std::vector<LayerDelta> &, bool)>;

    static Bytes Resolve(std::optional<Bytes> baseline, const std::vector<LayerDelta> &layers,
                         const Observer &observer = {}) {
        return ResolveSources(std::move(baseline), std::nullopt, layers, false, observer, Output::DECODED);
    }

    static Bytes Resolve(std::optional<Bytes> pristine, std::optional<Bytes> effective,
                         const std::vector<LayerDelta> &layers, const Observer &observer = {}) {
        return ResolveSources(std::move(pristine), std::move(effective), layers, true, observer, Output::DECODED);
    }

    static Bytes ResolveEncoded(std::optional<Bytes> baseline, const std::vector<LayerDelta> &layers,
                                const Observer &observer = {}) {
        return ResolveSources(std::move(baseline), std::nullopt, layers, false, observer, Output::ENCODED);
    }

    static Bytes ResolveEncoded(std::optional<Bytes> pristine, std::optional<Bytes> effective,
                                const std::vector<LayerDelta> &layers, const Observer &observer = {}) {
        return ResolveSources(std::move(pristine), std::move(effective), layers, true, observer, Output::ENCODED);
    }

    static void Inspect(std::optional<Bytes> baseline, const std::vector<LayerDelta> &layers,
                        const Observer &observer = {}) {
        ResolveSources(std::move(baseline), std::nullopt, layers, false, observer, Output::INSPECTION);
    }

    static void Inspect(std::optional<Bytes> pristine, std::optional<Bytes> effective,
                        const std::vector<LayerDelta> &layers, const Observer &observer = {}) {
        ResolveSources(std::move(pristine), std::move(effective), layers, true, observer, Output::INSPECTION);
    }

private:
    using Digest = LayerDelta::Digest;
    enum class Output { DECODED, ENCODED, INSPECTION };

    static std::string SourceContext(const std::vector<LayerDelta> &layers) {
        std::string result = "document=" + layers.front().path + " layers=[";
        for (std::size_t index = 0; index < layers.size(); ++index) {
            if (index) {
                result += ", ";
            }
            result += layers[index].modId;
        }
        return result + "] ";
    }

    static bool Compressed(const Bytes &bytes) {
        return bytes.size() >= 16 && (bytes[12] || bytes[13] || bytes[14] || bytes[15]);
    }

    static Bytes ResolveSources(std::optional<Bytes> pristine, std::optional<Bytes> effective,
                                const std::vector<LayerDelta> &layers, bool selectedBaseline, const Observer &observer,
                                Output output) {
        const bool hasPristine = pristine.has_value();
        const bool hasEffective = effective.has_value();
        const bool sameSource = selectedBaseline && pristine && effective && *pristine == *effective;
        const bool changed = std::any_of(layers.begin(), layers.end(), [](const auto &layer) {
            return !layer.classes.empty() || !layer.properties.empty() || !layer.objects.empty() ||
                   !layer.exports.empty() || !layer.topology.empty();
        });
        std::optional<Bytes> encoded;
        std::optional<Digest> digest;
        std::optional<Document> reference;
        std::optional<Document> document;
        auto decode = [&](std::optional<Bytes> &source, bool retain) {
            if (retain && Compressed(*source)) {
                encoded = std::move(*source);
                *source = DocumentCompression::Decode(std::span<const std::uint8_t>(*encoded));
            } else {
                *source = DocumentCompression::Decode(std::move(*source));
            }
        };
        if (pristine) {
            decode(pristine, output == Output::ENCODED && !changed && !selectedBaseline);
            {
                PreparationMetrics::Scope scope(L"pristine-digest", pristine->size());
                digest = Sha256::Digest(*pristine);
            }
            PreparationMetrics::Scope scope(L"parse", pristine->size());
            reference = DocumentReader::Read(*pristine);
        }
        if (selectedBaseline && effective) {
            if (sameSource) {
                if (output == Output::ENCODED && !changed) {
                    encoded = std::move(*effective);
                }
                effective.reset();
            } else {
                decode(effective, output == Output::ENCODED && !changed);
                if (!pristine || *effective != *pristine) {
                    PreparationMetrics::Scope scope(L"parse", effective->size());
                    document = DocumentReader::Read(*effective);
                }
            }
        }
        const bool exactTopology =
            (!reference ||
             (reference->originalTopologyCanonical && reference->originalRootCount == reference->topology.size())) &&
            (!document ||
             (document->originalTopologyCanonical && document->originalRootCount == document->topology.size()));
        const bool hasSelected = selectedBaseline ? hasEffective : hasPristine;
        if (changed || output == Output::INSPECTION) {
            pristine.reset();
            effective.reset();
        }
        auto unchanged = [&]() -> Bytes {
            if (output == Output::INSPECTION) {
                return {};
            }
            auto &bytes = encoded ? encoded : selectedBaseline && !sameSource ? effective : pristine;
            return std::move(*bytes);
        };
        if (layers.empty()) {
            if (!hasSelected) {
                throw std::runtime_error("NDF resolution requires an effective baseline or a creation delta");
            }
            const auto &resolved = document ? *document : *reference;
            {
                PreparationMetrics::Scope scope(L"validate");
                DocumentWriter::Validate(resolved);
            }
            if (observer) {
                observer(reference ? &*reference : nullptr, &resolved, resolved, layers, exactTopology);
            }
            return unchanged();
        }
        const auto path = LayerPath::Lower(LayerPath::Member(layers.front().path));
        for (const auto &layer : layers) {
            if (LayerPath::Lower(LayerPath::Member(layer.path)) != path) {
                throw std::runtime_error("NDF layer member paths disagree");
            }
            if (layer.baseline != digest) {
                throw std::runtime_error("NDF layer does not match its exact pristine reference digest");
            }
        }
        if (selectedBaseline && hasPristine != hasEffective) {
            throw std::runtime_error(hasPristine
                                         ? "Effective NDF baseline removed a document required by layered content"
                                         : "NDF creation conflicts with a document added by the effective baseline");
        }
        if (hasSelected && !changed) {
            LayerComposer::ValidateUnchanged(reference ? &*reference : nullptr, digest, layers);
            const auto &observed = document ? *document : *reference;
            {
                PreparationMetrics::Scope scope(L"validate");
                DocumentWriter::Validate(observed);
            }
            if (observer) {
                observer(reference ? &*reference : nullptr, &observed, observed, layers, exactTopology);
            }
            return unchanged();
        }
        std::optional<BaselineIdentity> reconciliation;
        Document resolved;
        try {
            if (document && reference) {
                PreparationMetrics::Scope scope(L"identity-align");
                BaselineIdentity::Separate(*document);
                reconciliation.emplace(*reference, *document);
            }
            PreparationMetrics::Scope scope(L"compose");
            resolved =
                LayerComposer::Compose(reference ? &*reference : nullptr, digest, layers,
                                       document ? &*document : nullptr, reconciliation ? &*reconciliation : nullptr);
        } catch (const CompositionConflict &error) {
            auto details = error.Details();
            const auto context = SourceContext(layers);
            for (auto &detail : details) {
                detail = context + detail;
            }
            throw CompositionConflict(std::move(details));
        } catch (const std::exception &error) {
            throw CompositionConflict({SourceContext(layers) + error.what()});
        }
        reconciliation.reset();
        if (observer) {
            observer(reference ? &*reference : nullptr,
                     document    ? &*document
                     : reference ? &*reference
                                 : nullptr,
                     resolved, layers,
                     exactTopology && std::is_sorted(resolved.topology.begin(), resolved.topology.end()));
        }
        if (output == Output::INSPECTION) {
            PreparationMetrics::Scope scope(L"validate");
            DocumentWriter::Validate(resolved);
            return {};
        }
        reference.reset();
        document.reset();
        Bytes bytes;
        {
            PreparationMetrics::Scope scope(L"serialize");
            bytes = DocumentWriter::Write(resolved);
        }
        {
            PreparationMetrics::Scope scope(L"validate-emission", bytes.size());
            DocumentEmissionValidation::Check(resolved, bytes);
        }
        if (output != Output::ENCODED) {
            return bytes;
        }
        resolved = {};
        const auto size = bytes.size();
        const auto emissionDigest = Sha256::Digest(bytes);
        auto encodedBytes = DocumentCompression::Encode(std::move(bytes));
        const auto decodedBytes = DocumentCompression::Decode(std::span<const std::uint8_t>(encodedBytes));
        if (decodedBytes.size() != size || Sha256::Digest(decodedBytes) != emissionDigest) {
            throw std::runtime_error("Composed NDF compression readback differs");
        }
        return encodedBytes;
    }
};

}
