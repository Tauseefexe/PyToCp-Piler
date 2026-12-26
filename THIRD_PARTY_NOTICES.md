# Third-party notices

The root [`LICENSE`](./LICENSE) applies to PyToCp-Piler-authored project material. It does not replace or relicense third-party-derived materials identified below.

## CPython 3.15.2 grammar reference

`docs/python315_grammar_coverage.csv` is generated from the CPython 3.15.2 grammar source, `Grammar/python.gram`, and includes grammar production/alternative text for audit purposes. CPython's source distribution is licensed under the Python Software Foundation License Version 2. The corresponding license text is included at [`LICENSES/CPython-3.15.2-LICENSE.txt`](./LICENSES/CPython-3.15.2-LICENSE.txt). The CPython interpreter itself is not bundled with PyToCp-Piler.

## Unicode 17.0.0 data

`include/pytocppiler/unicode_identifier_data.hpp` contains generated identifier, normalization, combining-class, and composition tables built against the Unicode Character Database version 17.0.0 exposed by the pinned CPython 3.15.2 oracle. Unicode data is subject to the Unicode License; a copy is included at [`LICENSES/Unicode-17.0.0-LICENSE.txt`](./LICENSES/Unicode-17.0.0-LICENSE.txt). The official license source is <https://www.unicode.org/license.txt>.

If you redistribute or modify these artifacts, preserve the applicable upstream notices and license terms.
