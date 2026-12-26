// source_encoding.hpp - the source-file decoding step that precedes Python
// newline normalization and tokenization.
#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace max {

struct PythonSourceDecodeResult {
    std::string text;
    std::string error;
    int errorLine = 1;
};

namespace source_encoding_detail {

inline bool isCookieSpace(char c) {
    return c == ' ' || c == '\t' || c == '\f';
}

// PEP 263's cookie regex is anchored to a comment line and looks for the
// first lowercase "coding[:=]NAME" occurrence. Keep this deliberately small
// and byte-oriented: the cookie itself is ASCII syntax, even when it selects
// a legacy single-byte encoding for the rest of the file.
inline std::optional<std::string> findCookie(std::string_view line) {
    std::size_t p = 0;
    while (p < line.size() && isCookieSpace(line[p])) ++p;
    if (p == line.size() || line[p] != '#') return std::nullopt;
    std::size_t search = p + 1;
    while ((search = line.find("coding", search)) != std::string_view::npos) {
        std::size_t q = search + 6;
        if (q < line.size() && (line[q] == ':' || line[q] == '=')) {
            ++q;
            while (q < line.size() && (line[q] == ' ' || line[q] == '\t')) ++q;
            std::size_t const begin = q;
            while (q < line.size()) {
                unsigned char const c = static_cast<unsigned char>(line[q]);
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.') {
                    ++q;
                } else {
                    break;
                }
            }
            if (q != begin) return std::string(line.substr(begin, q - begin));
            return std::nullopt;
        }
        ++search;
    }
    return std::nullopt;
}

inline bool blankOrCommentLine(std::string_view line) {
    std::size_t p = 0;
    while (p < line.size() && isCookieSpace(line[p])) ++p;
    return p == line.size() || line[p] == '#' || line[p] == '\r' || line[p] == '\n';
}

inline std::string tokenizerCanonicalName(std::string_view original) {
    // This mirrors the canonical spellings CPython's tokenizer uses for its
    // special UTF-8/Latin-1 checks; other codec aliases are handled below.
    std::string enc(original.substr(0, 12));
    for (char& c : enc) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        else if (c == '_') c = '-';
    }
    if (enc == "utf-8" || enc.starts_with("utf-8-")) return "utf-8";
    if (enc == "latin-1" || enc == "iso-8859-1" || enc == "iso-latin-1" ||
        enc.starts_with("latin-1-") || enc.starts_with("iso-8859-1-") ||
        enc.starts_with("iso-latin-1-")) return "iso-8859-1";
    return std::string(original);
}

inline std::string lowerHyphenated(std::string_view original) {
    std::string out(original);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        else if (c == '_') c = '-';
    }
    return out;
}

inline bool isUtf8(std::string_view s, std::size_t& badOffset) {
    for (std::size_t i = 0; i < s.size();) {
        unsigned char const b0 = static_cast<unsigned char>(s[i]);
        if (b0 <= 0x7f) { ++i; continue; }
        if (b0 >= 0xc2 && b0 <= 0xdf) {
            if (i + 1 < s.size() && (static_cast<unsigned char>(s[i + 1]) & 0xc0) == 0x80) { i += 2; continue; }
        } else if (b0 >= 0xe0 && b0 <= 0xef) {
            if (i + 2 < s.size()) {
                unsigned char const b1 = static_cast<unsigned char>(s[i + 1]);
                unsigned char const b2 = static_cast<unsigned char>(s[i + 2]);
                bool const secondOk = (b1 & 0xc0) == 0x80 &&
                    !(b0 == 0xe0 && b1 < 0xa0) && !(b0 == 0xed && b1 >= 0xa0);
                if (secondOk && (b2 & 0xc0) == 0x80) { i += 3; continue; }
            }
        } else if (b0 >= 0xf0 && b0 <= 0xf4) {
            if (i + 3 < s.size()) {
                unsigned char const b1 = static_cast<unsigned char>(s[i + 1]);
                unsigned char const b2 = static_cast<unsigned char>(s[i + 2]);
                unsigned char const b3 = static_cast<unsigned char>(s[i + 3]);
                bool const secondOk = (b1 & 0xc0) == 0x80 &&
                    !(b0 == 0xf0 && b1 < 0x90) && !(b0 == 0xf4 && b1 > 0x8f);
                if (secondOk && (b2 & 0xc0) == 0x80 && (b3 & 0xc0) == 0x80) { i += 4; continue; }
            }
        }
        badOffset = i;
        return false;
    }
    return true;
}

inline void appendUtf8(std::string& out, char32_t cp) {
    if (cp <= 0x7f) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7ff) {
        out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else {
        out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    }
}

inline int lineAt(std::string_view s, std::size_t offset) {
    int line = 1;
    for (std::size_t i = 0; i < offset && i < s.size(); ++i) {
        if (s[i] == '\n') ++line;
    }
    return line;
}

} // namespace source_encoding_detail

// Decode a Python source file before normalizeNewlines() and lexing. This
// compiler has a deliberately explicit codec profile: UTF-8 (including a
// UTF-8 BOM), ASCII, ISO-8859-1/Latin-1, and Windows-1252 are decoded here;
// an unrecognized/unsupported coding cookie is diagnosed rather than being
// silently treated as UTF-8. The codec set can grow independently without
// changing the lexer, parser, or generated-program runtime.
[[nodiscard]] inline PythonSourceDecodeResult decodePythonSource(std::string raw) {
    using namespace source_encoding_detail;
    PythonSourceDecodeResult result;
    std::size_t const bomSize = raw.starts_with("\xEF\xBB\xBF") ? 3 : 0;
    bool const hasBom = bomSize != 0;
    if (hasBom) raw.erase(0, bomSize);

    // CPython rejects NUL anywhere in source before normal tokenization.
    if (std::size_t const nul = raw.find('\0'); nul != std::string::npos) {
        result.errorLine = lineAt(raw, nul);
        result.error = "source code cannot contain null bytes";
        result.text = std::move(raw);
        return result;
    }

    auto getLine = [&](std::size_t start) -> std::pair<std::string_view, std::size_t> {
        if (start >= raw.size()) return {{}, raw.size()};
        std::size_t end = raw.find('\n', start);
        if (end == std::string::npos) end = raw.size();
        std::size_t contentEnd = end;
        if (contentEnd > start && raw[contentEnd - 1] == '\r') --contentEnd;
        return {std::string_view(raw).substr(start, contentEnd - start), end};
    };

    auto [firstLine, firstEnd] = getLine(0);
    std::optional<std::string> cookie = findCookie(firstLine);
    int cookieLine = 1;
    if (!cookie && firstEnd < raw.size() && blankOrCommentLine(firstLine)) {
        auto [secondLine, secondEnd] = getLine(firstEnd + 1);
        (void)secondEnd;
        cookie = findCookie(secondLine);
        if (cookie) cookieLine = 2;
    }

    std::string encoding = "utf-8";
    if (cookie) {
        std::string const canonical = tokenizerCanonicalName(*cookie);
        if (hasBom && canonical != "utf-8") {
            result.error = "encoding problem: UTF-8 BOM is incompatible with declared encoding '" + *cookie + "'";
            result.errorLine = cookieLine;
            result.text = std::move(raw);
            return result;
        }
        std::string const label = lowerHyphenated(*cookie);
        if (canonical == "utf-8" || label == "utf8" || label == "cp65001" || label == "u8") {
            encoding = "utf-8";
        } else if (canonical == "iso-8859-1" || label == "latin1" || label == "l1" ||
                   label == "iso8859-1" || label == "iso8859-1" || label == "iso8859_1" ||
                   label == "cp819" || label == "ibm819" || label == "819") {
            encoding = "latin-1";
        } else if (label == "ascii" || label == "us-ascii" || label == "646" ||
                   label == "ansi-x3.4-1968" || label == "iso646-us") {
            encoding = "ascii";
        } else if (label == "cp1252" || label == "windows-1252" || label == "windows1252" ||
                   label == "x-cp1252") {
            encoding = "cp1252";
        } else {
            result.error = "unsupported source encoding '" + *cookie +
                           "' (supported: UTF-8, ASCII, Latin-1, and Windows-1252)";
            result.errorLine = cookieLine;
            result.text = std::move(raw);
            return result;
        }
    }

    if (encoding == "utf-8") {
        std::size_t badOffset = 0;
        if (!isUtf8(raw, badOffset)) {
            result.error = "invalid UTF-8 byte sequence in source";
            result.errorLine = lineAt(raw, badOffset);
            result.text = std::move(raw);
            return result;
        }
        result.text = std::move(raw);
        return result;
    }

    std::string decoded;
    decoded.reserve(raw.size() * (encoding == "ascii" ? 1 : 2));
    static constexpr std::array<char32_t, 32> cp1252High = {
        0x20ac, 0,      0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
        0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0,      0x017d, 0,
        0,      0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
        0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0,      0x017e, 0x0178,
    };
    for (std::size_t i = 0; i < raw.size(); ++i) {
        unsigned char const byte = static_cast<unsigned char>(raw[i]);
        if (encoding == "ascii") {
            if (byte > 0x7f) {
                result.error = "source byte is outside the declared ASCII encoding";
                result.errorLine = lineAt(raw, i);
                result.text = std::move(raw);
                return result;
            }
            decoded.push_back(static_cast<char>(byte));
        } else if (encoding == "cp1252" && byte >= 0x80 && byte <= 0x9f) {
            char32_t const cp = cp1252High[byte - 0x80];
            if (cp == 0) {
                result.error = "undefined byte in declared Windows-1252 source encoding";
                result.errorLine = lineAt(raw, i);
                result.text = std::move(raw);
                return result;
            }
            appendUtf8(decoded, cp);
        } else if (byte < 0x80 || encoding == "latin-1" || byte >= 0xa0) {
            if (byte < 0x80) decoded.push_back(static_cast<char>(byte));
            else appendUtf8(decoded, byte);
        } else {
            // This branch is unreachable for the declared codec profile; keep
            // it explicit in case a new codec is added without a decoder.
            result.error = "internal error decoding declared source encoding";
            result.errorLine = lineAt(raw, i);
            result.text = std::move(raw);
            return result;
        }
    }
    result.text = std::move(decoded);
    return result;
}

} // namespace max
