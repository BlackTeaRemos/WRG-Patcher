#pragma once

#include "model/LayerComposer.h"
#include "model/StageIdentity.h"
#include "wire/DocumentReader.h"
#include "wire/DocumentWriter.h"
#include "wire/compression/DocumentCompression.h"
#include <functional>

namespace wrg::ndf::composition {

class StageResolver final {
public:
    using Bytes = std::vector<std::uint8_t>;
    using Derivation = std::function<void(std::size_t, LayerDelta &, const Document *,
                                          const std::optional<LayerDelta::Digest> &)>;

    static Document Compose(std::optional<Bytes> pristineBytes, std::optional<Bytes> effectiveBytes,
                          std::vector<LayerDelta> &layers, const std::string &baselineOwner,
                          const Derivation &derive) {
        if (layers.size() > 32) {
            throw std::runtime_error("NDF stage exceeds the supported layer count");
        }
        std::optional<std::string> documentPath;
        for (const auto &layer : layers) {
            auto path = layer.path;
            for (auto &character : path) {
                if (character == '\\') {
                    character = '/';
                } else if (character >= 'A' && character <= 'Z') {
                    character = static_cast<char>(character + 'a' - 'A');
                }
            }
            if (path.empty() || (documentPath && *documentPath != path)) {
                throw std::runtime_error("NDF parent stages name different documents");
            }
            documentPath = std::move(path);
        }
        std::optional<Document> pristine;
        std::optional<LayerDelta::Digest> pristineDigest;
        std::optional<Document> current;
        bool pristineStage = false;
        if (pristineBytes) {
            *pristineBytes = DocumentCompression::Decode(std::move(*pristineBytes));
            pristineDigest = Sha256::Digest(*pristineBytes);
            pristine = DocumentReader::Read(*pristineBytes);
        }
        if (effectiveBytes) {
            *effectiveBytes = DocumentCompression::Decode(std::move(*effectiveBytes));
            if (baselineOwner.empty() && (!pristineBytes || *effectiveBytes != *pristineBytes)) {
                throw std::runtime_error("Effective NDF source requires an explicit physical parent identity");
            }
            current = DocumentReader::Read(*effectiveBytes);
            pristineStage = pristineBytes && *effectiveBytes == *pristineBytes;
            if (!baselineOwner.empty() && (!pristineBytes || *effectiveBytes != *pristineBytes)) {
                StageIdentity::Source(*current, baselineOwner, Sha256::Digest(*effectiveBytes));
            }
        } else if (baselineOwner.empty()) {
            current = pristine;
            pristineStage = current.has_value();
        }
        pristineBytes.reset();
        effectiveBytes.reset();
        std::set<std::string> owners;
        for (std::size_t index = 0; index < layers.size();) {
            auto &layer = layers[index];
            if (!owners.insert(layer.modId).second) {
                throw std::runtime_error("Duplicate NDF mod identity in resolved parent stages");
            }
            if (layer.format == 2) {
                if (!layer.declaredBaseline || layer.declaredBaseline != layer.admittedBaseline) {
                    throw std::runtime_error("Dependent NDF parent-stack digest differs from admission");
                }
                std::optional<LayerDelta::Digest> stageDigest;
                if (layer.admittedIdentity) {
                    if (current) {
                        stageDigest =
                            Sha256::Digest(DocumentWriter::Write(*current, DocumentWriter::Purpose::STAGE_IDENTITY));
                    } else if (*layer.admittedIdentity != StageIdentity::EmptyMapDigest()) {
                        throw std::runtime_error("Absent dependent NDF stage has no explicit absence identity");
                    }
                } else {
                    RequireImplicitPristine(pristine ? &*pristine : nullptr,
                                            current ? &*current : nullptr, pristineStage);
                    if (current) {
                        stageDigest = pristineDigest;
                    }
                }
                derive(index, layer, current ? &*current : nullptr, stageDigest);
                if (layer.baseline != stageDigest) {
                    throw std::runtime_error("Dependent NDF document does not match its exact resolved parent stage");
                }
                if (current && layer.admittedIdentity &&
                    *layer.admittedIdentity != Sha256::Digest(StageIdentity::Sidecar(*current))) {
                    throw std::runtime_error(
                        "Dependent NDF semantic identity table differs from its declared parent stage");
                }
                current = LayerComposer::ComposeDependent(current ? &*current : nullptr, layer);
                pristineStage = false;
                ++index;
                continue;
            }
            const auto first = index++;
            while (index < layers.size() && layers[index].format == 1) {
                if (!owners.insert(layers[index].modId).second) {
                    throw std::runtime_error("Duplicate NDF mod identity in resolved parent stages");
                }
                ++index;
            }
            if (first == 0 && !baselineOwner.empty() && bool(current) != bool(pristine)) {
                throw std::runtime_error(
                    "Independent NDF content conflicts with effective document creation or removal");
            }
            for (auto position = first; position < index; ++position) {
                derive(position, layers[position], pristine ? &*pristine : nullptr, pristineDigest);
            }
            const auto independent = std::span(layers).subspan(first, index - first);
            if (current && pristine && (!baselineOwner.empty() || first != 0)) {
                StageIdentity::Internalize(*current);
                BaselineIdentity reconciliation(*pristine, *current);
                current =
                    LayerComposer::Compose(&*pristine, pristineDigest, independent, &*current, &reconciliation);
            } else if (current && !pristine) {
                throw std::runtime_error(
                    "Independent NDF layers cannot claim a document introduced by a physical baseline");
            } else {
                current =
                    LayerComposer::Compose(pristine ? &*pristine : nullptr, pristineDigest, independent);
            }
            pristineStage = false;
        }
        if (!current) {
            throw std::runtime_error("NDF parent stage has no document or creation delta");
        }
        DocumentWriter::Validate(*current);
        return std::move(*current);
    }

private:
    static void RequireImplicitPristine(const Document *pristine, const Document *current, bool pristineStage) {
        if (!current) {
            if (pristine) {
                throw std::runtime_error("Dependent NDF declaration omits a document removed by its parents");
            }
            return;
        }
        if (!pristine || !pristineStage) {
            throw std::runtime_error("Dependent NDF declaration omits a composed or introduced parent document");
        }
        if (current->objects.size() != pristine->objects.size() ||
            !std::equal(current->objects.begin(), current->objects.end(), pristine->objects.begin(),
                        [](const auto &object, const auto &original) {
                            return object.first.kind == ObjectIdentity::Kind::VANILLA && object.first == original.first;
                        })) {
            throw std::runtime_error("Implicit pristine NDF stage does not retain its original Vanilla identities");
        }
    }
};

}
