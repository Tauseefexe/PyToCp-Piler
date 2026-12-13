// lexer.hpp - indentation-aware tokenizer for the Python-subset source language
#pragma once
#include <string>
#include <vector>
#include "pytocppiler/token.hpp"
#include "pytocppiler/diagnostics.hpp"

namespace max {

// Converts CRLF (`\r\n`) and lone CR (`\r`) line endings to plain LF
// (`\n`), matching CPython's own "universal newlines" text-mode file
// reading EXACTLY (CPython normalizes every line ending - including ones
// embedded inside multi-line/triple-quoted string literals - the instant
// a .py file is opened, long before its tokenizer ever sees a single
// byte of the source). This engine reads source files in BINARY mode
// (see `readFile` in main.cpp / the module-loading code in codegen.cpp),
// deliberately preserving the exact on-disk bytes for everything else
// (e.g. pyrt.hpp's own verbatim copy into generated output) - so this
// normalization is applied explicitly, once, at every point actual
// *Python* source text is about to be lexed, rather than baked silently
// into file I/O. Every caller that constructs a `Lexer` (the main entry
// file in main.cpp, an imported module file in codegen.cpp's
// `lowerOneModuleFile`, and the `DiagnosticEngine` constructed alongside
// each - so error messages display the same normalized line text) must
// route the raw bytes it just read through this function first.
//
// Before this normalization existed, a file saved with CRLF endings hit
// a real, previously-undetected bug: `Lexer::handleLineStart`'s
// blank-line check (`peek() == '\n'`) never matched on a blank line
// whose only content was the lone `\r` of a `\r\n` pair (the preceding
// indentation-skip loop only consumes ` `/`\t`, not `\r`), so a blank
// line between two statements at the same indentation was wrongly
// treated as a real, zero-indented content line - producing spurious
// `Dedent`/`Indent`s and an "unexpected indentation" parse error on
// otherwise completely valid, CPython-accepted source. Normalizing line
// endings once, up front, fixes this (and every other `\r`-related edge
// case - comments, triple-quoted strings, f-strings, line continuations)
// in one place, exactly mirroring CPython's own architecture, rather
// than patching N separate `\r`-aware special cases scattered through
// the lexer.
[[nodiscard]] inline std::string normalizeNewlines(std::string s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '\r') {
            out += '\n';
            if (i + 1 < s.size() && s[i + 1] == '\n') ++i; // `\r\n` -> one `\n`, not two
        } else {
            out += c;
        }
    }
    return out;
}

class Lexer {
public:
    Lexer(std::string source, DiagnosticEngine& diags)
        : src_(std::move(source)), diags_(diags) {}

    [[nodiscard]] std::vector<Token> tokenize();

private:
    [[nodiscard]] bool atEnd() const { return pos_ >= src_.size(); }
    char peek(int offset = 0) const;
    char advance();
    bool match(char expected);
    Token make(TokenType type, std::string text, int line, int col);

    void handleLineStart(std::vector<Token>& out); // indentation at start of logical line
    void lexNumber(std::vector<Token>& out);
    void lexString(std::vector<Token>& out, bool isF, bool isRaw = false, bool isBytes = false);
    void lexNameOrKeyword(std::vector<Token>& out);

    std::string src_;
    DiagnosticEngine& diags_;
    std::size_t pos_ = 0;
    int line_ = 1;
    int col_ = 1;
    int parenDepth_ = 0;
    std::vector<int> indentStack_{0};
    bool atLineStart_ = true;
};

} // namespace max
