// token.hpp - token kinds for the Python-subset lexer
#pragma once
#include <string>

namespace max {

enum class TokenType {
    // literals
    Int, Float, Imag, Str, FString, TString, BytesStr, Name,
    // keywords
    KwDef, KwIf, KwElif, KwElse, KwWhile, KwFor, KwIn,
    KwReturn, KwTrue, KwFalse, KwNone, KwAnd, KwOr, KwNot, KwIs,
    KwPass, KwBreak, KwContinue, KwGlobal, KwNonlocal,
    KwAssert, KwDel, KwLambda,
    KwTry, KwExcept, KwFinally, KwRaise,
    KwClass, KwWith,
    KwImport, KwFrom,
    KwYield,
    KwAsync, KwAwait,
    At,
    // layout
    Newline, Indent, Dedent, EndOfFile,
    // punctuation / operators
    Plus, Minus, Star, DoubleStar, Slash, DoubleSlash, Percent,
    Assign, Eq, NotEq, Less, LessEq, Greater, GreaterEq,
    Comma, Colon, Dot, Arrow, ColonEq,
    Ellipsis, // `...` - the Ellipsis literal (PEP 3107/484 stub-file placeholder, slicing, etc.) - a single token (CPython's own tokenizer treats `.` `.` `.` with no space as one token too, never 3 separate Dots)
    LParen, RParen, LBracket, RBracket, LBrace, RBrace,
    Amp, Pipe, Caret, Tilde, LShift, RShift,
    AmpEq, PipeEq, CaretEq, LShiftEq, RShiftEq,
    // augmented assignment
    PlusEq, MinusEq, StarEq, SlashEq, DoubleSlashEq, PercentEq, DoubleStarEq, AtEq,
};

struct Token {
    TokenType type;
    std::string text;
    int line = 1;
    int col = 1;
    long long intValue = 0;
    double floatValue = 0.0;
    std::string strValue; // decoded string value (Str/FString)
    // Set when a decimal/hex/octal/binary integer literal's magnitude
    // exceeds this engine's fixed-width 64-bit `int` range (e.g.
    // `9223372036854775808`, `0xFFFFFFFFFFFFFFFF`) - `intValue` is then
    // meaningless (left at 0) and `bigDigits`/`bigRadix` carry the exact
    // unsigned digit text and base through to codegen instead, which
    // emits a call that parses it into a real arbitrary-precision
    // pyrt::BigInt at the *generated program's* runtime (see
    // runtime/pyrt.hpp's BigInt and DOCUMENTATION.md's bignum writeup) -
    // PyToCp-Piler's own compiler never needs to do bignum math itself, just
    // preserve the literal's exact text through lex/parse/codegen.
    bool intTooLarge = false;
    std::string bigDigits;
    int bigRadix = 10;
    bool isRawString = false; // true for r"..."/rf"..." - FString literal segments skip escape decoding
};

[[nodiscard]] inline std::string tokenTypeName(TokenType t) {
    switch (t) {
        case TokenType::Int: return "integer";
        case TokenType::Float: return "float";
        case TokenType::Imag: return "imaginary number";
        case TokenType::Str: return "string";
        case TokenType::FString: return "f-string";
        case TokenType::TString: return "t-string";
        case TokenType::BytesStr: return "bytes literal";
        case TokenType::Name: return "identifier";
        case TokenType::KwDef: return "'def'";
        case TokenType::KwIf: return "'if'";
        case TokenType::KwElif: return "'elif'";
        case TokenType::KwElse: return "'else'";
        case TokenType::KwWhile: return "'while'";
        case TokenType::KwFor: return "'for'";
        case TokenType::KwIn: return "'in'";
        case TokenType::KwReturn: return "'return'";
        case TokenType::KwTrue: return "'True'";
        case TokenType::KwFalse: return "'False'";
        case TokenType::KwNone: return "'None'";
        case TokenType::KwAnd: return "'and'";
        case TokenType::KwOr: return "'or'";
        case TokenType::KwNot: return "'not'";
        case TokenType::KwIs: return "'is'";
        case TokenType::KwPass: return "'pass'";
        case TokenType::KwBreak: return "'break'";
        case TokenType::KwContinue: return "'continue'";
        case TokenType::KwGlobal: return "'global'";
        case TokenType::KwNonlocal: return "'nonlocal'";
        case TokenType::KwAssert: return "'assert'";
        case TokenType::KwDel: return "'del'";
        case TokenType::KwLambda: return "'lambda'";
        case TokenType::KwTry: return "'try'";
        case TokenType::KwExcept: return "'except'";
        case TokenType::KwFinally: return "'finally'";
        case TokenType::KwRaise: return "'raise'";
        case TokenType::KwWith: return "'with'";
        case TokenType::KwClass: return "'class'";
        case TokenType::KwImport: return "'import'";
        case TokenType::KwFrom: return "'from'";
        case TokenType::KwYield: return "'yield'";
        case TokenType::KwAsync: return "'async'";
        case TokenType::KwAwait: return "'await'";
        case TokenType::At: return "'@'";
        case TokenType::Newline: return "newline";
        case TokenType::Indent: return "indent";
        case TokenType::Dedent: return "dedent";
        case TokenType::EndOfFile: return "end of file";
        case TokenType::Plus: return "'+'";
        case TokenType::Minus: return "'-'";
        case TokenType::Star: return "'*'";
        case TokenType::DoubleStar: return "'**'";
        case TokenType::Slash: return "'/'";
        case TokenType::DoubleSlash: return "'//'";
        case TokenType::Percent: return "'%'";
        case TokenType::Assign: return "'='";
        case TokenType::Eq: return "'=='";
        case TokenType::NotEq: return "'!='";
        case TokenType::Less: return "'<'";
        case TokenType::LessEq: return "'<='";
        case TokenType::Greater: return "'>'";
        case TokenType::GreaterEq: return "'>='";
        case TokenType::Comma: return "','";
        case TokenType::Colon: return "':'";
        case TokenType::ColonEq: return "':='";
        case TokenType::Dot: return "'.'";
        case TokenType::Ellipsis: return "'...'";
        case TokenType::Arrow: return "'->'";
        case TokenType::LParen: return "'('";
        case TokenType::RParen: return "')'";
        case TokenType::LBracket: return "'['";
        case TokenType::RBracket: return "']'";
        case TokenType::LBrace: return "'{'";
        case TokenType::RBrace: return "'}'";
        case TokenType::PlusEq: return "'+='";
        case TokenType::MinusEq: return "'-='";
        case TokenType::StarEq: return "'*='";
        case TokenType::SlashEq: return "'/='";
        case TokenType::DoubleSlashEq: return "'//='";
        case TokenType::PercentEq: return "'%='";
        case TokenType::DoubleStarEq: return "'**='";
        case TokenType::AtEq: return "'@='";
        case TokenType::Amp: return "'&'";
        case TokenType::Pipe: return "'|'";
        case TokenType::Caret: return "'^'";
        case TokenType::Tilde: return "'~'";
        case TokenType::LShift: return "'<<'";
        case TokenType::RShift: return "'>>'";
        case TokenType::AmpEq: return "'&='";
        case TokenType::PipeEq: return "'|='";
        case TokenType::CaretEq: return "'^='";
        case TokenType::LShiftEq: return "'<<='";
        case TokenType::RShiftEq: return "'>>='";
    }
    return "?";
}

} // namespace max
