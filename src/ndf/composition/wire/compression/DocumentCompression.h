#pragma once

#include "../ByteWriter.h"
#include "ZlibDecoder.h"
#include "ZlibEncoder.h"
#include "../../../diagnostics/PreparationMetrics.h"

namespace wrg::ndf::composition {

class DocumentCompression final {
public:
    static std::vector<std::uint8_t> Decode(std::vector<std::uint8_t> bytes) {
        if (Encoding(bytes) == 0) {
            const PreparationMetrics::Scope stage(L"decode", bytes.size());
            return bytes;
        }
        return Decode(std::span<const std::uint8_t>(bytes));
    }

    static std::vector<std::uint8_t> Decode(std::span<const std::uint8_t> bytes) {
        const PreparationMetrics::Scope stage(L"decode", bytes.size());
        if (bytes.size() > 512u * 1024u * 1024u) {
            throw std::runtime_error("Encoded NDF document exceeds the native size limit");
        }
        ByteReader reader(bytes);
        if (reader.Text(4) != "EUG0") {
            throw std::runtime_error("Invalid NDF compression header");
        }
        reader.Read(4);
        if (reader.Text(4) != "CNDF") {
            throw std::runtime_error("Invalid NDF document tag");
        }
        const auto encoding = reader.Word();
        reader.Read(24);
        if (encoding == 0) {
            return {bytes.begin(), bytes.end()};
        }
        const auto length = reader.Word();
        if (length > 512 * 1024 * 1024 - 40) {
            throw std::runtime_error("NDF decompression exceeds the document size limit");
        }
        std::vector<std::uint8_t> output(bytes.begin(), bytes.begin() + 40);
        output.reserve(40 + length);
        ByteWriter::SetWord(output, 12, 0);
        auto body = reader.Read(reader.Remaining());
        if (encoding == 0x80 || encoding == 3) {
            ZlibDecoder::Decode(body, output, length, encoding == 0x80);
        } else if (encoding == 1) {
            __Lz4(body, output, length);
        } else {
            throw std::runtime_error("Native patcher does not support this NDF compression encoding");
        }
        return output;
    }

    static std::vector<std::uint8_t> Encode(std::vector<std::uint8_t> document) {
        const PreparationMetrics::Scope stage(L"compression", document.size());
        auto bytes = std::span<const std::uint8_t>(document);
        if (bytes.size() < 40) {
            throw std::runtime_error("Cannot encode a truncated native NDF document");
        }
        const auto body = bytes.subspan(40);
        auto compressed = ZlibEncoder::Encode(body);
        if (compressed.size() + 4 >= body.size()) {
            return document;
        }
        ByteWriter output;
        output.Bytes(bytes.first(40));
        output.Patch(12, 0x80);
        output.Word(ByteWriter::Size(body.size()));
        output.Bytes(compressed);
        return std::move(output).Finish();
    }

    static bool Uncompressed(std::span<const std::uint8_t> bytes) { return Encoding(bytes) == 0; }

    static std::uint64_t DecodedSize(std::span<const std::uint8_t> prefix, std::uint32_t encodedSize) {
        const auto encoding = Encoding(prefix);
        if (encoding == 0) { return encodedSize; }
        ByteReader reader(prefix);
        reader.Read(40);
        const auto length = reader.Word();
        if (length > 512u * 1024u * 1024u - 40) {
            throw std::runtime_error("NDF decompression exceeds the document size limit");
        }
        return std::uint64_t{40} + length;
    }

private:
    static std::uint32_t Encoding(std::span<const std::uint8_t> bytes) {
        if (bytes.size() > 512u * 1024u * 1024u) {
            throw std::runtime_error("Encoded NDF document exceeds the native size limit");
        }
        ByteReader reader(bytes);
        if (reader.Text(4) != "EUG0") { throw std::runtime_error("Invalid NDF compression header"); }
        reader.Read(4);
        if (reader.Text(4) != "CNDF") { throw std::runtime_error("Invalid NDF document tag"); }
        const auto encoding = reader.Word();
        reader.Read(24);
        return encoding;
    }

    static std::size_t __Length(ByteReader& reader, unsigned value, std::size_t limit) {
        std::size_t total = value;
        if (value == 15) {
            unsigned extra = 0;
            do {
                extra = reader.Byte();
                total += extra;
                if (total > limit) {
                    throw std::runtime_error("NDF LZ4 token exceeds decoded extent");
                }
            } while (extra == 255);
        }
        return total;
    }

    static void __Lz4(std::span<const std::uint8_t> data, std::vector<std::uint8_t>& output, std::size_t length) {
        ByteReader reader(data);
        const auto start = output.size();
        const auto limit = start + length;
        while (reader.Remaining()) {
            const auto token = reader.Byte();
            auto literal = __Length(reader, token >> 4, limit - output.size());
            if (literal > limit - output.size()) {
                throw std::runtime_error("NDF LZ4 literals exceed the decoded extent");
            }
            auto bytes = reader.Read(literal);
            output.insert(output.end(), bytes.begin(), bytes.end());
            if (!reader.Remaining()) {
                break;
            }
            const unsigned low = reader.Byte();
            const unsigned distance = low | (static_cast<unsigned>(reader.Byte()) << 8);
            const auto count = __Length(reader, token & 15, limit - output.size()) + 4;
            if (!distance || distance > output.size() - start || count > limit - output.size()) {
                throw std::runtime_error("Invalid NDF LZ4 back-reference");
            }
            for (std::size_t index = 0; index < count; ++index) {
                const auto byte = output[output.size() - distance];
                output.push_back(byte);
            }
        }
        if (output.size() != limit) {
            throw std::runtime_error("Invalid NDF LZ4 decoded extent");
        }
    }
};

}
