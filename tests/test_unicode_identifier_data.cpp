#include "pytocppiler/unicode_identifier_data.hpp"
#include <cassert>
#include <string>

int main() {
    using max::unicode_data::isXidContinue;
    using max::unicode_data::isXidStart;
    using max::unicode_data::normalizeNfkcIdentifier;

    assert(isXidStart(U'A'));
    assert(isXidStart(U'\u03B1'));
    assert(isXidStart(U'\u53D8'));
    assert(!isXidStart(U'7'));
    assert(isXidContinue(U'7'));
    assert(isXidContinue(U'\u0301'));
    assert(!isXidStart(U'\u0301'));
    assert(!isXidContinue(U'\U0001F600'));

    assert(normalizeNfkcIdentifier("\xE2\x84\xAA") == "K");          // KELVIN SIGN
    assert(normalizeNfkcIdentifier("\xEF\xAC\x81") == "fi");         // LATIN LIGATURE FI
    assert(normalizeNfkcIdentifier("cafe\xCC\x81") == "caf\xC3\xA9"); // combining acute
    assert(normalizeNfkcIdentifier("\xE1\x84\x80\xE1\x85\xA1") == "\xEA\xB0\x80"); // Hangul Jamo -> 가
    assert(normalizeNfkcIdentifier("a\xCC\x95\xCC\x80") == "\xC3\xA0\xCC\x95"); // reorder then compose
}
