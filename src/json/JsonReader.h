#pragma once

#include "JsonStringReader.h"
#include "validation/JsonEncodingValidator.h"
#include "validation/JsonNumberValidator.h"
#include "validation/JsonSyntaxValidator.h"

class JsonReader {
public:
    explicit JsonReader(std::string_view text) : _text(text) {
        JsonEncodingValidator::Validate(text);
        if (_text.starts_with("\xEF\xBB\xBF")) {
            _position = 3;
        }
    }

    bool Consume(char expected) {
        __SkipWhitespace();
        if (_position < _text.size() && _text[_position] == expected) {
            ++_position;
            return true;
        }
        return false;
    }

    void Expect(char expected) { JsonSyntaxValidator::ValidateToken(Consume(expected)); }

    std::string ReadString() {
        __SkipWhitespace();
        return JsonStringReader::Read(_text, _position);
    }

    unsigned char ReadByte() {
        __SkipWhitespace();
        const auto begin = _position;
        unsigned value = 0;
        while (_position < _text.size() && _text[_position] >= '0' && _text[_position] <= '9') {
            value = value * 10 + static_cast<unsigned>(_text[_position++] - '0');
            if (value > 255) {
                throw std::runtime_error("JSON byte exceeds its numeric range");
            }
        }
        if (_position == begin || (_position - begin > 1 && _text[begin] == '0')) {
            throw std::runtime_error("Invalid JSON byte");
        }
        return static_cast<unsigned char>(value);
    }

    void ReadNull() {
        __SkipWhitespace();
        __ReadLiteral("null");
    }

    bool ReadBoolean() {
        __SkipWhitespace();
        JsonSyntaxValidator::ValidateValue(_text, _position);
        const bool value = _text[_position] == 't';
        __ReadLiteral(value ? "true" : "false");
        return value;
    }

    std::string ReadInteger() {
        __SkipWhitespace();
        const auto begin = _position;
        JsonNumberValidator::Validate(_text, _position);
        auto value = std::string(_text.substr(begin, _position - begin));
        if (value.find_first_of(".eE") != std::string::npos) {
            throw std::runtime_error("Semantic manifest numbers must be integers");
        }
        return value == "-0" ? "0" : value;
    }

    char ValueKind() {
        __SkipWhitespace();
        JsonSyntaxValidator::ValidateValue(_text, _position);
        return _text[_position];
    }

    bool NextMember(bool &first, std::string &name) {
        if (Consume('}')) {
            return false;
        }
        if (!first) {
            Expect(',');
        }
        name = ReadString();
        Expect(':');
        first = false;
        return true;
    }

    bool NextElement(bool &first) {
        if (Consume(']')) {
            return false;
        }
        if (!first) {
            Expect(',');
        }
        first = false;
        return true;
    }

    std::string ReadRawValue() {
        __SkipWhitespace();
        const auto start = _position;
        SkipValue();
        return std::string(_text.substr(start, _position - start));
    }

    void SkipValue(unsigned int depth = 0) {
        JsonSyntaxValidator::ValidateDepth(depth);
        __SkipWhitespace();
        JsonSyntaxValidator::ValidateValue(_text, _position);
        char character = _text[_position];
        if (character == '"') {
            ReadString();
        } else if (character == '{') {
            Expect('{');
            bool first = true;
            std::string name;
            while (NextMember(first, name)) {
                SkipValue(depth + 1);
            }
        } else if (character == '[') {
            Expect('[');
            bool first = true;
            while (NextElement(first)) {
                SkipValue(depth + 1);
            }
        } else if (character == 't') {
            __ReadLiteral("true");
        } else if (character == 'f') {
            __ReadLiteral("false");
        } else if (character == 'n') {
            __ReadLiteral("null");
        } else {
            JsonNumberValidator::Validate(_text, _position);
        }
    }

    void Finish() {
        __SkipWhitespace();
        JsonSyntaxValidator::ValidateComplete(_text, _position);
    }

private:
    void __SkipWhitespace() {
        while (_position < _text.size()) {
            char character = _text[_position];
            if (character != ' ' && character != '\t' && character != '\r' && character != '\n') {
                break;
            }
            ++_position;
        }
    }

    void __ReadLiteral(std::string_view literal) {
        JsonSyntaxValidator::ValidateLiteral(_text, _position, literal);
        _position += literal.size();
    }

    std::string_view _text;
    std::size_t _position = 0;
};
