// codegen.hpp - emits a real, statically-typed-where-possible C++23 program
// from the full AST (variables, if/elif/else, for/while loops, functions,
// f-strings, dict/tuple/set, input(), is/in). See src/compiler/codegen.cpp for the
// design notes on the hybrid native/dynamic typing strategy.
#pragma once
#include <string>
#include <vector>
#include "pytocppiler/ast.hpp"
#include "pytocppiler/diagnostics.hpp"

namespace max {

struct GeneratedProgram {
    std::string cpp;
    bool ok = false;
};

// `sourcePath`: the main entry file being compiled - used to resolve
// relative `import`/`from ... import` statements against the directory it
// lives in (see Codegen::lowerImports in codegen.cpp for the full module
// search order: the entry file's own directory, then each of
// `extraSearchPaths` in order, then a discovered `python3`/`python`
// interpreter's own `sys.path`, for simple pure-Python modules it can
// find). Both new parameters default to "nothing special" so every
// existing caller (and the whole pre-import-support test suite) keeps
// compiling unchanged.
[[nodiscard]] GeneratedProgram generateCpp(Program& prog, DiagnosticEngine& diags,
                                            std::string const& sourcePath = "",
                                            std::vector<std::string> const& extraSearchPaths = {});

} // namespace max
