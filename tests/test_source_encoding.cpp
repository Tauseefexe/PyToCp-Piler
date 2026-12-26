#include "pytocppiler/source_encoding.hpp"
#include <cassert>
#include <string>

int main() {
    using max::decodePythonSource;

    auto utf8Bom = decodePythonSource(
        std::string("\xEF\xBB\xBF# coding: utf-8\n") + "café = 'olé'\n");
    assert(utf8Bom.error.empty());
    assert(utf8Bom.text == "# coding: utf-8\ncafé = 'olé'\n");

    auto utf8SecondLine = decodePythonSource("#!/usr/bin/env python\n# coding=utf_8\nname = 'é'\n");
    assert(utf8SecondLine.error.empty());
    assert(utf8SecondLine.text == "#!/usr/bin/env python\n# coding=utf_8\nname = 'é'\n");

    auto latin1Source = std::string("# coding: latin-1\ncaf") + "\xE9" + " = 'ol" + "\xE9" + "'\n";
    auto latin1 = decodePythonSource(std::move(latin1Source));
    assert(latin1.error.empty());
    assert(latin1.text == "# coding: latin-1\ncafé = 'olé'\n");

    auto cp1252Source = std::string("# coding: cp1252\nquote = \"") + "\x93" + "quoted" + "\x94" + " " + "\x80" + "\"\n";
    auto cp1252 = decodePythonSource(std::move(cp1252Source));
    assert(cp1252.error.empty());
    assert(cp1252.text == "# coding: cp1252\nquote = \"“quoted” €\"\n");

    auto ascii = decodePythonSource("# coding: us-ascii\nvalue = 42\n");
    assert(ascii.error.empty());
    assert(ascii.text == "# coding: us-ascii\nvalue = 42\n");

    auto bomConflict = decodePythonSource("\xEF\xBB\xBF# coding: latin-1\nvalue = 1\n");
    assert(!bomConflict.error.empty());
    assert(bomConflict.error.find("encoding problem") != std::string::npos);
    assert(bomConflict.errorLine == 1);

    auto asciiHighByteSource = std::string("# coding: ascii\nvalue = '") + "\xE9" + "'\n";
    auto asciiHighByte = decodePythonSource(std::move(asciiHighByteSource));
    assert(!asciiHighByte.error.empty());
    assert(asciiHighByte.error.find("ASCII") != std::string::npos);
    assert(asciiHighByte.errorLine == 2);

    auto unsupported = decodePythonSource("# coding: shift_jis\nvalue = 1\n");
    assert(!unsupported.error.empty());
    assert(unsupported.error.find("unsupported source encoding") != std::string::npos);

    auto ignoredSecondCookie = decodePythonSource("value = 1\n# coding: shift_jis\n");
    assert(ignoredSecondCookie.error.empty());

    auto nul = decodePythonSource(std::string("x = 1\n") + '\0' + "y = 2\n");
    assert(nul.error.find("null bytes") != std::string::npos);
    assert(nul.errorLine == 2);

    auto badUtf8Source = std::string("x = '") + "\xC3" + "'\n";
    auto badUtf8 = decodePythonSource(std::move(badUtf8Source));
    assert(badUtf8.error.find("UTF-8") != std::string::npos);
}
