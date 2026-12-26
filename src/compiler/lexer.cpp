#include "pytocppiler/lexer.hpp"
#include "pytocppiler/unicode_identifier_data.hpp"
#include <unordered_map>
#include <cctype>
#include <format>
#include <cstdlib>
#include <cerrno>
#include <climits>

namespace max {

namespace {
const std::unordered_map<std::string, TokenType> kKeywords = {
    {"def", TokenType::KwDef}, {"if", TokenType::KwIf}, {"elif", TokenType::KwElif},
    {"else", TokenType::KwElse}, {"while", TokenType::KwWhile}, {"for", TokenType::KwFor},
    {"in", TokenType::KwIn}, {"return", TokenType::KwReturn},
    {"True", TokenType::KwTrue}, {"False", TokenType::KwFalse}, {"None", TokenType::KwNone},
    {"and", TokenType::KwAnd}, {"or", TokenType::KwOr}, {"not", TokenType::KwNot},
    {"is", TokenType::KwIs},
    {"pass", TokenType::KwPass}, {"break", TokenType::KwBreak}, {"continue", TokenType::KwContinue},
    {"global", TokenType::KwGlobal}, {"nonlocal", TokenType::KwNonlocal},
    {"assert", TokenType::KwAssert}, {"del", TokenType::KwDel}, {"lambda", TokenType::KwLambda},
    {"try", TokenType::KwTry}, {"except", TokenType::KwExcept},
    {"finally", TokenType::KwFinally}, {"raise", TokenType::KwRaise},
    {"class", TokenType::KwClass}, {"with", TokenType::KwWith},
    {"import", TokenType::KwImport}, {"from", TokenType::KwFrom},
    {"yield", TokenType::KwYield},
    {"async", TokenType::KwAsync}, {"await", TokenType::KwAwait},
};
}

char Lexer::peek(int offset) const {
    std::size_t p = pos_ + static_cast<std::size_t>(offset);
    return p < src_.size() ? src_[p] : '\0';
}

char Lexer::advance() {
    char c = src_[pos_++];
    if (c == '\n') {
        line_++;
        col_ = 1;
    } else if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) {
        // Source columns count Unicode code points, not UTF-8 bytes. This
        // keeps diagnostics after a non-ASCII identifier aligned with the
        // source displayed by DiagnosticEngine.
        col_++;
    }
    return c;
}

bool Lexer::match(char expected) {
    if (atEnd() || src_[pos_] != expected) return false;
    advance();
    return true;
}

Token Lexer::make(TokenType type, std::string text, int line, int col) {
    Token t;
    t.type = type;
    t.text = std::move(text);
    t.line = line;
    t.col = col;
    return t;
}

void Lexer::handleLineStart(std::vector<Token>& out) {
    // measure indentation (spaces; tabs count as 8)
    int indent = 0;
    for (;;) {
        char c = peek();
        if (c == ' ') { indent += 1; advance(); }
        else if (c == '\t') { indent += 8; advance(); }
        else break;
    }
    // blank line or comment-only line: skip, do not affect indentation
    if (peek() == '\0' || peek() == '\n' || peek() == '#') return;

    if (indent > indentStack_.back()) {
        indentStack_.push_back(indent);
        out.push_back(make(TokenType::Indent, "", line_, 1));
    } else {
        while (indent < indentStack_.back()) {
            indentStack_.pop_back();
            out.push_back(make(TokenType::Dedent, "", line_, 1));
        }
        if (indent != indentStack_.back()) {
            diags_.error(line_, 1, "inconsistent indentation");
        }
    }
}

void Lexer::lexNumber(std::vector<Token>& out) {
    int sl = line_, sc = col_;
    std::string text;
    bool isFloat = false;

    // Hex (0x.../0X...), octal (0o.../0O...), and binary (0b.../0B...)
    // integer literals - matching CPython's exact prefixes, with the same
    // `_` digit-separator support as decimal literals (`0xFF_FF`).
    if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X' || peek(1) == 'o' || peek(1) == 'O' || peek(1) == 'b' || peek(1) == 'B')) {
        char base = peek(1);
        advance(); advance(); // '0' and the base letter
        std::string digits;
        auto isValidDigit = [&](char c) {
            if (base == 'x' || base == 'X') return static_cast<bool>(std::isxdigit(static_cast<unsigned char>(c)));
            if (base == 'o' || base == 'O') return c >= '0' && c <= '7';
            return c == '0' || c == '1'; // b/B
        };
        while (isValidDigit(peek()) || peek() == '_') {
            char c = advance();
            if (c != '_') digits += c;
        }
        if (digits.empty()) {
            diags_.error(sl, sc, "invalid number literal: missing digits after base prefix");
            digits = "0";
        }
        int radix = (base == 'x' || base == 'X') ? 16 : (base == 'o' || base == 'O') ? 8 : 2;
        Token t = make(TokenType::Int, std::string("0") + base + digits, sl, sc);
        errno = 0;
        unsigned long long raw = std::strtoull(digits.c_str(), nullptr, radix);
        // A hex/octal/binary literal whose value exceeds INT64_MAX (e.g.
        // `0xFFFFFFFFFFFFFFFF`, which real Python evaluates as the exact
        // positive value 18446744073709551615) used to be silently
        // bit-reinterpreted as a negative `int64_t` (`-1` here) via a raw
        // `static_cast`, with no error - the same silent-miscompile bug
        // class as the arithmetic-overflow fix elsewhere in this engine
        // (see DOCUMENTATION.md section 11.1). This engine now has real
        // arbitrary-precision integers (`pyrt::BigInt`, see pyrt.hpp), so
        // rather than erroring, the raw digit text and radix are carried
        // through to codegen (via `bigDigits`/`bigRadix`) to build the
        // exact value at the generated program's runtime - `strtoull`'s
        // own result is only used as the (fast, common-case) in-range
        // value; it saturates/sets ERANGE on overflow, which is exactly
        // the signal used to switch to the bignum-literal path, but the
        // ORIGINAL digit text (not strtoull's clamped value) is what
        // actually gets parsed as a bignum, so arbitrarily long hex/octal/
        // binary literals are handled exactly, not just ones that merely
        // overflow `unsigned long long` by a little.
        if (errno == ERANGE || raw > static_cast<unsigned long long>(INT64_MAX)) {
            t.intTooLarge = true;
            t.bigDigits = digits;
            t.bigRadix = radix;
            t.intValue = 0;
        } else {
            t.intValue = static_cast<std::int64_t>(raw);
        }
        out.push_back(std::move(t));
        return;
    }

    while (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_') {
        char c = advance();
        if (c != '_') text += c;
    }
    if (peek() == '.' && std::isdigit(static_cast<unsigned char>(peek(1)))) {
        isFloat = true;
        text += advance();
        // PEP 515 underscores-in-numeric-literals: valid anywhere a
        // fractional-part digit is valid too (e.g. `2.509_08_09e+3`,
        // real-world usage seen in CPython's own `statistics.py`), not
        // just in the integer part handled by the loop above - skip
        // (don't append) each `_` the same way that loop already does.
        while (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_') {
            char c = advance();
            if (c != '_') text += c;
        }
    }
    if ((peek() == 'e' || peek() == 'E') &&
        (std::isdigit(static_cast<unsigned char>(peek(1))) ||
         ((peek(1) == '+' || peek(1) == '-') && std::isdigit(static_cast<unsigned char>(peek(2)))))) {
        isFloat = true;
        text += advance(); // e/E
        if (peek() == '+' || peek() == '-') text += advance();
        // Same PEP 515 underscore allowance in the exponent digits.
        while (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_') {
            char c = advance();
            if (c != '_') text += c;
        }
    }
    // An imaginary-number literal (PEP 3141) is just an ordinary int/float
    // numeral immediately followed by `j`/`J` - e.g. `4j`, `3.5J`, `1e3j`.
    // `3+4j` is NOT one literal: it's the Binary `+` of a plain `IntLit`
    // (3) and an `Imag` literal (4j) - matching CPython's own grammar,
    // where the imaginary suffix only ever attaches to a single NUMBER
    // token, never to a whole parenthesized/compound expression.
    if (peek() == 'j' || peek() == 'J') {
        advance();
        Token t = make(TokenType::Imag, text + "j", sl, sc);
        t.floatValue = std::strtod(text.c_str(), nullptr);
        out.push_back(std::move(t));
        return;
    }
    Token t = make(isFloat ? TokenType::Float : TokenType::Int, text, sl, sc);
    if (isFloat) {
        t.floatValue = std::strtod(text.c_str(), nullptr);
    } else {
        // A plain decimal integer literal whose text exceeds this engine's
        // fixed-width 64-bit `int` range (e.g. the bare literal
        // `9223372036854775808`, one past INT64_MAX - note this is also
        // exactly the positive literal inside a *negative* literal like
        // `-9223372036854775808`, since the lexer always tokenizes the
        // digits before any unary minus is applied) used to crash this
        // *compiler itself* with an unhandled `std::out_of_range` from
        // `std::stoll`. This engine now has real arbitrary-precision
        // integers (`pyrt::BigInt`), so rather than erroring, the raw
        // decimal digit text is carried through to codegen instead (see
        // `bigDigits`/`bigRadix`'s comment on the Token declaration),
        // which builds the exact value at the generated program's own
        // runtime via `pyrt::BigInt::fromString`.
        try {
            t.intValue = std::stoll(text);
        } catch (std::out_of_range const&) {
            t.intTooLarge = true;
            t.bigDigits = text;
            t.bigRadix = 10;
            t.intValue = 0;
        }
    }
    out.push_back(std::move(t));
}

void Lexer::lexString(std::vector<Token>& out, bool isF, bool isRaw, bool isBytes, bool isT) {
    int sl = line_, sc = col_;
    char quote = advance(); // ' or "
    // Triple-quoted strings ('''...''' or """...""") span multiple lines
    // and only terminate on three consecutive matching quote characters;
    // embedded newlines and single/double occurrences of the quote
    // character are just ordinary content.
    bool triple = false;
    if (peek() == quote && peek(1) == quote) { advance(); advance(); triple = true; }
    std::string value;
    auto isTerminator = [&]() -> bool {
        if (!triple) return peek() == quote;
        return peek() == quote && peek(1) == quote && peek(2) == quote;
    };
    while (!atEnd() && !isTerminator()) {
        // PEP 701 (Python 3.12+): inside an f-string or t-string `{expr}`
        // replacement field, a nested string literal is free to use the
        // *same* quote character as the f-string itself (`f"{d["k"]}"`)
        // or be a bare literal of any kind (`f"hello {"nested"} {name}"`)
        // - something pre-3.12 Python forbade entirely. Scan such a field
        // specially: track real brace depth (so a `{...}` dict/set
        // literal, or a nested format-spec replacement field like
        // `f"{x:{width}}"`, doesn't confuse the scan) and, whenever a
        // quote character is hit while inside the field, skip an entire
        // independent nested string literal (optionally triple-quoted,
        // with its own ordinary backslash-escaping) without regard to
        // whether it matches `quote` - exactly the PEP 701 relaxation.
        // The field's raw text (braces, nested quotes and all) is kept
        // verbatim in `value`; `parseFString` (which already has its own
        // brace/expression splitting logic) re-scans it from there, so
        // this only needs to prevent the *outer* lexer loop here from
        // mistaking an inner quote for its own terminator.
        if ((isF || isT) && peek() == '{' && peek(1) == '{') {
            // Doubled `{{` - a literal brace, not a replacement field;
            // consume both characters here so the second one is never
            // mistaken for the start of an expression on the next loop
            // iteration. `parseFString`'s own re-scan still collapses
            // this pair to one literal '{', exactly as before.
            value += advance();
            value += advance();
            continue;
        }
        if ((isF || isT) && peek() == '{') {
            value += advance(); // '{'
            int depth = 1;
            while (!atEnd() && depth > 0) {
                char d = peek();
                if (d == '#') {
                    // PEP 701 permits comments in multiline replacement
                    // fields. Braces and quotes in the comment are ordinary
                    // comment text, not field delimiters or nested strings.
                    while (!atEnd() && peek() != '\n') value += advance();
                    continue;
                }
                if (d == '\'' || d == '"') {
                    // In a single-quoted f/t-string, a matching quote seen
                    // inside a replacement field can either open a PEP 701
                    // nested string literal or be the outer string's closing
                    // delimiter when the field is malformed (for example,
                    // t"{"). Treat it as nested only when a matching nested
                    // delimiter exists before the physical newline; otherwise
                    // leave it to the outer loop so the parser can diagnose
                    // the unmatched replacement field rather than reporting
                    // a misleading unterminated string.
                    if (!triple && d == quote) {
                        bool const nestedTriple = peek(1) == d && peek(2) == d;
                        std::size_t probe = pos_ + (nestedTriple ? 3 : 1);
                        bool foundNestedEnd = false;
                        while (probe < src_.size() && (nestedTriple || src_[probe] != '\n')) {
                            if (src_[probe] == '\\') {
                                probe += (probe + 1 < src_.size()) ? 2 : 1;
                                continue;
                            }
                            if (nestedTriple) {
                                if (src_[probe] == d && probe + 2 < src_.size() &&
                                    src_[probe + 1] == d && src_[probe + 2] == d) {
                                    foundNestedEnd = true;
                                    break;
                                }
                            } else if (src_[probe] == d) {
                                foundNestedEnd = true;
                                break;
                            }
                            ++probe;
                        }
                        if (!foundNestedEnd) break;
                    }
                    char nq = advance();
                    value += nq;
                    bool nTriple = false;
                    if (peek() == nq && peek(1) == nq) { value += advance(); value += advance(); nTriple = true; }
                    auto nTerm = [&]() {
                        if (!nTriple) return peek() == nq;
                        return peek() == nq && peek(1) == nq && peek(2) == nq;
                    };
                    while (!atEnd() && !nTerm() && !(peek() == '\n' && !nTriple)) {
                        char e2 = advance();
                        value += e2;
                        if (e2 == '\\' && !atEnd()) value += advance();
                    }
                    if (nTriple) { if (nTerm()) { value += advance(); value += advance(); value += advance(); } }
                    else if (!atEnd() && peek() == nq) value += advance();
                    continue;
                }
                if (d == '{') { depth++; value += advance(); continue; }
                if (d == '}') { depth--; value += advance(); continue; }
                value += advance();
            }
            continue;
        }
        char c = advance();
        if (c == '\\' && isRaw) {
            // Raw strings: backslash is kept literally, except it still
            // escapes the closing quote character so `r"a\"b"` doesn't
            // terminate early (matching CPython: a raw string can't end in
            // an odd number of backslashes, but an escaped quote inside is
            // still recognized and both characters are kept verbatim).
            value += c;
            if (!atEnd() && (peek() == quote || peek() == '\\')) value += advance();
        } else if (c == '\\') {
            char esc = atEnd() ? '\0' : advance();
            if (isF || isT) {
                // f-strings/t-strings: defer escape decoding to the parser, which has
                // to re-scan the raw text anyway to find {expr} segments.
                value += '\\';
                value += esc;
            } else {
                switch (esc) {
                    case 'n': value += '\n'; break;
                    case 't': value += '\t'; break;
                    case 'r': value += '\r'; break;
                    case '0': value += '\0'; break;
                    case 'a': value += '\a'; break;
                    case 'b': value += '\b'; break;
                    case 'f': value += '\f'; break;
                    case 'v': value += '\v'; break;
                    case '\'': value += '\''; break;
                    case '"': value += '"'; break;
                    case '\\': value += '\\'; break;
                    case '\n': break; // backslash-newline: line continuation inside string
                    // `\xHH` - exactly two hex digits -> that raw byte
                    // value (0-255). Needed for both ordinary `str`
                    // literals (CPython decodes `\xHH` the same way,
                    // producing a one-character string whose codepoint is
                    // that byte value for the common 0-127 ASCII range)
                    // and `bytes`/`bytearray` literals, where this is the
                    // primary way to write an arbitrary byte value.
                    case 'x': {
                        std::string hex;
                        while (hex.size() < 2 && std::isxdigit(static_cast<unsigned char>(peek()))) hex += advance();
                        if (hex.empty()) { diags_.error(line_, col_, "invalid \\x escape (expected 2 hex digits)"); break; }
                        value += static_cast<char>(static_cast<unsigned char>(std::stoi(hex, nullptr, 16)));
                        break;
                    }
                    default: value += esc; break;
                }
            }
        } else if (c == '\n' && !triple) {
            diags_.error(sl, sc, isT ? "unterminated t-string literal" : "unterminated string literal");
            break;
        } else {
            value += c;
        }
    }
    if (triple) {
        if (isTerminator()) { advance(); advance(); advance(); }
        else diags_.error(sl, sc, isT ? "unterminated triple-quoted t-string literal" : "unterminated triple-quoted string literal");
    } else {
        if (!atEnd() && peek() == quote) advance();
        else diags_.error(sl, sc, isT ? "unterminated t-string literal" : "unterminated string literal");
    }
    TokenType stringType = isBytes ? TokenType::BytesStr : isT ? TokenType::TString : isF ? TokenType::FString : TokenType::Str;
    Token t = make(stringType, value, sl, sc);
    t.strValue = value; // FString/TString: RAW text (escapes undecoded, {expr} intact); Str/BytesStr: decoded
    t.isRawString = isRaw;
    out.push_back(std::move(t));
}

void Lexer::lexNameOrKeyword(std::vector<Token>& out) {
    int const sl = line_, sc = col_;
    std::string sourceName;
    bool first = true;
    while (!atEnd()) {
        char32_t cp = 0;
        std::size_t length = 0;
        if (!unicode_data::decodeUtf8At(src_, pos_, cp, length)) break;
        if (first ? !unicode_data::isXidStart(cp) : !unicode_data::isXidContinue(cp)) break;
        for (std::size_t i = 0; i < length; ++i) sourceName += advance();
        first = false;
    }

    // Python recognizes hard keywords by their literal ASCII spelling, then
    // normalizes NAME tokens to NFKC for identifier binding. In particular,
    // a full-width spelling of `if` is a NAME whose normalized identifier is
    // `if`, not the `if` keyword.
    TokenType type = TokenType::Name;
    if (auto it = kKeywords.find(sourceName); it != kKeywords.end()) type = it->second;
    std::string text = sourceName;
    if (type == TokenType::Name) {
        text = unicode_data::normalizeNfkcIdentifier(sourceName);
        if (text != sourceName && (text == "None" || text == "True" || text == "False")) {
            diags_.error(sl, sc, std::format("identifier normalizes to reserved constant '{}'", text));
        }
    }
    out.push_back(make(type, std::move(text), sl, sc));
}

std::vector<Token> Lexer::tokenize() {
    std::vector<Token> out;
    atLineStart_ = true;

    while (!atEnd()) {
        if (atLineStart_ && parenDepth_ == 0) {
            handleLineStart(out);
            atLineStart_ = false;
            continue;
        }

        char c = peek();
        if (c == '\0') break;

        if (c == '#') { while (!atEnd() && peek() != '\n') advance(); continue; }

        if (c == '\n') {
            advance();
            if (parenDepth_ == 0) {
                if (!out.empty() && out.back().type != TokenType::Newline &&
                    out.back().type != TokenType::Indent && out.back().type != TokenType::Dedent) {
                    out.push_back(make(TokenType::Newline, "\\n", line_ - 1, col_));
                }
                atLineStart_ = true;
            }
            continue;
        }

        // `;` separates two or more simple statements on the SAME
        // physical/logical line (e.g. `a = 1; b = 2; print(a, b)`). Emitted
        // as an ordinary Newline token (reusing every `expect(Newline, ...)`/
        // parseStmtList statement-boundary check in the parser as-is) but,
        // unlike a real '\n', deliberately does NOT set `atLineStart_` -
        // the next statement continues on the current physical line at the
        // current indentation level, so no INDENT/DEDENT recalculation
        // should (or does) happen for it.
        if (c == ';') {
            advance();
            if (!out.empty() && out.back().type != TokenType::Newline &&
                out.back().type != TokenType::Indent && out.back().type != TokenType::Dedent) {
                out.push_back(make(TokenType::Newline, ";", line_, col_ - 1));
            }
            continue;
        }

        if (c == ' ' || c == '\t' || c == '\r') { advance(); continue; }

        if (c == '\\' && peek(1) == '\n') { advance(); advance(); continue; } // line continuation

        if (std::isdigit(static_cast<unsigned char>(c))) { lexNumber(out); continue; }

        // A leading-dot float literal (`.05`, `.5e3`, `.5j`) - CPython
        // allows the integer part before the decimal point to be
        // entirely omitted (very common in real-world code, e.g.
        // `min(delay * 2, remaining, .05)` in CPython's own
        // `subprocess.py`). `lexNumber` already handles this correctly
        // once entered (its integer-part digit loop just consumes
        // nothing, then its existing `.` + digit check takes over) - the
        // only piece actually missing was this dispatch condition, since
        // the plain `.` case below unconditionally treats `.` as the Dot/
        // Ellipsis token.
        if (c == '.' && std::isdigit(static_cast<unsigned char>(peek(1)))) { lexNumber(out); continue; }

        // String prefixes: u/U (legacy Unicode marker), f/F (f-string),
        // t/T (template string), r/R (raw), rf/fr and rt/tr combos,
        // b/B, and rb/br bytes literals. Prefix letters are checked
        // case-insensitively, matching CPython.
        {
            auto isQuote = [](char ch) { return ch == '"' || ch == '\''; };
            char c0 = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            char c1 = static_cast<char>(std::tolower(static_cast<unsigned char>(peek(1))));
            // Python 3 still accepts the legacy `u`/`U` prefix as an
            // ordinary Unicode string marker. It has no effect on the
            // decoded value, but must be consumed as part of the literal
            // rather than tokenized as an identifier before the quote.
            if (c0 == 'u' && isQuote(peek(1))) {
                advance();
                lexString(out, /*isF=*/false, /*isRaw=*/false);
                continue;
            }
            if (c0 == 'f' && isQuote(peek(1))) {
                advance();
                lexString(out, /*isF=*/true, /*isRaw=*/false);
                continue;
            }
            if (c0 == 't' && isQuote(peek(1))) {
                advance();
                lexString(out, /*isF=*/false, /*isRaw=*/false, /*isBytes=*/false, /*isT=*/true);
                continue;
            }
            if ((c0 == 'r' && c1 == 't' && isQuote(peek(2))) ||
                (c0 == 't' && c1 == 'r' && isQuote(peek(2)))) {
                advance(); advance();
                lexString(out, /*isF=*/false, /*isRaw=*/true, /*isBytes=*/false, /*isT=*/true);
                continue;
            }
            if (c0 == 'r' && isQuote(peek(1))) {
                advance();
                lexString(out, /*isF=*/false, /*isRaw=*/true);
                continue;
            }
            if ((c0 == 'r' && c1 == 'f' && isQuote(peek(2))) || (c0 == 'f' && c1 == 'r' && isQuote(peek(2)))) {
                advance(); advance();
                lexString(out, /*isF=*/true, /*isRaw=*/true);
                continue;
            }
            if (c0 == 'b' && isQuote(peek(1))) {
                advance();
                lexString(out, /*isF=*/false, /*isRaw=*/false, /*isBytes=*/true);
                continue;
            }
            if ((c0 == 'r' && c1 == 'b' && isQuote(peek(2))) || (c0 == 'b' && c1 == 'r' && isQuote(peek(2)))) {
                advance(); advance();
                lexString(out, /*isF=*/false, /*isRaw=*/true, /*isBytes=*/true);
                continue;
            }
        }

        char32_t identifierCodepoint = 0;
        std::size_t identifierLength = 0;
        if (unicode_data::decodeUtf8At(src_, pos_, identifierCodepoint, identifierLength) &&
            unicode_data::isXidStart(identifierCodepoint)) {
            lexNameOrKeyword(out);
            continue;
        }
        if (static_cast<unsigned char>(c) >= 0x80) {
            int const sl = line_, sc = col_;
            char32_t invalidCodepoint = 0;
            std::size_t invalidLength = 0;
            if (!unicode_data::decodeUtf8At(src_, pos_, invalidCodepoint, invalidLength)) {
                diags_.error(sl, sc, "invalid UTF-8 byte in source");
                advance();
            } else {
                for (std::size_t i = 0; i < invalidLength; ++i) advance();
                diags_.error(sl, sc, std::format("unexpected character U+{:04X}",
                                                  static_cast<unsigned int>(invalidCodepoint)));
            }
            continue;
        }

        if (c == '"' || c == '\'') { lexString(out, false); continue; }

        int sl = line_, sc = col_;
        advance();
        TokenType type;
        std::string lex(1, c);
        switch (c) {
            case '+':
                type = match('=') ? (lex = "+=", TokenType::PlusEq) : TokenType::Plus;
                break;
            case '-':
                if (match('>')) { type = TokenType::Arrow; lex = "->"; }
                else if (match('=')) { type = TokenType::MinusEq; lex = "-="; }
                else type = TokenType::Minus;
                break;
            case '*':
                if (match('*')) {
                    type = match('=') ? (lex = "**=", TokenType::DoubleStarEq) : (lex = "**", TokenType::DoubleStar);
                } else if (match('=')) { type = TokenType::StarEq; lex = "*="; }
                else type = TokenType::Star;
                break;
            case '/':
                if (match('/')) {
                    type = match('=') ? (lex = "//=", TokenType::DoubleSlashEq) : (lex = "//", TokenType::DoubleSlash);
                } else if (match('=')) { type = TokenType::SlashEq; lex = "/="; }
                else type = TokenType::Slash;
                break;
            case '%':
                type = match('=') ? (lex = "%=", TokenType::PercentEq) : TokenType::Percent;
                break;
            case '=': type = match('=') ? (lex = "==", TokenType::Eq) : TokenType::Assign; break;
            case '!':
                if (match('=')) { type = TokenType::NotEq; lex = "!="; }
                else { diags_.error(sl, sc, "unexpected character '!'"); continue; }
                break;
            case '<':
                if (match('<')) { type = match('=') ? (lex = "<<=", TokenType::LShiftEq) : (lex = "<<", TokenType::LShift); }
                else type = match('=') ? (lex = "<=", TokenType::LessEq) : TokenType::Less;
                break;
            case '>':
                if (match('>')) { type = match('=') ? (lex = ">>=", TokenType::RShiftEq) : (lex = ">>", TokenType::RShift); }
                else type = match('=') ? (lex = ">=", TokenType::GreaterEq) : TokenType::Greater;
                break;
            case '&': type = match('=') ? (lex = "&=", TokenType::AmpEq) : TokenType::Amp; break;
            case '|': type = match('=') ? (lex = "|=", TokenType::PipeEq) : TokenType::Pipe; break;
            case '^': type = match('=') ? (lex = "^=", TokenType::CaretEq) : TokenType::Caret; break;
            case '~': type = TokenType::Tilde; break;
            case '@': type = match('=') ? (lex = "@=", TokenType::AtEq) : TokenType::At; break;
            case ',': type = TokenType::Comma; break;
            case ':': type = match('=') ? (lex = ":=", TokenType::ColonEq) : TokenType::Colon; break;
            case '.':
                if (peek() == '.' && peek(1) == '.') { advance(); advance(); type = TokenType::Ellipsis; lex = "..."; }
                else type = TokenType::Dot;
                break;
            case '(': type = TokenType::LParen; parenDepth_++; break;
            case ')': type = TokenType::RParen; if (parenDepth_ > 0) parenDepth_--; break;
            case '[': type = TokenType::LBracket; parenDepth_++; break;
            case ']': type = TokenType::RBracket; if (parenDepth_ > 0) parenDepth_--; break;
            case '{': type = TokenType::LBrace; parenDepth_++; break;
            case '}': type = TokenType::RBrace; if (parenDepth_ > 0) parenDepth_--; break;
            default:
                diags_.error(sl, sc, std::format("unexpected character '{}'", c));
                continue;
        }
        out.push_back(make(type, lex, sl, sc));
    }

    if (!out.empty() && out.back().type != TokenType::Newline) {
        out.push_back(make(TokenType::Newline, "\\n", line_, col_));
    }
    while (indentStack_.size() > 1) {
        indentStack_.pop_back();
        out.push_back(make(TokenType::Dedent, "", line_, 1));
    }
    out.push_back(make(TokenType::EndOfFile, "", line_, col_));
    return out;
}

} // namespace max
