# crlf_line_endings.py - regression test for a real, previously-fixed bug:
# this file is intentionally saved with WINDOWS-STYLE CRLF ("\r\n") line
# endings (every physical line - see `tests/run_tests.sh`'s own note
# about it) rather than this project's usual LF. A blank line between two
# statements at the same indentation, when terminated by CRLF, used to
# make `Lexer::handleLineStart` miss its own blank-line check (it looked
# for a bare '\n' right after skipping leading spaces/tabs, but a CRLF
# blank line has a '\r' there instead) - wrongly treating the blank line
# as real, zero-indented content and emitting a spurious DEDENT, which
# produced a bogus "unexpected indentation" parse error on completely
# valid, CPython-accepted source. See `normalizeNewlines` in
# include/pytocppiler/lexer.hpp for the fix (normalizes every line ending to LF,
# matching CPython's own universal-newlines text-mode file reading,
# before either the lexer or the diagnostics engine ever look at the
# source) and DOCUMENTATION.md section 10's changelog entry for the
# full writeup.

def add(a, b):
    total = a + b

    return total


class Box:
    def __init__(self, value):
        self.value = value

    def doubled(self):
        return self.value * 2


def classify(n):
    if n < 0:

        return "negative"

    elif n == 0:
        return "zero"

    else:
        return "positive"


multiline = """line one
line two
line three"""

print(add(1, 2))

print(Box(21).doubled())

for n in (-1, 0, 5):
    print(classify(n))

print(multiline)
print(len(multiline.split("\n")))
