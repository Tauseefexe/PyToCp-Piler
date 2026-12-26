// main.cpp - PyToCp-Piler CLI.
//
// Subcommands:
//   pytocppiler check <file.py>              lex + parse + codegen only, report errors/
//                                             warnings, write nothing to disk - fast
//                                             validation for editors/CI.
//   pytocppiler transpile <file.py> [-o out.cpp]
//                                             transpile only (no compiling); writes
//                                             <stem>.generated.cpp unless -o is given.
//   pytocppiler build <file.py>               transpile + compile, does NOT run.
//                                             Builds a portable and a local optimized
//                                             binary unless --debug/--release narrows it.
//   pytocppiler run <file.py>                 transpile + compile ONE binary, then runs it.
//   pytocppiler inspect <file.py>             parse and summarize the file; writes nothing.
//   pytocppiler <file.py>                     same as `pytocppiler run <file.py>`.
//   pytocppiler <file.py> -o <output.cpp>     legacy transpile-only shorthand.
//
// Only `.py` inputs are accepted. `.mx` and `.max` are reserved for the future
// Max language and are deliberately rejected by this Python-to-C++ tool.
//
// Global flags (work with every subcommand above, in any position):
//   -Idir / -I dir     extra directory to search for 'import X' modules
//   --verbose          print stage timings, resolved search paths, and the
//                       exact compiler commands being run
//   --debug            build with -g -O0 and sanitizers instead of
//                       optimized flags (build/run only)
//   --release          build only the fastest local profile (uses native CPU
//                       tuning where the selected compiler supports it)
//   --standalone       embed the entire runtime/pyrt.hpp into the generated
//                       .cpp so it compiles standalone (no -I, no
//                       PYTOCPILER_RUNTIME_PATH, no nearby runtime/ folder needed)
//   --version          print version/build info and exit
//   -h / --help        print usage and exit
//
// Runtime header resolution (for the implicit -I the compiler needs unless
// --standalone is used): PYTOCPILER_RUNTIME_PATH env var (or the legacy
// MAX_RUNTIME_PATH alias) > the compile-time baked-in path > locations
// relative to this executable > ./runtime in the current directory. See
// findRuntimeDir's doc comment for the exact order.
#include <print>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <cstdlib>
#include <format>
#include <filesystem>
#include <cctype>
#include <cstdio>
#include <chrono>
#include <optional>
#include <algorithm>
#include <iostream>
#include <cstring>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

#include "pytocppiler/lexer.hpp"
#include "pytocppiler/source_encoding.hpp"
#include "pytocppiler/parser.hpp"
#include "pytocppiler/codegen.hpp"
#include "pytocppiler/diagnostics.hpp"

#ifndef MAX_RUNTIME_DIR
#define MAX_RUNTIME_DIR "runtime"
#endif

#if defined(_WIN32)
extern "C" {
    typedef unsigned long DWORD;
    __declspec(dllimport) DWORD __stdcall GetConsoleProcessList(DWORD*, DWORD);
}
#endif

namespace fs = std::filesystem;

namespace {

constexpr const char* kVersion = "0.13.0-preview.1";

bool readFile(std::string const& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

std::string toLower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool hasSuffix(std::string const& s, std::string const& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool hasRecognizedExtension(std::string const& path) {
    return hasSuffix(toLower(path), ".py");
}

bool isReservedMaxExtension(std::string const& path) {
    std::string lower = toLower(path);
    return hasSuffix(lower, ".mx") || hasSuffix(lower, ".max");
}

std::size_t countLines(std::string const& s) {
    if (s.empty()) return 0;
    std::size_t n = static_cast<std::size_t>(std::count(s.begin(), s.end(), '\n'));
    if (s.back() != '\n') ++n;
    return n;
}

double msBetween(std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

// Fresh console (e.g. Explorer double-click / drag-drop onto the exe) vs. an
// existing shell the user is already typing in. Used to decide whether to
// pause with "press enter" before the window would otherwise vanish.
bool launchedIntoFreshConsole() {
#if defined(_WIN32)
    DWORD pids[2];
    DWORD count = GetConsoleProcessList(pids, 2);
    return count <= 1;
#else
    return false;
#endif
}

void pauseIfFreshConsole() {
    if (launchedIntoFreshConsole()) {
        std::println("");
        std::println("Press Enter to exit...");
        std::getchar();
    }
}

void printVersion() {
    std::println("PyToCp-Piler {}", kVersion);
    std::println("A Python-to-C++23 compiler for native applications - see DOCUMENTATION.md");
    std::println("for the implemented language profile and compatibility boundaries.");
#if defined(__VERSION__)
    std::println("Built {} {} with {}", __DATE__, __TIME__, __VERSION__);
#else
    std::println("Built {} {}", __DATE__, __TIME__);
#endif
}

void printUsage() {
    std::println("PyToCp-Piler {} - Python-to-C++23 compiler for native applications", kVersion);
    std::println("");
    std::println("Usage:");
    std::println("  pytocppiler check <file.py>               lex+parse+codegen only; writes nothing");
    std::println("  pytocppiler transpile <file.py> [-o out.cpp]");
    std::println("                                            transpile only; writes <stem>.generated.cpp");
    std::println("  pytocppiler build <file.py>                transpile + compile, does NOT run");
    std::println("  pytocppiler run <file.py>                  transpile + compile and run");
    std::println("  pytocppiler inspect <file.py>              parse and summarize the file");
    std::println("  pytocppiler <file.py>                      shorthand for 'pytocppiler run'");
    std::println("  pytocppiler <file.py> -o <output.cpp>      legacy transpile-only shorthand");
    std::println("");
    std::println("Flags (combine with any subcommand above, any position):");
    std::println("  -Idir / -I dir     extra directory to search for 'import X' modules");
    std::println("                     (repeatable) - see 'import' in DOCUMENTATION.md for");
    std::println("                     the full search order");
    std::println("  --verbose          print stage timings, resolved paths, and the exact");
    std::println("                     compiler commands being run");
    std::println("  --debug            build/run with debug symbols and low optimization");
    std::println("  --release          build/run only the fastest available profile");
    std::println("  --windows          build a Windows x64 .exe (cross-compiles with MinGW-w64");
    std::println("                     from Linux/macOS; on Windows, uses the selected host compiler);");
    std::println("                     'pytocppiler run --windows' uses Wine when available");
    std::println("  CXX                optional environment override for the C++ compiler");
    std::println("                     (otherwise GCC -> Clang -> MSVC on Windows; manual path prompt)");
    std::println("  --standalone       embed the ENTIRE runtime/pyrt.hpp content directly into");
    std::println("                     the generated .cpp (transpile/build/run) so it compiles");
    std::println("                     with a C++23 compiler from any directory, with no");
    std::println("                     separate runtime include path or PYTOCPILER_RUNTIME_PATH");
    std::println("                     (MAX_RUNTIME_PATH remains a legacy alias)");
    std::println("                     use this to hand a single self-contained .cpp file to");
    std::println("                     someone else, or archive one for later");
    std::println("  --version          print version/build info and exit");
    std::println("  -h / --help        print this message and exit");
    std::println("");
    std::println("Subcommands are recognized only when the first argument is an exact keyword.");
    std::println("Python inputs must still use the .py extension (for example, ./build.py).");
    std::println("");
    std::println("Implemented Python profile: see DOCUMENTATION.md (section 8) for coverage and limits.");
    std::println("Includes control flow, functions/closures, C3 multiple-inheritance classes,");
    std::println("exceptions, context managers, match/case, comprehensions, generators,");
    std::println("async/await, arbitrary-precision ints, f-strings, and stdlib shims.");
}

// Locates runtime/pyrt.hpp so a `pytocppiler` binary works out-of-the-box no matter
// which directory it's run from or copied to. Resolution order:
//   1. `PYTOCPILER_RUNTIME_PATH`, then the legacy `MAX_RUNTIME_PATH` alias,
//      if set - an explicit, highest-priority override for unusual installs
//      (packaging a build where the runtime headers live somewhere
//      nonstandard, CI sandboxes, etc.). The new variable wins when both
//      are valid, matching the usual "environment overrides auto-detection"
//      convention.
//   2. The compile-time baked-in path (matches the tree `pytocppiler` was itself
//      built from exactly - the common case for a dev build run in place).
//   3. A handful of paths resolved relative to the `pytocppiler` EXECUTABLE's own
//      location (via `argv[0]`, resolved to an absolute path first since
//      argv[0] is frequently a relative path like `./pytocppiler` or bare `pytocppiler`
//      found via PATH) - `<exeDir>/runtime`, `<exeDir>/../runtime`, and
//      `<exeDir>/../share/pytocppiler/runtime` (the conventional install
//      layout). `<exeDir>/../share/max/runtime` is retained as a legacy
//      layout fallback. This lets a built/installed `pytocppiler` keep
//      working after being moved with its runtime folder, regardless of the
//      caller's current working directory.
//   4. `./runtime` relative to the current working directory, as a last-
//      resort fallback for an ad hoc layout.
// Returns the baked-in path if NONE of these actually contain pyrt.hpp,
// so the caller's own compiler-invocation error message is the one the
// user ultimately sees (clearer than failing silently here).
fs::path findRuntimeDir(std::string const& argv0) {
    for (char const* envName : {"PYTOCPILER_RUNTIME_PATH", "MAX_RUNTIME_PATH"}) {
        if (const char* envPath = std::getenv(envName); envPath && *envPath) {
            fs::path cand = envPath;
            if (fs::exists(cand / "pyrt.hpp")) return cand;
            // Also accept an environment variable pointing directly at the
            // header file instead of its containing runtime directory.
            if (cand.filename() == "pyrt.hpp" && fs::exists(cand)) return cand.parent_path();
        }
    }
    fs::path baked = MAX_RUNTIME_DIR;
    if (fs::exists(baked / "pyrt.hpp")) return baked;
    fs::path exeDir = fs::absolute(fs::path(argv0)).parent_path();
    for (fs::path cand : {exeDir / "runtime", exeDir.parent_path() / "runtime",
                          exeDir.parent_path() / "share" / "pytocppiler" / "runtime",
                          exeDir.parent_path() / "share" / "max" / "runtime",
                          fs::current_path() / "runtime"}) {
        if (fs::exists(cand / "pyrt.hpp")) return cand;
    }
    return baked;
}

// For `--standalone`: reads `runtimeDir/pyrt.hpp` in full and splices its
// entire content in place of the generated source's `#include "pyrt.hpp"`
// line, producing one single, fully self-contained `.cpp` file with no
// external header dependency at all - compilable from any directory on any
// machine with a C++23 compiler via a plain `g++ -std=c++23 out.cpp -o out`,
// no `-I`/`PYTOCPILER_RUNTIME_PATH`/nearby `runtime/` folder required. `pyrt.hpp`'s
// own `#pragma once` is harmless once inlined (it only matters for guarding
// against a SECOND separate `#include` directive of the same file elsewhere
// in the translation unit, which never happens here). Returns nullopt (and
// prints an error) only if `pyrt.hpp` itself couldn't be read - the caller
// should abort the build in that case rather than emit a broken source file.
std::optional<std::string> embedRuntimeIntoSource(std::string const& cppSource, fs::path const& runtimeDir) {
    std::string pyrtContent;
    fs::path pyrtPath = runtimeDir / "pyrt.hpp";
    if (!readFile(pyrtPath.string(), pyrtContent)) {
        std::println(stderr, "error: --standalone requires runtime/pyrt.hpp to be readable, but '{}' could not be opened", pyrtPath.string());
        return std::nullopt;
    }
    static const std::string kNeedle = "#include \"pyrt.hpp\"";
    std::string out = cppSource;
    std::size_t pos = out.find(kNeedle);
    if (pos == std::string::npos) {
        // Defensive: codegen always emits this exact include line today,
        // but if that ever changes, fail loudly rather than silently
        // producing a non-standalone file while claiming success.
        std::println(stderr, "error: --standalone could not find the expected '{}' line in the generated source", kNeedle);
        return std::nullopt;
    }
    out.replace(pos, kNeedle.size(),
                "// ---- BEGIN embedded runtime/pyrt.hpp (--standalone) ----\n" + pyrtContent +
                "\n// ---- END embedded runtime/pyrt.hpp ----");
    return out;
}

// Shared lex+parse step (used by every subcommand). Prints diagnostics and
// returns nullopt on failure; the caller decides what to do next (e.g.
// `inspect` still wants to report a line count even on failure).
std::optional<max::Program> lexAndParse(std::string const& source, max::DiagnosticEngine& diags,
                                         bool verbose = false) {
    auto t0 = std::chrono::steady_clock::now();
    max::Lexer lexer(source, diags);
    auto tokens = lexer.tokenize();
    auto t1 = std::chrono::steady_clock::now();
    if (diags.hasErrors()) {
        diags.printAll();
        std::println(stderr, "{} error(s) during lexing", diags.errorCount());
        return std::nullopt;
    }
    if (verbose) std::println("  [lex]     {} token(s) in {:.2f} ms", tokens.size(), msBetween(t0, t1));

    max::Parser parser(std::move(tokens), diags);
    auto program = parser.parseProgram();
    auto t2 = std::chrono::steady_clock::now();
    if (diags.hasErrors()) {
        diags.printAll();
        std::println(stderr, "{} error(s) during parsing", diags.errorCount());
        return std::nullopt;
    }
    if (verbose) std::println("  [parse]   {} top-level statement(s) in {:.2f} ms", program.stmts.size(), msBetween(t1, t2));
    return program;
}

// Runs the full lexer -> parser -> codegen pipeline. Prints all diagnostics
// itself. Returns the generated C++23 source, or nullopt on error.
std::optional<std::string> transpile(std::string const& inputPath, std::vector<std::string> const& importSearchPaths = {},
                                      bool verbose = false) {
    std::string source;
    if (!readFile(inputPath, source)) {
        std::println(stderr, "error: cannot read file '{}'", inputPath);
        return std::nullopt;
    }
    // Decode the PEP 263 source encoding cookie (and optional UTF-8 BOM)
    // before universal-newline normalization and tokenization. Unsupported
    // codecs are diagnosed explicitly; they are never silently interpreted
    // as UTF-8.
    max::PythonSourceDecodeResult decoded = max::decodePythonSource(std::move(source));
    source = max::normalizeNewlines(std::move(decoded.text));

    max::DiagnosticEngine diags(inputPath, source);
    if (!decoded.error.empty()) {
        diags.error(decoded.errorLine, 1, std::move(decoded.error));
        diags.printAll();
        std::println(stderr, "{} error(s) while decoding source", diags.errorCount());
        return std::nullopt;
    }
    auto programOpt = lexAndParse(source, diags, verbose);
    if (!programOpt) return std::nullopt;

    if (verbose && !importSearchPaths.empty()) {
        std::println("  [import]  extra search path(s): {}", [&] {
            std::string s;
            for (std::size_t i = 0; i < importSearchPaths.size(); ++i) { if (i) s += ", "; s += importSearchPaths[i]; }
            return s;
        }());
    }

    auto t0 = std::chrono::steady_clock::now();
    auto generated = max::generateCpp(*programOpt, diags, inputPath, importSearchPaths);
    auto t1 = std::chrono::steady_clock::now();
    if (!generated.ok || diags.hasErrors()) {
        diags.printAll();
        std::println(stderr, "{} error(s) during codegen", diags.errorCount());
        return std::nullopt;
    }
    if (verbose) std::println("  [codegen] {} line(s) of C++ in {:.2f} ms", countLines(generated.cpp), msBetween(t0, t1));
    if (diags.warningCount() > 0) diags.printAll();

    return generated.cpp;
}

std::string shQuote(std::string const& s) { return "\"" + s + "\""; }

// ---------------------------------------------------------------------
// `pytocppiler check <file>` - validate only, write nothing.
// ---------------------------------------------------------------------
int runCheck(std::string const& inputPath, std::vector<std::string> const& importSearchPaths, bool verbose) {
    auto cpp = transpile(inputPath, importSearchPaths, verbose);
    if (!cpp) {
        std::println(stderr, "{}: FAILED", inputPath);
        return 1;
    }
    std::println("{}: OK - no errors, transpiles cleanly to {} line(s) of C++", inputPath, countLines(*cpp));
    return 0;
}

// ---------------------------------------------------------------------
// `pytocppiler transpile <file> [-o out.cpp]` - write C++ and stop.
// ---------------------------------------------------------------------
int runTranspileCmd(std::string const& inputPath, std::optional<std::string> const& explicitOutput,
                     std::vector<std::string> const& importSearchPaths, bool verbose,
                     bool standalone, std::string const& argv0) {
    auto cpp = transpile(inputPath, importSearchPaths, verbose);
    if (!cpp) return 1;

    if (standalone) {
        auto embedded = embedRuntimeIntoSource(*cpp, findRuntimeDir(argv0));
        if (!embedded) return 1;
        cpp = embedded;
    }

    std::string outputPath;
    if (explicitOutput) {
        outputPath = *explicitOutput;
    } else {
        fs::path src(inputPath);
        outputPath = (src.parent_path() / src.stem()).string() + ".generated.cpp";
    }

    std::ofstream out(outputPath, std::ios::binary);
    if (!out) {
        std::println(stderr, "error: cannot write output file '{}'", outputPath);
        return 1;
    }
    out << *cpp;
    if (standalone) {
        std::println("Generated standalone {} from {} (no -I/runtime folder needed to compile it)", outputPath, inputPath);
    } else {
        std::println("Generated {} from {}", outputPath, inputPath);
    }
    return 0;
}

// Which optimization/compile-flag profile to use for a compile step.
enum class BuildProfile { Portable, Native, Debug };

// Which OS the COMPILED PROGRAM targets - independent of which OS `pytocppiler`
// itself happens to be running on. `Windows` cross-compiles via the
// `x86_64-w64-mingw32-g++`/`-g++` MinGW-w64 toolchain (installed
// alongside `pytocppiler` itself, or available separately) even when `pytocppiler` is
// built and run on Linux/macOS - this is how a single Linux-hosted CI
// machine or dev sandbox can still produce real, runnable Windows x64
// `.exe` binaries, matching this project's "Windows as primary target
// platform" directive without requiring literal Windows hardware for
// every build. See `compileOne`'s doc comment for the exact flags and
// `runWindowsExe`'s for how `pytocppiler run --windows` on non-Windows actually
// EXECUTES the result (via `wine`, when present) rather than just
// building it and stopping.
enum class TargetOS { Host, Windows };
enum class CompilerKind { GCC, Clang, ClangCL, MSVC };

struct CompilerInfo {
    std::string command;       // shell-ready executable or explicit CXX command
    std::string displayPath;   // human-readable path shown in diagnostics
    CompilerKind kind;
    bool crossWindows = false; // true only for Windows-target builds from non-Windows hosts
};

bool usesMsvcCommandLine(CompilerKind kind);

// Linux ELF native builds can bypass PLT stubs for imported calls; keep this
// host-only and out of cross-Windows builds. The generated FFI hot path uses
// cached function pointers already, but this can help other runtime calls.
std::string nativeNoPltFlag(CompilerInfo const& compiler) {
#if defined(__linux__)
    if (!compiler.crossWindows &&
        (compiler.kind == CompilerKind::GCC || compiler.kind == CompilerKind::Clang))
        return "-fno-plt ";
#else
    (void)compiler;
#endif
    return "";
}

std::string flagsFor(BuildProfile profile, CompilerInfo const& compiler) {
    if (compiler.kind == CompilerKind::ClangCL) {
        switch (profile) {
            case BuildProfile::Portable: return "/O2 ";
            case BuildProfile::Native:   return "/O2 /clang:-O3 /clang:-march=native /clang:-funroll-loops ";
            case BuildProfile::Debug:    return "/Zi /Od ";
        }
    }
    if (compiler.kind == CompilerKind::MSVC) {
        switch (profile) {
            case BuildProfile::Portable: return "/O2 /GL /Gy /Gw ";
            case BuildProfile::Native:   return "/O2 /GL /Gy /Gw ";
            case BuildProfile::Debug:    return "/Zi /Od ";
        }
    }
    if (compiler.crossWindows && profile == BuildProfile::Debug) return "-g -O0 ";
    if (compiler.kind == CompilerKind::Clang) {
        switch (profile) {
            case BuildProfile::Portable: return "-O2 ";
            case BuildProfile::Native:   return std::string("-O3 -march=native -flto -funroll-loops ") + nativeNoPltFlag(compiler);
            case BuildProfile::Debug:    return "-g -O0 -fsanitize=address,undefined -fno-omit-frame-pointer ";
        }
    }
    switch (profile) {
        case BuildProfile::Portable: return "-O2 -flto ";
        case BuildProfile::Native:   return std::string("-O3 -march=native -flto -funroll-loops ") + nativeNoPltFlag(compiler);
        case BuildProfile::Debug:    return "-g -O0 -fsanitize=address,undefined -fno-omit-frame-pointer ";
    }
    return "-O2 ";
}

const char* labelFor(BuildProfile profile, CompilerInfo const& compiler) {
    switch (profile) {
        case BuildProfile::Portable:
            return usesMsvcCommandLine(compiler.kind) ? "portable optimized build (/O2)" : "portable optimized build";
        case BuildProfile::Native:
            if (compiler.kind == CompilerKind::MSVC) return "optimized MSVC build (/O2, LTCG)";
            if (compiler.kind == CompilerKind::ClangCL) return "local Clang-CL -march=native build (THIS PC ONLY, do not share)";
            return "local -march=native build (THIS PC ONLY, do not share)";
        case BuildProfile::Debug:
            if (usesMsvcCommandLine(compiler.kind)) return "debug build (/Zi, /Od)";
            return compiler.crossWindows ? "debug build (-g, -O0)" : "debug build (-g, -O0, sanitizers enabled)";
    }
    return "";
}

bool isWindowsHost() {
#if defined(_WIN32)
    return true;
#else
    return false;
#endif
}

bool isWindowsCrossTarget(TargetOS target) {
    return target == TargetOS::Windows && !isWindowsHost();
}

const char* compilerKindName(CompilerKind kind) {
    switch (kind) {
        case CompilerKind::GCC: return "GCC";
        case CompilerKind::Clang: return "Clang";
        case CompilerKind::ClangCL: return "Clang/CL";
        case CompilerKind::MSVC: return "MSVC";
    }
    return "unknown";
}

int compilerPriority(CompilerKind kind) {
    switch (kind) {
        case CompilerKind::GCC: return 0;
        case CompilerKind::Clang:
        case CompilerKind::ClangCL: return 1;
        case CompilerKind::MSVC: return 2;
    }
    return 3;
}

bool usesMsvcCommandLine(CompilerKind kind) {
    return kind == CompilerKind::ClangCL || kind == CompilerKind::MSVC;
}

std::vector<std::string> compilerNamesFor(CompilerKind kind, TargetOS target) {
    std::vector<std::string> names;
    if (isWindowsCrossTarget(target)) {
        if (kind == CompilerKind::GCC) {
            return {"x86_64-w64-mingw32-g++", "x86_64-w64-mingw32-g++-posix", "x86_64-w64-mingw32-g++-win32"};
        }
        if (kind == CompilerKind::Clang) return {"x86_64-w64-mingw32-clang++"};
        return {}; // MSVC is not a host-native cross-compiler on Linux/macOS.
    }

    if (kind == CompilerKind::GCC) {
        names.push_back("g++");
        for (int version = 25; version >= 10; --version) names.push_back("g++-" + std::to_string(version));
    } else if (kind == CompilerKind::Clang) {
        names.push_back("clang++");
        for (int version = 30; version >= 10; --version) names.push_back("clang++-" + std::to_string(version));
#if defined(_WIN32)
        names.push_back("clang-cl.exe");
        names.push_back("clang-cl");
#endif
    } else if (kind == CompilerKind::MSVC) {
#if defined(_WIN32)
        names = {"cl.exe", "cl"};
#endif
    }
    return names;
}

std::optional<fs::path> executableInDirectory(fs::path const& directory, std::string const& name) {
    std::vector<fs::path> variants{fs::path(name)};
#if defined(_WIN32)
    if (fs::path(name).extension().empty()) variants.emplace_back(name + ".exe");
#endif
    for (auto const& variant : variants) {
        fs::path candidate = directory / variant;
        std::error_code ec;
        if (fs::is_regular_file(candidate, ec)) return candidate;
    }
    return std::nullopt;
}

std::optional<fs::path> findExecutable(std::string const& name) {
    fs::path requested(name);
    if (requested.has_parent_path() || requested.is_absolute()) {
        fs::path directory = requested.parent_path();
        if (directory.empty()) directory = ".";
        return executableInDirectory(directory, requested.filename().string());
    }
    char const* pathEnv = std::getenv("PATH");
    if (!pathEnv) return std::nullopt;
#if defined(_WIN32)
    constexpr char pathSeparator = ';';
#else
    constexpr char pathSeparator = ':';
#endif
    std::string pathValue(pathEnv);
    std::size_t start = 0;
    while (start <= pathValue.size()) {
        std::size_t end = pathValue.find(pathSeparator, start);
        if (end == std::string::npos) end = pathValue.size();
        std::string entry = pathValue.substr(start, end - start);
        if (entry.empty()) entry = ".";
        if (auto found = executableInDirectory(fs::path(entry), name)) return found;
        if (end == pathValue.size()) break;
        start = end + 1;
    }
    return std::nullopt;
}

struct CompilerProbe {
    std::string output;
    int exitCode = -1;
};

std::optional<CompilerProbe> runCompilerProbe(std::string const& command, std::string const& argument) {
    std::string probeCommand = command + " " + argument + " 2>&1";
#if defined(_WIN32)
    FILE* pipe = _popen(probeCommand.c_str(), "r");
#else
    FILE* pipe = popen(probeCommand.c_str(), "r");
#endif
    if (!pipe) return std::nullopt;
    CompilerProbe result;
    char buffer[512];
    while (std::fgets(buffer, sizeof(buffer), pipe)) {
        if (result.output.size() < 16384) result.output.append(buffer, std::min<std::size_t>(std::strlen(buffer), 16384 - result.output.size()));
    }
#if defined(_WIN32)
    result.exitCode = _pclose(pipe);
#else
    result.exitCode = pclose(pipe);
#endif
    if (result.output.empty()) return std::nullopt;
    return result;
}

std::optional<CompilerKind> compilerKindFromProbe(CompilerProbe const& probe,
                                                  std::optional<CompilerKind> expected,
                                                  std::string const& display) {
    std::string output = toLower(probe.output);
    std::string name = toLower(fs::path(display).filename().string());
    bool shellFailure = output.find("not found") != std::string::npos ||
                        output.find("not recognized as an internal or external command") != std::string::npos ||
                        output.find("no such file") != std::string::npos ||
                        output.find("permission denied") != std::string::npos;
    if (shellFailure) return std::nullopt;
    if (output.find("microsoft") != std::string::npos || output.find("optimizing compiler") != std::string::npos)
        return CompilerKind::MSVC;
    if (name.find("clang-cl") != std::string::npos && (output.find("clang") != std::string::npos || probe.exitCode == 0))
        return CompilerKind::ClangCL;
    if (output.find("clang") != std::string::npos) return CompilerKind::Clang;
    if (output.find("g++") != std::string::npos || output.find("gcc") != std::string::npos ||
        output.find("gnu") != std::string::npos || output.find("mingw") != std::string::npos)
        return CompilerKind::GCC;
    if (name == "cl" || name == "cl.exe") {
        if (probe.exitCode == 0 || (expected && *expected == CompilerKind::MSVC)) return CompilerKind::MSVC;
    }
    if (expected && probe.exitCode == 0) return expected;
    return std::nullopt;
}

std::optional<CompilerKind> compilerKindHint(std::string const& value) {
    std::string lower = toLower(value);
    if (lower.find("clang-cl") != std::string::npos) return CompilerKind::ClangCL;
    std::string base = toLower(fs::path(value).filename().string());
    if (base == "cl" || base == "cl.exe") return CompilerKind::MSVC;
    if (lower.find("clang") != std::string::npos) return CompilerKind::Clang;
    if (lower.find("g++") != std::string::npos || lower.find("gcc") != std::string::npos ||
        lower.find("mingw") != std::string::npos)
        return CompilerKind::GCC;
    return std::nullopt;
}

bool reportsWindowsTarget(std::string const& command, std::string const& display) {
    auto probe = runCompilerProbe(command, "-dumpmachine");
    std::string target = probe ? toLower(probe->output) : std::string{};
    std::string name = toLower(display);
    return target.find("mingw") != std::string::npos || target.find("windows") != std::string::npos ||
           name.find("mingw") != std::string::npos;
}

std::optional<CompilerInfo> verifyCompiler(std::string command, std::string display,
                                           std::optional<CompilerKind> expected,
                                           TargetOS target) {
    std::vector<std::string> probeArgs;
    if (expected && usesMsvcCommandLine(*expected)) probeArgs = {"/Bv", "/?", "--version"};
    else probeArgs = {"--version", "-v", "/Bv", "/?"};
    for (auto const& arg : probeArgs) {
        auto probe = runCompilerProbe(command, arg);
        if (!probe) continue;
        auto kind = compilerKindFromProbe(*probe, expected, display);
        if (!kind) continue;
        bool crossWindows = isWindowsCrossTarget(target);
        if (crossWindows && (usesMsvcCommandLine(*kind) || !reportsWindowsTarget(command, display))) continue;
        return CompilerInfo{std::move(command), std::move(display), *kind, crossWindows};
    }
    return std::nullopt;
}

void announceCompiler(CompilerInfo const& compiler) {
    std::println("note: using {} C++ compiler: {}", compilerKindName(compiler.kind), compiler.displayPath);
    if (compiler.crossWindows) std::println("note: this compiler targets Windows from the current host");
}

std::string trimWhitespace(std::string value) {
    auto isSpace = [](unsigned char c) { return std::isspace(c) != 0; };
    auto first = std::find_if_not(value.begin(), value.end(), isSpace);
    auto last = std::find_if_not(value.rbegin(), value.rend(), isSpace).base();
    if (first >= last) return {};
    return std::string(first, last);
}

bool hasInteractiveInput() {
#if defined(_WIN32)
    return _isatty(_fileno(stdin)) != 0;
#else
    return isatty(STDIN_FILENO) != 0;
#endif
}

std::optional<CompilerInfo> verifyManualCompiler(std::string input, TargetOS target) {
    input = trimWhitespace(std::move(input));
    if (input.size() >= 2 && ((input.front() == '"' && input.back() == '"') ||
                              (input.front() == '\'' && input.back() == '\'')))
        input = input.substr(1, input.size() - 2);
    if (input.empty()) return std::nullopt;

    std::error_code ec;
    fs::path requested(input);
    if (fs::is_directory(requested, ec)) {
        for (CompilerKind family : {CompilerKind::GCC, CompilerKind::Clang, CompilerKind::MSVC}) {
            for (auto const& name : compilerNamesFor(family, target)) {
                if (auto path = executableInDirectory(requested, name)) {
                    auto hint = compilerKindHint(name);
                    if (!hint) hint = family;
                    if (auto compiler = verifyCompiler(shQuote(path->string()), path->string(), hint, target)) return compiler;
                }
            }
        }
        return std::nullopt;
    }

    auto path = findExecutable(input);
    if (!path) return std::nullopt;
    return verifyCompiler(shQuote(path->string()), path->string(), compilerKindHint(path->filename().string()), target);
}

std::optional<CompilerInfo> promptForCompilerPath(TargetOS target) {
    bool crossWindows = isWindowsCrossTarget(target);
    std::println(stderr, "error: no supported C++23 compiler was found on PATH.");
    if (!hasInteractiveInput()) {
        std::println(stderr, "       Install GCC/Clang (or MSVC on Windows), set CXX, or run from a terminal to enter a compiler path.");
        if (crossWindows) std::println(stderr, "       For --windows from Linux/macOS, provide a MinGW-w64 cross-compiler.");
        return std::nullopt;
    }
    std::println("Enter the path to a GCC, Clang, or MSVC C++ compiler executable.");
    if (crossWindows) std::println("For this Windows target, use a Windows-targeting MinGW-w64 compiler.");
    for (;;) {
        std::print("Compiler path (press Enter to cancel): ");
        std::fflush(stdout);
        std::string input;
        if (!std::getline(std::cin, input)) return std::nullopt;
        input = trimWhitespace(std::move(input));
        if (input.empty()) return std::nullopt;
        if (auto compiler = verifyManualCompiler(input, target)) {
            announceCompiler(*compiler);
            return compiler;
        }
        std::println(stderr, "error: '{}' is not a usable C++23 compiler for this target; enter an executable path or press Enter to cancel.", input);
    }
}

std::optional<CompilerInfo> resolveCompiler(TargetOS target, bool verbose) {
    if (char const* cxx = std::getenv("CXX"); cxx && *cxx) {
        std::string command(cxx);
        if (auto compiler = verifyCompiler(command, command, compilerKindHint(command), target)) {
            announceCompiler(*compiler);
            return compiler;
        }
        std::println(stderr, "warning: CXX='{}' was not a usable C++23 compiler for this target; searching standard locations.", command);
    }

    std::vector<CompilerKind> order{CompilerKind::GCC, CompilerKind::Clang, CompilerKind::MSVC};
    // Include a spare slot for compilerPriority's defensive "unknown" rank;
    // it is not expected for the current enum, but keeps probing robust if a
    // future compiler family is added before the priority table is updated.
    std::vector<std::optional<CompilerInfo>> fallback(4);
    for (CompilerKind preferred : order) {
        if (verbose) std::println("checking {} compiler candidates on PATH...", compilerKindName(preferred));
        for (auto const& name : compilerNamesFor(preferred, target)) {
            auto path = findExecutable(name);
            if (!path) continue;
            auto hint = compilerKindHint(name);
            if (!hint) hint = preferred;
            auto compiler = verifyCompiler(shQuote(path->string()), path->string(), hint, target);
            if (!compiler) continue;
            int rank = compilerPriority(compiler->kind);
            if (rank < compilerPriority(preferred)) {
                announceCompiler(*compiler);
                return compiler;
            }
            if (!fallback[static_cast<std::size_t>(rank)]) fallback[static_cast<std::size_t>(rank)] = compiler;
            if (rank == compilerPriority(preferred)) {
                announceCompiler(*compiler);
                return compiler;
            }
        }
        int rank = compilerPriority(preferred);
        if (fallback[static_cast<std::size_t>(rank)]) {
            announceCompiler(*fallback[static_cast<std::size_t>(rank)]);
            return fallback[static_cast<std::size_t>(rank)];
        }
    }
    return promptForCompilerPath(target);
}

// Windows-specific extra flags, needed ONLY when cross-compiling (a real
// Windows-hosted `g++`/MinGW build doesn't need any of this - it's
// already linking against its own real system DLLs correctly by
// default). `-static -static-libgcc -static-libstdc++`: statically
// links libgcc/libstdc++/libwinpthread into the `.exe` itself, so it
// runs standalone on a bare Windows install with NO MinGW runtime DLLs
// (`libgcc_s_seh-1.dll`/`libstdc++-6.dll`/`libwinpthread-1.dll`) needing
// to be separately installed or shipped alongside it - verified
// necessary by direct testing: a dynamically-linked cross-compiled
// `.exe` fails to even start under a real Windows loader (and under
// Wine, which surfaces the exact same `STATUS_DLL_NOT_FOUND`-class
// error) with those three DLLs reported missing; the fully static build
// starts and runs correctly with zero extra files. `-s`: strips
// debug/symbol info at link time - a meaningful size reduction (roughly
// 2x smaller in direct testing) for a binary that's about to be
// redistributed, with no effect on program behavior.
std::string windowsExtraFlags(TargetOS target, CompilerInfo const& compiler) {
    if (target != TargetOS::Windows || !compiler.crossWindows || usesMsvcCommandLine(compiler.kind)) return "";
    return "-static -static-libgcc -static-libstdc++ -s ";
}

// POSIX dynamic loading is in libc on newer Linux releases but remains in
// libdl on older supported toolchains. Windows resolves LoadLibrary/GetProcAddress
// from the system libraries already linked by the platform toolchain.
std::string nativeRuntimeLinkFlags(TargetOS target) {
#if defined(__linux__)
    if (target == TargetOS::Host) return " -ldl";
#else
    (void)target;
#endif
    return "";
}

// Compiles `cppPath` into `exePath` using the selected compiler's native
// command-line dialect and the requested optimization profile. A standalone
// source omits the runtime include path; other generated programs need it.
bool compileOne(std::string const& cppPath, std::string const& exePath, fs::path const& runtimeDir,
                BuildProfile profile, bool verbose, CompilerInfo const& compiler,
                TargetOS target = TargetOS::Host) {
    std::string cmd = compiler.command;
    if (usesMsvcCommandLine(compiler.kind)) {
        cmd += " /nologo /std:c++latest /EHsc /W4 ";
        if (fs::exists(runtimeDir)) cmd += "/I" + shQuote(runtimeDir.string()) + " ";
        cmd += flagsFor(profile, compiler) + shQuote(cppPath) + " /Fe:" + shQuote(exePath);
        if (compiler.kind == CompilerKind::MSVC && profile != BuildProfile::Debug)
            cmd += " /link /LTCG /OPT:REF";
    } else {
        cmd += " -std=c++23 -Wall -Wextra ";
        if (fs::exists(runtimeDir)) cmd += "-I" + shQuote(runtimeDir.string()) + " ";
        cmd += flagsFor(profile, compiler) + windowsExtraFlags(target, compiler) +
               shQuote(cppPath) + nativeRuntimeLinkFlags(target) + " -o " + shQuote(exePath);
    }
    std::string targetNote = target == TargetOS::Windows
        ? (compiler.crossWindows ? " (Windows x64 cross-compile)" : " (Windows x64 target)")
        : "";
    std::println("==> Building {}{} ...", labelFor(profile, compiler), targetNote);
    if (verbose) std::println("    $ {}", cmd);
    std::fflush(stdout);
    bool ok = std::system(cmd.c_str()) == 0;
    if (ok) std::println("    -> {}", exePath);
    return ok;
}

// `pytocppiler run --windows` on a non-Windows host can't just `std::system()`
// the resulting PE `.exe` directly (it's not a native executable for
// THIS machine) - it needs an x86-64 Windows emulation/compatibility
// layer. `wine` (https://www.winehq.org) is the de facto standard one,
// widely used in real cross-platform CI pipelines specifically to
// validate Windows builds without needing actual Windows hardware - so
// using it here is a legitimate way to verify a cross-compiled `.exe`
// really runs correctly, not a simulation/approximation of running it.
// Uses a dedicated `WINEPREFIX`/`XDG_RUNTIME_DIR` under the system temp
// directory (rather than the caller's real `$HOME/.wine`) so repeated
// runs are consistent and don't pollute - or depend on the state of - a
// developer's own actual Wine installation, if they have one for
// unrelated reasons. Returns the child process's exit code, or -1 if
// `wine` itself isn't available (a build-only result - NOT a build or
// program failure - printed as a clear informational note so a user on
// a genuinely Windows-less, Wine-less machine still gets their `.exe`,
// just without this engine also being able to run it for them).
int runWindowsExe(std::string const& exePath, bool verbose) {
#if defined(_WIN32)
    std::string cmd = shQuote(exePath);
    std::fflush(stdout);
    return std::system(cmd.c_str());
#else
    if (std::system("which wine > /dev/null 2>&1") != 0) {
        std::println("note: 'wine' isn't on PATH, so this Windows .exe can't be run from here -");
        std::println("      copy it to a real Windows machine (or install Wine - e.g. 'sudo apt-get");
        std::println("      install wine64' on Debian/Ubuntu - to run/test it from this machine too).");
        return -1;
    }
    // Wine refuses to create its configuration directory under a path it
    // doesn't consider "owned" by the current user (verified by direct
    // testing: a plain system temp directory like `/tmp` itself - a
    // shared, sticky-bit, root-owned directory on most Linux systems -
    // is rejected outright with "'/tmp' is not owned by you"), so this
    // deliberately uses a directory under `$HOME` (falling back to the
    // current working directory if `$HOME` isn't set) instead of
    // `fs::temp_directory_path()`.
    char const* homeEnv = std::getenv("HOME");
    fs::path base = homeEnv ? fs::path(homeEnv) : fs::current_path();
    fs::path winePrefix = base / ".cache" / "pytocppiler-wine-prefix";
    fs::path xdgRuntime = base / ".cache" / "pytocppiler-wine-xdg-runtime";
    std::error_code ec;
    fs::create_directories(xdgRuntime, ec);
    std::string cmd = "env WINEPREFIX=" + shQuote(winePrefix.string()) +
                       " XDG_RUNTIME_DIR=" + shQuote(xdgRuntime.string()) +
                       " WINEDEBUG=-all wine " + shQuote(fs::absolute(exePath).string());
    if (verbose) std::println("    $ {}", cmd);
    std::fflush(stdout);
    return std::system(cmd.c_str());
#endif
}

// ---------------------------------------------------------------------
// `pytocppiler build <file>` - transpile + compile, does NOT run.
// ---------------------------------------------------------------------
int runBuildCmd(std::string const& inputPath, std::string const& argv0,
                std::vector<std::string> const& importSearchPaths, bool verbose,
                bool debugMode, bool releaseMode, bool standalone, bool windowsTarget) {
    TargetOS target = windowsTarget ? TargetOS::Windows : TargetOS::Host;
    auto compiler = resolveCompiler(target, verbose);
    if (!compiler) { pauseIfFreshConsole(); return 1; }

    auto cpp = transpile(inputPath, importSearchPaths, verbose);
    if (!cpp) { pauseIfFreshConsole(); return 1; }

    fs::path runtimeDir = findRuntimeDir(argv0);
    if (standalone) {
        auto embedded = embedRuntimeIntoSource(*cpp, runtimeDir);
        if (!embedded) { pauseIfFreshConsole(); return 1; }
        cpp = embedded;
    }

    fs::path src(inputPath);
    fs::path stem = src.parent_path() / src.stem();
    std::string cppPath = stem.string() + ".generated.cpp";
    {
        std::ofstream out(cppPath, std::ios::binary);
        if (!out) { std::println(stderr, "error: cannot write '{}'", cppPath); return 1; }
        out << *cpp;
    }
    std::println("Transpiled {} -> {}{}", inputPath, cppPath, standalone ? " (standalone - runtime embedded)" : "");
    std::println("");

#if defined(_WIN32)
    std::string exeSuffix = ".exe";
#else
    std::string exeSuffix = windowsTarget ? ".exe" : "";
#endif

    bool anyOk = false;
    std::vector<std::string> builtPaths;

    if (debugMode) {
        std::string exe = stem.string() + ".debug" + exeSuffix;
        if (compileOne(cppPath, exe, runtimeDir, BuildProfile::Debug, verbose, *compiler, target)) { anyOk = true; builtPaths.push_back(exe); }
    } else if (releaseMode) {
        std::string exe = stem.string() + exeSuffix;
        if (compileOne(cppPath, exe, runtimeDir, BuildProfile::Native, verbose, *compiler, target)) { anyOk = true; builtPaths.push_back(exe); }
    } else {
        std::string portableExe = stem.string() + exeSuffix;
        std::string nativeExe = stem.string() + ".native" + exeSuffix;
        if (compileOne(cppPath, portableExe, runtimeDir, BuildProfile::Portable, verbose, *compiler, target)) { anyOk = true; builtPaths.push_back(portableExe); }
        else { std::println(stderr, "error: portable build failed with the selected C++23 compiler."); }
        std::println("");
        if (compileOne(cppPath, nativeExe, runtimeDir, BuildProfile::Native, verbose, *compiler, target)) { builtPaths.push_back(nativeExe); }
        else { std::println(stderr, "warning: -march=native build failed (continuing - the portable build above is fine)"); }
    }

    if (!anyOk) { pauseIfFreshConsole(); return 1; }

    std::println("");
    std::println("Build complete:");
    for (auto const& p : builtPaths) std::println("  {}", p);
    std::println("  {}   (generated C++ source, for inspection)", cppPath);
    std::println("");
    std::println("(use 'pytocppiler run {}' to also execute it immediately)", inputPath);

    pauseIfFreshConsole();
    return 0;
}

// ---------------------------------------------------------------------
// `pytocppiler run <file>` - transpile + compile ONE binary, fastest for this
// machine by default, then execute it immediately.
// ---------------------------------------------------------------------
int runRunCmd(std::string const& inputPath, std::string const& argv0,
              std::vector<std::string> const& importSearchPaths, bool verbose,
              bool debugMode, bool releaseMode, bool standalone, bool windowsTarget) {
    (void)releaseMode; // run's default already is the fastest profile; --release is accepted as a no-op alias
    TargetOS target = windowsTarget ? TargetOS::Windows : TargetOS::Host;
    auto compiler = resolveCompiler(target, verbose);
    if (!compiler) { pauseIfFreshConsole(); return 1; }

    auto cpp = transpile(inputPath, importSearchPaths, verbose);
    if (!cpp) { pauseIfFreshConsole(); return 1; }

    fs::path runtimeDir = findRuntimeDir(argv0);
    if (standalone) {
        auto embedded = embedRuntimeIntoSource(*cpp, runtimeDir);
        if (!embedded) { pauseIfFreshConsole(); return 1; }
        cpp = embedded;
    }

    fs::path src(inputPath);
    fs::path stem = src.parent_path() / src.stem();
    std::string cppPath = stem.string() + ".generated.cpp";
    {
        std::ofstream out(cppPath, std::ios::binary);
        if (!out) { std::println(stderr, "error: cannot write '{}'", cppPath); return 1; }
        out << *cpp;
    }
    std::println("Transpiled {} -> {}{}", inputPath, cppPath, standalone ? " (standalone - runtime embedded)" : "");
    std::println("");

#if defined(_WIN32)
    std::string exeSuffix = ".exe";
#else
    std::string exeSuffix = windowsTarget ? ".exe" : "";
#endif
    std::string exe = stem.string() + exeSuffix;

    // Since this binary runs on the same machine right away (never shared),
    // the default profile is the fastest one available - '--debug' is the
    // only thing that deliberately trades speed for sanitizers/diagnostics.
    // For `--windows`, "this machine" still means "the CPU this `pytocppiler`
    // process is actually running on" (cross-compiling doesn't change
    // which physical CPU's feature set `-march=native` detects - GCC's
    // detection reads the HOST's CPUID, not the target OS), so the exact
    // same "fastest for this one machine, not for sharing" caveat applies
    // equally to a `--windows --release`/default `.exe` - see
    // `labelFor`'s/`compileOne`'s own wording.
    BuildProfile profile = debugMode ? BuildProfile::Debug : BuildProfile::Native;
    if (!compileOne(cppPath, exe, runtimeDir, profile, verbose, *compiler, target)) {
        if (profile == BuildProfile::Native) {
            std::println(stderr, "note: -march=native build failed - retrying with portable flags...");
            if (!compileOne(cppPath, exe, runtimeDir, BuildProfile::Portable, verbose, *compiler, target)) {
                std::println(stderr, "error: build failed with the selected C++23 compiler.");
                pauseIfFreshConsole();
                return 1;
            }
        } else {
            std::println(stderr, "error: build failed with the selected C++23 compiler.");
            pauseIfFreshConsole();
            return 1;
        }
    }

    std::println("");
    std::println("==> Running {} ...", exe);
    std::println("------------------------------------------------------------");
    std::fflush(stdout);
    std::fflush(stderr);
    auto t0 = std::chrono::steady_clock::now();
    int runResult;
    bool ranAtAll = true;
    if (windowsTarget) {
        runResult = runWindowsExe(exe, verbose);
        ranAtAll = runResult != -1;
    } else {
#if defined(_WIN32)
        std::string runCmd = shQuote(exe);
#else
        std::string runCmd = shQuote(fs::path(exe).is_absolute() ? exe : "./" + exe);
#endif
        runResult = std::system(runCmd.c_str());
    }
    auto t1 = std::chrono::steady_clock::now();
    std::println("------------------------------------------------------------");
    if (ranAtAll) {
        std::println("Program exited with code {}", runResult);
        if (verbose) std::println("  [run]     wall time {:.2f} ms", msBetween(t0, t1));
    }

    std::println("");
    std::println("  {}   ({})", exe, windowsTarget ? "Windows x64 binary - see note above if it didn't run here" : "binary, this machine");
    std::println("  {}   (generated C++ source, for inspection)", cppPath);

    pauseIfFreshConsole();
    return 0;
}

// ---------------------------------------------------------------------
// `pytocppiler inspect <file>` - structural summary, writes nothing.
// ---------------------------------------------------------------------
std::string paramSummary(std::vector<max::Param> const& params,
                          std::optional<std::string> const& starArgs,
                          std::optional<std::string> const& starKwargs) {
    std::vector<std::string> parts;
    for (auto const& p : params) parts.push_back(p.defaultValue ? (p.name + "=...") : p.name);
    if (starArgs) parts.push_back("*" + *starArgs);
    if (starKwargs) parts.push_back("**" + *starKwargs);
    std::string s;
    for (std::size_t i = 0; i < parts.size(); ++i) { if (i) s += ", "; s += parts[i]; }
    return s;
}

int runInspect(std::string const& inputPath, std::vector<std::string> const& importSearchPaths, bool verbose) {
    std::string source;
    if (!readFile(inputPath, source)) {
        std::println(stderr, "error: cannot read file '{}'", inputPath);
        return 1;
    }
    max::PythonSourceDecodeResult decoded = max::decodePythonSource(std::move(source));
    source = max::normalizeNewlines(std::move(decoded.text));

    std::size_t lineCount = countLines(source);
    std::println("File: {}", inputPath);
    std::println("  {} source line(s)", lineCount);

    max::DiagnosticEngine diags(inputPath, source);
    if (!decoded.error.empty()) {
        diags.error(decoded.errorLine, 1, std::move(decoded.error));
        diags.printAll();
        return 1;
    }
    auto programOpt = lexAndParse(source, diags, verbose);
    if (!programOpt) {
        std::println(stderr, "");
        std::println(stderr, "could not inspect further - fix the syntax error(s) above first");
        return 1;
    }
    max::Program& program = *programOpt;

    std::vector<std::string> imports;
    struct ClassInfo { std::string name; std::vector<std::string> bases; std::vector<std::string> methods; };
    std::vector<ClassInfo> classes;
    struct FuncInfo { std::string name, params; };
    std::vector<FuncInfo> functions;
    std::vector<std::string> globals;
    std::size_t otherStmts = 0;

    for (auto const& stmt : program.stmts) {
        switch (stmt.kind) {
            case max::StmtKind::Import: {
                std::string line = "import ";
                for (std::size_t i = 0; i < stmt.importModules.size(); ++i) {
                    if (i) line += ", ";
                    auto const& m = stmt.importModules[i];
                    line += m.name;
                    if (!m.asname.empty()) line += " as " + m.asname;
                }
                imports.push_back(line);
                break;
            }
            case max::StmtKind::ImportFrom: {
                std::string line = "from " + stmt.name + " import ";
                if (stmt.importIsStar) {
                    line += "*";
                } else {
                    for (std::size_t i = 0; i < stmt.importNames.size(); ++i) {
                        if (i) line += ", ";
                        auto const& n = stmt.importNames[i];
                        line += n.name;
                        if (!n.asname.empty()) line += " as " + n.asname;
                    }
                }
                imports.push_back(line);
                break;
            }
            case max::StmtKind::ClassDef: {
                ClassInfo info;
                info.name = stmt.name;
                info.bases = stmt.baseClassNames;
                for (auto const& m : stmt.classBody) {
                    if (m.kind == max::StmtKind::FunctionDef) info.methods.push_back(m.name);
                }
                classes.push_back(std::move(info));
                break;
            }
            case max::StmtKind::FunctionDef: {
                functions.push_back({stmt.name, paramSummary(stmt.params, stmt.starArgsName, stmt.starKwargsName)});
                break;
            }
            case max::StmtKind::Assign: {
                bool isSimpleName = stmt.targets.empty() && stmt.nestedTargets.empty() &&
                                     !stmt.subscriptTargetContainer && !stmt.sliceTargetContainer &&
                                     !stmt.attrTargetObject && !stmt.name.empty();
                if (isSimpleName) globals.push_back(stmt.name);
                else ++otherStmts;
                break;
            }
            default:
                ++otherStmts;
                break;
        }
    }

    std::println("  {} top-level statement(s)", program.stmts.size());
    std::println("");

    std::println("Imports ({}):", imports.size());
    for (auto const& s : imports) std::println("  {}", s);

    std::println("");
    std::println("Classes ({}):", classes.size());
    for (auto const& c : classes) {
        std::string basesJoined;
        for (std::size_t i = 0; i < c.bases.size(); ++i) { if (i) basesJoined += ", "; basesJoined += c.bases[i]; }
        std::string baseStr = c.bases.empty() ? "no base" : ("base(s): " + basesJoined);
        std::string methodList;
        for (std::size_t i = 0; i < c.methods.size(); ++i) { if (i) methodList += ", "; methodList += c.methods[i]; }
        std::println("  {} ({}) - {} method(s): {}", c.name, baseStr, c.methods.size(), methodList);
    }

    std::println("");
    std::println("Functions ({}):", functions.size());
    for (auto const& f : functions) std::println("  {}({})", f.name, f.params);

    std::println("");
    std::println("Top-level variable(s) ({}):", globals.size());
    if (!globals.empty()) {
        std::string list;
        for (std::size_t i = 0; i < globals.size(); ++i) { if (i) list += ", "; list += globals[i]; }
        std::println("  {}", list);
    }

    std::println("");
    std::println("Other top-level statement(s): {}", otherStmts);

    std::println("");
    auto t0 = std::chrono::steady_clock::now();
    auto generated = max::generateCpp(program, diags, inputPath, importSearchPaths);
    auto t1 = std::chrono::steady_clock::now();
    if (generated.ok && !diags.hasErrors()) {
        std::println("Codegen check: OK - transpiles cleanly to {} line(s) of C++{}", countLines(generated.cpp),
                      verbose ? std::format(" ({:.2f} ms)", msBetween(t0, t1)) : "");
        if (diags.warningCount() > 0) {
            std::println("{} warning(s):", diags.warningCount());
            diags.printAll();
        }
        return 0;
    }
    std::println(stderr, "Codegen check: FAILED");
    diags.printAll();
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    // Unbuffered so our own messages always interleave correctly with both
    // stderr and the direct console writes of child processes we spawn.
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    std::vector<std::string> rawArgs(argv + 1, argv + argc);
    if (rawArgs.empty()) { printUsage(); return 1; }

    // ---- Pass 1: pull out global flags (work in any position, with any
    // subcommand) before touching anything positional. ----
    bool verbose = false, debugMode = false, releaseMode = false, showVersion = false, showHelp = false;
    bool standalone = false, windowsTarget = false;
    std::vector<std::string> importSearchPaths;
    std::vector<std::string> args; // everything left after stripping global flags

    for (std::size_t i = 0; i < rawArgs.size(); ++i) {
        std::string const& a = rawArgs[i];
        if (a == "-h" || a == "--help") { showHelp = true; }
        else if (a == "--version") { showVersion = true; }
        else if (a == "--verbose") { verbose = true; }
        else if (a == "--debug") { debugMode = true; }
        else if (a == "--release") { releaseMode = true; }
        else if (a == "--standalone") { standalone = true; }
        else if (a == "--windows") { windowsTarget = true; }
        else if (a.rfind("-I", 0) == 0 && a != "-I") { importSearchPaths.push_back(a.substr(2)); }
        else if (a == "-I" && i + 1 < rawArgs.size()) { importSearchPaths.push_back(rawArgs[++i]); }
        else { args.push_back(a); }
    }

    if (showVersion) { printVersion(); return 0; }
    if (showHelp) { printUsage(); return 0; }
    if (debugMode && releaseMode) {
        std::println(stderr, "error: --debug and --release are mutually exclusive");
        return 1;
    }
    if (args.empty()) { printUsage(); return 1; }

    // ---- Pass 2: figure out the subcommand (or default to bare-file mode). ----
    static const std::vector<std::string> kSubcommands = {"check", "transpile", "build", "run", "inspect"};
    std::string cmd;
    std::vector<std::string> remaining = args;
    if (std::find(kSubcommands.begin(), kSubcommands.end(), remaining[0]) != kSubcommands.end()) {
        cmd = remaining[0];
        remaining.erase(remaining.begin());
    }

    // ---- Pass 3: pull `-o <path>` (only meaningful for 'transpile', also
    // the legacy no-subcommand `pytocppiler input -o output.cpp` form) out of what's
    // left, leaving pure positional arguments. ----
    std::optional<std::string> outputPath;
    std::vector<std::string> positional;
    for (std::size_t i = 0; i < remaining.size(); ++i) {
        if (remaining[i] == "-o") {
            if (i + 1 >= remaining.size()) { std::println(stderr, "error: -o requires an argument"); return 1; }
            outputPath = remaining[++i];
        } else {
            positional.push_back(remaining[i]);
        }
    }

    // No explicit subcommand: `-o` present means the legacy transpile-only
    // shorthand; otherwise a bare file means "run it".
    if (cmd.empty()) cmd = outputPath ? "transpile" : "run";

    if (outputPath && cmd != "transpile") {
        std::println(stderr, "error: -o is only valid with 'pytocppiler transpile' (got '{}')", cmd);
        return 1;
    }

    if (positional.size() != 1) {
        std::println(stderr, "error: 'pytocppiler {}' expects exactly one input file (got {})", cmd, positional.size());
        printUsage();
        return 1;
    }
    std::string inputPath = positional[0];
    if (isReservedMaxExtension(inputPath)) {
        std::println(stderr, "error: PyToCp-Piler does not accept '{}'; .mx and .max are reserved for the future Max language.", inputPath);
        return 1;
    }
    if (!hasRecognizedExtension(inputPath)) {
        std::println(stderr, "error: PyToCp-Piler accepts Python source files with a .py extension; got '{}'", inputPath);
        return 1;
    }

    if ((debugMode || releaseMode) && cmd != "build" && cmd != "run") {
        std::println(stderr, "note: --debug/--release only affect 'build'/'run' - ignoring for '{}'", cmd);
    }
    if (windowsTarget && cmd != "build" && cmd != "run") {
        std::println(stderr, "note: --windows only affects 'build'/'run' - ignoring for '{}'", cmd);
    }
    if (cmd == "check") return runCheck(inputPath, importSearchPaths, verbose);
    if (cmd == "transpile") return runTranspileCmd(inputPath, outputPath, importSearchPaths, verbose, standalone, argv[0]);
    if (cmd == "inspect") return runInspect(inputPath, importSearchPaths, verbose);
    if (cmd == "build") return runBuildCmd(inputPath, argv[0], importSearchPaths, verbose, debugMode, releaseMode, standalone, windowsTarget);
    if (cmd == "run") return runRunCmd(inputPath, argv[0], importSearchPaths, verbose, debugMode, releaseMode, standalone, windowsTarget);

    // unreachable
    printUsage();
    return 1;
}
