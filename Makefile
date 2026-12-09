# Makefile for PyToCp-Piler.
# Builds the transpiler executable with GCC (preferred) or Clang; an explicit
# CXX setting overrides auto-selection. Generated C++ uses the C++23 runtime
# in runtime/pyrt.hpp and is compiled by the selected target compiler in src/main.cpp.

# Prefer GCC, then Clang. Explicit `make CXX=...` or an environment CXX wins.
ifeq ($(origin CXX),default)
CXX := $(shell command -v g++ 2>/dev/null || command -v clang++ 2>/dev/null)
endif
ifeq ($(strip $(CXX)),)
$(error No GCC/Clang C++ compiler found. Install one or set CXX=/path/to/compiler.)
endif
CXXSTD   := -std=c++23
WARN     := -Wall -Wextra
OPT      := -O2
QUICKOPT := -O0
RUNTIME_DIR := $(abspath runtime)
SRC      := src/lexer.cpp src/parser.cpp src/codegen.cpp src/main.cpp
INCLUDE  := -Iinclude -DMAX_RUNTIME_DIR=\"$(RUNTIME_DIR)\"
BUILD    := build

.PHONY: all clean native quick test

all: native

native: $(BUILD)/pytocppiler

$(BUILD)/pytocppiler: $(SRC) $(wildcard include/*.hpp) runtime/pyrt.hpp
	mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) $(OPT) $(INCLUDE) $(SRC) -o $(BUILD)/pytocppiler

# `make quick` - builds build/pytocppiler with -O0 instead of -O2, to reduce
# compile time while iterating on the transpiler's own C++ source (src/*.cpp).
# This does not change correctness: it should emit the same generated C++ as
# `make native`, but the compiler executable itself runs slower because its
# optimization passes are disabled. The exact trade-off depends on the
# machine and toolchain; no current timing ratio is claimed here. Always
# rebuilds so switching between `make quick` and `make native` cannot
# silently reuse the other build's executable.
#
# Use `make quick` only for compiler-development edit/build/test cycles.
# Use plain `make`/`make native` for everyday use and benchmarks. The
# `build`/`run` subcommands still compile generated C++ using their normal
# target-program optimization profile; this option affects only the
# PyToCp-Piler executable itself.
quick:
	@echo "=============================================================================="
	@echo "WARNING: 'make quick' uses -O0: faster to compile, slower to run."
	@echo "The exact trade-off depends on your machine and toolchain. Use this only"
	@echo "for compiler-development iteration, not everyday use or benchmarking."
	@echo "Use 'make native' for the normal optimized compiler build."
	@echo "=============================================================================="
	mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) $(QUICKOPT) $(INCLUDE) $(SRC) -o $(BUILD)/pytocppiler
	@echo "Quick build complete: $(BUILD)/pytocppiler (built with -O0 - fast to build, slower to run)"

test: native
	CXX="$(CXX)" bash tests/run_tests.sh

clean:
	rm -rf $(BUILD)
