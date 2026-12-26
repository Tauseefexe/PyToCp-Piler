# Makefile for PyToCp-Piler.
# Builds the CLI from the compiler core in src/compiler/ and the application
# entry point in src/cli/. Generated C++ uses runtime/pyrt.hpp and is compiled
# by the selected target compiler in src/cli/main.cpp.

# Prefer GCC, then Clang. Explicit `make CXX=...` or an environment CXX wins.
ifeq ($(origin CXX),default)
CXX := $(shell command -v g++ 2>/dev/null || command -v clang++ 2>/dev/null)
endif
ifeq ($(strip $(CXX)),)
$(error No GCC/Clang C++ compiler found. Install one or set CXX=/path/to/compiler.)
endif
CXXSTD   := -std=c++23
WARN     := -Wall -Wextra
# The default executable is optimized for the machine building it. Do not
# distribute this binary to unlike/older CPUs; use `make portable` instead.
NATIVE_OPT   ?= -O3 -march=native -mtune=native -flto -funroll-loops
PORTABLE_OPT ?= -O2 -flto
QUICKOPT     ?= -O0
HOST_OS      := $(shell uname -s 2>/dev/null)
ifeq ($(HOST_OS),Linux)
NATIVE_PLATFORM_OPT ?= -fno-plt
else
NATIVE_PLATFORM_OPT ?=
endif
CXXFLAGS     ?=
RUNTIME_DIR := $(abspath runtime)
PYTHON ?= python3
SRC      := src/compiler/lexer.cpp src/compiler/parser.cpp src/compiler/codegen.cpp src/cli/main.cpp
INCLUDE  := -Iinclude -DMAX_RUNTIME_DIR=\"$(RUNTIME_DIR)\"
BUILD    := build

.PHONY: all clean native portable quick test test-unicode-identifiers test-source-encoding test-python315-grammar bench-ctypes \
	python315-grammar-report check-python315-grammar-coverage FORCE

# Profiles may be changed on the command line, so intentionally rebuild each
# requested optimized binary rather than silently reusing a differently-flagged one.
FORCE:

all: native

native: $(BUILD)/pytocppiler

$(BUILD)/pytocppiler: FORCE $(SRC) $(wildcard include/pytocppiler/*.hpp) runtime/pyrt.hpp Makefile
	mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) $(NATIVE_OPT) $(NATIVE_PLATFORM_OPT) $(CXXFLAGS) $(INCLUDE) $(SRC) -o $(BUILD)/pytocppiler

# Build an architecture-neutral optimized executable for sharing with other
# machines. LTO needs a working linker plugin in the selected toolchain; if
# unavailable, override PORTABLE_OPT (for example, PORTABLE_OPT=-O2).
portable: $(BUILD)/pytocppiler-portable

$(BUILD)/pytocppiler-portable: FORCE $(SRC) $(wildcard include/pytocppiler/*.hpp) runtime/pyrt.hpp Makefile
	mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) $(PORTABLE_OPT) $(CXXFLAGS) $(INCLUDE) $(SRC) -o $(BUILD)/pytocppiler-portable

# `make quick` builds with -O0 to reduce compile time while iterating on the
# transpiler's own C++ source in src/compiler/ and src/cli/.
# It emits the same generated C++ as the optimized build, but the compiler
# executable itself runs slower. It always rebuilds so changing profiles
# cannot silently reuse the other build's executable.
#
# Use `make quick` only for compiler-development edit/build/test cycles.
# Use plain `make`/`make native` for maximum local optimization. The
# `build`/`run` subcommands compile generated C++ using their own target-
# program optimization profiles; this option affects only PyToCp-Piler itself.
quick:
	@echo "=============================================================================="
	@echo "WARNING: 'make quick' uses -O0: faster to compile, slower to run."
	@echo "The exact trade-off depends on your machine and toolchain. Use this only"
	@echo "for compiler-development iteration, not everyday use or benchmarking."
	@echo "Use 'make native' for the maximum local optimized compiler build."
	@echo "=============================================================================="
	mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) $(QUICKOPT) $(CXXFLAGS) $(INCLUDE) $(SRC) -o $(BUILD)/pytocppiler
	@echo "Quick build complete: $(BUILD)/pytocppiler (built with -O0 - fast to build, slower to run)"

test-unicode-identifiers: native
	$(CXX) $(CXXSTD) $(WARN) -Iinclude tests/test_unicode_identifier_data.cpp -o $(BUILD)/test_unicode_identifier_data
	$(BUILD)/test_unicode_identifier_data

test-source-encoding: native
	$(CXX) $(CXXSTD) $(WARN) -Iinclude tests/test_source_encoding.cpp -o $(BUILD)/test_source_encoding
	$(BUILD)/test_source_encoding

test: native test-unicode-identifiers test-source-encoding
	CXX="$(CXX)" PYTHON="$(PYTHON)" bash tests/run_tests.sh
	CXX="$(CXX)" PYTHON="$(PYTHON)" bash tests/test_sys_exit_boundaries.sh
	CXX="$(CXX)" PYTHON="$(PYTHON)" bash tests/run_ctypes_tests.sh native

test-python315-grammar: native test-unicode-identifiers test-source-encoding
	PYTHON="$(PYTHON)" bash tests/run_python315_syntax_tests.sh
	CXX="$(CXX)" PYTHON="$(PYTHON)" bash tests/run_tests.sh \
		async_iterator_laziness comprehension_scope_isolation \
		python315_unpack_comprehensions \
		python315_tstrings python315_tstrings_extended python315_tstrings_docstring \
		python315_unicode_identifiers python315_source_encoding_utf8_bom \
		python315_source_encoding_latin1 python315_source_encoding_cp1252 \
		python315_source_encoding_import python315_type_syntax \
		python315_starred_subscripts assignment_target_order loop_control_finally global_nonlocal generator_return_value \
		yield_from_return_value

# Regenerate the CPython 3.15.2 production/alternative inventory and stage map.
# Set CPYTHON_SOURCE to the root of the checksum-verified source tree when it
# is not in the bootstrap script's default /tmp location.
python315-grammar-report:
	$(PYTHON) tools/python315_grammar_coverage.py

# Intentional completion gate: this fails until every grammar production and
# PEG alternative has evidence for lexer, parser, AST, semantics, codegen,
# tests, and CPython 3.15.2 verification (or a justified not_applicable stage).
check-python315-grammar-coverage:
	$(PYTHON) tools/python315_grammar_coverage.py --check-only --require-complete

# Non-gating runtime comparison for the same fixture call from direct C++,
# the generated guarded c_int accumulation kernel, and CPython ctypes.
# Set FFI_BENCH_ITERS/FFI_BENCH_TRIALS to adjust.
bench-ctypes: native
	CXX="$(CXX)" PYTHON="$(PYTHON)" bash tests/benchmark_ctypes.sh

clean:
	rm -rf $(BUILD)
