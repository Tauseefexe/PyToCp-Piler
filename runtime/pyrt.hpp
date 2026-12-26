// pyrt.hpp - PyToCp-Piler runtime support library.
//
// This is embedded verbatim (see src/compiler/codegen.cpp) into the top of every
// generated C++ program that needs more than milestone-1/2-style constant
// output - i.e. anything using loops, functions, f-strings, dict/tuple/set,
// input(), or variables whose static type can't be pinned down to one
// native C++ type.
//
// Design: `Val` is a dynamically-tagged value (mirrors real Python's object
// model closely enough for this subset) used for function parameters and
// returns, container elements, and Python `int` values. Keeping ints in `Val`
// lets ordinary integer arithmetic use a checked int64 fast case and promote
// to BigInt without changing a variable's C++ type. Proven `float`/`bool`
// locals and eligible monomorphic function overloads can use raw native C++
// types; other dynamic operations use `Val` dispatch. Everything is compiled
// C++, not interpreted by a Python runtime.
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <initializer_list>
#include <vector>
#include <memory>
#include <functional>
#include <variant>
#include <stdexcept>
#include <cmath>
#include <limits>
#include <charconv>
#include <format>
#include <sstream>
#include <iostream>
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <new>
#include <optional>
#include <cctype>
#include <unordered_map>
#include <unordered_set>
#include <coroutine>
#include <regex>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <exception>
#include <chrono>
#include <queue>
#include <thread>
#include <deque>
#include <mutex>
#include <atomic>
#include <type_traits>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#define PYRT_UNDEFINE_NOMINMAX
#endif
#include <windows.h>
#ifdef PYRT_UNDEFINE_NOMINMAX
#undef NOMINMAX
#undef PYRT_UNDEFINE_NOMINMAX
#endif
#else
#include <dlfcn.h>
#endif

namespace pyrt {

struct Val;
struct BigInt;
using ValList = std::vector<Val>;
using ValPair = std::pair<Val, Val>;
// Real open-addressing hash table (O(1) average get/set/contains), not a
// linear-scan vector - see the full definition below Val, and the
// out-of-line method bodies further down (after valHash/valEq exist).
// Also backs `set` (whose "value" half of each pair is unused), so both
// dict and set get the same real hashing - entries stay in insertion
// order for iteration, matching real Python's dict guarantee (Python's
// actual `set` iteration order is unspecified/hash-bucket-based rather
// than insertion order, so this is a deliberate, harmless, and arguably
// friendlier deviation - any program that depends on *dict* iteration
// order still matches CPython exactly).
struct ValDict;
// Forward declaration for the real async engine's shared completion/
// waiter state (see its own doc comment much further down, right above
// `struct AsyncTask`) - a `Val` of kind `K::Coroutine` carries a
// `shared_ptr` to one of these, so the full type only needs to be
// complete by the time that field is actually dereferenced, not here.
struct NativeAwaitable;
// Async-generator runtime state is defined beside the coroutine engine
// below. Async-generator objects reuse the existing K::Object identity and
// attribute model, with this optional pointer distinguishing the internal
// async_generator representation from an ordinary user object.
struct AsyncGeneratorState;
inline Val asyncGenAnext(Val const& generator);
inline Val asyncGenAsend(Val const& generator, Val const& sentValue);
inline std::string asyncGeneratorName(Val const& generator);
inline bool asyncGeneratorRunning(Val const& generator);
// Calling convention matches every generated function/closure exactly
// (plain-by-value vectors, not references) so a top-level C++ function
// pointer (`fn_name`) or a nested closure's `std::function` variable can
// both convert into a `Val::func_(...)` with zero adapter code - see
// `callVal` below and the Name-expression / lambda-hoisting codegen that
// produces these.
using ValFunc = std::function<Val(std::vector<Val>, std::vector<std::pair<std::string, Val>>)>;

// A copyable, heap-indirected wrapper around a `ValFunc`, used for every
// NESTED (non-top-level) Python function/lambda's underlying C++ value
// (see `Codegen::emitNestedFunctionDef`) instead of a raw `std::function`
// captured directly by `[=]`.
//
// The problem this fixes (found and fixed this session - a genuine,
// previously-undiscovered crash, not a style preference): a nested
// function that calls ITSELF recursively by name captures its own
// enclosing variable via the lambda's blanket `[=]` capture at the exact
// moment the lambda object is *constructed* - which is necessarily
// BEFORE that variable has actually been assigned the completed lambda
// (the C++ pattern is unavoidably `std::function<...> f; f = [=](...)
// { ... f(...) ...};` - `[=]` captures whatever `f` equals at the point
// the right-hand lambda expression is evaluated, which is the empty,
// default-constructed `std::function` from the line just above). Every
// self-recursive nested Python function previously crashed at runtime
// with `std::bad_function_call` the instant it tried to call itself.
//
// Capturing `f` BY REFERENCE instead (`[&]`) would fix recursion but
// breaks the - far more common - case of a closure ESCAPING its
// enclosing C++ function (returned, stored in a list/dict, called later)
// by leaving a dangling reference to a destroyed stack frame the moment
// the defining function returns.
//
// `Closure` resolves both at once: its `std::shared_ptr<ValFunc>` cell is
// allocated up front (`Closure::make()`), BEFORE the actual
// implementation lambda is built; the lambda is assigned into `*cell`
// afterwards, and the lambda's own body captures its enclosing `Closure`
// (which holds a copy of that SAME `shared_ptr`) by value for any
// self-recursive call. Copying a `shared_ptr` is just a refcount bump
// (cheap), and - critically - every copy keeps pointing at the same
// underlying cell no matter how many of those copies end up outliving
// the C++ function that originally created it, so a self-recursive call
// correctly sees the real implementation once it's assigned (fixing
// recursion), while an escaped closure also remains valid and callable
// forever after its defining function has returned (preserving safe
// escaping) - both properties simultaneously, with no reference-lifetime
// tradeoff either way.
//
// Implicitly converts to a plain `ValFunc` (needed wherever a nested
// function's value flows into `Val::func_(...)` or any other `ValFunc`-
// typed sink) by capturing just the `shared_ptr` cell in a tiny
// forwarding lambda - so this type requires no change anywhere outside
// `emitNestedFunctionDef`'s own emission of a nested function/lambda's
// declaration, assignment, and self-reference.
// `operator()`/`operator ValFunc()` are declared here but DEFINED out-of-
// line, well below, right next to `Val`'s other out-of-line methods
// (`Val::dict_`, etc.) - `Val` is still only forward-declared at this
// point in the file (same reasoning as those), and both of these bodies
// need it complete (to move/return a `Val` by value).
struct Closure {
    std::shared_ptr<ValFunc> fn;
    static Closure make() { Closure c; c.fn = std::make_shared<ValFunc>(); return c; }
    Val operator()(std::vector<Val> args, std::vector<std::pair<std::string, Val>> kwargs) const;
    operator ValFunc() const;
};

// =======================================================================
// `class` support - a deliberately minimal single-inheritance object
// model (see DOCUMENTATION.md section 8.11 for the full list of
// narrowings: no multiple inheritance, no metaclasses, no classmethod/
// staticmethod/property). Methods live here, in one process-wide
// registry shared by every instance of a class (not per-instance, unlike
// a K::Object Val's own attribute dict) - codegen emits one registration
// line per class/method at the very start of main(), before any user
// code runs, so lookups below always see a fully-populated registry.
// This only needs `ValFunc` (already fully defined above) and
// `std::string` - it deliberately doesn't need `Val` to be complete yet,
// so it can live this early in the header and be available to every
// Val-level helper (toStr/toRepr/valEq/methodCall/...) defined below.
struct ClassInfo {
    // Zero or more direct base classes, written left-to-right exactly as
    // in `class Name(Base1, Base2, ...):` (empty => no base class, i.e.
    // inherits from plain `object`). A real C3 linearization (see
    // `classMRO` below, defined after `Val`/`classRegistry` are complete)
    // computes the full method-resolution order from this list, so
    // multiple inheritance/diamond hierarchies resolve attribute/method
    // lookups in the same left-to-right, depth-first-but-monotonic order
    // CPython itself uses.
    std::vector<std::string> bases;
    // True when this is a user-defined subclass of BaseException. Such
    // classes share the registry's real method/MRO machinery with ordinary
    // classes, while instances use the K::Exception representation so they
    // remain catchable by the separate Python-exception dispatch path.
    bool isExceptionClass = false;
    std::unordered_map<std::string, ValFunc> methods;
    // Names (within `methods`, this class's own level only - not
    // inherited) decorated `@staticmethod`/`@classmethod`. Consulted by
    // `methodCall` below to decide whether to prepend `self` (ordinary
    // method), nothing at all (`staticmethod`), or a pseudo-`cls` value
    // (`classmethod` - see methodCall's comment for exactly what that
    // value is, since this engine has no real class/type object model).
    std::unordered_set<std::string> staticMethods;
    std::unordered_set<std::string> classMethods;
    // Names (within `methods`) decorated `@property` - a zero-argument
    // getter method that reads like a plain attribute (`obj.name` calls
    // it instead of looking `name` up in the instance's attribute dict).
    std::unordered_set<std::string> properties;
    // Names (within `methods`) decorated `@<prop>.setter` - a one-argument
    // method invoked for `obj.name = value` instead of a plain attribute
    // store, when `name` is also in `properties`.
    std::unordered_set<std::string> propertySetters;
    // Names (within `methods`, this class's own level only) decorated
    // `@abstractmethod` (from `abc`) - see `pyrt::outstandingAbstractMethods`
    // for how this combines with inheritance to decide whether a class can
    // be instantiated at all (matching real CPython's `ABCMeta`/
    // `__abstractmethods__` enforcement), and `Codegen::lowerOneClass`'s
    // method-decorator recognition for how this gets populated.
    std::unordered_set<std::string> declaredAbstractMethods;
    // A property's setter method, keyed separately from `methods` (not
    // merged into it) because the getter and setter share the exact same
    // Python-level name - they'd collide in one shared map.
    std::unordered_map<std::string, ValFunc> propertySetterMethods;
    // Class-level attributes (`class Foo: X = 1` - a plain name assigned
    // directly in the class body, not inside a method). Populated once,
    // in source order, when the class's ClassRegister statement executes
    // (matching real Python's class-body-runs-top-to-bottom-once timing,
    // so a later class attribute's initializer may reference an earlier
    // one by name). Looked up as a fallback by `getAttr` - AFTER an
    // instance's own `__init__`-set attributes (an instance attribute of
    // the same name always shadows the class attribute, exactly like
    // CPython) but before the final AttributeError - and directly via the
    // class's own name used as a bare value (`Foo.X`, handled by codegen's
    // class-name-attribute-access special case). Only a plain `NAME =
    // value` class-body statement is supported (no tuple-unpack/subscript/
    // attribute targets, no augmented assignment) - anything else is a
    // clear compile-time diagnostic from `Codegen::lowerOneClass`, not a
    // silent miscompile.
    std::unordered_map<std::string, Val> classAttrs;
    // Preserves class-body declaration order for `classAttrs` (an
    // `unordered_map` has none) - needed so a class-attribute read that
    // falls back to a BASE class in the MRO can still report/iterate
    // deterministically if ever needed, and so dump/debug tooling sees a
    // stable order; not currently load-bearing for ordinary attribute
    // reads (those are name-keyed) but kept for parity with how Python
    // itself preserves class-`__dict__` insertion order.
    std::vector<std::string> classAttrOrder;
    // True for a class lowered from `class Name(Enum/IntEnum/StrEnum):
    // ...)` (see `Codegen::expandEnum`) - every class attribute (in
    // `classAttrOrder` order) is then a real, singleton enum member
    // instance. Consulted by `iterableToList`/`containsVal`/`lenOf`
    // (iterating/`len()`/`in` on the class itself, e.g. `for c in
    // Color:`) and by `getItem` (`Color['RED']`, lookup by name) - lookup
    // BY VALUE (`Color(1)`) is instead handled entirely at compile time,
    // in `Codegen::emitCall`'s class-construction shortcut, which calls
    // `enumLookupByValue` directly.
    bool isEnum = false;
    // '\0' for a plain `Enum` (or non-enum class); 'i' for `IntEnum`;
    // 's' for `StrEnum` - lets the runtime treat a member as its own
    // underlying `int`/`str` value for arithmetic/comparison/string-
    // method calls that aren't themselves satisfied by the enum class's
    // own (synthesized) methods, exactly like real Python's `IntEnum`/
    // `StrEnum` (which really do multiply-inherit from `int`/`str`) -
    // see `unwrapEnumPrimitive` below.
    char enumPrimitiveKind = '\0';
    // True for a class lowered from `class Name(Flag/IntFlag): ...)` -
    // such a class's members are bitwise-combinable (`|`, `&`, `^`, `~`)
    // and `classAttrOrder`/`classAttrs` holds only the CANONICAL
    // (explicitly declared) members; a combined value like `Color.RED |
    // Color.BLUE` is a freshly-constructed instance (see `flagCombine`),
    // not one of these. `isEnum` is also always true alongside this.
    bool isFlag = false;
    // `__slots__ = (...)`/`['...']`/`"single_name"` declared DIRECTLY in
    // this class's own body, as a statically-resolvable list/tuple/set of
    // string literals (or a single bare string literal, meaning one
    // slot) - populated by `Codegen::lowerOneClass` when it recognizes
    // that exact shape. `std::nullopt` means this class did NOT declare
    // `__slots__` at all (or declared it with a value this engine can't
    // statically resolve, e.g. a computed expression - a narrow disclosed
    // limitation, see `effectiveSlotNames`'s doc comment) - either way,
    // real CPython gives such a class (and therefore every subclass of
    // it too, transitively) a real instance `__dict__`, so no attribute-
    // assignment restriction applies anywhere in that subtree. An empty-
    // but-present set (`__slots__ = ()`) is a real, deliberate "this class
    // adds no new slots AND provides no `__dict__`" declaration, distinct
    // from `nullopt` - see `effectiveSlotNames`.
    std::optional<std::unordered_set<std::string>> slotNames;
};
// Looks up a class-level attribute (`class Foo: X = 1`) by walking
// `className`'s MRO, exactly like `findMethod` - returns nullptr if not
// found anywhere in the hierarchy. Used by both `getAttr`'s instance-
// attribute-fallback path and the class-name-used-as-a-bare-value
// attribute-access codegen path (`Foo.X`).
inline Val const* findClassAttr(std::string const& className, std::string const& name);
inline std::unordered_map<std::string, ClassInfo>& classRegistry() {
    static std::unordered_map<std::string, ClassInfo> reg;
    return reg;
}
// findMethod/findMethodFromBase/classIsA are defined further below (right
// after methodCall), NOT here - even though they only need ClassInfo
// (already complete above), they're ordinary (non-template) inline
// functions, so the C++ standard compiles their bodies once, at their
// point of definition. `ValFunc const*`/`it->second.methods.find(...)`
// forces `ValFunc = std::function<Val(...)>` to be fully instantiated
// right there, which needs `Val` itself to be a complete type - and Val
// isn't defined until later in this header. Defining them after Val
// (and after ValDict, which Val's own methods need) avoids that.

// K::Exception and K::Type are rarer, auxiliary value kinds used only by
// the exception-handling (try/except/raise) and isinstance()/type()
// machinery - they reuse the existing `s` (shared_ptr<string>) field
// rather than adding new fields to Val, so the common hot-path Val copy
// cost (every other kind) is completely unaffected. An exception Val
// packs "ExcType\x01message" into `s` (see Val::exception_/excType/
// excMsg below); a type Val just packs the bare type name ("int", "str",
// ...) into `s` (see Val::type_ below).
//
// K::Object (a `class` instance) similarly reuses two already-existing
// fields instead of adding new ones: `s` holds the class name (exactly
// like K::Type), and `dict` (normally List/Set's backing store) holds the
// instance's own attribute dict (`self.x = ...` writes go straight into
// it). Methods are *not* stored per-instance - they live in a separate
// global class registry (see classRegistry() below), shared across every
// instance of a class, looked up by (class name, method name) through the
// single-inheritance base chain on every attribute access/method call.
// `Iterator` backs `itertools.count`/`repeat`/`cycle`/`islice`/`chain`/
// etc. (see the `itertools` shim in codegen.cpp and the `Val::iterator_`
// factory below) - a GENUINELY lazy, pull-based value (each `next()` call
// computes exactly one more element on demand via a stored closure,
// never materializing a backing list), which is what makes a truly
// infinite sequence like `itertools.count()` actually work (`for x in
// itertools.count(): ...` with a `break` terminates; `list(itertools.
// count())` hangs forever, exactly like real Python). User-defined
// generator functions share this lazy iterator representation and expose
// `.send(value)` for resuming ordinary yield expressions (see `GenTask`
// and `makeGenIterator` below); async generators use a separate internal
// object representation and awaitable `__anext__`/`asend` protocol.
// K::Coroutine - the result of CALLING an `async def` function (or of
// `asyncio`'s `Future()`/the sleep-awaitable/race-awaitable helper
// objects' internal state) - see `NativeAwaitable`/`AsyncTask`'s own doc
// comments much further down for the real engine this now backs (a
// genuine single-threaded cooperative event loop, not a synchronous
// passthrough - see DOCUMENTATION.md's async/await section for the
// before/after writeup, mirroring how K::Iterator's own doc comment
// above describes the equivalent true-laziness upgrade generators
// already got).
enum class K { None, Bool, Int, Float, Complex, Str, Bytes, ByteArray, List, Tuple, Dict, Set, FrozenSet, Func, Exception, Type, Object, BigInt, Iterator, Coroutine, Slice };

// Forward declaration: `pyError` itself is defined further down (it
// throws the PyException type defined in between), but BigInt's division/
// shift/float-conversion edge cases need to raise the same real,
// catchable Python-style exceptions (ZeroDivisionError, ValueError,
// OverflowError) as every other runtime error path in this file, rather
// than a second, inconsistent error mechanism just for bignums.
[[noreturn]] void pyError(std::string const& msg);
// Forward declarations for the same reason as pyError above: Flag/
// IntFlag bitwise operators (opBitAnd/opBitOr/opBitXor/opBitNot, defined
// well before `instantiate`/`flagCombine` themselves further down this
// file) need to construct brand-new composite member instances on the
// fly (`Color.RED | Color.BLUE`), which only `instantiate` (the generic
// `ClassName(args...)` constructor-call backing) can do.
inline Val instantiate(std::string const& className, std::vector<Val> args, std::vector<std::pair<std::string, Val>> kwargs);
inline Val flagCombine(std::string const& className, std::int64_t value);
inline Val flagCombine(std::string const& className, BigInt value);
// Forward declaration for the same reason as the above: the general
// descriptor protocol's `__get__(self, instance, owner)` call (see
// `getAttr`'s K::Object branch, defined well before `typeOf` itself
// further down this file) needs to pass the real "owner" type value.
inline Val typeOf(Val const& v);
inline ValList enumMembersOf(std::string const& className);

// =======================================================================
// BigInt - a real arbitrary-precision integer (sign + magnitude, base
// 2^32 limbs, little-endian, normalized so there is never a leading
// (highest-order) zero limb; zero itself is always {neg=false, limbs={}}).
//
// Backs the K::BigInt Val kind, which only ever exists for a magnitude
// too large to fit in a 64-bit `int64_t` - every arithmetic result that
// *does* fit back in `int64_t` is normalized straight back down to a
// plain K::Int Val (see Val::bigint_ below). K::BigInt values are uncommon
// in workloads whose integers stay small. The general Python-int path and
// ordinary `_fast` overloads use `Val`; the compiler also emits restricted,
// guarded `_i64` bodies with a generic fallback when a shape is proven safe.
// Python itself has no user-visible distinction between a "small" and "big"
// int - both are just `int` - so `typeName()`/`type()`/`isinstance(x, int)`
// all report plain "int" for a K::BigInt Val too (see Val::typeName()).
//
// Python `int` is exact and unbounded, so `2**100` must produce its full
// decimal value rather than wrap or fail. Integer operations normally enter
// through `Val`: values fitting int64 stay in K::Int and use checked
// machine-arithmetic fast cases; overflow promotes to K::BigInt, and a later
// result that fits again demotes to K::Int. The guarded `_i64` code signals
// overflow to the wrapper, which runs the generic Val body; the recognized
// ctypes accumulation kernel checks its worst-case sum bound before native
// calls. Thus general Python-integer behavior remains arbitrary-precision.
struct BigInt {
    bool neg = false;
    std::vector<std::uint32_t> limbs; // base 2^32, little-endian, no leading zero limb

    void trim() {
        while (!limbs.empty() && limbs.back() == 0) limbs.pop_back();
        if (limbs.empty()) neg = false;
    }
    [[nodiscard]] bool isZero() const { return limbs.empty(); }

    static BigInt fromU64(std::uint64_t value) {
        BigInt r;
        while (value) { r.limbs.push_back(static_cast<std::uint32_t>(value & 0xFFFFFFFFu)); value >>= 32; }
        return r;
    }
    static BigInt fromI64(std::int64_t v) {
        BigInt r;
        r.neg = v < 0;
        // Two's-complement-safe magnitude extraction: works even for
        // INT64_MIN, where naive `-v` would itself overflow `int64_t`.
        std::uint64_t umag = r.neg ? (static_cast<std::uint64_t>(~static_cast<std::uint64_t>(v)) + 1ULL)
                                    : static_cast<std::uint64_t>(v);
        r = fromU64(umag);
        r.neg = v < 0 && !r.isZero();
        return r;
    }

    // Parses the exact unsigned digit text of an integer literal (as
    // preserved by the lexer/parser - see Token::bigDigits's comment) in
    // the given radix (10, 16, 8, or 2) into a non-negative BigInt. Used
    // only for literals already proven too large for `int64_t`
    // (`9223372036854775808`, `0xFFFFFFFFFFFFFFFF`, ...) - codegen emits
    // a call to this for exactly those, so PyToCp-Piler's own compiler never needs
    // to do bignum arithmetic itself; the *generated* program computes
    // this once, at its own startup/first use.
    static BigInt fromDigits(std::string const& digits, int radix) {
        BigInt r;
        // Process decimal digits in chunks of 9 (10^9 < 2^32) and
        // hex/octal/binary digits in chunks sized so the chunk's numeric
        // value still fits in a uint32_t multiplier - this turns what
        // would otherwise be one multiply-by-small-radix-and-add per
        // single digit into one per several digits, which matters for a
        // very long literal (astronomically rare in practice, but cheap
        // to get right here).
        int chunkLen = radix == 10 ? 9 : radix == 16 ? 7 : radix == 8 ? 10 : 31; // radix^chunkLen fits in uint32
        std::uint32_t chunkMul = 1;
        for (int i = 0; i < chunkLen; ++i) chunkMul *= static_cast<std::uint32_t>(radix);
        std::size_t i = 0;
        while (i < digits.size()) {
            std::size_t take = std::min(static_cast<std::size_t>(chunkLen), digits.size() - i);
            std::uint32_t mul = 1;
            std::uint32_t chunkVal = 0;
            for (std::size_t k = 0; k < take; ++k) {
                char c = digits[i + k];
                int d = (c >= '0' && c <= '9') ? (c - '0') : (std::tolower(static_cast<unsigned char>(c)) - 'a' + 10);
                chunkVal = chunkVal * static_cast<std::uint32_t>(radix) + static_cast<std::uint32_t>(d);
                mul *= static_cast<std::uint32_t>(radix);
            }
            r = mulSmall(r, (take == static_cast<std::size_t>(chunkLen)) ? chunkMul : mul);
            r = addSmall(r, chunkVal);
            i += take;
        }
        r.trim();
        return r;
    }

    // --- magnitude-only primitives (ignore `neg` entirely) ---------------
    static int compareMag(BigInt const& a, BigInt const& b) {
        if (a.limbs.size() != b.limbs.size()) return a.limbs.size() < b.limbs.size() ? -1 : 1;
        for (std::size_t i = a.limbs.size(); i-- > 0;) {
            if (a.limbs[i] != b.limbs[i]) return a.limbs[i] < b.limbs[i] ? -1 : 1;
        }
        return 0;
    }
    static int compare(BigInt const& a, BigInt const& b) {
        if (a.neg != b.neg) return a.neg ? -1 : 1;
        int mag = compareMag(a, b);
        return a.neg ? -mag : mag;
    }
    [[nodiscard]] bool isOdd() const { return !limbs.empty() && (limbs[0] & 1u) != 0; }
    static std::vector<std::uint32_t> addMagRaw(std::vector<std::uint32_t> const& a, std::vector<std::uint32_t> const& b) {
        std::vector<std::uint32_t> r;
        std::size_t largest = std::max(a.size(), b.size());
        if (largest >= r.max_size()) pyError("OverflowError: too many digits in integer");
        r.reserve(largest + 1);
        std::uint64_t carry = 0;
        for (std::size_t i = 0; i < std::max(a.size(), b.size()) || carry; ++i) {
            std::uint64_t s = carry;
            if (i < a.size()) s += a[i];
            if (i < b.size()) s += b[i];
            r.push_back(static_cast<std::uint32_t>(s & 0xFFFFFFFFu));
            carry = s >> 32;
        }
        return r;
    }
    // Requires |a| >= |b| (magnitude).
    static std::vector<std::uint32_t> subMagRaw(std::vector<std::uint32_t> const& a, std::vector<std::uint32_t> const& b) {
        std::vector<std::uint32_t> r;
        r.reserve(a.size());
        std::int64_t borrow = 0;
        for (std::size_t i = 0; i < a.size(); ++i) {
            std::int64_t d = static_cast<std::int64_t>(a[i]) - borrow - (i < b.size() ? static_cast<std::int64_t>(b[i]) : 0);
            if (d < 0) { d += (static_cast<std::int64_t>(1) << 32); borrow = 1; } else borrow = 0;
            r.push_back(static_cast<std::uint32_t>(d));
        }
        while (!r.empty() && r.back() == 0) r.pop_back();
        return r;
    }
    static BigInt mulSmall(BigInt const& a, std::uint32_t m) {
        BigInt r; r.neg = a.neg;
        if (m == 0 || a.isZero()) return BigInt{};
        std::uint64_t carry = 0;
        r.limbs.reserve(a.limbs.size() + 1);
        for (std::size_t i = 0; i < a.limbs.size(); ++i) {
            std::uint64_t p = static_cast<std::uint64_t>(a.limbs[i]) * m + carry;
            r.limbs.push_back(static_cast<std::uint32_t>(p & 0xFFFFFFFFu));
            carry = p >> 32;
        }
        if (carry) r.limbs.push_back(static_cast<std::uint32_t>(carry));
        r.trim();
        return r;
    }
    static BigInt addSmall(BigInt const& a, std::uint32_t v) {
        if (v == 0) return a;
        if (a.isZero()) { BigInt r; r.limbs.push_back(v); return r; }
        // a is always non-negative in the fromDigits accumulation this is
        // used for, so plain magnitude addition is correct there.
        BigInt r; r.neg = a.neg;
        r.limbs = addMagRaw(a.limbs, {v});
        r.trim();
        return r;
    }
    // Divides the magnitude by a small (<= UINT32_MAX) divisor; returns
    // the quotient magnitude and writes the remainder (always < divisor).
    static BigInt divmodSmall(BigInt const& a, std::uint32_t divisor, std::uint32_t& remainder) {
        BigInt q; q.limbs.assign(a.limbs.size(), 0);
        std::uint64_t rem = 0;
        for (std::size_t i = a.limbs.size(); i-- > 0;) {
            std::uint64_t cur = (rem << 32) | a.limbs[i];
            q.limbs[i] = static_cast<std::uint32_t>(cur / divisor);
            rem = cur % divisor;
        }
        q.trim();
        remainder = static_cast<std::uint32_t>(rem);
        return q;
    }

    // --- signed operations -------------------------------------------------
    static BigInt add(BigInt const& a, BigInt const& b) {
        BigInt r;
        if (a.neg == b.neg) {
            r.neg = a.neg;
            r.limbs = addMagRaw(a.limbs, b.limbs);
        } else {
            int c = compareMag(a, b);
            if (c == 0) return BigInt{};
            if (c > 0) { r.neg = a.neg; r.limbs = subMagRaw(a.limbs, b.limbs); }
            else { r.neg = b.neg; r.limbs = subMagRaw(b.limbs, a.limbs); }
        }
        r.trim();
        return r;
    }
    static BigInt negate(BigInt const& a) {
        if (a.isZero()) return a;
        BigInt r = a; r.neg = !r.neg; return r;
    }
    static BigInt sub(BigInt const& a, BigInt const& b) { return add(a, negate(b)); }
    static BigInt mul(BigInt const& a, BigInt const& b) {
        if (a.isZero() || b.isZero()) return BigInt{};
        BigInt r; r.neg = (a.neg != b.neg);
        if (a.limbs.size() > r.limbs.max_size() - b.limbs.size())
            pyError("OverflowError: too many digits in integer");
        r.limbs.assign(a.limbs.size() + b.limbs.size(), 0);
        for (std::size_t i = 0; i < a.limbs.size(); ++i) {
            std::uint64_t carry = 0;
            std::uint64_t ai = a.limbs[i];
            if (ai == 0) continue;
            for (std::size_t j = 0; j < b.limbs.size() || carry; ++j) {
                std::uint64_t cur = r.limbs[i + j];
                if (j < b.limbs.size()) cur += ai * b.limbs[j];
                cur += carry;
                r.limbs[i + j] = static_cast<std::uint32_t>(cur & 0xFFFFFFFFu);
                carry = cur >> 32;
            }
        }
        r.trim();
        return r;
    }
    [[nodiscard]] std::size_t bitLength() const {
        if (limbs.empty()) return 0;
        std::uint32_t top = limbs.back();
        std::size_t topBits = 0;
        while (top) { ++topBits; top >>= 1; }
        if (limbs.size() - 1 > (std::numeric_limits<std::size_t>::max() - topBits) / 32)
            pyError("OverflowError: too many digits in integer");
        return (limbs.size() - 1) * 32 + topBits;
    }
    // Magnitude-only shift-left by `n` bits (sign carried through
    // unchanged by the caller - shifting zero stays zero either way).
    static std::vector<std::uint32_t> shiftLeftMag(std::vector<std::uint32_t> const& a, std::size_t n) {
        if (a.empty() || n == 0) return a;
        std::size_t limbShift = n / 32;
        unsigned bitShift = static_cast<unsigned>(n % 32);
        std::size_t maxSize = std::vector<std::uint32_t>().max_size();
        if (limbShift >= maxSize || a.size() > maxSize - limbShift - 1)
            pyError("OverflowError: too many digits in integer");
        std::vector<std::uint32_t> r(a.size() + limbShift + 1, 0);
        for (std::size_t i = 0; i < a.size(); ++i) {
            std::uint64_t v = static_cast<std::uint64_t>(a[i]) << bitShift;
            r[i + limbShift] |= static_cast<std::uint32_t>(v & 0xFFFFFFFFu);
            r[i + limbShift + 1] |= static_cast<std::uint32_t>(v >> 32);
        }
        while (!r.empty() && r.back() == 0) r.pop_back();
        return r;
    }
    static BigInt shiftLeft(BigInt const& a, std::int64_t n) {
        if (n < 0) pyError("ValueError: negative shift count");
        if (a.isZero() || n == 0) return a;
        std::uint64_t shift64 = static_cast<std::uint64_t>(n);
        if (shift64 > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
            pyError("OverflowError: too many digits in integer");
        std::size_t bits = a.bitLength();
        std::size_t shift = static_cast<std::size_t>(shift64);
        if (shift > std::numeric_limits<std::size_t>::max() - bits)
            pyError("OverflowError: too many digits in integer");
        std::size_t newBits = bits + shift;
        std::size_t newLimbs = newBits / 32 + (newBits % 32 != 0);
        if (newLimbs > std::vector<std::uint32_t>().max_size())
            pyError("OverflowError: too many digits in integer");
        BigInt r; r.neg = a.neg; r.limbs = shiftLeftMag(a.limbs, shift); r.trim();
        return r;
    }
    // Magnitude-only, bit-at-a-time restoring long division - O(bits(a) *
    // limbs(b)), not the fastest possible (Knuth Algorithm D would be),
    // but simple to get exactly correct. This is used only when at least
    // one operand is already a BigInt; int64-sized Val operands use the
    // checked small-integer division helpers instead.
    static void divmodMag(BigInt const& a, BigInt const& b, BigInt& outQ, BigInt& outR) {
        BigInt q, r;
        std::size_t bits = a.bitLength();
        std::size_t qLimbs = bits / 32 + (bits % 32 != 0);
        if (qLimbs > q.limbs.max_size()) pyError("OverflowError: too many digits in integer");
        q.limbs.assign(qLimbs, 0);
        for (std::size_t i = bits; i-- > 0;) {
            // r = (r << 1) | bit i of a
            r.limbs = shiftLeftMag(r.limbs, 1);
            if ((a.limbs[i / 32] >> (i % 32)) & 1u) {
                if (r.limbs.empty()) r.limbs.push_back(1); else r.limbs[0] |= 1u;
            }
            if (compareMag(r, b) >= 0) {
                r.limbs = subMagRaw(r.limbs, b.limbs);
                q.limbs[i / 32] |= (1u << (i % 32));
            }
        }
        q.trim(); r.trim();
        outQ = q; outR = r;
    }
    // Python floor-division semantics: quotient rounds toward negative
    // infinity, remainder has the same sign as the divisor (or is zero) -
    // exactly like this engine's existing `floorDivI`/`modI` helpers for
    // int64-sized Val operands, just generalized to arbitrary magnitude.
    static void floorDivMod(BigInt const& a, BigInt const& b, BigInt& q, BigInt& r) {
        if (b.isZero()) pyError("ZeroDivisionError: integer division or modulo by zero");
        BigInt tq, tr;
        divmodMag(a, b, tq, tr); // truncating (toward zero) magnitude division
        tq.neg = (a.neg != b.neg);
        tr.neg = a.neg;
        tq.trim(); tr.trim();
        if (!tr.isZero() && (tr.neg != b.neg)) {
            tq = sub(tq, BigInt::fromI64(1));
            tr = add(tr, b);
        }
        q = tq; r = tr;
    }
    static BigInt pow(BigInt base, std::int64_t exp) {
        if (exp < 0) pyError("ZeroDivisionError: 0.0 to a negative or complex power"); // caller guards the real 0** case; non-zero negative base/int exponent is handled by the Val-level opPow before reaching here
        BigInt result = fromI64(1);
        while (exp > 0) {
            if (exp & 1) result = mul(result, base);
            if (exp > 1) base = mul(base, base);
            exp >>= 1;
        }
        return result;
    }
    [[nodiscard]] std::string toDecimalString() const {
        if (isZero()) return "0";
        BigInt mag = *this; mag.neg = false;
        std::vector<std::string> chunks;
        while (!mag.isZero()) {
            std::uint32_t rem = 0;
            mag = divmodSmall(mag, 1000000000u, rem);
            chunks.push_back(std::to_string(rem));
        }
        std::string out = neg ? "-" : "";
        out += chunks.back();
        for (std::size_t i = chunks.size() - 1; i-- > 0;) {
            out += std::string(9 - chunks[i].size(), '0');
            out += chunks[i];
        }
        return out;
    }
    // Formats the magnitude in any power-of-two base (2, 8, or 16) by
    // reading bits directly out of the limb array (exact, and much
    // cheaper than repeated division, unlike toDecimalString's necessary
    // divide-by-10^9 approach - decimal isn't a power of two so it has no
    // equivalent direct-bit-read shortcut).
    [[nodiscard]] std::string toRadixStringMag(int base) const {
        if (isZero()) return "0";
        std::size_t bitsPerDigit = base == 2 ? 1u : base == 8 ? 3u : 4u; // base 16
        std::size_t bits = bitLength();
        std::size_t digitCount = bits / bitsPerDigit + (bits % bitsPerDigit != 0);
        std::string out;
        out.reserve(digitCount);
        for (std::size_t digitIndex = digitCount; digitIndex-- > 0;) {
            unsigned digit = 0;
            std::size_t firstBit = digitIndex * bitsPerDigit;
            for (std::size_t b = bitsPerDigit; b-- > 0;) {
                std::size_t bitPos = firstBit + b;
                unsigned bit = bitPos < bits
                    ? ((limbs[bitPos / 32] >> (bitPos % 32)) & 1u)
                    : 0u;
                digit = (digit << 1) | bit;
            }
            out += static_cast<char>(digit < 10 ? ('0' + digit) : ('a' + digit - 10));
        }
        return out.empty() ? "0" : out;
    }
    [[nodiscard]] double toDouble() const {
        std::size_t bits = bitLength();
        if (bits == 0) return 0.0;
        if (bits > 1024) pyError("OverflowError: int too large to convert to float");
        auto bitAt = [&](std::size_t bit) -> bool {
            return ((limbs[bit / 32] >> (bit % 32)) & 1u) != 0;
        };
        std::size_t discarded = bits > 53 ? bits - 53 : 0;
        std::uint64_t significand = 0;
        for (std::size_t bit = bits; bit-- > discarded;)
            significand = (significand << 1) | (bitAt(bit) ? 1u : 0u);
        if (discarded != 0) {
            bool guard = bitAt(discarded - 1);
            bool sticky = false;
            std::size_t wholeLimbs = (discarded - 1) / 32;
            std::size_t scanLimbs = std::min(wholeLimbs, limbs.size());
            for (std::size_t i = 0; i < scanLimbs; ++i) sticky = sticky || limbs[i] != 0;
            unsigned remainingBits = static_cast<unsigned>((discarded - 1) % 32);
            if (remainingBits != 0 && wholeLimbs < limbs.size()) {
                std::uint32_t mask = (std::uint32_t{1} << remainingBits) - 1u;
                sticky = sticky || (limbs[wholeLimbs] & mask) != 0;
            }
            if (guard && (sticky || (significand & 1u))) ++significand; // round-to-nearest, ties-to-even
        }
        std::size_t scale = discarded;
        if (significand == (std::uint64_t{1} << 53)) {
            significand >>= 1;
            ++scale;
        }
        double magnitude = discarded == 0
            ? static_cast<double>(significand)
            : std::ldexp(static_cast<double>(significand), static_cast<int>(scale));
        if (std::isinf(magnitude)) pyError("OverflowError: int too large to convert to float");
        return neg ? -magnitude : magnitude;
    }
    // Attempts to narrow back to a plain int64_t; returns false (leaving
    // `out` unspecified) if the magnitude is too large - used by
    // Val::bigint_ to auto-normalize a BigInt result that happens to fit
    // back in 64 bits, and by asInt()-style narrowing contexts.
    [[nodiscard]] bool toI64(std::int64_t& out) const {
        if (limbs.size() > 2) return false;
        std::uint64_t umag = 0;
        for (std::size_t i = limbs.size(); i-- > 0;) umag = (umag << 32) | limbs[i];
        if (!neg) {
            if (umag > static_cast<std::uint64_t>(INT64_MAX)) return false;
            out = static_cast<std::int64_t>(umag);
        } else {
            if (umag > (static_cast<std::uint64_t>(INT64_MAX) + 1ULL)) return false;
            out = (umag == static_cast<std::uint64_t>(INT64_MAX) + 1ULL) ? INT64_MIN : -static_cast<std::int64_t>(umag);
        }
        return true;
    }
    // --- bitwise operators (&, |, ^, >>) -----------------------------------
    // Real Python's bitwise operators work on a conceptually-infinite
    // two's-complement representation (so e.g. `-1 & 0xFF == 0xFF`, and
    // `-1`'s bits are "all 1s" out to infinity) - reproduced here by
    // materializing each operand's two's-complement bit pattern out to
    // one limb beyond whichever operand is wider (always enough room to
    // safely hold the result's own sign bit, since AND/OR/XOR of two
    // N-bit-or-narrower two's-complement values never needs more than
    // N+1 bits to represent exactly), bitwise-combining those limb
    // arrays directly, then converting back.
    [[nodiscard]] std::vector<std::uint32_t> twosComplementLimbs(std::size_t n) const {
        std::vector<std::uint32_t> out(n, 0);
        if (!neg) {
            for (std::size_t i = 0; i < limbs.size() && i < n; ++i) out[i] = limbs[i];
        } else {
            // Two's complement of a negative value == NOT(magnitude - 1).
            BigInt magMinus1; magMinus1.limbs = limbs; magMinus1.trim();
            magMinus1 = sub(magMinus1, fromI64(1));
            for (std::size_t i = 0; i < n; ++i) {
                std::uint32_t v = i < magMinus1.limbs.size() ? magMinus1.limbs[i] : 0;
                out[i] = ~v;
            }
        }
        return out;
    }
    // Inverse of twosComplementLimbs: `negative` is the implied sign-
    // extension bit beyond the provided limbs (1 for every higher-order
    // bit => this represents a negative value).
    static BigInt fromTwosComplementLimbs(std::vector<std::uint32_t> limbs, bool negative) {
        if (!negative) { BigInt r; r.limbs = std::move(limbs); r.trim(); return r; }
        for (auto& l : limbs) l = ~l;
        BigInt notted; notted.limbs = std::move(limbs); notted.trim();
        BigInt mag = add(notted, fromI64(1));
        mag.neg = !mag.isZero();
        return mag;
    }
    static BigInt bitwiseCombine(BigInt const& a, BigInt const& b, char op) {
        std::size_t n = std::max(a.limbs.size(), b.limbs.size()) + 1;
        auto la = a.twosComplementLimbs(n), lb = b.twosComplementLimbs(n);
        std::vector<std::uint32_t> r(n);
        for (std::size_t i = 0; i < n; ++i) r[i] = op == '&' ? (la[i] & lb[i]) : op == '|' ? (la[i] | lb[i]) : (la[i] ^ lb[i]);
        bool resultNeg = op == '&' ? (a.neg && b.neg) : op == '|' ? (a.neg || b.neg) : (a.neg != b.neg);
        return fromTwosComplementLimbs(std::move(r), resultNeg);
    }
    static BigInt bitAnd(BigInt const& a, BigInt const& b) { return bitwiseCombine(a, b, '&'); }
    static BigInt bitOr(BigInt const& a, BigInt const& b) { return bitwiseCombine(a, b, '|'); }
    static BigInt bitXor(BigInt const& a, BigInt const& b) { return bitwiseCombine(a, b, '^'); }
    // `~x == -x - 1` for any integer, exactly like CPython - no fixed-width
    // overflow is possible in the arbitrary-precision BigInt representation.
    static BigInt bitNot(BigInt const& a) { return sub(negate(a), fromI64(1)); }
    // Arithmetic right shift, floor-rounding toward negative infinity for
    // a negative value (matching Python's `>>` exactly, same as this
    // engine's native `shiftRightI` already does) - implemented as floor
    // division by 2^n, reusing floorDivMod rather than a dedicated bit-
    // level routine, since an arbitrary-precision right shift is rare
    // enough that the extra division cost here is never observable.
    static BigInt shiftRight(BigInt const& a, std::int64_t n) {
        if (n < 0) pyError("ValueError: negative shift count");
        if (n == 0 || a.isZero()) return a;
        // Once the count reaches the magnitude's bit length, every further
        // arithmetic right shift is already at its fixed point: 0 for a
        // non-negative value, -1 for a negative value. This also avoids
        // narrowing an arbitrarily large positive count to an allocation size.
        std::size_t bits = a.bitLength();
        if (static_cast<std::uint64_t>(n) >= static_cast<std::uint64_t>(bits))
            return a.neg ? fromI64(-1) : BigInt{};
        BigInt divisor = fromI64(1);
        divisor.limbs = shiftLeftMag(divisor.limbs, static_cast<std::size_t>(n));
        BigInt q, r;
        floorDivMod(a, divisor, q, r);
        return q;
    }
    // CPython-exact integer hash algorithm (see CPython's `Objects/
    // longobject.c` `long_hash`): reduce the magnitude modulo the Mersenne
    // prime 2^61-1 (`_PyHASH_MODULUS` on a 64-bit build) via Horner's
    // method over the base-2^32 limbs (using a portable 64-bit Mersenne
    // reduction), apply the sign, and remap a result of exactly -1
    // to -2 (CPython reserves -1 to mean "no hash computed yet" as a C
    // sentinel) - this keeps `hash(10**30) `self-consistent and, for a
    // value that happens to also be expressible as a plain machine int,
    // identical to this engine's existing plain-`int` hash.
    [[nodiscard]] std::int64_t pyHash() const {
        constexpr std::uint64_t M = (std::uint64_t{1} << 61) - 1;
        std::uint64_t h = 0;
        for (std::size_t i = limbs.size(); i-- > 0;) {
            // Since 2^61 == 1 (mod M), write h = hi*2^32 + lo and
            // reduce h*2^32 + limb as lo*2^32 + hi*8 + limb. Reduce
            // the first term before adding the small remainder so every
            // intermediate stays below 2^64; this works on MSVC too
            // without a compiler-specific 128-bit integer extension.
            std::uint64_t lo = h & 0xffffffffu;
            std::uint64_t hi = h >> 32;
            std::uint64_t lowTerm = (lo << 32) % M;
            std::uint64_t highTerm = (hi << 3) + limbs[i];
            h = (lowTerm + highTerm) % M;
        }
        std::int64_t hs = static_cast<std::int64_t>(h);
        if (neg) hs = -hs;
        if (hs == -1) hs = -2;
        return hs;
    }
};


// A small heap "cell" used to box variables captured by closures, so nested
// functions observe live updates to outer-scope variables (Python's real
// late-binding closure semantics), not a value frozen at definition time.
template <class T>
struct Box {
    std::shared_ptr<T> p;
    Box() : p(std::make_shared<T>()) {}
    explicit Box(T v) : p(std::make_shared<T>(std::move(v))) {}
    T& get() { return *p; }
    T const& get() const { return *p; }
    operator T&() { return *p; }
    operator T const&() const { return *p; }
    Box& operator=(T const& v) { *p = v; return *this; }
};

// A real, catchable C++ exception carrying Python-style error info, thrown
// by `pyError` below (every internal runtime error - TypeError,
// ValueError, ZeroDivisionError, IndexError, KeyError, etc. - funnels
// through this single chokepoint) and by generated `raise` statements.
// `type` is the bare Python exception class name (e.g. "ValueError"),
// `message` is the text after "Type: " (empty if none), and `full` is the
// complete original "Type: message" (or just "Type" with no message)
// text - this is exactly what an *uncaught* exception prints to stderr
// before the process exits with status 1, matching CPython's own
// uncaught-exception behavior (just without a full multi-frame traceback
// - see DOCUMENTATION.md's disclosed limitations).
struct PyException {
    std::string type;
    std::string message;
    std::string full;
    // The exception constructor's REAL positional arguments, as actual
    // typed `Val`s (e.g. `ValueError(5).args == (5,)` with a real `int`,
    // not the string `"5"`), letting `.args`/`str(e)`/`repr(e)` reproduce
    // CPython's exact multi-argument semantics
    // (`str(ValueError(1, 2)) == "(1, 2)"`,
    // `repr(ValueError(1, 2)) == "ValueError(1, 2)"`) instead of the old
    // single-flattened-string approximation that lost argument types and
    // rejected more than one constructor argument outright. A
    // `std::shared_ptr` (not a plain `std::vector<Val>` member) purely so
    // this struct can still be declared here, above `Val`'s own full
    // definition (`Val` is still an incomplete type at this point in the
    // file - a `shared_ptr<T>` member only needs `T` complete at the
    // point it's actually constructed/dereferenced, which only ever
    // happens later in this same header, well after `Val` is fully
    // defined - see `makeRaisedExc`/`Val::excArgs`). Null for the handful
    // of very early, pre-`Val`-aware call sites (the legacy `pyError`
    // helpers just below, and a couple of early-abort sentinel throws in
    // codegen) that never had typed argument Vals to begin with; every
    // reader of this field (`excToVal`, `valToRaisedExc`) treats null as
    // "fall back to the single-string `(message,)`/`()` approximation",
    // exactly matching those call sites' pre-existing, still-correct
    // behavior for the plain-string-message case.
    std::shared_ptr<std::vector<Val>> args;
    // Set only for `raise X from Y` (PEP 3134 explicit exception chaining)
    // when `Y` evaluated to a real exception value - the ENTIRE chain
    // (Y might itself carry its own `.cause`) is captured by recursively
    // copying through `excToVal`'s construction below, so `e.__cause__`
    // (and, if that in turn has one, `e.__cause__.__cause__`, ...) is
    // fully walkable from Python-level code. Null for an ordinary `raise
    // X` with no `from` clause, OR for the `from None` explicit-
    // suppression form (this engine doesn't print real tracebacks at all -
    // see emitRaise's doc comment - so the display-suppression half of
    // `from None`'s real behavior has no observable effect either way;
    // only `e.__cause__`/`e.__suppress_context__` introspection would
    // differ, a disclosed narrowing).
    std::shared_ptr<PyException> cause;
    // Set only by `sysExit` (`sys.exit(...)` - see its own doc comment)
    // to let the top-level `catch` in generated `main()` (the only place
    // these two fields are read) implement real CPython `sys.exit()`
    // process-exit-code semantics instead of always printing `full` and
    // returning 1 like every other uncaught exception.
    bool isSystemExitCode = false; // true: `systemExitCode` is the real process exit status (int/bool/None argument); false: `message` (if non-empty) is printed to stderr and the process exits 1, exactly like CPython's `sys.exit("some string")`
    int systemExitCode = 0;
    // CPython's *implicit* exception chaining (PEP 3134's other half,
    // distinct from the explicit `raise X from Y` `.cause` above): when a
    // NEW exception is raised while another one is already being handled
    // (i.e. execution is currently inside a matched `except`/`finally`
    // block for it), the new exception's `__context__` is automatically
    // set to that already-being-handled exception, with NO explicit
    // `from` needed - e.g. `except ValueError: raise RuntimeError("x")`
    // sets the `RuntimeError`'s `__context__` to the caught `ValueError`.
    // Populated automatically by `attachImplicitContext` (just below),
    // called from every one of this engine's three "root" exception-
    // construction points (`pyError`, `pyRaise`, `makeRaisedExc` - every
    // other raise site, internal or user-level, funnels through one of
    // those three) - reading the thread-local "currently handled
    // exception" stack that `pyrt::HandledExceptionGuard` (an RAII guard
    // the generated code for a matched `except`/`except*` clause pushes
    // for the duration of that clause's body - see `emitTry` in
    // src/compiler/codegen.cpp) maintains. Appended as the LAST field (rather than
    // alongside `cause` above) specifically so every existing positional
    // `PyException{...}` aggregate-initializer in this file and in
    // generated code keeps compiling unchanged (a trailing omitted
    // aggregate member uses its default member initializer, `nullptr`
    // here) instead of needing every call site updated for a mid-struct
    // insertion. Independent of `cause`: a `raise X from Y` can set BOTH
    // (explicit `cause` from `Y`, implicit `context` from whatever was
    // already being handled) - real CPython does exactly this too.
    std::shared_ptr<PyException> context = nullptr;
    // The raised value itself for an exception that originated as a real
    // Python-level exception Val (not merely an internal runtime error).
    // Keeping the shared Val preserves its instance dictionary/identity
    // across throw/catch/re-raise, which is essential for custom exception
    // subclasses with __init__-assigned attributes and user-defined
    // methods. `Val` is forward-declared above, so shared_ptr keeps this
    // aggregate legal before Val's full definition.
    std::shared_ptr<Val> value = nullptr;
    // `raise X from Y` is observable even when Y is None: CPython sets
    // __cause__ to None and __suppress_context__ to True. A null `cause`
    // alone cannot distinguish that form from a raise with no `from`.
    bool causeSpecified = false;
    bool suppressContext = false;
};

// The thread-local stack of "currently being handled" exceptions backing
// `PyException::context`'s implicit auto-chaining (see its doc comment) -
// a plain `std::vector`, not `thread_local` state shared across real OS
// threads in a way that would race: each generated program here runs its
// Python-level call stack on a single OS thread (this engine's async
// engine is single-threaded cooperative coroutines, not OS-level
// parallelism), so `thread_local` just gives the simplest, zero-locking
// correct storage for that one logical call stack - entirely analogous to
// CPython's own real `sys.exc_info()`, which is likewise per-thread.
inline std::vector<std::shared_ptr<PyException>>& handledExceptionStack() {
    static thread_local std::vector<std::shared_ptr<PyException>> stack;
    return stack;
}

// RAII guard pushing `e` onto `handledExceptionStack()` for exactly the
// lifetime of a matched `except`/`except*` clause's body (constructed
// right after that clause's condition matched, destroyed when control
// leaves the clause by any path - falling off the end, `return`/`break`/
// `continue`, or a new exception propagating out) - see `emitTry`'s call
// site for exactly where. This is what lets a `raise` *executed from
// inside that body* (whether a brand new exception or an internal runtime
// error) see "the exception currently being handled" and auto-populate
// its own `__context__`, matching CPython's real per-frame
// `sys.exc_info()` stack/restore behavior closely enough for this
// engine's disclosed scope (nested/sequential `except` blocks, including
// one `except` handling another's `raise`, all chain correctly - what's
// NOT modeled is restoring a slightly-wrong single-global-stack entry in
// some deeply adversarial generator/coroutine-interleaving edge cases,
// since real CPython's version is one stack per physical interpreter
// frame rather than one global stack).
struct HandledExceptionGuard {
    explicit HandledExceptionGuard(PyException const& e) {
        handledExceptionStack().push_back(std::make_shared<PyException>(e));
    }
    ~HandledExceptionGuard() { handledExceptionStack().pop_back(); }
    HandledExceptionGuard(HandledExceptionGuard const&) = delete;
    HandledExceptionGuard& operator=(HandledExceptionGuard const&) = delete;
};

// Called by every one of this engine's three "root" exception-
// construction points (`pyError`, `pyRaise`, `makeRaisedExc`) right
// before the `PyException` is returned/thrown: if there's a currently-
// handled exception on `handledExceptionStack()` (i.e. this new exception
// is being raised from inside an active `except`/`finally` body) AND this
// exception doesn't already have an explicit `context` set some other
// way, auto-populate `e.context` from the top of that stack - implementing
// CPython's implicit `__context__` chaining (see `PyException::context`'s
// doc comment) for every raise site uniformly, user-level and internal
// runtime errors alike (e.g. `except ValueError: d[missing_key]` chains
// the resulting `KeyError.__context__` to the `ValueError` too, exactly
// like CPython). A bare `raise` (a true re-raise of the SAME exception
// object, never constructing a new `PyException` at all) compiles to a
// plain C++ `throw;` and never reaches this function in the first place,
// so there's no self-chain/cycle risk to guard against here.
inline void attachImplicitContext(PyException& e) {
    if (e.context) return; // already explicitly set by the caller
    auto& stack = handledExceptionStack();
    if (stack.empty()) return;
    e.context = stack.back();
}

// Every internal runtime error path funnels through here. Historically
// this printed straight to stderr and called std::exit(1) - now it throws
// a real, catchable PyException instead, so generated `try`/`except` code
// can intercept it; the top level of generated `main()` still wraps
// everything in a try/catch that prints `e.full` to stderr and returns 1
// for any exception that escapes every `try`/`except` in the program -
// byte-for-byte identical observable behavior to the old
// print-then-exit for any program that doesn't use try/except, and
// correct, real error-recovery behavior for any program that does.
[[noreturn]] inline void pyError(std::string const& msg) {
    std::string type = "Exception";
    std::string message = msg;
    auto pos = msg.find(": ");
    if (pos != std::string::npos) {
        std::string candidate = msg.substr(0, pos);
        bool looksLikeType = !candidate.empty() && std::isupper(static_cast<unsigned char>(candidate[0])) &&
                              candidate.find(' ') == std::string::npos;
        if (looksLikeType) { type = candidate; message = msg.substr(pos + 2); }
    }
    PyException e{std::move(type), std::move(message), msg, nullptr, nullptr, false, 0};
    attachImplicitContext(e);
    throw e;
}

// Guards an ordinary local-variable read against real Python's
// `UnboundLocalError` - every name assigned *anywhere* inside a function
// is a local of that *entire* function (never just from the assigning
// statement onward), so reading it on a code path that executes before
// any assignment to it actually ran is an error, not a read of some
// earlier/default value. The generated code for every ordinary local
// (see Codegen::declareIfNeeded in src/compiler/codegen.cpp) declares this
// variable with a companion `bool __ub_<name> = false` flag that every
// real assignment to it (Codegen::markBound) flips to `true`; every
// ordinary read (Codegen::checkedRead) routes through this function
// first. `bound` is checked before `value` is even looked at, so the
// (harmless, since it's just the hoisted default) read of an
// as-yet-unassigned native/Val local never has a chance to feed a wrong
// value into whatever expression is reading it - matching CPython's own
// "raises before the read value is ever used for anything" behavior
// exactly. Returns a reference to the *original* variable (not a copy)
// so this drops transparently into every context a bare `vid(name)` read
// used to appear in, including the handful that need a genuine mutable
// lvalue (e.g. a receiver passed to `pyrt::methodCall`'s `Val&` parameter
// for an in-place-mutating method call like `.append(...)`) - a `Val`
// copy would have been just as alias-correct there too (its payload is
// reference-counted - see Val's own doc comment) but a reference avoids
// even that copy, so this is strictly cheaper, not just equally correct.
template <typename T>
inline T& requireBound(bool bound, T& value, char const* name) {
    if (!bound) {
        pyError("UnboundLocalError: cannot access local variable '" + std::string(name) +
                "' where it is not associated with a value");
    }
    return value;
}

// Module globals are declared before main() so every generated function can
// refer to them, but Python binds their names only when the corresponding
// module statement executes. Guard reads with a separate module binding flag
// to preserve catchable NameError behavior before assignment and after del.
template <typename T>
inline T& requireGlobalBound(bool bound, T& value, char const* name) {
    if (!bound) pyError("NameError: name '" + std::string(name) + "' is not defined");
    return value;
}

// Direct top-level `def` names are emitted as static free C++ functions,
// not module value slots. Guard their reads/calls with the same module
// binding state, without needing to materialize a function pointer value.
inline void requireGlobalNameBound(bool bound, char const* name) {
    if (!bound) pyError("NameError: name '" + std::string(name) + "' is not defined");
}

// Like pyError, but for internal runtime call sites that already know the
// *exact* type name they want (no ": "-splitting heuristic needed/wanted) -
// used by the operator-dunder-protocol machinery below to raise
// `StopIteration` with its precise type preserved, so a `try/except
// StopIteration:` around a manual `next(it)` call (or this engine's own
// internal iterable-draining loop) matches it correctly.
[[noreturn]] inline void pyRaise(std::string const& type, std::string const& msg = "") {
    PyException e{type, msg, msg.empty() ? type : (type + ": " + msg), nullptr, nullptr, false, 0};
    attachImplicitContext(e);
    throw e;
}

// Matches a thrown exception's actual type name against an `except
// SomeType:` clause's requested type name, including a small hardcoded
// hierarchy for the handful of common builtin exception relationships
// this engine's own internal errors raise (e.g. `except LookupError:`
// catches both IndexError and KeyError; `except ArithmeticError:`
// catches ZeroDivisionError). `except Exception:` (and the implicit
// catch-all `except:`, which doesn't even call this) also catches any
// *unrecognized* raised type name - i.e. any name a user's own `raise
// MyError(...)` makes up - since this engine has no real `class`
// statement to declare `class MyError(Exception): ...` with, so a custom
// exception "tag" is simply assumed to derive from `Exception`, matching
// the overwhelmingly common real-world pattern.
// Dynamic, program-specific exception-hierarchy edges contributed by
// `class Foo(SomeExceptionBase): ...` declarations (see codegen.cpp's
// `lowerOneClass`) - each entry maps a custom exception "tag" name to its
// immediate declared parent's name (itself either a built-in name already
// known to `excIsA`'s static `kBases` table, or another custom name
// that's itself a key here, supporting arbitrarily deep custom
// hierarchies). Populated once per program, at startup, before any user
// code runs (see the generated `__registerExceptionBase(...)` calls
// `lowerOneClass` emits) - a function-local `static` rather than a
// namespace-scope global to sidestep any static-initialization-order
// concerns, exactly like every other lazily-initialized registry in this
// file (e.g. `classRegistry()`).
inline std::unordered_map<std::string, std::vector<std::string>>& userExceptionBases() {
    static std::unordered_map<std::string, std::vector<std::string>> m;
    return m;
}
inline void registerExceptionBases(std::string child, std::vector<std::string> parents) {
    userExceptionBases()[std::move(child)] = std::move(parents);
}
inline void registerExceptionBase(std::string child, std::string parent) {
    registerExceptionBases(std::move(child), {std::move(parent)});
}
inline bool isBuiltinExceptionType(std::string const& name) {
    static const std::unordered_set<std::string> names = {
        "BaseException", "Exception", "LookupError", "IndexError", "KeyError",
        "ArithmeticError", "ZeroDivisionError", "OverflowError", "ValueError",
        "TypeError", "AttributeError", "NameError", "UnboundLocalError",
        "RuntimeError", "NotImplementedError", "RecursionError", "StopIteration",
        "StopAsyncIteration", "AssertionError", "IOError", "OSError",
        "FileNotFoundError", "Warning", "DeprecationWarning", "UserWarning",
        "GeneratorExit", "KeyboardInterrupt", "SystemExit", "ModuleNotFoundError",
        "ImportError", "FloatingPointError", "MemoryError", "BufferError", "EOFError",
        "SyntaxError", "IndentationError", "TabError", "SystemError", "ReferenceError",
        "UnicodeError", "UnicodeDecodeError", "UnicodeEncodeError", "ConnectionError",
        "BrokenPipeError", "PermissionError", "ProcessLookupError", "TimeoutError",
        "InterruptedError", "NotADirectoryError", "IsADirectoryError", "FileExistsError",
        "ChildProcessError", "BlockingIOError", "ConnectionAbortedError",
        "ConnectionRefusedError", "ConnectionResetError", "PendingDeprecationWarning",
        "SyntaxWarning", "RuntimeWarning", "FutureWarning", "ImportWarning",
        "UnicodeWarning", "BytesWarning", "ResourceWarning", "EncodingWarning",
        "ExceptionGroup", "EnvironmentError", "WindowsError"
    };
    return names.count(name) != 0;
}

inline bool excIsA(std::string const& actualType, std::string const& wantType) {
    if (wantType == actualType) return true;
    if (wantType == "BaseException") return true;
    static const std::unordered_map<std::string, std::vector<std::string>> kBases = {
        {"LookupError", {"Exception"}},
        {"IndexError", {"LookupError", "Exception"}},
        {"KeyError", {"LookupError", "Exception"}},
        {"ArithmeticError", {"Exception"}},
        {"ZeroDivisionError", {"ArithmeticError", "Exception"}},
        {"OverflowError", {"ArithmeticError", "Exception"}},
        {"ValueError", {"Exception"}},
        {"TypeError", {"Exception"}},
        {"AttributeError", {"Exception"}},
        {"NameError", {"Exception"}},
        {"UnboundLocalError", {"NameError", "Exception"}},
        {"RuntimeError", {"Exception"}},
        {"NotImplementedError", {"RuntimeError", "Exception"}},
        {"RecursionError", {"RuntimeError", "Exception"}},
        {"StopIteration", {"Exception"}},
        {"StopAsyncIteration", {"Exception"}},
        {"ExceptionGroup", {"Exception"}},
        {"AssertionError", {"Exception"}},
        {"IOError", {"OSError", "Exception"}},
        {"OSError", {"Exception"}},
        {"FileNotFoundError", {"OSError", "Exception"}},
        // Added for the `pathlib` shim's real filesystem operations (see
        // `pyrt::fsMkdir`/`fsRmdir`/`fsListDir` etc., right above
        // `fsExists`) - these are real CPython `OSError` subclasses
        // (`os.py`'s own `errno`-to-exception-class mapping), each raised
        // for exactly the same real-world condition here (file/directory
        // already exists, wrong entry kind for the requested operation,
        // insufficient permissions) that CPython's own `os`/`pathlib`
        // raise it for, so `except FileExistsError:`/`except OSError:`
        // both correctly catch it.
        {"FileExistsError", {"OSError", "Exception"}},
        {"NotADirectoryError", {"OSError", "Exception"}},
        {"IsADirectoryError", {"OSError", "Exception"}},
        {"PermissionError", {"OSError", "Exception"}},
    };
    auto it = kBases.find(actualType);
    if (it != kBases.end()) for (auto const& b : it->second) if (b == wantType) return true;
    // Walk a custom (program-specific) exception hierarchy edge, if any -
    // see `userExceptionBases`'s doc comment. Recursing on the declared
    // parents correctly handles builtin and user-defined ancestors. A
    // registered `class Fatal(BaseException)` must NOT be treated as an
    // `Exception` merely because the old tag-only model assumed every
    // unknown custom name derived from `Exception`.
    auto uit = userExceptionBases().find(actualType);
    if (uit != userExceptionBases().end()) {
        for (auto const& parent : uit->second) {
            if (excIsA(parent, wantType)) return true;
        }
        return false;
    }
    // Undeclared capitalized raise tags retain the engine's historical
    // default (assume `Exception`), while builtin BaseException-only
    // system-exit types remain outside `Exception` as in CPython.
    if (wantType == "Exception") return actualType != "BaseException" && actualType != "SystemExit" && actualType != "KeyboardInterrupt" && actualType != "GeneratorExit";
    return false;
}

struct Val {
    K k = K::None;
    bool b = false;
    std::int64_t i = 0;
    double f = 0.0;
    // Only meaningful for K::Complex (the imaginary component; `f` above
    // holds the real component for a Complex Val, exactly like it holds
    // the single value for a Float Val) - kept as its own plain `double`
    // member rather than a `std::complex<double>` so Val's layout/copy
    // cost for every OTHER kind stays exactly as it was before complex
    // support existed.
    double imag = 0.0;
    std::shared_ptr<std::string> s;
    std::shared_ptr<ValList> list;   // List or Tuple only
    std::shared_ptr<ValDict> dict;   // Dict or Set (Set's "value" half is unused)
    std::shared_ptr<ValFunc> func;
    // Only present for K::BigInt - a plain K::Int (holding `i` directly,
    // no allocation at all) is used for every integer value that fits in
    // `int64_t`, which is the overwhelming majority of real integers a
    // Python program ever computes; K::BigInt only exists for the rare
    // value that doesn't, so this `shared_ptr` costs one extra null
    // pointer (8 bytes) on every Val everywhere else, with no allocation
    // and no extra work unless a value actually overflows - matching the
    // pattern this file already uses for K::Exception/K::Type/K::Object,
    // which pack their rarely-needed extra data into the existing `s`
    // field instead of growing Val; a dedicated field is used here rather
    // than reusing `s` because a BigInt also needs a sign bit alongside
    // its digit vector, which doesn't fit `std::string`'s shape as
    // naturally as it fits a dedicated struct.
    std::shared_ptr<BigInt> big;
    // Only present for K::Iterator - see K::Iterator's own doc comment
    // above. Calling it returns the next element, or `std::nullopt` once
    // exhausted (never throws to signal end-of-sequence, unlike a user
    // generator's `StopIteration` - this is purely an internal plumbing
    // detail consumed by `iterBuiltin`/`nextBuiltin`/`containsVal`/
    // `emitFor`'s dedicated K::Iterator branch, which translate it into
    // real `StopIteration` only where real Python code could observe
    // one, e.g. via an explicit `next(it)` call).
    std::shared_ptr<std::function<std::optional<Val>()>> iterFn;
    // Only present for K::Coroutine - see `NativeAwaitable`'s own doc
    // comment (much further down, right before `struct AsyncTask`) for
    // what this actually holds: the shared completion/waiter state for
    // an `async def` call's not-yet-started (or in-flight, or finished)
    // coroutine, OR for a manually-constructed `asyncio.Future`, OR for
    // the internal sleep-awaitable/race-awaitable helper objects the
    // `asyncio` shim module builds - every one of these is "a thing an
    // `await` expression can suspend on", unified behind this one field
    // exactly like K::Iterator unifies every "thing a `for` loop can
    // pull from" behind `iterFn` above.
    std::shared_ptr<NativeAwaitable> awaitable;
    // Only present for the internal async-generator object representation
    // (K::Object with className `<async_generator>`). Keeping the protocol
    // state directly on the Val avoids a process-global object registry and
    // lets a suspended generator be destroyed when its last Python-level
    // reference goes away.
    std::shared_ptr<AsyncGeneratorState> asyncGen;
    // Sync generator iterators additionally install this optional bound
    // send callback; ordinary builtin iterators leave it null.
    std::shared_ptr<std::function<Val(Val)>> genSendFn;

    static Val none() { Val v; v.k = K::None; return v; }
    static Val boolean(bool x) { Val v; v.k = K::Bool; v.b = x; return v; }
    static Val integer(std::int64_t x) { Val v; v.k = K::Int; v.i = x; return v; }
    static Val floating(double x) { Val v; v.k = K::Float; v.f = x; return v; }
    static Val complex_(double re, double im) { Val v; v.k = K::Complex; v.f = re; v.imag = im; return v; }
    static Val str(std::string x) { Val v; v.k = K::Str; v.s = std::make_shared<std::string>(std::move(x)); return v; }
    static Val list_(ValList xs) { Val v; v.k = K::List; v.list = std::make_shared<ValList>(std::move(xs)); return v; }
    static Val tuple_(ValList xs) { Val v; v.k = K::Tuple; v.list = std::make_shared<ValList>(std::move(xs)); return v; }
    // Python slice objects store their start/stop/step values without
    // normalizing them; the shared ValList keeps those three values visible
    // to user-defined __getitem__ methods and to .start/.stop/.step reads.
    static Val slice_(ValList parts) { Val v; v.k = K::Slice; v.list = std::make_shared<ValList>(std::move(parts)); return v; }
    static Val set_(ValList xs);
    static Val frozenset_(ValList xs);
    // `bytes`/`bytearray` - an immutable/mutable raw byte sequence,
    // reusing the existing `s` (shared_ptr<string>) field exactly like
    // K::Str (a std::string is already just a byte container - no new
    // Val member needed). `rawBytes` must already be the exact byte
    // content (e.g. from a `b"..."` literal's already-decoded text, or
    // one byte per element of an int list for `bytes([65, 66, 67])`).
    static Val bytes_(std::string rawBytes) { Val v; v.k = K::Bytes; v.s = std::make_shared<std::string>(std::move(rawBytes)); return v; }
    static Val bytearray_(std::string rawBytes) { Val v; v.k = K::ByteArray; v.s = std::make_shared<std::string>(std::move(rawBytes)); return v; }
    // The ONE constructor for any BigInt-producing operation (literal
    // parse, overflow-checked +/-/*/**/shift, ...) to funnel through:
    // whenever the result's magnitude actually fits back in `int64_t`
    // (which happens constantly - e.g. `10**20 // 10**19` == 10, or two
    // huge numbers that happen to mostly cancel), this immediately
    // demotes back to a plain, zero-allocation K::Int Val rather than
    // leaving it boxed as a K::BigInt - keeping K::BigInt a true rarity
    // and ensuring `type(10**20 // 10**19) is int` prints/compares/
    // hashes identically regardless of which internal representation
    // happened to produce it, exactly like real CPython (which also
    // transparently demotes a PyLong computation back down - CPython's
    // small-int cache aside, there is no user-visible "big int" type
    // distinct from "int" there either).
    static Val bigint_(BigInt v) {
        std::int64_t small;
        if (v.toI64(small)) return integer(small);
        Val r; r.k = K::BigInt; r.big = std::make_shared<BigInt>(std::move(v));
        return r;
    }
    static Val dict_(ValDict xs); // out-of-line (below) - needs ValDict complete, which Val's own class body predates
    // Out-of-line (below, next to Val::object_/Val::dict_) - needs ValDict
    // complete, since every K::Func Val also carries its own (initially
    // empty) attribute dict, exactly like K::Object, so `obj.attr = value`/
    // `obj.__name__` work uniformly on a function VALUE too (e.g. a
    // decorator's wrapper closure) - see `pyrt::getAttr`/`pyrt::setAttr`'s
    // K::Func handling and `funcNamed_` below for the `__name__`/`__doc__`
    // convenience constructor used for a bare, already-named `def`.
    static Val func_(ValFunc fn);
    // Like `func_`, but also immediately records `__name__`/`__doc__` into
    // the new Val's attribute dict - used wherever codegen already
    // statically knows a function's real Python-level name/docstring (a
    // bare reference to an already-defined `def foo(): ...` used as a
    // value, e.g. `f = foo`/`apply(foo)`/the raw function handed into a
    // decorator) - `pyDoc` empty means "no docstring" (`__doc__` reads as
    // `None`, matching real CPython for an undocumented function).
    static Val funcNamed_(ValFunc fn, std::string pyName, std::string pyDoc = "");
    // Exact-match overloads taking a `Closure` directly (rather than
    // relying on `Closure`'s implicit `operator ValFunc()` conversion to
    // reach the two overloads just above) - this is NOT merely a
    // convenience, it fixes a genuine silent-miscompile-class ambiguity:
    // `Closure` is itself directly callable (it has its own `operator()`
    // with exactly `ValFunc`'s call signature), which makes it ALSO a
    // viable argument for `std::function`'s own generic "wrap any
    // callable" converting constructor - competing with `operator
    // ValFunc()` as a second, different implicit conversion route to the
    // very same target type. Left ambiguous (or silently resolved by the
    // compiler to the generic-callable-wrapping route - empirically what
    // actually happens, with zero diagnostic), `ValFunc fn = someClosure;`
    // can end up wrapping a COPY OF THE CLOSURE STRUCT ITSELF (which still
    // shares the exact same underlying mutable `shared_ptr<ValFunc>`
    // cell) instead of a true independent snapshot of its CURRENT target
    // function - silently reviving the exact live-aliasing bug `operator
    // ValFunc()`'s own eager-snapshot design is meant to prevent (most
    // visibly: every closure a module-level `for`-loop appends to a list
    // across iterations would wrongly end up calling whatever the LAST
    // iteration's `def` left behind, since they'd all still be secretly
    // aliasing one shared cell). Defining `func_`/`funcNamed_` overloads
    // that accept a `Closure` argument directly sidesteps the ambiguity
    // entirely: an exact, no-conversion-needed match always wins overload
    // resolution outright over either implicit-conversion route, so
    // codegen passing a `pyrt::Closure` variable straight into `func_`/
    // `funcNamed_` (as it already does) deterministically takes this
    // overload - which explicitly dereferences the cell and copies out a
    // genuine, frozen `ValFunc` snapshot - rather than ever risking the
    // ambiguous/wrong one.
    static Val func_(Closure const& c);
    static Val funcNamed_(Closure const& c, std::string pyName, std::string pyDoc = "");
    // See K::Iterator's doc comment above `Val::iterFn`.
    static Val iterator_(std::function<std::optional<Val>()> fn, std::string pyTypeName = "itertools_iterator") {
        Val v; v.k = K::Iterator; v.s = std::make_shared<std::string>(std::move(pyTypeName));
        v.iterFn = std::make_shared<std::function<std::optional<Val>()>>(std::move(fn));
        return v;
    }
    // See the K::Exception/K::Type comment above the `enum class K`
    // definition for why these pack their data into the existing `s`
    // field rather than adding new Val members.
    static Val exception_(std::string type, std::string msg) {
        Val v; v.k = K::Exception;
        v.s = std::make_shared<std::string>(std::move(type) + '\x01' + std::move(msg));
        return v;
    }
    // Like the above, but also records a `__cause__` value (see
    // `PyException::cause`'s doc comment and `excToVal` below) - `dict` is
    // otherwise unused for K::Exception, reusing the same per-instance
    // attribute-store mechanism a real class instance (K::Object) uses, so
    // `getAttr`'s K::Exception branch can look `__cause__`/`__context__`/
    // `args` up exactly like an ordinary attribute. Out-of-line (below,
    // next to `excToVal`) - needs `ValDict` complete, like `object_`.
    static Val exceptionWithCause_(std::string type, std::string msg, Val cause);
    static Val type_(std::string name) { Val v; v.k = K::Type; v.s = std::make_shared<std::string>(std::move(name)); return v; }
    // A fresh class instance: `s` holds the class name (like K::Type),
    // `dict` holds the (initially empty) per-instance attribute store -
    // see the K::Object comment above `enum class K` for the full layout.
    // Out-of-line (below) - needs ValDict complete, like dict_/set_.
    static Val object_(std::string className);
    static Val ellipsis(); // the `...` literal singleton - see its out-of-line definition's doc comment
    static Val notImplemented(); // the `NotImplemented` singleton - see its out-of-line definition's doc comment
    // Safe to define inline despite `NativeAwaitable` still being an
    // incomplete type at this point in the file - a `shared_ptr<T>` move
    // doesn't need `T` complete, only constructing/destroying the
    // pointee does, neither of which happens here (see `NativeAwaitable`'s
    // own doc comment much further down for what this field actually is).
    static Val coroutine_(std::shared_ptr<NativeAwaitable> state) { Val v; v.k = K::Coroutine; v.awaitable = std::move(state); return v; }
    [[nodiscard]] std::string excType() const { auto p = s->find('\x01'); return s->substr(0, p); }
    [[nodiscard]] std::string excMsg() const { auto p = s->find('\x01'); return s->substr(p + 1); }
    // K::Object/K::Type store a bare class/type name in `s`; K::Exception
    // stores "type\\x01message" there, so when generic instance machinery
    // (notably custom exception methods and `super()`) asks for its class
    // name, return the exception's actual dynamic type rather than the
    // packed payload.
    [[nodiscard]] std::string className() const { return k == K::Exception ? excType() : *s; }

    // Returns by value (std::string), not char const*: an exception Val's
    // "type name" is its own actual dynamically-raised exception class
    // name (e.g. "ValueError"), which has to be extracted out of the
    // combined `s` payload (see the K::Exception comment above `enum
    // class K`) rather than being one of the other kinds' fixed string
    // literals - so a stable `char const*` isn't available for every kind
    // here. Every call site already uses this inside std::format or
    // string concatenation, so the by-value return costs nothing
    // observable (and this is never on the native fast path - a Val's
    // typeName() is only ever called from the already-dynamic/boxed code
    // paths).
    [[nodiscard]] std::string typeName() const {
        switch (k) {
            case K::None: return "NoneType";
            case K::Bool: return "bool";
            case K::Int: return "int";
            case K::BigInt: return "int"; // no user-visible "big int" type in Python, see Val::bigint_'s comment
            case K::Float: return "float";
            case K::Complex: return "complex";
            case K::Str: return "str";
            case K::Bytes: return "bytes";
            case K::ByteArray: return "bytearray";
            case K::List: return "list";
            case K::Tuple: return "tuple";
            case K::Dict: return "dict";
            case K::Set: return "set";
            case K::FrozenSet: return "frozenset";
            case K::Func: return "function";
            case K::Exception: return excType();
            case K::Type: return "type";
            // See Val::ellipsis()'s doc comment for the general pattern;
            // Val::notImplemented() reuses it identically - matches real
            // CPython's own `type(NotImplemented).__name__ ==
            // "NotImplementedType"`.
            case K::Object: {
                std::string const& name = className();
                if (name == "<ellipsis>") return "ellipsis";
                if (name == "<not-implemented>") return "NotImplementedType";
                if (name.size() > 2 && name.front() == '<' && name.back() == '>')
                    return name.substr(1, name.size() - 2);
                return name;
            }
            case K::Iterator: return s ? *s : "itertools_iterator";
            case K::Coroutine: return "coroutine";
            case K::Slice: return "slice";
        }
        return "?";
    }

    [[nodiscard]] bool isNumeric() const { return k == K::Int || k == K::BigInt || k == K::Float || k == K::Bool; }

    [[nodiscard]] double asDouble() const {
        if (k == K::Float) return f;
        if (k == K::Int) return static_cast<double>(i);
        if (k == K::Bool) return b ? 1.0 : 0.0;
        if (k == K::BigInt) return big->toDouble();
        pyError(std::string("TypeError: cannot convert ") + typeName() + " to float");
    }
    [[nodiscard]] std::int64_t asInt() const {
        if (k == K::Int) return i;
        if (k == K::Bool) return b ? 1 : 0;
        if (k == K::Float) {
            if (std::isnan(f)) pyError("ValueError: cannot convert float NaN to integer");
            if (!std::isfinite(f)) pyError("OverflowError: cannot convert float infinity to integer");
            constexpr double i64Limit = 0x1p63;
            if (f < -i64Limit || f >= i64Limit)
                pyError("OverflowError: Python int too large to convert to C ssize_t");
            return static_cast<std::int64_t>(f); // defined truncation only after a checked range
        }
        // A BigInt is, by construction (see Val::bigint_), only ever this
        // Val kind when its exact value does NOT fit in int64_t - so
        // narrowing it here always legitimately overflows, exactly like
        // real Python only raises on an actual out-of-range conversion
        // (e.g. `(10**30).to_bytes(...)` with too few bytes), not on
        // every big int. Most call sites needing a native array index/
        // count/etc. from a value this large were already going to be
        // impossible to satisfy anyway.
        if (k == K::BigInt) pyError("OverflowError: Python int too large to convert to C ssize_t");
        pyError(std::string("TypeError: cannot convert ") + typeName() + " to int");
    }
    // The exact BigInt magnitude+sign for this Val, whether it's actually
    // stored as K::BigInt already or is a plain K::Int/K::Bool that needs
    // widening first - the single call every binary-int-op's "promote
    // both operands to the same representation" step goes through.
    [[nodiscard]] BigInt asBigInt() const {
        if (k == K::BigInt) return *big;
        if (k == K::Bool) return BigInt::fromI64(b ? 1 : 0);
        return BigInt::fromI64(i); // K::Int
    }

    // ValDict is only forward-declared at this point in the file (Val must
    // come first, since ValDict's hashing needs the complete Val type) -
    // so truthy() is declared here and defined out-of-line once ValDict
    // is fully defined below.
    [[nodiscard]] bool truthy() const;
};

inline bool tryIntValI64(Val const& value, std::int64_t& out) {
    if (value.k == K::Int) { out = value.i; return true; }
    if (value.k == K::Bool) { out = value.b ? 1 : 0; return true; }
    if (value.k == K::BigInt) return value.big->toI64(out);
    return false;
}
inline void assignRangeInt(Val& value, std::int64_t index) {
    // Val-based fast-range loops assign Python ints. Reuse the existing
    // boxed K::Int payload after the first iteration instead of constructing
    // and assigning a fresh Val each time.
    if (value.k == K::Int) { value.i = index; return; }
    value = Val::integer(index);
}
inline void assignRangeInt(Box<Val>& value, std::int64_t index) {
    assignRangeInt(value.get(), index);
}

// =======================================================================
// ValDict - real open-addressing hash table (O(1) average find/insert/
// erase), backing both `dict` and `set`. Entries live in a dense,
// insertion-ordered vector (so iteration is O(n) and matches real
// Python's dict insertion-order guarantee); a separate power-of-two
// index table maps hash(key) -> entry index via linear probing, kept at
// load factor <= 0.5 by doubling. Methods that need valHash()/valEq()
// (which aren't defined until later in this file, since they need the
// complete Val type) are declared here and defined out-of-line below,
// mirroring how Val::set_ is already forward-declared/out-of-line.
// =======================================================================
struct ValDict {
    std::vector<ValPair> entries;        // insertion order, dense (no tombstones)
    std::vector<std::uint64_t> entryIds; // stable insertion identities for live dict/set iterators
    std::vector<std::int64_t> indexTbl;  // power-of-two sized; -1 = empty slot, else index into entries
    std::size_t mask = 0;
    std::uint64_t nextEntryId = 1;
    bool isSet = false; // selects CPython 3.15's contextual unhashable-key error wording

    ValDict() = default;
    ValDict(std::initializer_list<ValPair> il);

    [[nodiscard]] std::size_t size() const { return entries.size(); }
    [[nodiscard]] bool empty() const { return entries.empty(); }
    void clear() { entries.clear(); entryIds.clear(); indexTbl.clear(); mask = 0; }
    ValPair& operator[](std::size_t idx) { return entries[idx]; }
    ValPair const& operator[](std::size_t idx) const { return entries[idx]; }
    auto begin() { return entries.begin(); }
    auto end() { return entries.end(); }
    [[nodiscard]] auto begin() const { return entries.begin(); }
    [[nodiscard]] auto end() const { return entries.end(); }

    void rebuildIndex(std::size_t minCap);
    void indexInsertRaw(std::size_t entryIdx);
    void ensureCapacity();
    void pushUnique(Val const& key, Val const& value); // caller guarantees key isn't already present
    void pushUniqueWithHash(Val const& key, Val const& value, std::size_t hash); // reuses the hash already computed by set/find
    void push_back(ValPair p) { pushUnique(p.first, p.second); }

    [[nodiscard]] std::optional<std::size_t> findWithHash(Val const& key, std::size_t hash) const;
    [[nodiscard]] std::optional<std::size_t> find(Val const& key) const; // O(1) average
    void set(Val const& key, Val const& value);                          // insert-or-update, O(1) average
    bool erase(Val const& key);                                          // O(n) worst case (rebuilds index)
};

// ---------------------------------------------------------------------
// Conversions from native C++ scalars to Val. Codegen primarily uses
// double/bool for proven native storage; int64_t overloads also support
// internal counters and other runtime helpers crossing into dynamic-value
// territory (print, containers, function calls, etc.).
inline Val toVal(Val v) { return v; }
inline Val toVal(std::int64_t x) { return Val::integer(x); }
inline Val toVal(int x) { return Val::integer(x); }
inline Val toVal(double x) { return Val::floating(x); }
inline Val toVal(bool x) { return Val::boolean(x); }
inline Val toVal(std::string x) { return Val::str(std::move(x)); }
inline Val toVal(char const* x) { return Val::str(std::string(x)); }

// =======================================================================
// Python-exact string formatting (str/repr), ported from the transpiler's
// own compile-time formatter (include/value.hpp) so output matches exactly
// whether a value was known at transpile time or only at runtime.
// =======================================================================

inline std::string floatRepr(double value) {
    if (std::isnan(value)) return "nan";
    if (std::isinf(value)) return value < 0 ? "-inf" : "inf";
    bool neg = std::signbit(value);
    double mag = neg ? -value : value;
    if (mag == 0.0) return neg ? "-0.0" : "0.0";

    char buf[64];
    auto res = std::to_chars(buf, buf + sizeof(buf), mag, std::chars_format::scientific);
    std::string sci(buf, res.ptr);
    std::size_t ePos = sci.find('e');
    std::string mantissa = sci.substr(0, ePos);
    int exponent = std::stoi(sci.substr(ePos + 1));

    std::string digits;
    for (char c : mantissa) if (c != '.') digits += c;
    while (digits.size() > 1 && digits.back() == '0') digits.pop_back();

    std::string out;
    if (exponent < -4 || exponent >= 16) {
        out += digits[0];
        if (digits.size() > 1) { out += '.'; out += digits.substr(1); }
        out += 'e';
        out += (exponent < 0 ? '-' : '+');
        int aexp = exponent < 0 ? -exponent : exponent;
        std::string expDigits = std::to_string(aexp);
        if (expDigits.size() < 2) expDigits = "0" + expDigits;
        out += expDigits;
    } else if (exponent >= 0) {
        std::size_t intLen = static_cast<std::size_t>(exponent) + 1;
        if (digits.size() <= intLen) out = digits + std::string(intLen - digits.size(), '0') + ".0";
        else out = digits.substr(0, intLen) + "." + digits.substr(intLen);
    } else {
        out = "0." + std::string(static_cast<std::size_t>(-exponent - 1), '0') + digits;
    }
    return (neg ? "-" : "") + out;
}

// Formats one component (real or imaginary magnitude) of a `complex`
// value for `repr()`/`str()` (which are identical for `complex`, exactly
// like CPython). Unlike `floatRepr` above (plain `float`'s own
// `repr()`/`str()`, which always forces a visible ".0" on a whole-number
// value, e.g. `3.0`), a complex NUMBER's components never get that
// forced ".0" - CPython's complex formatter shows `(3+4j)`, never
// `(3.0+4.0j)` - so this is `floatRepr`'s digit-generation logic with
// that one forcing step removed, plus nan/inf left bare (no induced
// sign - the caller supplies the sign for the imaginary part itself,
// since nan's sign is never shown even if its sign bit is set, matching
// CPython's `repr(complex(0, float('nan')))` => `'nanj'` exactly).
inline std::string complexComponentRepr(double value) {
    if (std::isnan(value)) return "nan";
    if (std::isinf(value)) return std::signbit(value) ? "-inf" : "inf";
    bool neg = std::signbit(value);
    double mag = neg ? -value : value;
    if (mag == 0.0) return neg ? "-0" : "0";

    char buf[64];
    auto res = std::to_chars(buf, buf + sizeof(buf), mag, std::chars_format::scientific);
    std::string sci(buf, res.ptr);
    std::size_t ePos = sci.find('e');
    std::string mantissa = sci.substr(0, ePos);
    int exponent = std::stoi(sci.substr(ePos + 1));

    std::string digits;
    for (char c : mantissa) if (c != '.') digits += c;
    while (digits.size() > 1 && digits.back() == '0') digits.pop_back();

    std::string out;
    if (exponent < -4 || exponent >= 16) {
        out += digits[0];
        if (digits.size() > 1) { out += '.'; out += digits.substr(1); }
        out += 'e';
        out += (exponent < 0 ? '-' : '+');
        int aexp = exponent < 0 ? -exponent : exponent;
        std::string expDigits = std::to_string(aexp);
        if (expDigits.size() < 2) expDigits = "0" + expDigits;
        out += expDigits;
    } else if (exponent >= 0) {
        std::size_t intLen = static_cast<std::size_t>(exponent) + 1;
        if (digits.size() <= intLen) out = digits + std::string(intLen - digits.size(), '0'); // no forced ".0" (see function comment)
        else out = digits.substr(0, intLen) + "." + digits.substr(intLen);
    } else {
        out = "0." + std::string(static_cast<std::size_t>(-exponent - 1), '0') + digits;
    }
    return (neg ? "-" : "") + out;
}

// `repr()`/`str()` of a whole `complex` value - CPython shows the bare
// `<imag>j` form (no parens, no real part at all) only when the real
// part is EXACTLY positive zero (not just `== 0.0` - `complex(-0.0, 1)`
// still gets the full parenthesized form, `(-0+1j)`); otherwise it's
// always `(<real><sign><|imag|>j)`, where the sign is '-' only when
// imag's sign bit is set and imag isn't NaN (NaN's own sign bit is
// ignored and always prints as '+', matching CPython exactly - see
// complexComponentRepr's comment).
inline std::string complexRepr(double re, double im) {
    bool realIsPosZero = (re == 0.0) && !std::signbit(re);
    if (realIsPosZero) return complexComponentRepr(im) + "j";
    char sign = (!std::isnan(im) && std::signbit(im)) ? '-' : '+';
    return "(" + complexComponentRepr(re) + sign + complexComponentRepr(std::fabs(im)) + "j)";
}

inline std::string reprString(std::string const& s) {
    bool hasSingle = s.find('\'') != std::string::npos;
    bool hasDouble = s.find('"') != std::string::npos;
    char quote = (hasSingle && !hasDouble) ? '"' : '\'';
    std::string out;
    out += quote;
    for (unsigned char c : s) {
        if (c == static_cast<unsigned char>(quote)) { out += '\\'; out += static_cast<char>(c); }
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else if (c == '\r') out += "\\r";
        else if (c < 0x20 || c == 0x7f) out += std::format("\\x{:02x}", c);
        else out += static_cast<char>(c);
    }
    out += quote;
    return out;
}

// `repr()` of a `bytes`/`bytearray` value (`b'...'` / `bytearray(b'...')`)
// - unlike `reprString` above, every byte outside printable ASCII
// (0x20-0x7e) is shown as `\xHH`, not just the C0-control/DEL range: a
// `bytes` object has no concept of "this byte is part of a multi-byte
// printable character" the way a real `str` does, so CPython's own
// bytes repr escapes everything above 0x7e too.
inline std::string reprBytesContent(std::string const& s) {
    bool hasSingle = s.find('\'') != std::string::npos;
    bool hasDouble = s.find('"') != std::string::npos;
    char quote = (hasSingle && !hasDouble) ? '"' : '\'';
    std::string out;
    out += quote;
    for (unsigned char c : s) {
        if (c == static_cast<unsigned char>(quote)) { out += '\\'; out += static_cast<char>(c); }
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else if (c == '\r') out += "\\r";
        else if (c < 0x20 || c >= 0x7f) out += std::format("\\x{:02x}", c);
        else out += static_cast<char>(c);
    }
    out += quote;
    return out;
}

inline std::string toRepr(Val const& v); // fwd
inline Val chrVal(Val const& v); // fwd; also used by printf-style %c formatting
// Both defined later (right after methodCall) - see ClassInfo's comment
// on why findMethod can't be *defined* this early, but a declaration-only
// forward reference is fine since neither signature needs Val complete.
inline ValFunc const* findMethod(std::string const& className, std::string const& methodName,
                                  std::string* outOwner = nullptr);
inline bool classHashDisabledByEq(std::string const& className);
inline bool isDictViewValue(Val const& v);
inline std::optional<bool> dictViewEquality(Val const& a, Val const& b);
inline std::optional<Val> dictViewSetOperation(char op, Val const& a, Val const& b);
inline std::optional<bool> dictViewSetComparison(char op, Val const& a, Val const& b);
inline Val iterBuiltin(Val const& v);
inline Val nextBuiltin(Val const& v);
inline void ensureBuiltinIteratorClassRegistered();
inline Val makeBuiltinIterator(Val const& container, std::string const& iteratorClass);
inline Val makeDictView(Val const& mapping, std::string const& kind);
inline void dictInitFrom(ValDict& dst, Val const& src);
// Builtin BaseException methods used when a custom exception class's MRO
// reaches a builtin base that has no user ClassInfo entry.
inline ValFunc const* exceptionBaseMethod(std::string const& methodName);
inline Val callVal(Val const& f, std::vector<Val> args, std::vector<std::pair<std::string, Val>> kwargs);
// Declared here (defined later, after methodCall) so methodCall's
// `@property`-is-called-with-args special case (see its comment) can
// call it; same "declaration-only forward reference is fine, the
// signature doesn't need Val complete" reasoning as findMethod/callVal
// above.
inline Val getAttr(Val const& recv, std::string const& name);

// The real exception argument list (CPython's `.args`) for a caught/
// constructed `K::Exception` Val. Every such Val built through
// `excToVal` (the one real path - see its own doc comment) carries its
// true, type-preserving argument list in `dict["args"]` (a `K::Tuple`
// Val); this just unwraps it. Falls back to the old single-string
// approximation (`(excMsg(),)`, or `()` for an empty message) only for
// the handful of exception Vals that bypass `excToVal` entirely (an
// exception Val built directly via the raw `Val::exception_` two-
// argument helper, with no real `PyException`/args list behind it -
// every current call site of that form already only ever has a single
// string message to offer anyway, so this fallback is lossless for
// them).
inline std::vector<Val> excArgsOf(Val const& v) {
    if (v.dict) {
        if (auto f = v.dict->find(Val::str("args"))) {
            Val const& t = (*v.dict)[*f].second;
            if (t.list) return *t.list;
        }
    }
    return v.excMsg().empty() ? std::vector<Val>{} : std::vector<Val>{Val::str(v.excMsg())};
}

inline std::string toRepr(Val const& v); // needed by excStrFromArgs below; defined further down
inline std::string toStr(Val const& v);  // ditto

// Formats an exception's display text from its REAL argument list,
// exactly matching CPython's `BaseException.__str__` (and `KeyError`'s
// one-case override): no arguments -> `""`; exactly one argument ->
// `str(args[0])`, except `KeyError`, which uses `repr(args[0])` instead
// (its one deliberate quirk - e.g. `str(KeyError("x"))` is `"'x'"`,
// quotes included, while `str(ValueError("x"))` is just `"x"`); two or
// more arguments -> `repr()` of the whole arguments tuple (e.g.
// `str(ValueError(1, 2))` is `"(1, 2)"`) for EVERY exception type,
// `KeyError` included - CPython's `KeyError.__str__` override only ever
// special-cases the exactly-one-argument case, falling through to the
// ordinary tuple-repr formatting otherwise. Verified against real
// CPython for all three arities.
inline std::string excStrFromArgs(std::string const& type, std::vector<Val> const& args) {
    if (args.empty()) return std::string();
    if (args.size() == 1) return type == "KeyError" ? toRepr(args[0]) : toStr(args[0]);
    return toRepr(Val::tuple_(args));
}

inline std::string toStr(Val const& v) {
    // User-defined exception subclasses participate in the same real
    // method registry as ordinary classes. Their `__str__` overrides
    // replace BaseException.__str__, while an absent override keeps the
    // builtin args-based formatting below.
    if (v.k == K::Exception) {
        if (ValFunc const* m = findMethod(v.excType(), "__str__")) {
            Val result = (*m)({v}, {});
            if (result.k != K::Str) pyError(std::format("TypeError: __str__ returned non-string (type {})", result.typeName()));
            return result.s ? *result.s : std::string();
        }
    }
    // A class instance prefers its own `__str__` (falling back to
    // `__repr__`, exactly like real Python's `str()` does when a class
    // defines only `__repr__`), through the single-inheritance base
    // chain; absent either, a generic placeholder (CPython's own default
    // is `<module.Class object at 0x...>` - this engine has no module
    // path or stable address to show, so it's shortened accordingly).
    if (v.k == K::Object) {
        if (v.className() == "<ellipsis>") return "Ellipsis"; // see Val::ellipsis()'s doc comment
        if (v.className() == "<not-implemented>") return "NotImplemented"; // see Val::notImplemented()'s doc comment
        if (v.className() == "Template" || v.className() == "Interpolation") return toRepr(v);
        if (ValFunc const* m = findMethod(v.className(), "__str__")) return toStr((*m)({v}, {}));
        if (ValFunc const* m = findMethod(v.className(), "__repr__")) return toStr((*m)({v}, {}));
        return "<" + v.className() + " object>";
    }
    switch (v.k) {
        case K::None: return "None";
        case K::Bool: return v.b ? "True" : "False";
        case K::Int: return std::to_string(v.i);
        case K::BigInt: return v.big->toDecimalString();
        case K::Float: return floatRepr(v.f);
        case K::Complex: return complexRepr(v.f, v.imag); // str()==repr() for complex, exactly like CPython
        case K::Str: return v.s ? *v.s : "";
        // Unlike `str`, `bytes`/`bytearray` have no implicit decode when
        // printed/`str()`-ed - real Python's `str(b"abc")` prints the
        // `b'abc'`/`bytearray(b'abc')` repr form itself, not the decoded
        // text (that's what `.decode()` is for - see methodCall).
        case K::Bytes: return "b" + reprBytesContent(v.s ? *v.s : std::string());
        case K::ByteArray: return "bytearray(b" + reprBytesContent(v.s ? *v.s : std::string()) + ")";
        case K::List: {
            std::string out = "[";
            if (v.list) for (std::size_t idx = 0; idx < v.list->size(); ++idx) {
                if (idx) out += ", ";
                out += toRepr((*v.list)[idx]);
            }
            return out + "]";
        }
        case K::Tuple: {
            std::string out = "(";
            if (v.list) for (std::size_t idx = 0; idx < v.list->size(); ++idx) {
                if (idx) out += ", ";
                out += toRepr((*v.list)[idx]);
            }
            if (v.list && v.list->size() == 1) out += ",";
            return out + ")";
        }
        case K::Set: {
            if (!v.dict || v.dict->empty()) return "set()";
            std::string out = "{";
            bool first = true;
            for (auto const& kv : *v.dict) {
                if (!first) out += ", ";
                first = false;
                out += toRepr(kv.first);
            }
            return out + "}";
        }
        case K::FrozenSet: {
            if (!v.dict || v.dict->empty()) return "frozenset()";
            std::string out = "frozenset({";
            bool first = true;
            for (auto const& kv : *v.dict) {
                if (!first) out += ", ";
                first = false;
                out += toRepr(kv.first);
            }
            return out + "})";
        }
        case K::Dict: {
            std::string out = "{";
            if (v.dict) for (std::size_t idx = 0; idx < v.dict->size(); ++idx) {
                if (idx) out += ", ";
                out += toRepr((*v.dict)[idx].first) + ": " + toRepr((*v.dict)[idx].second);
            }
            return out + "}";
        }
        case K::Func: return "<function>";
        // CPython's exact `BaseException.__str__`/`KeyError.__str__`
        // formatting, computed from the REAL argument list rather than a
        // pre-baked single string - see `excStrFromArgs`'s doc comment
        // for the full no-args/one-arg/multi-arg(+KeyError) rule table.
        case K::Exception: return excStrFromArgs(v.excType(), excArgsOf(v));
        case K::Type: return "<class '" + (v.s ? *v.s : std::string()) + "'>";
        case K::Object: return ""; // unreachable - handled by the early return above
        case K::Iterator: return "<itertools object>";
        // Real CPython prints `<coroutine object NAME at 0x...>` - no
        // stable function name or address is available here (and a
        // right-after-`asyncio.run`-style address would be meaningless
        // anyway), so this uses a fixed, honest placeholder; code that
        // actually depends on parsing a coroutine's repr string is
        // vanishingly rare and not a goal this engine targets.
        case K::Coroutine: return "<coroutine object>";
        case K::Slice: {
            auto component = [&](std::size_t index) {
                return v.list && index < v.list->size() ? toRepr((*v.list)[index]) : std::string("None");
            };
            return "slice(" + component(0) + ", " + component(1) + ", " + component(2) + ")";
        }
    }
    return "";
}

inline std::string toRepr(Val const& v) {
    if (v.k == K::Str) return reprString(*v.s);
    if (v.k == K::Exception) {
        if (ValFunc const* m = findMethod(v.excType(), "__repr__")) {
            Val result = (*m)({v}, {});
            if (result.k != K::Str) pyError(std::format("TypeError: __repr__ returned non-string (type {})", result.typeName()));
            return result.s ? *result.s : std::string();
        }
        // `repr()` of an exception is always `Type(repr(a0), repr(a1),
        // ...)` - every argument individually `repr()`'d and comma-
        // joined, regardless of arity (0, 1, or many), with no
        // `KeyError`-vs-everyone-else special case at all (unlike
        // `str()`/`excStrFromArgs` above): joining the real args
        // directly reproduces CPython's actual `BaseException.__repr__`
        // output for every arity, `KeyError` included.
        std::vector<Val> args = excArgsOf(v);
        std::string out = v.excType() + "(";
        for (std::size_t idx = 0; idx < args.size(); ++idx) {
            if (idx) out += ", ";
            out += toRepr(args[idx]);
        }
        return out + ")";
    }
    // Unlike toStr, repr() does NOT fall back to `__str__` if only that
    // one is defined - matches real Python's asymmetric str()/repr()
    // fallback rule exactly.
    if (v.k == K::Object) {
        if (v.className() == "<ellipsis>") return "Ellipsis"; // see Val::ellipsis()'s doc comment
        if (v.className() == "<not-implemented>") return "NotImplemented"; // see Val::notImplemented()'s doc comment
        if (v.className() == "Interpolation") {
            return "Interpolation(" + toRepr(getAttr(v, "value")) + ", " +
                   toRepr(getAttr(v, "expression")) + ", " +
                   toRepr(getAttr(v, "conversion")) + ", " +
                   toRepr(getAttr(v, "format_spec")) + ")";
        }
        if (v.className() == "Template") {
            return "Template(strings=" + toRepr(getAttr(v, "strings")) +
                   ", interpolations=" + toRepr(getAttr(v, "interpolations")) + ")";
        }
        if (ValFunc const* m = findMethod(v.className(), "__repr__")) return toStr((*m)({v}, {}));
        return "<" + v.className() + " object>";
    }
    return toStr(v);
}

// =======================================================================
// Arithmetic / comparison - Python-exact semantics, mirrors eval.cpp.
// =======================================================================

// ---- Overflow-checked fixed-width integer helpers ----------------------
// These helpers are for codegen paths that deliberately hold a value as a
// raw `std::int64_t`; they must detect overflow before evaluating an unsafe
// C++ operation. They are not the ordinary Python-int semantics: Python
// integers in `pyrt::Val` use addIntOrBig/subIntOrBig/mulIntOrBig below and
// promote to BigInt when needed. GCC/Clang use checked-arithmetic builtins;
// MSVC uses portable bounds checks.
// Internal deoptimization signal for the guarded native-int specialization.
// The fast wrapper catches this and reruns the generic Val body, which
// preserves Python's arbitrary-precision result instead of exposing an
// OverflowError to user code.
struct FastIntOverflow final {};

[[noreturn]] inline void intOverflowErr() {
    pyRaise("OverflowError",
        "integer operation result is too large for the optimized native 64-bit int path");
}
inline bool addOverflowI64(std::int64_t a, std::int64_t b, std::int64_t& out) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_add_overflow(a, b, &out);
#else
    constexpr auto lo = std::numeric_limits<std::int64_t>::min();
    constexpr auto hi = std::numeric_limits<std::int64_t>::max();
    if ((b > 0 && a > hi - b) || (b < 0 && a < lo - b)) return true;
    out = a + b;
    return false;
#endif
}
inline bool subOverflowI64(std::int64_t a, std::int64_t b, std::int64_t& out) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_sub_overflow(a, b, &out);
#else
    constexpr auto lo = std::numeric_limits<std::int64_t>::min();
    constexpr auto hi = std::numeric_limits<std::int64_t>::max();
    if ((b < 0 && a > hi + b) || (b > 0 && a < lo + b)) return true;
    out = a - b;
    return false;
#endif
}
inline bool mulOverflowI64(std::int64_t a, std::int64_t b, std::int64_t& out) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_mul_overflow(a, b, &out);
#else
    constexpr auto lo = std::numeric_limits<std::int64_t>::min();
    constexpr auto hi = std::numeric_limits<std::int64_t>::max();
    if (a == 0 || b == 0) { out = 0; return false; }
    if ((a == -1 && b == lo) || (b == -1 && a == lo)) return true;
    if (a > 0) {
        if ((b > 0 && a > hi / b) || (b < 0 && b < lo / a)) return true;
    } else {
        if ((b > 0 && a < lo / b) || (b < 0 && a < hi / b)) return true;
    }
    out = a * b;
    return false;
#endif
}
inline std::int64_t addOvfI64(std::int64_t a, std::int64_t b) {
    std::int64_t r; if (addOverflowI64(a, b, r)) intOverflowErr(); return r;
}
inline std::int64_t subOvfI64(std::int64_t a, std::int64_t b) {
    std::int64_t r; if (subOverflowI64(a, b, r)) intOverflowErr(); return r;
}
inline std::int64_t mulOvfI64(std::int64_t a, std::int64_t b) {
    std::int64_t r; if (mulOverflowI64(a, b, r)) intOverflowErr(); return r;
}
inline std::int64_t negOvfI64(std::int64_t a) {
    return subOvfI64(0, a);
}

inline std::int64_t floorDivI(std::int64_t a, std::int64_t b) {
    if (b == 0) pyError("ZeroDivisionError: integer division or modulo by zero");
    std::int64_t q = a / b, r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) q -= 1;
    return q;
}
inline std::int64_t modI(std::int64_t a, std::int64_t b) {
    if (b == 0) pyError("ZeroDivisionError: integer division or modulo by zero");
    std::int64_t r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) r += b;
    return r;
}
inline std::int64_t fastI64Add(std::int64_t a, std::int64_t b) {
    std::int64_t result;
    if (addOverflowI64(a, b, result)) throw FastIntOverflow{};
    return result;
}
inline std::int64_t fastI64Sub(std::int64_t a, std::int64_t b) {
    std::int64_t result;
    if (subOverflowI64(a, b, result)) throw FastIntOverflow{};
    return result;
}
inline std::int64_t fastI64Mul(std::int64_t a, std::int64_t b) {
    std::int64_t result;
    if (mulOverflowI64(a, b, result)) throw FastIntOverflow{};
    return result;
}
inline std::int64_t fastI64Neg(std::int64_t value) {
    if (value == INT64_MIN) throw FastIntOverflow{};
    return -value;
}
inline std::int64_t fastI64FloorDiv(std::int64_t a, std::int64_t b) {
    if (b == 0) pyError("ZeroDivisionError: integer division or modulo by zero");
    if (a == INT64_MIN && b == -1) throw FastIntOverflow{};
    return floorDivI(a, b);
}
inline std::int64_t fastI64Mod(std::int64_t a, std::int64_t b) {
    if (b == 0) pyError("ZeroDivisionError: integer division or modulo by zero");
    if (a == INT64_MIN && b == -1) return 0;
    return modI(a, b);
}
inline double modF(double a, double b) {
    double r = std::fmod(a, b);
    if (r != 0 && ((r < 0) != (b < 0))) r += b;
    return r;
}
inline double floorDivF(double a, double b) { return std::floor(a / b); }
// True division (`/`) by zero must raise ZeroDivisionError in Python even
// for two floats - unlike raw IEEE-754 double division, which would
// silently produce +/-inf or nan. Used by both the dynamic `opDiv` path
// and the native-double fast-path codegen for `/` (previously the fast
// path emitted a bare C++ `a / b`, bypassing this check entirely -
// see DOCUMENTATION.md's changelog for the full writeup of this
// previously-undetected correctness bug).
inline double trueDivF(double a, double b) {
    if (b == 0.0) pyError("ZeroDivisionError: division by zero");
    return a / b;
}

inline std::int64_t ipow(std::int64_t base, std::int64_t exp) {
    std::int64_t result = 1;
    // Overflow-checked at every squaring/multiply step (see addOvfI64's
    // comment above for why) - `2**100`/`2**63`/etc. now raise a clear
    // OverflowError instead of silently wrapping to a wrong 64-bit value.
    while (exp > 0) {
        if (exp & 1) result = mulOvfI64(result, base);
        if (exp > 1) base = mulOvfI64(base, base);
        exp >>= 1;
    }
    return result;
}

[[noreturn]] inline void typeErr(std::string const& op, Val const& a, Val const& b) {
    pyError(std::format("TypeError: unsupported operand type(s) for {}: '{}' and '{}'", op, a.typeName(), b.typeName()));
}

// Hash function used by ValDict (backing both dict and set). Must agree
// with valEq: equal values (by valEq, including cross-numeric-type
// equality like 1 == 1.0 == True) must hash identically, so all numeric
// kinds hash via their common double value. Unhashable kinds (list/dict/
// set/function - exactly the Python-mutable/unhashable ones) raise
// TypeError, matching real Python's "unhashable type" error instead of
// silently allowing them as dict keys/set elements.
inline bool exactDoubleToBigInt(double value, BigInt& out);
inline std::size_t numericFloatHash(double value) {
    BigInt integer;
    if (exactDoubleToBigInt(value, integer)) return static_cast<std::size_t>(integer.pyHash());
    return std::hash<double>{}(value);
}
inline std::size_t hashCombine(std::size_t seed, std::size_t h) {
    return seed ^ (h + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2));
}
inline std::size_t valHash(Val const& v) {
    switch (v.k) {
        case K::None: return 0;
        case K::Bool: return static_cast<std::size_t>(BigInt::fromI64(v.b ? 1 : 0).pyHash());
        case K::Int: return static_cast<std::size_t>(BigInt::fromI64(v.i).pyHash());
        case K::Float: return numericFloatHash(v.f);
        // A K::BigInt Val's exact numeric value is, by construction (see
        // Val::bigint_), never one a plain K::Int/K::Bool could also
        // represent, so there's no cross-kind "must hash equal to an
        // equal Int" obligation to satisfy here the way Complex's
        // zero-imaginary case has to match plain numbers above - using
        // BigInt's own CPython-exact `pyHash()` (see its comment) keeps
        // every BigInt-to-BigInt dict/set lookup correct and, as a bonus,
        // matches real CPython's own `hash()` output exactly.
        case K::BigInt: return static_cast<std::size_t>(v.big->pyHash());
        // Matches CPython's requirement that equal values hash equal:
        // `complex(x, 0) == x` for a plain number `x` (see valEq), so a
        // zero-imaginary complex must hash identically to that same real
        // value hashed as a plain Int/Float/Bool above - hence delegating
        // to the exact same Float-hashing branch for the real part in
        // that case. A genuinely complex (non-zero imaginary) value
        // combines both components' hashes (order-sensitive, unlike
        // frozenset's XOR-mixing, since real/imag aren't interchangeable).
        case K::Complex: {
            if (v.imag == 0.0) return numericFloatHash(v.f);
            std::size_t hr = numericFloatHash(v.f);
            std::size_t hi = numericFloatHash(v.imag);
            return hashCombine(hr, hi);
        }
        case K::Str: return std::hash<std::string>{}(*v.s);
        // Like real Python, `bytes` is hashable (its content never
        // changes); `bytearray` is NOT (falls through to the unhashable
        // list below, alongside list/dict/set/etc.) since it's mutable.
        case K::Bytes: return std::hash<std::string>{}(*v.s);
        case K::Tuple: {
            std::size_t h = 0xcbf29ce484222325ULL;
            for (auto const& e : *v.list) h = hashCombine(h, valHash(e));
            return h;
        }
        case K::Type: return std::hash<std::string>{}(*v.s);
        case K::Slice: {
            std::size_t h = 0x534c494345ULL;
            if (v.list) for (auto const& part : *v.list) h = hashCombine(h, valHash(part));
            return h;
        }
        // A class instance hashes via its own/inherited `__hash__` method
        // if one is present (must return an int), falls back to identity
        // when it inherits the default object behavior, and is explicitly
        // unhashable when the first `__eq__` implementation in its MRO has
        // no corresponding `__hash__` slot - CPython's type-creation rule.
        case K::Object: {
            if (classHashDisabledByEq(v.className()))
                pyError(std::format("TypeError: unhashable type: '{}'", v.typeName()));
            if (ValFunc const* m = findMethod(v.className(), "__hash__")) {
                std::vector<Val> args{v};
                Val result = (*m)(std::move(args), {});
                if (result.k != K::Int && result.k != K::Bool && result.k != K::BigInt)
                    pyError("TypeError: __hash__ method should return an integer");
                if (result.k == K::BigInt) return static_cast<std::size_t>(result.big->pyHash());
                std::int64_t hash = result.asInt();
                if (hash == -1) hash = -2; // CPython reserves -1 as the C-level hash-error sentinel.
                return static_cast<std::size_t>(hash);
            }
            return std::hash<void const*>{}(v.dict.get());
        }
        // Unlike mutable `set`, `frozenset` IS hashable - combined with
        // XOR (not hashCombine's order-sensitive mixing, used for Tuple
        // above) so the hash doesn't depend on iteration/insertion order,
        // matching the requirement that `frozenset({1,2}) ==
        // frozenset({2,1})` implies equal hashes.
        case K::FrozenSet: {
            std::size_t h = 0;
            for (auto const& kv : *v.dict) h ^= hashCombine(0x9e3779b97f4a7c15ULL, valHash(kv.first));
            return h;
        }
        case K::List: case K::Dict: case K::Set: case K::ByteArray: case K::Func: case K::Exception: case K::Iterator: case K::Coroutine:
            pyError(std::format("TypeError: unhashable type: '{}'", v.typeName()));
    }
    return 0;
}

inline bool listEq(ValList const& a, ValList const& b);
inline bool setEq(ValDict const& a, ValDict const& b); // fwd - defined after ValDict's out-of-line methods
// If `v` is an instance of an `IntEnum`/`StrEnum` class (`ClassInfo::
// enumPrimitiveKind != '\0'`), returns its `.value` attribute (a plain
// `K::Int`/`K::Str` `Val`, exactly what `expandEnum`'s synthesized
// `__init__` already stored there) - otherwise returns `v` itself,
// unchanged. This is what lets `Status.OK == 200`, `Status.OK + 1`,
// `"prefix_" + Suit.HEARTS` (for a `StrEnum`), or `name.upper()` on a
// `StrEnum` member all work exactly like real Python, where `IntEnum`/
// `StrEnum` genuinely multiply-inherit from `int`/`str` - this engine has
// no multiple-native-type inheritance in its `Val` model, so arithmetic/
// comparison/string-method dispatch instead explicitly unwraps to the
// underlying primitive on demand, at each of those (already-dynamic,
// already-boxed-object) call sites, rather than changing what a member's
// own `Val::k` tag is (which would break its enum-level identity/`isinstance`/
// `.name`/repr behavior). Plain `Enum` (not `IntEnum`/`StrEnum`) members
// are deliberately left untouched - matching CPython, which raises
// `TypeError` for `Color.RED + 1` since plain `Enum` does NOT inherit
// from any primitive type.
inline Val unwrapEnumPrimitive(Val const& v) {
    if (v.k != K::Object) return v;
    auto it = classRegistry().find(v.className());
    if (it == classRegistry().end() || it->second.enumPrimitiveKind == '\0') return v;
    if (!v.dict) return v;
    auto f = v.dict->find(Val::str("value"));
    if (!f) return v;
    return (*v.dict)[*f].second;
}
// Python's index protocol is distinct from arithmetic coercion: built-in
// index consumers (range, slices, sequence subscripts, chr/bin/hex/oct,
// and round's ndigits) accept an object's __index__ method. Arithmetic
// operators deliberately do not use this helper; their normal dunder
// dispatch rules remain unchanged. Return nullopt only when no index
// conversion exists; a malformed __index__ result raises immediately.
inline std::optional<BigInt> tryIndexBigInt(Val const& value) {
    Val primitive = unwrapEnumPrimitive(value);
    if (primitive.k != value.k) return tryIndexBigInt(primitive);
    if (value.k == K::Int || value.k == K::Bool || value.k == K::BigInt)
        return value.asBigInt();
    if (value.k == K::Object) {
        if (ValFunc const* method = findMethod(value.className(), "__index__")) {
            std::vector<Val> args{value};
            Val result = (*method)(std::move(args), {});
            Val indexed = unwrapEnumPrimitive(result);
            if (indexed.k == K::Int || indexed.k == K::Bool || indexed.k == K::BigInt)
                return indexed.asBigInt();
            pyError(std::format("TypeError: __index__ returned non-int (type '{}')", result.typeName()));
        }
    }
    return std::nullopt;
}
inline BigInt indexBigInt(Val const& value) {
    if (std::optional<BigInt> result = tryIndexBigInt(value)) return std::move(*result);
    pyError(std::format("TypeError: '{}' object cannot be interpreted as an integer", value.typeName()));
}
inline std::int64_t indexAsI64(Val const& value, std::string const& overflowMessage) {
    BigInt result = indexBigInt(value);
    std::int64_t narrowed = 0;
    if (!result.toI64(narrowed)) pyError(overflowMessage);
    return narrowed;
}
inline std::int64_t sequenceIndexAsI64(Val const& index, std::string const& noun, bool acceptsSliceToken) {
    std::optional<BigInt> value = tryIndexBigInt(index);
    if (!value) {
        if (acceptsSliceToken)
            pyError(std::format("TypeError: {} indices must be integers or slices, not {}", noun, index.typeName()));
        pyError(std::format("TypeError: {} indices must be integers, not '{}'", noun, index.typeName()));
    }
    std::int64_t narrowed = 0;
    if (!value->toI64(narrowed))
        pyError(std::format("IndexError: cannot fit '{}' into an index-sized integer", index.typeName()));
    return narrowed;
}
inline std::int64_t clampBigIntToI64(BigInt const& value, std::int64_t low, std::int64_t high) {
    if (BigInt::compare(value, BigInt::fromI64(low)) < 0) return low;
    if (BigInt::compare(value, BigInt::fromI64(high)) > 0) return high;
    std::int64_t narrowed = 0;
    (void)value.toI64(narrowed);
    return narrowed;
}
inline std::int64_t normalizeSliceBound(Val const& value, std::int64_t length,
                                       std::int64_t low, std::int64_t high) {
    BigInt index = indexBigInt(value);
    if (index.neg) index = BigInt::add(index, BigInt::fromI64(length));
    return clampBigIntToI64(index, low, high);
}
inline std::int64_t clampSliceStep(BigInt const& step, std::int64_t length) {
    if (step.isZero()) pyError("ValueError: slice step cannot be zero");
    std::int64_t limit = std::max<std::int64_t>(length, 1);
    BigInt maxStep = BigInt::fromI64(limit);
    if (BigInt::compare(step, maxStep) > 0) return limit;
    BigInt minStep = BigInt::negate(maxStep);
    if (BigInt::compare(step, minStep) < 0) return -limit;
    std::int64_t narrowed = 0;
    (void)step.toI64(narrowed);
    return narrowed;
}
inline std::int64_t normalizeSliceStep(Val const& value, std::int64_t length) {
    if (value.k == K::None) return 1;
    return clampSliceStep(indexBigInt(value), length);
}
inline std::int64_t byteValueAsI64(Val const& value,
                                    char const* rangeError = "ValueError: byte must be in range(0, 256)") {
    BigInt byte = indexBigInt(value);
    if (byte.neg || BigInt::compare(byte, BigInt::fromI64(255)) > 0) pyError(rangeError);
    std::int64_t narrowed = 0;
    (void)byte.toI64(narrowed);
    return narrowed;
}
// bytes/bytearray search methods accept a bytes-like needle OR an integer
// (including __index__ objects) in the inclusive byte range 0..255. Keep
// this separate from byteValueAsI64(): the latter is a constructor/item
// validator whose generic index-conversion error is correct for those APIs,
// while the search methods have their own exact TypeError text.
inline std::string bytesSearchNeedle(Val const& value) {
    if (value.k == K::Bytes || value.k == K::ByteArray) return *value.s;
    if (std::optional<BigInt> index = tryIndexBigInt(value)) {
        if (index->neg || BigInt::compare(*index, BigInt::fromI64(255)) > 0)
            pyError("ValueError: byte must be in range(0, 256)");
        std::int64_t byte = 0;
        (void)index->toI64(byte);
        return std::string(1, static_cast<char>(static_cast<unsigned char>(byte)));
    }
    pyError(std::format("TypeError: argument should be integer or bytes-like object, not '{}'", value.typeName()));
}
inline std::int64_t bytesSearchBound(Val const& value, std::int64_t length,
                                     std::int64_t defaultValue) {
    if (value.k == K::None) return defaultValue;
    std::optional<BigInt> index = tryIndexBigInt(value);
    if (!index) pyError("TypeError: slice indices must be integers or have an __index__ method");
    if (index->neg) *index = BigInt::add(*index, BigInt::fromI64(length));
    return clampBigIntToI64(*index, 0, length);
}
// Fallback used by every arithmetic/bitwise/comparison operator function
// below, right before it would otherwise raise `TypeError`: if either
// operand is an `IntEnum`/`StrEnum` member, unwrap it (both sides, for
// uniformity) to its underlying primitive and retry the SAME operator
// function once more - never loops more than once, since the unwrapped
// result is never itself an enum-wrapped `K::Object` again.
#define PYRT_ENUM_PRIM_FALLBACK(FN, A, B) \
    do { \
        Val const pyrt_ua_ = ::pyrt::unwrapEnumPrimitive(A); \
        Val const pyrt_ub_ = ::pyrt::unwrapEnumPrimitive(B); \
        if (pyrt_ua_.k != (A).k || pyrt_ub_.k != (B).k) return FN(pyrt_ua_, pyrt_ub_); \
    } while (0)

// True for an instance of an `enum.Flag`/`IntFlag` class (`ClassInfo::
// isFlag`) - see `flagCombine`'s doc comment.
inline bool isFlagObject(Val const& v) {
    if (v.k != K::Object) return false;
    auto it = classRegistry().find(v.className());
    return it != classRegistry().end() && it->second.isFlag;
}
// Reads a Flag/IntFlag instance's `.value` straight out of its
// instance-attribute dict (set by `expandEnum`'s synthesized `__init__`,
// exactly like a plain Enum member's) - 0 if somehow absent.
inline BigInt flagValueOf(Val const& v) {
    if (!v.dict) return BigInt{};
    auto f = v.dict->find(Val::str("value"));
    return f ? (*v.dict)[*f].second.asBigInt() : BigInt{};
}
// `Color.RED | Color.BLUE`, `~Color.RED`, `Perm.R & 6`, ... (PEP 435's
// `Flag`/`IntFlag`, bitwise-combinable enum members) construct a NEW
// member value on demand rather than ever being one of the fixed,
// compile-time-enumerated singletons `expandEnum` builds for canonical
// members - this is the one place in this engine's enum support that
// does real, dynamic (runtime) member construction. Two rules, matching
// real CPython's `Flag.__new__`/pseudo-member behavior as closely as
// this engine's static-codegen model allows (disclosed narrowing: exotic
// "boundary" modes - STRICT/CONFORM/EJECT/KEEP - and negative values are
// NOT replicated; any unrecognized stray bits are simply dropped from the
// decomposed name silently rather than raising/renumbering, unlike
// real CPython's default STRICT boundary, which would raise ValueError):
//   1. If `value` exactly matches one of the class's own CANONICAL
//      (explicitly declared) members, return THAT SAME singleton `Val`
//      (preserves `is`-identity with the originally-declared member,
//      e.g. `Color.RED | 0`).
//   2. Otherwise, greedily decompose `value`'s bits into the canonical
//      members (in declaration order) whose own bits are fully present,
//      joining their names with `|` (e.g. `"RED|BLUE"`) exactly like
//      CPython's own default `str()`/`repr()` formatting - a `value` of
//      0 (no bits at all) gets a `None` name, matching `Color(0).name`
//      being `None` in real CPython - and constructs a genuinely fresh
//      instance via the class's own generated `__init__(self, name,
//      value)`, through the same `instantiate()` every ordinary `Class(
//      ...)` call uses.
inline Val flagCombine(std::string const& className, BigInt value) {
    ValList members = enumMembersOf(className);
    for (auto const& m : members)
        if (BigInt::compare(flagValueOf(m), value) == 0) return m;
    BigInt remaining = value;
    std::string joined;
    for (auto const& m : members) {
        BigInt memberValue = flagValueOf(m);
        if (!memberValue.isZero() && BigInt::compare(BigInt::bitAnd(remaining, memberValue), memberValue) == 0) {
            if (!joined.empty()) joined += "|";
            auto f = m.dict->find(Val::str("name"));
            joined += f ? *(*m.dict)[*f].second.s : std::string();
            remaining = BigInt::bitAnd(remaining, BigInt::bitNot(memberValue));
        }
    }
    Val nameVal = joined.empty() ? Val::none() : Val::str(joined);
    return instantiate(className, {nameVal, Val::bigint_(std::move(value))}, {});
}
inline Val flagCombine(std::string const& className, std::int64_t value) {
    return flagCombine(className, BigInt::fromI64(value));
}

// True for the real `Val::notImplemented()` singleton - shared by every
// dunder-dispatch site below (valEq, opLt/opLe/opGt/opGe, tryDunderBinOp)
// that needs to recognize "this method explicitly opted out, try the
// other side" per real CPython's actual two-way binary-operator protocol.
inline bool isNotImplementedVal(Val const& v) { return v.k == K::Object && v.className() == "<not-implemented>"; }

// Converts an exactly integral finite IEEE-754 double to BigInt using its
// binary significand/exponent (never a decimal round-trip). Returns false
// for infinities, NaN, or a fractional value.
inline bool exactDoubleToBigInt(double value, BigInt& out) {
    if (!std::isfinite(value) || std::trunc(value) != value) return false;
    if (value == 0.0) { out = BigInt{}; return true; }
    bool neg = std::signbit(value);
    int exponent = 0;
    double fraction = std::frexp(std::fabs(value), &exponent);
    std::uint64_t significand = static_cast<std::uint64_t>(std::ldexp(fraction, 53));
    int shift = exponent - 53;
    BigInt magnitude = BigInt::fromI64(static_cast<std::int64_t>(significand));
    if (shift >= 0) {
        magnitude = BigInt::shiftLeft(magnitude, shift);
    } else {
        // For a nonzero integral double, the discarded low bits are all
        // zero and the right shift is at most the significand width.
        unsigned right = static_cast<unsigned>(-shift);
        magnitude = BigInt::fromI64(static_cast<std::int64_t>(significand >> right));
    }
    magnitude.neg = neg && !magnitude.isZero();
    out = std::move(magnitude);
    return true;
}

// Exact ordering of an arbitrary integer against a double. The double is
// split into its sign, integral magnitude, and fractional remainder, so
// values beyond 2^53 (or beyond int64 altogether) are never rounded through
// `asDouble()` merely to compare them.
inline int compareIntToDouble(BigInt const& integer, double value) {
    if (std::isnan(value)) return 2; // unordered sentinel used by rich comparisons
    if (std::isinf(value)) return value > 0.0 ? -1 : 1;
    if (value == 0.0) return integer.isZero() ? 0 : (integer.neg ? -1 : 1);
    bool valueNeg = std::signbit(value);
    if (integer.neg != valueNeg) return integer.neg ? -1 : 1;
    BigInt integerMag = integer; integerMag.neg = false;
    BigInt valueWhole;
    (void)exactDoubleToBigInt(std::trunc(std::fabs(value)), valueWhole);
    int magnitudeCmp = BigInt::compareMag(integerMag, valueWhole);
    if (!valueNeg) {
        if (magnitudeCmp != 0) return magnitudeCmp;
        return std::trunc(value) == value ? 0 : -1;
    }
    if (magnitudeCmp != 0) return -magnitudeCmp;
    return std::trunc(value) == value ? 0 : 1;
}

inline bool valEq(Val const& a, Val const& b) {
    // Compare integral pairs exactly, and also compare an integer against
    // the exact binary value of a float rather than rounding the integer
    // through `double` (which loses distinct values above 2^53).
    auto isIntegral = [](Val const& v) { return v.k == K::Int || v.k == K::Bool || v.k == K::BigInt; };
    if (isIntegral(a) && isIntegral(b)) return BigInt::compare(a.asBigInt(), b.asBigInt()) == 0;
    if (isIntegral(a) && b.k == K::Float) return compareIntToDouble(a.asBigInt(), b.f) == 0;
    if (a.k == K::Float && isIntegral(b)) return compareIntToDouble(b.asBigInt(), a.f) == 0;
    if (a.isNumeric() && b.isNumeric()) return a.asDouble() == b.asDouble();
    // `complex` compares equal to a plain number (int/float/bool) when its
    // imaginary part is exactly zero and its real part matches, and to
    // another `complex` by comparing both components (ordinary IEEE
    // double equality per component - so e.g. `complex(nan,0) !=
    // complex(nan,0)`, matching real Python's float-nan-is-never-equal
    // rule extended componentwise).
    if (a.k == K::Complex && b.k == K::Complex) return a.f == b.f && a.imag == b.imag;
    if (a.k == K::Complex && isIntegral(b))
        return a.imag == 0.0 && compareIntToDouble(b.asBigInt(), a.f) == 0;
    if (a.k == K::Complex && b.k == K::Float) return a.imag == 0.0 && a.f == b.f;
    if (b.k == K::Complex && isIntegral(a))
        return b.imag == 0.0 && compareIntToDouble(a.asBigInt(), b.f) == 0;
    if (b.k == K::Complex && a.k == K::Float) return b.imag == 0.0 && b.f == a.f;
    // A class instance's own `__eq__` (if defined) is consulted BEFORE the
    // `a.k != b.k` early-out below, exactly like real Python - `__eq__` is
    // free to compare against any type, not just another instance of the
    // same class (e.g. `my_vector == (1, 2)`). If `a`'s own `__eq__`
    // doesn't exist, OR exists but explicitly returns `NotImplemented`
    // (real two-way dispatch - see `isNotImplementedVal`'s comment),
    // `b`'s `__eq__` is tried next (reflected) exactly like CPython. If
    // THAT also opts out, real Python falls back to identity-comparison
    // default equality - which is exactly where this function's own
    // existing fall-through logic (the set/bytes-like special cases, then
    // the `a.k != b.k` kind-mismatch path, then the final `switch`'s
    // `K::Object: return a.dict.get() == b.dict.get()` case) already
    // lands, so no extra code is needed beyond not returning early on a
    // `NotImplemented` result.
    if (a.k == K::Object) {
        if (ValFunc const* m = findMethod(a.className(), "__eq__")) {
            std::vector<Val> args{a, b};
            Val r = (*m)(std::move(args), {});
            if (!isNotImplementedVal(r)) return r.truthy();
        }
    }
    if (b.k == K::Object) {
        if (ValFunc const* m = findMethod(b.className(), "__eq__")) {
            std::vector<Val> args{b, a};
            Val r = (*m)(std::move(args), {});
            if (!isNotImplementedVal(r)) return r.truthy();
        }
    }
    if (std::optional<bool> viewEq = dictViewEquality(a, b); viewEq.has_value()) return *viewEq;
    // `set`/`frozenset` compare equal to each other by *contents*, same
    // as real Python (`frozenset({1,2}) == {1,2}` is True) - checked
    // before the strict `a.k != b.k` kind-mismatch early-out below, which
    // would otherwise incorrectly treat them as never-equal just because
    // they're different Val kinds.
    bool aIsSetLike = a.k == K::Set || a.k == K::FrozenSet;
    bool bIsSetLike = b.k == K::Set || b.k == K::FrozenSet;
    if (aIsSetLike && bIsSetLike) return setEq(*a.dict, *b.dict);
    // `bytes`/`bytearray` compare equal to each other by *content*, same
    // as real Python (`b"abc" == bytearray(b"abc")` is True) - checked
    // before the strict kind-mismatch early-out, same reasoning as
    // set/frozenset just above.
    bool aIsBytesLike = a.k == K::Bytes || a.k == K::ByteArray;
    bool bIsBytesLike = b.k == K::Bytes || b.k == K::ByteArray;
    if (aIsBytesLike && bIsBytesLike) return *a.s == *b.s;
    // No `__eq__` matched above and the kinds don't even match (e.g. an
    // `IntEnum` member, `K::Object`, against a plain `K::Int`) - before
    // giving up, try unwrapping either side's `IntEnum`/`StrEnum`
    // primitive value (a no-op for every other kind/plain-`Enum` member)
    // and retrying once, so `Status.OK == 200` and `Suit.HEARTS ==
    // "hearts"` work exactly like real Python.
    if (a.k != b.k) {
        Val const ua = unwrapEnumPrimitive(a), ub = unwrapEnumPrimitive(b);
        if (ua.k != a.k || ub.k != b.k) return valEq(ua, ub);
        return false;
    }
    switch (a.k) {
        case K::None: return true;
        case K::Str: return *a.s == *b.s;
        case K::List: case K::Tuple: return listEq(*a.list, *b.list);
        case K::Set: case K::FrozenSet: return setEq(*a.dict, *b.dict); // FrozenSet==FrozenSet already handled above; kept for switch exhaustiveness
        // `type(x) == type(y)` - a `type` Val's `s` is just its bare type-
        // name string (see Val::type_'s comment); comparing by that name
        // is exactly equivalent to real Python's type-identity comparison
        // here, since this engine never creates two distinct `type`
        // objects for the same name.
        case K::Type: return a.s && b.s && *a.s == *b.s;
        case K::Slice: return a.list && b.list && listEq(*a.list, *b.list);
        case K::Dict: {
            if (a.dict->size() != b.dict->size()) return false;
            for (auto const& [k1, v1] : *a.dict) {
                auto found = b.dict->find(k1);
                if (!found || !valEq(v1, (*b.dict)[*found].second)) return false;
            }
            return true;
        }
        // No `__eq__` was found on either side above - fall back to
        // identity, exactly like real Python's default `object.__eq__`.
        case K::Object: return a.dict.get() == b.dict.get();
        default: return false;
    }
}
inline bool listEq(ValList const& a, ValList const& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t idx = 0; idx < a.size(); ++idx) if (!valEq(a[idx], b[idx])) return false;
    return true;
}

// ---- ValDict out-of-line method bodies (need the complete Val type plus
// valHash()/valEq(), both defined just above) ----
// A duplicate key in a dict literal (e.g. `{1: "a", 1: "b"}`) must keep the
// *last* value, matching real Python - so this goes through set() (which
// checks for an existing key first), not the no-duplicate-checking
// pushUnique() fast path.
inline ValDict::ValDict(std::initializer_list<ValPair> il) { for (auto const& p : il) set(p.first, p.second); }

inline std::size_t valHashForContainerKey(ValDict const& container, Val const& key) {
    try {
        return valHash(key);
    } catch (PyException const& error) {
        // CPython 3.15 adds the container/key context to every TypeError
        // raised while asking a dict key or set element for its hash (not
        // just the built-in "unhashable type" case). Preserve the original
        // message in parentheses: this also covers nested unhashability
        // (e.g. a tuple containing a list) and invalid/custom __hash__.
        if (error.type == "TypeError") {
            std::string subject = container.isSet ? "set element" : "dict key";
            pyError("TypeError: cannot use '" + key.typeName() + "' as a " + subject + " (" + error.message + ")");
        }
        throw;
    }
}

inline void ValDict::rebuildIndex(std::size_t minCap) {
    std::size_t cap = 16;
    // Grow 4x per rehash (instead of 2x): for N total inserts this cuts
    // total amortized rehash work from ~2N to ~1.33N (geometric series
    // 1+1/4+1/16+... vs 1+1/2+1/4+...), trading a bit more peak memory
    // for meaningfully fewer/cheaper rehashes - entries are heavier
    // (176 bytes) than a typical hash-table slot, so rehash cost here
    // is unusually sensitive to how often it has to happen.
    while (cap < minCap) cap <<= 2;
    indexTbl.assign(cap, -1);
    mask = cap - 1;
    // Reserve `entries` to the same capacity (load factor 0.5) so it grows
    // in lockstep with the index table instead of following its own,
    // independent doubling schedule - that previously meant `entries`
    // (a vector of 176-byte ValPair/Val objects, several times heavier
    // than a typical hash map's compact slot) was being reallocated and
    // fully re-moved on its own separate cadence on top of the index
    // rebuild cost, roughly doubling real-world insert time.
    entries.reserve(cap / 2 + 1);
    for (std::size_t idx = 0; idx < entries.size(); ++idx) indexInsertRaw(idx);
}
inline void ValDict::indexInsertRaw(std::size_t entryIdx) {
    std::size_t h = valHashForContainerKey(*this, entries[entryIdx].first) & mask;
    while (indexTbl[h] != -1) h = (h + 1) & mask;
    indexTbl[h] = static_cast<std::int64_t>(entryIdx);
}
inline void ValDict::ensureCapacity() {
    if (indexTbl.size() < (entries.size() + 1) * 2) rebuildIndex((entries.size() + 1) * 2);
}
inline void ValDict::pushUniqueWithHash(Val const& key, Val const& value, std::size_t hash) {
    ensureCapacity();
    entries.push_back({key, value});
    entryIds.push_back(nextEntryId++);
    std::size_t h = hash & mask;
    while (indexTbl[h] != -1) h = (h + 1) & mask;
    indexTbl[h] = static_cast<std::int64_t>(entries.size() - 1);
}
inline void ValDict::pushUnique(Val const& key, Val const& value) {
    pushUniqueWithHash(key, value, valHashForContainerKey(*this, key));
}
inline std::optional<std::size_t> ValDict::findWithHash(Val const& key, std::size_t hash) const {
    if (entries.empty()) return std::nullopt;
    std::size_t h = hash & mask;
    for (;;) {
        std::int64_t idx = indexTbl[h];
        if (idx == -1) return std::nullopt;
        if (valEq(entries[static_cast<std::size_t>(idx)].first, key)) return static_cast<std::size_t>(idx);
        h = (h + 1) & mask;
    }
}
inline std::optional<std::size_t> ValDict::find(Val const& key) const {
    return findWithHash(key, valHashForContainerKey(*this, key));
}
inline void ValDict::set(Val const& key, Val const& value) {
    std::size_t hash = valHashForContainerKey(*this, key);
    auto found = findWithHash(key, hash);
    if (found) { entries[*found].second = value; return; }
    pushUniqueWithHash(key, value, hash);
}
inline bool ValDict::erase(Val const& key) {
    auto found = find(key);
    if (!found) return false;
    entries.erase(entries.begin() + static_cast<long>(*found));
    entryIds.erase(entryIds.begin() + static_cast<long>(*found));
    rebuildIndex(entries.size() * 2); // indices after the removed slot all shifted - full rebuild
    return true;
}

// Set equality: same size and every key in `a` is present in `b` (set
// equality is unordered, unlike list/tuple/dict-with-matching-insertion-
// order comparisons above).
inline bool setEq(ValDict const& a, ValDict const& b) {
    if (a.size() != b.size()) return false;
    for (auto const& kv : a) if (!b.find(kv.first)) return false;
    return true;
}

inline Val Val::dict_(ValDict xs) { Val v; v.k = K::Dict; v.dict = std::make_shared<ValDict>(std::move(xs)); return v; }

// Merges every key/value pair of `src` into `dst`, insert-or-update (a
// repeated key takes `src`'s value, matching CPython's left-to-right
// "later wins" merge order) - used by dict-display `**expr` unpacking
// (`{**a, "x": 1, **b}`). Raises the same shape of error CPython gives for
// unpacking something that isn't a mapping.
inline void dictMergeInto(ValDict& dst, Val const& src) {
    if (src.k != K::Dict) pyError(std::format("TypeError: argument of type '{}' is not a mapping", src.typeName()));
    for (auto const& kv : *src.dict) dst.set(kv.first, kv.second);
}
inline Val Val::object_(std::string className) {
    Val v; v.k = K::Object;
    v.s = std::make_shared<std::string>(std::move(className));
    v.dict = std::make_shared<ValDict>();
    return v;
}

// Pure-C++ runtime values for Python 3.14+ t-string literals. These retain
// the evaluated interpolation value, exact source expression, conversion
// metadata, format-spec string, and the alternating Template strings. The
// objects use the existing Val object/attribute machinery rather than any
// embedded CPython API or interpreter state.
inline Val makeInterpolation(Val value, std::string expression,
                             std::string conversion, std::string formatSpec) {
    Val interpolation = Val::object_("Interpolation");
    interpolation.dict->set(Val::str("value"), std::move(value));
    interpolation.dict->set(Val::str("expression"), Val::str(std::move(expression)));
    interpolation.dict->set(Val::str("conversion"), conversion.empty() ? Val::none() : Val::str(std::move(conversion)));
    interpolation.dict->set(Val::str("format_spec"), Val::str(std::move(formatSpec)));
    return interpolation;
}
inline Val makeTemplate(ValList strings, ValList interpolations) {
    Val templ = Val::object_("Template");
    templ.dict->set(Val::str("strings"), Val::tuple_(std::move(strings)));
    templ.dict->set(Val::str("interpolations"), Val::tuple_(std::move(interpolations)));
    return templ;
}
inline Val Val::func_(ValFunc fn) {
    Val v; v.k = K::Func;
    v.func = std::make_shared<ValFunc>(std::move(fn));
    v.dict = std::make_shared<ValDict>();
    return v;
}
inline Val Val::funcNamed_(ValFunc fn, std::string pyName, std::string pyDoc) {
    Val v = func_(std::move(fn));
    v.dict->set(Val::str("__name__"), Val::str(std::move(pyName)));
    v.dict->set(Val::str("__doc__"), pyDoc.empty() ? Val::none() : Val::str(std::move(pyDoc)));
    return v;
}
// See the `Closure`-argument overloads' own doc comment, well above (next
// to their declarations), for why these exist at all rather than just
// relying on `Closure`'s implicit `operator ValFunc()` - each explicitly
// dereferences the cell exactly once, right here, to build a genuine
// independent `ValFunc` snapshot, deterministically bypassing the
// ambiguous-implicit-conversion hazard entirely.
inline Val Val::func_(Closure const& c) { return func_(ValFunc(*c.fn)); }
inline Val Val::funcNamed_(Closure const& c, std::string pyName, std::string pyDoc) {
    return funcNamed_(ValFunc(*c.fn), std::move(pyName), std::move(pyDoc));
}

// See `Closure`'s own doc comment, well above, for the full design
// rationale (self-recursive nested functions without risking a dangling
// reference on escape).
inline Val Closure::operator()(std::vector<Val> args, std::vector<std::pair<std::string, Val>> kwargs) const {
    return (*fn)(std::move(args), std::move(kwargs));
}
inline Closure::operator ValFunc() const {
    // Deliberately an EAGER snapshot (`*fn`, a plain copy of whatever
    // `ValFunc` the cell currently holds) rather than a lambda that keeps
    // forwarding through the live `shared_ptr` cell at call time. This
    // conversion only ever runs after this def's own one-time `*fn =
    // [...]` assignment has already executed (every call site - escaping
    // a closure into a `Val` via `Val::func_`, returning/storing/passing
    // it, applying a decorator to it, etc. - is emitted strictly after
    // that assignment statement), so the cell is always already filled in
    // here; capturing a frozen copy of its CURRENT content at this exact
    // moment is what gives correct Python value semantics for every
    // *other* name that might later rebind the same underlying variable -
    // most importantly a `def` nested directly inside a module-level
    // `for`/`while` loop, where plain Python re-executes the `def`
    // statement fresh each iteration, producing a brand-new, independent
    // function object every time even though (at the C++ level) the
    // single corresponding translation-unit-scope global `Closure`
    // variable's cell gets reassigned in place on each iteration. Without
    // this snapshot, every closure already appended to a list/stored
    // earlier in that same loop would wrongly keep "seeing through" to
    // whatever the LAST iteration's reassignment left behind, since
    // they'd all alias the one shared cell instead of each capturing its
    // own iteration's implementation.
    return *fn;
}

// The `...` (Ellipsis) literal - a genuine CPython singleton (`... is
// ...` is always `True`, same object every time, exactly like `None`),
// modeled as a `K::Object` of class name "<ellipsis>" (angle-bracketed,
// like every other internal-sentinel pseudo-class - see
// `pyrt::typeOf`'s own `isInternal` comment - so `type(...)` correctly
// prints `<class 'ellipsis'>`, not `<class '__main__.ellipsis'>`) so every existing
// K::Object-handling switch case - typeName/toStr/toRepr/valEq/hashVal/
// idOf/etc, see each kind's own exhaustive switch - already handles it
// correctly with ZERO new cases needed anywhere) whose single shared
// backing `dict`/`s` pointer is cached in a static local here, so every
// call returns a `Val` that compares identical (by the existing
// K::Object identity-equality/idOf rules) to every other one - unlike
// `Val::object_("<ellipsis>")` called fresh each time, which would
// (incorrectly) allocate a new, distinct identity per call. `toStr`/
// `toRepr` special-case this one class name directly (see their own
// comments) to print CPython's actual `Ellipsis` text instead of the
// generic `<ellipsis object>` fallback a truly classless object would
// get.
inline Val Val::ellipsis() {
    static Val singleton = object_("<ellipsis>");
    return singleton;
}

// The real `NotImplemented` singleton - same cached-singleton pattern as
// `Val::ellipsis()` just above (see its doc comment for the full
// rationale: a `K::Object` with a reserved, non-user-constructible
// className, backed by a single shared, statically-cached instance so
// `NotImplemented is NotImplemented` and every other identity comparison
// is automatically correct via the existing K::Object identity rules -
// no new Val kind/switch-case plumbing needed anywhere). `truthy()`'s own
// `K::Object` branch already returns `true` for any class with no
// `__bool__`/`__len__` (which `<not-implemented>` - not a real registered
// class - trivially satisfies), exactly matching real CPython's own
// current `bool(NotImplemented) == True` behavior (Python 3.9+ also
// emits a `DeprecationWarning` when that conversion happens - NOT
// replicated here, a disclosed narrowing, since this engine has no
// `warnings` module/mechanism to begin with - see DOCUMENTATION.md).
inline Val Val::notImplemented() {
    static Val singleton = object_("<not-implemented>");
    return singleton;
}

inline Val Val::exceptionWithCause_(std::string type, std::string msg, Val cause) {
    Val v = exception_(std::move(type), std::move(msg));
    v.dict = std::make_shared<ValDict>();
    v.dict->set(Val::str("__cause__"), std::move(cause));
    return v;
}

// Builds a `PyException` for a freshly-raised exception (`raise
// SomeExc(a0, a1, ...)`), capturing the REAL argument `Val`s (not a
// pre-flattened string) so `.args`/`str(e)`/`repr(e)` reproduce CPython's
// exact multi-argument semantics (see `excStrFromArgs`'s doc comment).
// The one place `emitRaise`-generated code constructs a brand new
// user-raised exception from here on.
inline PyException makeRaisedExc(std::string type, std::vector<Val> args,
                                 std::shared_ptr<PyException> cause,
                                 bool causeSpecified = false) {
    PyException e;
    e.message = excStrFromArgs(type, args);
    e.full = e.message.empty() ? type : (type + ": " + e.message);
    e.type = std::move(type);
    e.args = std::make_shared<std::vector<Val>>(std::move(args));
    e.cause = std::move(cause);
    e.causeSpecified = causeSpecified;
    e.suppressContext = causeSpecified;

    // Keep a Python-level exception Val as the canonical instance payload
    // even before it is thrown. This gives custom exception subclasses a
    // real per-instance dict (for __init__ attributes) and lets the same
    // value/identity survive a later raise/catch cycle.
    Val value = Val::exception_(e.type, e.message);
    value.dict = std::make_shared<ValDict>();
    value.dict->set(Val::str("args"), Val::tuple_(*e.args));
    e.value = std::make_shared<Val>(std::move(value));
    return e;
}

inline Val excToVal(PyException const& e);

// Throws a fully-built `PyException` (from `makeRaisedExc`/
// `valToRaisedExc`) as an ACTUAL raise, auto-populating implicit
// `__context__` chaining first (see `attachImplicitContext`'s doc
// comment) - deliberately NOT folded into `makeRaisedExc` itself, since
// that function is also used to build a `PyException` purely as inert
// DATA that's never actually thrown (`valToExcCause`'s `__cause__`-chain
// reconstruction, `constructExcVal`'s `e = ValueError("x")` construct-
// without-raising case) - attaching "whatever happens to be currently
// handled right now" to one of those would be wrong, since nothing is
// actually being raised at that point.
[[noreturn]] inline void throwExc(PyException e) {
    attachImplicitContext(e);
    // Keep the shared Python-level Val (when this is a constructed/custom
    // exception) in sync before crossing the C++ boundary. User-visible
    // mutations made to a caught exception's dict remain authoritative in
    // excToVal; new cause/context values attached at this throw site are
    // written through the shared dict here.
    if (e.value && e.value->k == K::Exception) {
        if (!e.value->dict) e.value->dict = std::make_shared<ValDict>();
        if (e.causeSpecified) {
            e.value->dict->set(Val::str("__cause__"), e.cause ? excToVal(*e.cause) : Val::none());
            e.value->dict->set(Val::str("__suppress_context__"), Val::boolean(true));
        } else if (e.cause) {
            e.value->dict->set(Val::str("__cause__"), excToVal(*e.cause));
        }
        if (e.context) e.value->dict->set(Val::str("__context__"), excToVal(*e.context));
        if (e.suppressContext) e.value->dict->set(Val::str("__suppress_context__"), Val::boolean(true));
    }
    throw e;
}

// `KeyError`'s own internal raise helper, for every runtime call site
// that raises `KeyError` with a real missing-key `Val` (dict/EnumClass
// `[key]`, `dict.pop`/`del dict[key]`, `set.remove`) - as opposed to the
// plain `pyError("SomeError: literal message")` convenience path, which
// is only correct for exceptions whose single argument really is just a
// plain message string (e.g. `set.pop()` on an empty set). Threading the
// real key `Val` through here (rather than a pre-rendered
// `toRepr(key)` message string, which is how this used to work) is what
// lets `except KeyError as e: e.args[0]` recover the actual original
// key value/type, and keeps `repr()`/`str()` from re-`repr()`-ing an
// already-rendered string (which used to double-quote, e.g.
// `KeyError('x')` corrupting into `KeyError("'x'")`).
[[noreturn]] inline void pyErrorKeyError(Val const& key) {
    throwExc(makeRaisedExc("KeyError", {key}, nullptr));
}

// The reverse of `excToVal` - reconstructs a (possibly multi-level, if `v`
// itself has a `__cause__`/`__context__`) `PyException` chain from a Val,
// recursively carrying BOTH fields forward at every level - used for
// `raise X from Y` codegen (`Y` evaluates to `v` here, so the new
// exception's `.cause` becomes a full, walkable reconstruction of `v`
// itself, `__cause__`/`__context__` and all), and reused by
// `valToRaisedExc` below to preserve a re-raised value's own pre-existing
// `__cause__` when `raise e` (no explicit `from`) doesn't override it.
// Returns nullptr for anything other than a real caught/constructed
// exception Val (`raise X from None` - explicit suppression, see
// `PyException::cause`'s doc comment - or any other non-exception value,
// which `emitRaise` itself separately rejects as a TypeError before this
// is even called).
inline std::shared_ptr<PyException> valToExcCause(Val const& v) {
    if (v.k != K::Exception) return nullptr;
    auto p = std::make_shared<PyException>(makeRaisedExc(v.excType(), excArgsOf(v), nullptr));
    p->value = std::make_shared<Val>(v); // preserve attrs and the logical instance identity
    if (v.dict) {
        if (auto f = v.dict->find(Val::str("__cause__"))) p->cause = valToExcCause((*v.dict)[*f].second);
        if (auto f2 = v.dict->find(Val::str("__context__"))) p->context = valToExcCause((*v.dict)[*f2].second);
        if (auto f3 = v.dict->find(Val::str("__suppress_context__"))) p->suppressContext = (*v.dict)[*f3].second.truthy();
    }
    return p;
}

// Reconstructs a full `PyException` (REAL args included) from a
// previously-caught/constructed exception Val, for the `raise e` (bare
// re-raise-a-bound-exception-value) codegen path - see `emitRaise`'s
// "re-raising a previously-bound exception value" comment. `cause` is
// this re-raise's own cause - either an explicit `from Y` clause, or (see
// `emitRaise`'s call site) `v`'s own pre-existing `__cause__` reconstructed
// via `valToExcCause` when there's no explicit `from` at all, matching
// CPython's real "it's the same object, so of course its `__cause__` is
// unchanged unless you explicitly give it a new one" behavior.
// `__context__` is handled separately, unconditionally, right here: a
// re-raised exception value ALWAYS keeps its own pre-existing
// `__context__` (there's no `from`-equivalent syntax that could override
// it), so this always reconstructs it from `v`'s own `dict`, independent
// of whatever `cause` the caller passed in.
// Given a Val `v` representing a previously-caught/constructed exception,
// reconstructs `v`'s OWN pre-existing `__cause__` chain as a standalone
// `PyException` (or nullptr if `v` never had one) - used by `emitRaise`'s
// bare `raise e` (re-raise-by-name, no explicit `from`) codegen path to
// default the re-thrown exception's new `.cause` to whatever `e` already
// had, rather than dropping it. Deliberately distinct from
// `valToExcCause(v)` itself, which treats `v` as the "from Y" VALUE and
// builds a cause representing `v` itself - calling that directly on `v`
// here would wrongly wrap `v` AS its own new cause (and recurse one level
// too deep) instead of reaching through to what `v.__cause__` already was.
inline std::shared_ptr<PyException> valOwnCause(Val const& v) {
    if (v.k != K::Exception || !v.dict) return nullptr;
    auto f = v.dict->find(Val::str("__cause__"));
    if (!f) return nullptr;
    return valToExcCause((*v.dict)[*f].second);
}

inline PyException valToRaisedExc(Val const& v, std::shared_ptr<PyException> cause,
                                  bool causeSpecified = false) {
    // For direct runtime callers as well as generated `raise e`, preserve
    // the re-raised value's own cause unless a `from` clause explicitly
    // replaced it (including `from None`).
    if (!causeSpecified && !cause) cause = valOwnCause(v);
    PyException e = makeRaisedExc(v.excType(), excArgsOf(v), std::move(cause), causeSpecified);
    e.value = std::make_shared<Val>(v); // keep custom attrs and identity
    if (v.dict) {
        if (auto f = v.dict->find(Val::str("__context__"))) e.context = valToExcCause((*v.dict)[*f].second);
        if (!causeSpecified) {
            if (auto f2 = v.dict->find(Val::str("__suppress_context__"))) e.suppressContext = (*v.dict)[*f2].second.truthy();
        }
    }
    return e;
}

// Converts a caught `PyException` (as bound by `except Type as name:`) into
// a `K::Exception` Val, carrying its REAL argument list into `dict["args"]`
// (so `.args`/`str()`/`repr()` on the bound variable reproduce the exact
// original values and types - see `excArgsOf`) and recursively converting
// both its `.cause` AND `.context` chains too (so
// `e.__cause__.__cause__...`/`e.__context__` are fully walkable from
// Python-level code) - see `PyException::cause`/`PyException::context`'s
// and `Val::exceptionWithCause_`'s doc comments. This is the ONE place
// `.context` (populated by `attachImplicitContext`/the explicit
// preservation in `valToRaisedExc` - see their own doc comments) actually
// becomes visible to Python-level code at all: every reader
// (`getAttr`'s `__context__` case, `valToExcCause`'s/`valToRaisedExc`'s
// own chain-reconstruction) looks it up from a Val's `dict`, never from a
// live `PyException` directly.
inline Val excToVal(PyException const& e) {
    // Prefer the originating Python-level instance when available so the
    // caught value retains custom exception attributes, custom methods,
    // and object identity across the C++ throw/catch boundary. Internal
    // runtime errors still synthesize a plain BaseException-style value.
    Val v = e.value && e.value->k == K::Exception
        ? *e.value
        : Val::exception_(e.type, e.message);
    if (!v.dict) v.dict = std::make_shared<ValDict>();
    if (!v.dict->find(Val::str("args"))) {
        std::vector<Val> args = e.args ? *e.args : (e.message.empty() ? std::vector<Val>{} : std::vector<Val>{Val::str(e.message)});
        v.dict->set(Val::str("args"), Val::tuple_(std::move(args)));
    }
    if (excIsA(e.type, "StopIteration") && !v.dict->find(Val::str("value"))) {
        std::vector<Val> stopArgs = excArgsOf(v);
        v.dict->set(Val::str("value"), stopArgs.empty() ? Val::none() : stopArgs.front());
    }
    if (e.causeSpecified) v.dict->set(Val::str("__cause__"), e.cause ? excToVal(*e.cause) : Val::none());
    else if (e.cause && !v.dict->find(Val::str("__cause__"))) v.dict->set(Val::str("__cause__"), excToVal(*e.cause));
    if (e.context && !v.dict->find(Val::str("__context__"))) v.dict->set(Val::str("__context__"), excToVal(*e.context));
    if (e.causeSpecified) v.dict->set(Val::str("__suppress_context__"), Val::boolean(true));
    else if (e.suppressContext && !v.dict->find(Val::str("__suppress_context__"))) v.dict->set(Val::str("__suppress_context__"), Val::boolean(true));
    return v;
}

// Computes the concise uncaught-exception line only at the point the
// exception actually escapes to generated main(). Calling a user-defined
// __str__ while constructing/raising an exception would be observably too
// early (caught exceptions need not be stringified at all).
inline std::string uncaughtExceptionFull(PyException const& e) {
    if (e.value && e.value->k == K::Exception) {
        auto it = classRegistry().find(e.type);
        if (it != classRegistry().end() && it->second.isExceptionClass) {
            try {
                std::string message = toStr(*e.value);
                return message.empty() ? e.type : (e.type + ": " + message);
            } catch (PyException const& formattingError) {
                return formattingError.full;
            }
        }
    }
    return e.full;
}

// Builds an exception VALUE (e.g. `e = ValueError("x")`, or
// `[ValueError("a"), TypeError("b")]` - any ordinary expression context,
// as opposed to `raise ValueError("x")` which actually throws) with the
// exact same real-argument-list/`.args`/`str()`/`repr()` semantics as a
// thrown-and-caught exception - just reusing `makeRaisedExc` +
// `excToVal` to build the one true representation without ever actually
// throwing/catching a C++ exception for it. This is what lets exception
// types be constructed, stored in variables/collections, and later
// `raise`d (`e = ValueError("x"); ...; raise e`) exactly like real
// Python, instead of only being constructible directly in `raise`
// position.
inline Val constructExcVal(std::string type, std::vector<Val> args,
                           std::vector<std::pair<std::string, Val>> kwargs = {}) {
    bool isCustomException = false;
    if (auto it = classRegistry().find(type); it != classRegistry().end()) {
        isCustomException = it->second.isExceptionClass;
    }
    if (!isCustomException && !kwargs.empty()) {
        pyError(std::format("TypeError: {}() takes no keyword arguments", type));
    }

    Val instance = excToVal(makeRaisedExc(type, std::move(args), nullptr));
    if (isCustomException) {
        if (ValFunc const* init = findMethod(type, "__init__")) {
            std::vector<Val> initArgs;
            initArgs.reserve(args.size() + 1);
            initArgs.push_back(instance);
            // `args` was moved into makeRaisedExc above, so recover the
            // canonical pre-__init__ BaseException args from the instance.
            // This is also the right initial argument list if custom
            // __init__ calls `super().__init__()` to replace it.
            for (auto const& arg : excArgsOf(instance)) initArgs.push_back(arg);
            Val result = (*init)(std::move(initArgs), std::move(kwargs));
            if (result.k != K::None) {
                pyError(std::format("TypeError: __init__() should return None, not '{}'", result.typeName()));
            }
        } else if (!kwargs.empty()) {
            pyError(std::format("TypeError: {}() takes no keyword arguments", type));
        }
    }
    return instance;
}

inline bool Val::truthy() const {
    switch (k) {
        case K::None: return false;
        case K::Bool: return b;
        case K::Int: return i != 0;
        case K::BigInt: return big && !big->isZero();
        case K::Float: return f != 0.0;
        case K::Complex: return f != 0.0 || imag != 0.0;
        case K::Str: case K::Bytes: case K::ByteArray: return s && !s->empty();
        case K::List: case K::Tuple: return list && !list->empty();
        case K::Set: case K::FrozenSet: case K::Dict: return dict && !dict->empty();
        case K::Func: return true;
        case K::Exception: case K::Type: case K::Iterator: case K::Coroutine: case K::Slice: return true;
        // Matches real Python's truthiness resolution order for a class
        // instance: try `__bool__` first, then `__len__` (empty => falsy),
        // then default to always-truthy if neither is defined.
        case K::Object: {
            if (ValFunc const* m = findMethod(className(), "__bool__")) {
                std::vector<Val> args{*this};
                return (*m)(std::move(args), {}).truthy();
            }
            if (ValFunc const* m = findMethod(className(), "__len__")) {
                std::vector<Val> args{*this};
                BigInt length = indexBigInt((*m)(std::move(args), {}));
                if (length.neg) pyError("ValueError: __len__() should return >= 0");
                std::int64_t narrowed = 0;
                if (!length.toI64(narrowed)) pyError("OverflowError: cannot fit 'int' into an index-sized integer");
                return narrowed != 0;
            }
            return true;
        }
    }
    return false;
}

inline int cmpOrdered(Val const& a, Val const& b, char const* opSymbol = "<") {
    // Exact-integer ordering, for exactly the same reason valEq's
    // isIntegral fast path exists above: comparing via `asDouble()` loses
    // precision for a BigInt (and, in principle, for any int64 beyond a
    // double's 53-bit mantissa), which could wrongly order two distinct
    // large integers as equal or even swap their relative order.
    auto isIntegral = [](Val const& v) { return v.k == K::Int || v.k == K::Bool || v.k == K::BigInt; };
    if (isIntegral(a) && isIntegral(b)) return BigInt::compare(a.asBigInt(), b.asBigInt());
    if (isIntegral(a) && b.k == K::Float) return compareIntToDouble(a.asBigInt(), b.f);
    if (a.k == K::Float && isIntegral(b)) {
        int c = compareIntToDouble(b.asBigInt(), a.f);
        return c == 2 ? 2 : -c;
    }
    if (a.isNumeric() && b.isNumeric()) {
        double x = a.asDouble(), y = b.asDouble();
        if (std::isnan(x) || std::isnan(y)) return 2; // unordered sentinel
        return x < y ? -1 : (x > y ? 1 : 0);
    }
    if (a.k == K::Str && b.k == K::Str) return a.s->compare(*b.s) < 0 ? -1 : (*a.s == *b.s ? 0 : 1);
    // bytes/bytearray compare lexicographically by byte value, and - like
    // equality (see valEq) - freely cross-kind (bytes vs bytearray), unlike
    // str which never compares against a different kind at all.
    if ((a.k == K::Bytes || a.k == K::ByteArray) && (b.k == K::Bytes || b.k == K::ByteArray))
        return a.s->compare(*b.s) < 0 ? -1 : (*a.s == *b.s ? 0 : 1);
    // Not using the shared `PYRT_ENUM_PRIM_FALLBACK` macro here (unlike
    // every other binary-op function) specifically so the real operator
    // symbol can still be threaded through to the recursive call - the
    // macro's fixed 2-argument call shape would otherwise silently reset
    // back to the "<" default for this one enum-unwrapping path only.
    {
        Val const ua = unwrapEnumPrimitive(a), ub = unwrapEnumPrimitive(b);
        if (ua.k != a.k || ub.k != b.k) return cmpOrdered(ua, ub, opSymbol);
    }
    if ((a.k == K::List || a.k == K::Tuple) && a.k == b.k) {
        auto const& la = *a.list; auto const& lb = *b.list;
        std::size_t n = std::min(la.size(), lb.size());
        // Propagates the real outer operator symbol down into element
        // comparisons too, matching real CPython exactly (verified:
        // `[A()] <= [A()]` against an `A` with no comparison dunders
        // raises `'<=' not supported between instances of 'A' and 'A'`,
        // not a hardcoded `'<'`, even though list/tuple ordering is
        // itself always implemented via a flat `<` lexicographic scan
        // internally).
        for (std::size_t idx = 0; idx < n; ++idx) { int c = cmpOrdered(la[idx], lb[idx], opSymbol); if (c != 0) return c; }
        return la.size() < lb.size() ? -1 : (la.size() > lb.size() ? 1 : 0);
    }
    pyError(std::format("TypeError: '{}' not supported between instances of '{}' and '{}'", opSymbol, a.typeName(), b.typeName()));
}

// Rich-comparison dunder dispatch (`<`, `<=`, `>`, `>=` on a class
// instance) - each operator consults its own matching dunder first
// (`__lt__`/`__le__`/`__gt__`/`__ge__`, exactly like real Python; these
// are intentionally NOT synthesized from one another - a class that only
// defines `__lt__` still can't be compared with `<=` unless it also
// defines `__le__`, matching CPython's own behavior without
// `functools.total_ordering`), then tries the *reflected* operator on the
// other operand if the left side doesn't define its own method OR its
// method exists but explicitly returns `NotImplemented` (checked via the
// shared `dunderResultUsable` helper just below - real two-way dispatch,
// matching CPython's actual protocol: `NotImplemented` is a request to
// try the other side, not a value a caller ever sees). Falls back to
// `cmpOrdered` (numbers/strings/lists/tuples, and ultimately a
// CPython-exact `TypeError` naming the real operator symbol) when neither
// side is a class instance, or both opted out via `NotImplemented`.
inline bool opLt(Val const& a, Val const& b) {
    if (a.k == K::Object) { if (ValFunc const* m = findMethod(a.className(), "__lt__")) { std::vector<Val> args{a, b}; Val r = (*m)(std::move(args), {}); if (!isNotImplementedVal(r)) return r.truthy(); } }
    if (b.k == K::Object) { if (ValFunc const* m = findMethod(b.className(), "__gt__")) { std::vector<Val> args{b, a}; Val r = (*m)(std::move(args), {}); if (!isNotImplementedVal(r)) return r.truthy(); } }
    if (std::optional<bool> viewResult = dictViewSetComparison('<', a, b); viewResult.has_value()) return *viewResult;
    int c = cmpOrdered(a, b, "<");
    return c != 2 && c < 0;
}
inline bool opLe(Val const& a, Val const& b) {
    if (a.k == K::Object) { if (ValFunc const* m = findMethod(a.className(), "__le__")) { std::vector<Val> args{a, b}; Val r = (*m)(std::move(args), {}); if (!isNotImplementedVal(r)) return r.truthy(); } }
    if (b.k == K::Object) { if (ValFunc const* m = findMethod(b.className(), "__ge__")) { std::vector<Val> args{b, a}; Val r = (*m)(std::move(args), {}); if (!isNotImplementedVal(r)) return r.truthy(); } }
    if (std::optional<bool> viewResult = dictViewSetComparison('l', a, b); viewResult.has_value()) return *viewResult;
    int c = cmpOrdered(a, b, "<=");
    return c != 2 && c <= 0;
}
inline bool opGt(Val const& a, Val const& b) {
    if (a.k == K::Object) { if (ValFunc const* m = findMethod(a.className(), "__gt__")) { std::vector<Val> args{a, b}; Val r = (*m)(std::move(args), {}); if (!isNotImplementedVal(r)) return r.truthy(); } }
    if (b.k == K::Object) { if (ValFunc const* m = findMethod(b.className(), "__lt__")) { std::vector<Val> args{b, a}; Val r = (*m)(std::move(args), {}); if (!isNotImplementedVal(r)) return r.truthy(); } }
    if (std::optional<bool> viewResult = dictViewSetComparison('>', a, b); viewResult.has_value()) return *viewResult;
    int c = cmpOrdered(a, b, ">");
    return c != 2 && c > 0;
}
inline bool opGe(Val const& a, Val const& b) {
    if (a.k == K::Object) { if (ValFunc const* m = findMethod(a.className(), "__ge__")) { std::vector<Val> args{a, b}; Val r = (*m)(std::move(args), {}); if (!isNotImplementedVal(r)) return r.truthy(); } }
    if (b.k == K::Object) { if (ValFunc const* m = findMethod(b.className(), "__le__")) { std::vector<Val> args{b, a}; Val r = (*m)(std::move(args), {}); if (!isNotImplementedVal(r)) return r.truthy(); } }
    if (std::optional<bool> viewResult = dictViewSetComparison('g', a, b); viewResult.has_value()) return *viewResult;
    int c = cmpOrdered(a, b, ">=");
    return c != 2 && c >= 0;
}

inline bool isIdentical(Val const& a, Val const& b) {
    if (a.k != b.k) return false;
    switch (a.k) {
        case K::None: return true;
        case K::Bool: return a.b == b.b;
        case K::Int: return a.i == b.i;
        // `is` on two boxed BigInt Vals is identity on the underlying
        // allocation, exactly like Str/List/Dict/etc. below - matching
        // real Python/CPython where `is` on two separately-computed
        // equal-valued big ints is generally False (no small-int cache
        // covers them), while this engine's own `bigint_()` demotion (see
        // its comment) means two int64-range-fitting equal values are
        // already plain K::Int Vals compared by value here instead,
        // matching CPython's small-int cache behavior for that range too.
        case K::BigInt: return a.big.get() == b.big.get();
        case K::Float: return a.f == b.f;
        case K::Complex: return a.f == b.f && a.imag == b.imag;
        case K::Str: case K::Bytes: case K::ByteArray: return a.s.get() == b.s.get();
        case K::List: case K::Tuple: return a.list.get() == b.list.get();
        case K::Set: case K::FrozenSet: case K::Dict: return a.dict.get() == b.dict.get();
        case K::Func: return a.func.get() == b.func.get();
        case K::Exception: return a.s.get() == b.s.get();
        case K::Type: return a.s && b.s && *a.s == *b.s;
        case K::Object: return a.dict.get() == b.dict.get();
        case K::Iterator: return a.iterFn.get() == b.iterFn.get();
        case K::Coroutine: return a.awaitable.get() == b.awaitable.get();
        case K::Slice: return a.list.get() == b.list.get();
    }
    return false;
}

// Arithmetic-dunder dispatch helper, shared by every opX below: if `a` is
// a class instance defining `name` (e.g. `__add__`), call it with (a, b)
// and return true/outResult=the result - exactly like real Python trying
// the left operand's own method first. Callers additionally try the
// *reflected* method (`__radd__` etc.) on `b` if `a` doesn't define one
// (or isn't an instance at all) - and now ALSO when `a`'s own method
// exists but explicitly returns `NotImplemented` (checked by identity
// against `Val::notImplemented()` - a class returning "I can't handle
// this combination, try the other side" is itself what returning
// `NotImplemented` means), by simply reporting "not found" in that case
// too: returning `false` here makes the caller's very next line - every
// opX below unconditionally tries `tryDunderBinOp(b, a, "__rX__", r)`
// right after - transparently fire exactly as if `a` had never defined
// `name` at all, which is precisely CPython's real two-way dispatch
// resolution order (try left, if it opts out try right, if *that* also
// opts out or is absent fall through to this engine's existing
// numeric/string/container fallbacks, and ultimately `typeErr` - the
// exact same place a totally-absent method already fell through to
// before this fix, so this is a strict completeness improvement with no
// new failure mode). This closes the `NotImplemented` narrowing
// previously disclosed in DOCUMENTATION.md section 11.
inline bool tryDunderBinOp(Val const& a, Val const& b, char const* name, Val& outResult) {
    if (a.k == K::Object) {
        if (ValFunc const* m = findMethod(a.className(), name)) {
            std::vector<Val> args{a, b};
            outResult = (*m)(std::move(args), {});
            if (outResult.k == K::Object && outResult.className() == "<not-implemented>") return false;
            return true;
        }
    }
    return false;
}
// ---- complex arithmetic -----------------------------------------------
// Every formula below is transcribed directly from CPython's own
// Objects/complexobject.c (`_Py_c_prod`/`_Py_c_quot`/`_Py_c_powi`/
// `_Py_c_powu`/`_Py_c_pow`) rather than using `std::pow`/`std::complex` -
// deliberately, so results are bit-for-bit identical to real CPython on
// the same platform/libm (both ultimately call the same `hypot`/`atan2`/
// `exp`/`log`/`cos`/`sin` from the C standard library), which a
// differently-structured (if mathematically equivalent) computation
// could easily disagree with in the last bit or two - unacceptable for
// this project's byte-for-byte differential-testing requirement.
inline bool isComplexArith(Val const& a, Val const& b) {
    bool aOk = a.k == K::Complex || a.isNumeric();
    bool bOk = b.k == K::Complex || b.isNumeric();
    return (a.k == K::Complex || b.k == K::Complex) && aOk && bOk;
}
inline double complexRe(Val const& v) { return v.k == K::Complex ? v.f : v.asDouble(); }
inline double complexIm(Val const& v) { return v.k == K::Complex ? v.imag : 0.0; }
inline void complexProd(double ar, double ai, double br, double bi, double& outRe, double& outIm) {
    outRe = ar * br - ai * bi;
    outIm = ar * bi + ai * br;
}
// Smith's algorithm (avoids needless overflow vs. the textbook formula) -
// exactly `_Py_c_quot`.
inline void complexQuot(double ar, double ai, double br, double bi, double& outRe, double& outIm) {
    double absBReal = br < 0 ? -br : br;
    double absBImag = bi < 0 ? -bi : bi;
    if (absBReal >= absBImag) {
        if (absBReal == 0.0) pyRaise("ZeroDivisionError", "division by zero");
        double ratio = bi / br;
        double denom = br + bi * ratio;
        outRe = (ar + ai * ratio) / denom;
        outIm = (ai - ar * ratio) / denom;
    } else if (absBImag >= absBReal) {
        double ratio = br / bi;
        double denom = br * ratio + bi;
        outRe = (ar * ratio + ai) / denom;
        outIm = (ai * ratio - ar) / denom;
    } else {
        outRe = outIm = std::numeric_limits<double>::quiet_NaN();
    }
}
// Fast exponentiation by repeated squaring - exactly `_Py_c_powu`/`_Py_c_powi`
// (used for a real integral exponent in CPython's small-exponent fast-path,
// regardless of whether the source value was an int, float, or complex with
// zero imaginary part).
inline void complexPowU(double xr, double xi, std::uint64_t n, double& outRe, double& outIm) {
    double rr = 1.0, ri = 0.0, pr = xr, pi = xi;
    while (n != 0) {
        if (n & 1u) { double nr, ni; complexProd(rr, ri, pr, pi, nr, ni); rr = nr; ri = ni; }
        n >>= 1;
        if (n != 0) { double nr, ni; complexProd(pr, pi, pr, pi, nr, ni); pr = nr; pi = ni; }
    }
    outRe = rr; outIm = ri;
}
inline void complexPowI(double xr, double xi, std::int64_t n, double& outRe, double& outIm) {
    if (n > 0) { complexPowU(xr, xi, static_cast<std::uint64_t>(n), outRe, outIm); return; }
    // Avoid signed overflow for INT64_MIN while taking the magnitude.
    std::uint64_t magnitude = static_cast<std::uint64_t>(-(n + 1)) + 1u;
    double ur, ui; complexPowU(xr, xi, magnitude, ur, ui);
    // A negative-integer power of exactly zero divides 1 by zero - but
    // CPython's `**` reports this with its complex-power message
    // ("zero to a negative or complex power"), never `/`'s own "division
    // by zero" (which `complexQuot` would raise) - even though
    // internally this negative-int-exponent path IS implemented via a
    // division by `complexQuot` in real CPython too (see `c_powi`'s own
    // `_Py_c_quot(c_1, c_powu(x,-n))` call) - so this checks for the
    // zero divisor explicitly first, rather than letting `complexQuot`'s
    // own (differently-worded) exception propagate.
    if (ur == 0.0 && ui == 0.0) pyRaise("ZeroDivisionError", "zero to a negative or complex power");
    complexQuot(1.0, 0.0, ur, ui, outRe, outIm);
}
// General (non-integer-exponent) `complex ** complex` - exactly `_Py_c_pow`.
inline void complexPowGeneral(double ar, double ai, double br, double bi, double& outRe, double& outIm) {
    if (br == 0.0 && bi == 0.0) { outRe = 1.0; outIm = 0.0; return; }
    if (ar == 0.0 && ai == 0.0) {
        if (bi != 0.0 || br < 0.0) pyRaise("ZeroDivisionError", "zero to a negative or complex power");
        outRe = 0.0; outIm = 0.0;
        return;
    }
    double vabs = std::hypot(ar, ai);
    double len = std::pow(vabs, br);
    double at = std::atan2(ai, ar);
    double phase = at * br;
    if (bi != 0.0) {
        len *= std::exp(-at * bi); // NOT `len /= exp(at*bi)` - mathematically equal, but a different FP rounding; must match CPython's exact operation
        phase += bi * std::log(vabs);
    }
    outRe = len * std::cos(phase);
    outIm = len * std::sin(phase);
    // CPython's _Py_ADJUST_ERANGE2 maps an infinite component from the
    // complex-power calculation to "complex exponentiation". Without this
    // check, a large but finite BigInt exponent could silently produce
    // infinities instead of the required OverflowError.
    if (std::isinf(outRe) || std::isinf(outIm))
        pyRaise("OverflowError", "complex exponentiation");
}

// Exact integer +, -, * with automatic, transparent promotion to
// `pyrt::BigInt` on overflow - the one true chokepoint every dynamically-
// typed (boxed `Val`) integer arithmetic path funnels through (opAdd/
// opSub/opMul below), for any mix of Int/Bool/BigInt operands (never
// Float, which takes the ordinary IEEE-double path elsewhere - Python
// floats don't need or get arbitrary precision). The overwhelmingly
// common case - both operands already fit `int64_t` AND the exact result
// does too - costs one hardware overflow-checked instruction; the Val-based
// integer fast helpers call through this same checked chokepoint. Only an
// operation whose TRUE result doesn't fit 64 bits pays BigInt's cost, and then
// only for that one operation (the result, per `Val::bigint_`, demotes
// straight back to plain K::Int the moment a later operation brings its
// magnitude back in range).
inline Val addIntOrBig(Val const& a, Val const& b) {
    if (a.k != K::BigInt && b.k != K::BigInt) {
        std::int64_t r;
        if (!addOverflowI64(a.asInt(), b.asInt(), r)) return Val::integer(r);
    }
    return Val::bigint_(BigInt::add(a.asBigInt(), b.asBigInt()));
}
inline Val subIntOrBig(Val const& a, Val const& b) {
    if (a.k != K::BigInt && b.k != K::BigInt) {
        std::int64_t r;
        if (!subOverflowI64(a.asInt(), b.asInt(), r)) return Val::integer(r);
    }
    return Val::bigint_(BigInt::sub(a.asBigInt(), b.asBigInt()));
}
inline Val mulIntOrBig(Val const& a, Val const& b) {
    if (a.k != K::BigInt && b.k != K::BigInt) {
        std::int64_t r;
        if (!mulOverflowI64(a.asInt(), b.asInt(), r)) return Val::integer(r);
    }
    return Val::bigint_(BigInt::mul(a.asBigInt(), b.asBigInt()));
}
inline std::size_t repetitionCount(Val const& count, std::size_t unitSize, std::size_t maxSize) {
    if (count.k != K::Int && count.k != K::Bool && count.k != K::BigInt)
        pyError(std::format("TypeError: can't multiply sequence by non-int of type '{}'", count.typeName()));
    std::int64_t signedCount;
    if (!count.asBigInt().toI64(signedCount))
        pyError("OverflowError: cannot fit 'int' into an index-sized integer");
    if (signedCount <= 0 || unitSize == 0) return 0;
    std::uint64_t n = static_cast<std::uint64_t>(signedCount);
    if (unitSize > maxSize || n > maxSize / unitSize)
        pyError("MemoryError: repeated sequence is too long");
    return static_cast<std::size_t>(n);
}
inline Val opAdd(Val const& a, Val const& b) {
    Val r;
    if (tryDunderBinOp(a, b, "__add__", r)) return r;
    if (tryDunderBinOp(b, a, "__radd__", r)) return r;
    if (isComplexArith(a, b)) return Val::complex_(complexRe(a) + complexRe(b), complexIm(a) + complexIm(b));
    if (a.isNumeric() && b.isNumeric())
        return (a.k == K::Float || b.k == K::Float) ? Val::floating(a.asDouble() + b.asDouble()) : addIntOrBig(a, b);
    if (a.k == K::Str && b.k == K::Str) return Val::str(*a.s + *b.s);
    if (a.k == K::List && b.k == K::List) { ValList out = *a.list; out.insert(out.end(), b.list->begin(), b.list->end()); return Val::list_(std::move(out)); }
    if (a.k == K::Tuple && b.k == K::Tuple) { ValList out = *a.list; out.insert(out.end(), b.list->begin(), b.list->end()); return Val::tuple_(std::move(out)); }
    if (a.k == K::Object && a.className() == "Template") {
        if (b.k != K::Object || b.className() != "Template") {
            pyError("TypeError: can only concatenate string.templatelib.Template (not \"" + b.typeName() +
                    "\") to string.templatelib.Template");
        }
        Val leftStrings = getAttr(a, "strings"), rightStrings = getAttr(b, "strings");
        Val leftInterpolations = getAttr(a, "interpolations"), rightInterpolations = getAttr(b, "interpolations");
        if (leftStrings.k != K::Tuple || rightStrings.k != K::Tuple ||
            leftInterpolations.k != K::Tuple || rightInterpolations.k != K::Tuple ||
            leftStrings.list->empty() || rightStrings.list->empty()) {
            pyError("TypeError: invalid Template value layout");
        }
        ValList strings;
        strings.insert(strings.end(), leftStrings.list->begin(), leftStrings.list->end() - 1);
        Val const& leftTail = leftStrings.list->back();
        Val const& rightHead = rightStrings.list->front();
        if (leftTail.k != K::Str || rightHead.k != K::Str) pyError("TypeError: invalid Template string segment");
        strings.push_back(Val::str(*leftTail.s + *rightHead.s));
        strings.insert(strings.end(), rightStrings.list->begin() + 1, rightStrings.list->end());
        ValList interpolations = *leftInterpolations.list;
        interpolations.insert(interpolations.end(), rightInterpolations.list->begin(), rightInterpolations.list->end());
        return makeTemplate(std::move(strings), std::move(interpolations));
    }
    if (b.k == K::Object && b.className() == "Template" && a.k == K::Str) {
        pyError("TypeError: can only concatenate str (not \"string.templatelib.Template\") to str");
    }
    // `bytes`/`bytearray` concatenation - the LEFT operand's kind wins
    // (`bytearray(b"a") + b"b"` is a `bytearray`; `b"a" + bytearray(b"b")`
    // is a `bytes`), matching real Python's own (slightly surprising)
    // rule exactly.
    if ((a.k == K::Bytes || a.k == K::ByteArray) && (b.k == K::Bytes || b.k == K::ByteArray)) {
        std::string out = *a.s + *b.s;
        return a.k == K::Bytes ? Val::bytes_(std::move(out)) : Val::bytearray_(std::move(out));
    }
    PYRT_ENUM_PRIM_FALLBACK(opAdd, a, b);
    typeErr("+", a, b);
}
inline Val opSub(Val const& a, Val const& b) {
    Val r;
    if (tryDunderBinOp(a, b, "__sub__", r)) return r;
    if (tryDunderBinOp(b, a, "__rsub__", r)) return r;
    if (std::optional<Val> viewResult = dictViewSetOperation('-', a, b); viewResult.has_value()) return *viewResult;
    if (isComplexArith(a, b)) return Val::complex_(complexRe(a) - complexRe(b), complexIm(a) - complexIm(b));
    if (a.isNumeric() && b.isNumeric())
        return (a.k == K::Float || b.k == K::Float) ? Val::floating(a.asDouble() - b.asDouble()) : subIntOrBig(a, b);
    PYRT_ENUM_PRIM_FALLBACK(opSub, a, b);
    typeErr("-", a, b);
}
inline Val opMul(Val const& a, Val const& b) {
    Val r;
    if (tryDunderBinOp(a, b, "__mul__", r)) return r;
    if (tryDunderBinOp(b, a, "__rmul__", r)) return r;
    if (isComplexArith(a, b)) {
        double re, im;
        complexProd(complexRe(a), complexIm(a), complexRe(b), complexIm(b), re, im);
        return Val::complex_(re, im);
    }
    if (a.isNumeric() && b.isNumeric())
        return (a.k == K::Float || b.k == K::Float) ? Val::floating(a.asDouble() * b.asDouble()) : mulIntOrBig(a, b);
    auto repeatString = [](std::string const& s, Val const& count) {
        std::size_t n = repetitionCount(count, s.size(), s.max_size());
        std::string out; out.reserve(s.size() * n);
        for (std::size_t i = 0; i < n; ++i) out += s;
        return out;
    };
    auto repeatList = [](ValList const& list, Val const& count) {
        std::size_t n = repetitionCount(count, list.size(), list.max_size());
        ValList out; out.reserve(list.size() * n);
        for (std::size_t i = 0; i < n; ++i) out.insert(out.end(), list.begin(), list.end());
        return out;
    };
    if (a.k == K::Str && (b.k == K::Int || b.k == K::Bool || b.k == K::BigInt)) return Val::str(repeatString(*a.s, b));
    if ((a.k == K::Int || a.k == K::Bool || a.k == K::BigInt) && b.k == K::Str) return Val::str(repeatString(*b.s, a));
    if (a.k == K::List && (b.k == K::Int || b.k == K::Bool || b.k == K::BigInt)) return Val::list_(repeatList(*a.list, b));
    if ((a.k == K::Int || a.k == K::Bool || a.k == K::BigInt) && b.k == K::List) return Val::list_(repeatList(*b.list, a));
    if (a.k == K::Bytes && (b.k == K::Int || b.k == K::Bool || b.k == K::BigInt)) return Val::bytes_(repeatString(*a.s, b));
    if ((a.k == K::Int || a.k == K::Bool || a.k == K::BigInt) && b.k == K::Bytes) return Val::bytes_(repeatString(*b.s, a));
    if (a.k == K::ByteArray && (b.k == K::Int || b.k == K::Bool || b.k == K::BigInt)) return Val::bytearray_(repeatString(*a.s, b));
    if ((a.k == K::Int || a.k == K::Bool || a.k == K::BigInt) && b.k == K::ByteArray) return Val::bytearray_(repeatString(*b.s, a));
    PYRT_ENUM_PRIM_FALLBACK(opMul, a, b);
    typeErr("*", a, b);
}
inline Val opDiv(Val const& a, Val const& b) {
    Val r;
    if (tryDunderBinOp(a, b, "__truediv__", r)) return r;
    if (tryDunderBinOp(b, a, "__rtruediv__", r)) return r;
    if (isComplexArith(a, b)) {
        double re, im;
        complexQuot(complexRe(a), complexIm(a), complexRe(b), complexIm(b), re, im);
        return Val::complex_(re, im);
    }
    if (a.isNumeric() && b.isNumeric()) return Val::floating(trueDivF(a.asDouble(), b.asDouble()));
    PYRT_ENUM_PRIM_FALLBACK(opDiv, a, b);
    typeErr("/", a, b);
}
inline Val opFloorDiv(Val const& a, Val const& b) {
    Val r;
    if (tryDunderBinOp(a, b, "__floordiv__", r)) return r;
    if (tryDunderBinOp(b, a, "__rfloordiv__", r)) return r;
    if (a.isNumeric() && b.isNumeric()) {
        if (a.k == K::Float || b.k == K::Float) {
            double d = b.asDouble();
            if (d == 0.0) pyError("ZeroDivisionError: float floor division by zero");
            return Val::floating(floorDivF(a.asDouble(), d));
        }
        if (a.k == K::BigInt || b.k == K::BigInt) {
            BigInt q, rem;
            BigInt::floorDivMod(a.asBigInt(), b.asBigInt(), q, rem);
            return Val::bigint_(q);
        }
        std::int64_t av = a.asInt(), bv = b.asInt();
        if (av == INT64_MIN && bv == -1)
            return Val::bigint_(BigInt::negate(BigInt::fromI64(av)));
        return Val::integer(floorDivI(av, bv));
    }
    PYRT_ENUM_PRIM_FALLBACK(opFloorDiv, a, b);
    typeErr("//", a, b);
}
// Matrix-multiplication operator (`@`, PEP 465). This engine has no
// built-in matrix/array type (no numpy), so `@` is ENTIRELY a dunder-
// dispatch-only operator here - it only ever works between two class
// instances where at least one defines `__matmul__`/`__rmatmul__`;
// applying it to any built-in type (int, list, ...) always raises
// TypeError, exactly like real Python does for those types too.
inline Val opMatMul(Val const& a, Val const& b) {
    Val r;
    if (tryDunderBinOp(a, b, "__matmul__", r)) return r;
    if (tryDunderBinOp(b, a, "__rmatmul__", r)) return r;
    typeErr("@", a, b);
}
// Old-style `%` string formatting (`"%s and %d" % (a, b)`, or a single
// bare value on the right when the format string only needs one
// substitution - `"%d" % 5`). Supports the common conversion types (s, r,
// d/i, f/F, x/X, o, c), flags (-, +, 0, space, #), width, and precision,
// by building an equivalent C `snprintf` format spec for the numeric
// conversions (so width/precision/flag behavior matches C's - and so
// CPython's - printf-family semantics closely for realistic inputs).
// `%(name)s`-style mapping-based formatting (a dict on the right) is not
// supported - a disclosed, deliberate narrowing (see DOCUMENTATION.md).
// Joins parameter names for CPython's exact argument-binding error
// messages. `withAnd=true` matches the "missing required argument(s)"
// wording (`'a'` / `'a' and 'b'` / `'a', 'b', and 'c'`, Oxford comma from
// 3 items up); `withAnd=false` matches the plain comma-joined wording used
// by the "positional-only arguments passed as keyword arguments" message
// (`'a, b'` - note: no individual quotes per name, one pair around the
// whole joined list, unlike the `withAnd` form).
inline std::string joinParamNames(std::vector<std::string> const& names, bool withAnd) {
    if (names.empty()) return "";
    if (!withAnd) { std::string out; for (std::size_t i = 0; i < names.size(); ++i) { if (i) out += ", "; out += names[i]; } return out; }
    if (names.size() == 1) return "'" + names[0] + "'";
    if (names.size() == 2) return "'" + names[0] + "' and '" + names[1] + "'";
    std::string out;
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i) out += (i + 1 == names.size() ? ", and " : ", ");
        out += "'" + names[i] + "'";
    }
    return out;
}

// Formats a single already-computed sign+digit-string body (e.g. the
// decimal/hex/octal text of a BigInt that's far too large for any C
// printf "%lld"-family conversion to ever handle) according to the
// flags/width portion of a %-format spec (the `spec` here is everything
// between the leading '%' and the conversion letter, e.g. "%-08" or
// "%+"). Needed because printf itself has no concept of an arbitrary-
// precision integer, so percentFormat's '%d'/'%x'/'%X'/'%o' cases must
// bypass snprintf entirely for a K::BigInt operand and do the sign/
// zero-pad/width/left-justify logic by hand instead - mirroring exactly
// what CPython's own % formatting does for an oversized int.
inline std::string percentFormatBigBody(std::string digits, bool neg, std::string const& spec,
                                        std::string prefix = {}) {
    bool leftAlign = false, zeroPad = false, hasPrecision = false;
    char forceSign = 0; // '+' or ' ', else 0
    for (std::size_t i = 1; i < spec.size(); ++i) { // spec[0] is always '%'
        char c = spec[i];
        if (c == '-') leftAlign = true;
        else if (c == '0') zeroPad = true;
        else if (c == '+' || c == ' ') { if (!forceSign) forceSign = c; }
        else if (c == '.') { hasPrecision = true; break; }
    }
    std::string widthDigits;
    for (std::size_t i = 1; i < spec.size(); ++i) {
        char c = spec[i];
        if (c == '-' || c == '+' || c == ' ' || c == '0' || c == '#') continue;
        if (std::isdigit(static_cast<unsigned char>(c))) widthDigits += c; else break;
    }
    int width = widthDigits.empty() ? 0 : std::stoi(widthDigits);
    if (hasPrecision) {
        std::size_t dot = spec.find('.');
        int precision = dot + 1 < spec.size() ? std::stoi(spec.substr(dot + 1)) : 0;
        if (precision == 0 && digits == "0") digits.clear();
        if (precision > static_cast<int>(digits.size()))
            digits.insert(0, static_cast<std::size_t>(precision) - digits.size(), '0');
        zeroPad = false; // printf/Python integer precision overrides the 0 flag
    }
    std::string signStr = neg ? "-" : (forceSign ? std::string(1, forceSign) : "");
    std::string body = signStr + prefix + digits;
    int pad = width - static_cast<int>(body.size());
    if (pad <= 0) return body;
    if (leftAlign) return body + std::string(static_cast<std::size_t>(pad), ' ');
    if (zeroPad) return signStr + prefix + std::string(static_cast<std::size_t>(pad), '0') + digits;
    return std::string(static_cast<std::size_t>(pad), ' ') + body;
}

inline std::int64_t utf8CharCount(std::string const& text);
inline Val toIntConv(Val const& v); // used here for Python's truncating %d/%i conversions
inline Val percentFormat(std::string const& fmt, Val const& argsIn) {
    std::vector<Val> args;
    if (argsIn.k == K::Tuple) args = *argsIn.list;
    else args.push_back(argsIn);
    std::string out;
    std::size_t ai = 0;
    for (std::size_t idx = 0; idx < fmt.size(); ++idx) {
        char c = fmt[idx];
        if (c != '%') { out += c; continue; }
        ++idx;
        if (idx >= fmt.size()) pyError("ValueError: incomplete format");
        if (fmt[idx] == '%') { out += '%'; continue; }
        std::string spec = "%";
        while (idx < fmt.size() && (fmt[idx] == '-' || fmt[idx] == '+' || fmt[idx] == '0' || fmt[idx] == ' ' || fmt[idx] == '#')) spec += fmt[idx++];
        while (idx < fmt.size() && std::isdigit(static_cast<unsigned char>(fmt[idx]))) spec += fmt[idx++];
        if (idx < fmt.size() && fmt[idx] == '.') {
            spec += fmt[idx++];
            while (idx < fmt.size() && std::isdigit(static_cast<unsigned char>(fmt[idx]))) spec += fmt[idx++];
        }
        if (idx >= fmt.size()) pyError("ValueError: incomplete format");
        char conv = fmt[idx];
        if (ai >= args.size()) pyError("TypeError: not enough arguments for format string");
        Val const& v = args[ai];
        char buf[512];
        switch (conv) {
            case 's': out += toStr(v); ++ai; break;
            case 'r': out += toRepr(v); ++ai; break;
            case 'd': case 'i': {
                if (v.k != K::Int && v.k != K::Bool && v.k != K::BigInt && v.k != K::Float && v.k != K::Object)
                    pyError(std::format("TypeError: %d format: a real number is required, not '{}'", v.typeName()));
                Val converted = toIntConv(v);
                BigInt integer = converted.asBigInt();
                out += percentFormatBigBody(integer.toDecimalString().substr(integer.neg ? 1u : 0u), integer.neg, spec);
                ++ai; break;
            }
            case 'f': case 'F': {
                std::string cspec = spec;
                if (cspec.find('.') == std::string::npos) cspec += ".6";
                cspec += (conv == 'F' ? "F" : "f");
                std::snprintf(buf, sizeof(buf), cspec.c_str(), v.asDouble());
                out += buf; ++ai; break;
            }
            case 'x': {
                BigInt integer = indexBigInt(v);
                std::string prefix = spec.find('#') != std::string::npos ? "0x" : "";
                out += percentFormatBigBody(integer.toRadixStringMag(16), integer.neg, spec, prefix);
                ++ai; break;
            }
            case 'X': {
                BigInt integer = indexBigInt(v);
                std::string digits = integer.toRadixStringMag(16);
                for (auto& c : digits) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                std::string prefix = spec.find('#') != std::string::npos ? "0X" : "";
                out += percentFormatBigBody(std::move(digits), integer.neg, spec, prefix);
                ++ai; break;
            }
            case 'o': {
                BigInt integer = indexBigInt(v);
                std::string prefix = spec.find('#') != std::string::npos ? "0o" : "";
                out += percentFormatBigBody(integer.toRadixStringMag(8), integer.neg, spec, prefix);
                ++ai; break;
            }
            case 'c': {
                if (v.k == K::Str && utf8CharCount(*v.s) == 1) out += *v.s;
                else {
                    std::optional<BigInt> codePoint = tryIndexBigInt(v);
                    if (!codePoint) pyError("TypeError: %c requires int or char");
                    if (codePoint->neg || BigInt::compare(*codePoint, BigInt::fromI64(0x10FFFF)) > 0)
                        pyError("OverflowError: %c arg not in range(0x110000)");
                    out += *chrVal(Val::bigint_(std::move(*codePoint))).s;
                }
                ++ai; break;
            }
            default: pyError(std::format("ValueError: unsupported format character '{}'", conv));
        }
    }
    if (ai < args.size()) pyError("TypeError: not all arguments converted during string formatting");
    return Val::str(out);
}

inline Val opMod(Val const& a, Val const& b) {
    Val r;
    if (tryDunderBinOp(a, b, "__mod__", r)) return r;
    if (tryDunderBinOp(b, a, "__rmod__", r)) return r;
    if (a.k == K::Str) return percentFormat(*a.s, b);
    if (a.isNumeric() && b.isNumeric()) {
        if (a.k == K::Float || b.k == K::Float) {
            double d = b.asDouble();
            if (d == 0.0) pyError("ZeroDivisionError: float modulo");
            return Val::floating(modF(a.asDouble(), d));
        }
        if (a.k == K::BigInt || b.k == K::BigInt) {
            BigInt q, rem;
            BigInt::floorDivMod(a.asBigInt(), b.asBigInt(), q, rem);
            return Val::bigint_(rem);
        }
        std::int64_t av = a.asInt(), bv = b.asInt();
        if (av == INT64_MIN && bv == -1) return Val::integer(0);
        return Val::integer(modI(av, bv));
    }
    PYRT_ENUM_PRIM_FALLBACK(opMod, a, b);
    typeErr("%", a, b);
}
// Integer-only helpers used by statically inferred integer expressions in
// specialized code. They skip the general dunder/numeric dispatch on the
// overwhelmingly common exact-int case, but retain the ordinary operator as
// a guarded fallback so a conservative inference mismatch cannot change
// Python-visible behavior. BigInt inputs and overflow promotion remain exact.
inline bool isExactIntVal(Val const& value) {
    return value.k == K::Int || value.k == K::Bool || value.k == K::BigInt;
}
inline int compareExactIntVals(Val const& a, Val const& b) {
    if (a.k == K::Int && b.k == K::Int)
        return a.i < b.i ? -1 : (a.i > b.i ? 1 : 0);
    if (a.k != K::BigInt && b.k != K::BigInt) {
        std::int64_t av = a.asInt(), bv = b.asInt();
        return av < bv ? -1 : (av > bv ? 1 : 0);
    }
    return BigInt::compare(a.asBigInt(), b.asBigInt());
}
inline Val fastIntAdd(Val const& a, Val const& b) {
    if (a.k == K::Int && b.k == K::Int) {
        std::int64_t result;
        if (!addOverflowI64(a.i, b.i, result)) return Val::integer(result);
        return addIntOrBig(a, b);
    }
    if (isExactIntVal(a) && isExactIntVal(b)) return addIntOrBig(a, b);
    return opAdd(a, b);
}
inline void fastIntAddConstAssign(Val& value, std::int64_t delta) {
    if (value.k == K::Int) {
        if (delta == 1 && value.i != INT64_MAX) {
            ++value.i;
            return;
        }
        std::int64_t result;
        if (!addOverflowI64(value.i, delta, result)) {
            value.i = result;
            return;
        }
    }
    value = fastIntAdd(value, Val::integer(delta));
}
inline Val fastIntSub(Val const& a, Val const& b) {
    if (a.k == K::Int && b.k == K::Int) {
        std::int64_t result;
        if (!subOverflowI64(a.i, b.i, result)) return Val::integer(result);
        return subIntOrBig(a, b);
    }
    if (isExactIntVal(a) && isExactIntVal(b)) return subIntOrBig(a, b);
    return opSub(a, b);
}
inline Val fastIntMul(Val const& a, Val const& b) {
    if (a.k == K::Int && b.k == K::Int) {
        std::int64_t result;
        if (!mulOverflowI64(a.i, b.i, result)) return Val::integer(result);
        return mulIntOrBig(a, b);
    }
    if (isExactIntVal(a) && isExactIntVal(b)) return mulIntOrBig(a, b);
    return opMul(a, b);
}
inline Val fastIntFloorDiv(Val const& a, Val const& b) {
    if (a.k == K::Int && b.k == K::Int) {
        if (a.i == INT64_MIN && b.i == -1)
            return Val::bigint_(BigInt::negate(BigInt::fromI64(a.i)));
        return Val::integer(floorDivI(a.i, b.i));
    }
    if (!isExactIntVal(a) || !isExactIntVal(b)) return opFloorDiv(a, b);
    if (a.k == K::BigInt || b.k == K::BigInt) {
        BigInt quotient, remainder;
        BigInt::floorDivMod(a.asBigInt(), b.asBigInt(), quotient, remainder);
        return Val::bigint_(std::move(quotient));
    }
    std::int64_t av = a.asInt(), bv = b.asInt();
    if (av == INT64_MIN && bv == -1)
        return Val::bigint_(BigInt::negate(BigInt::fromI64(av)));
    return Val::integer(floorDivI(av, bv));
}
inline Val fastIntMod(Val const& a, Val const& b) {
    if (a.k == K::Int && b.k == K::Int) {
        if (a.i == INT64_MIN && b.i == -1) return Val::integer(0);
        return Val::integer(modI(a.i, b.i));
    }
    if (!isExactIntVal(a) || !isExactIntVal(b)) return opMod(a, b);
    if (a.k == K::BigInt || b.k == K::BigInt) {
        BigInt quotient, remainder;
        BigInt::floorDivMod(a.asBigInt(), b.asBigInt(), quotient, remainder);
        return Val::bigint_(std::move(remainder));
    }
    std::int64_t av = a.asInt(), bv = b.asInt();
    if (av == INT64_MIN && bv == -1) return Val::integer(0);
    return Val::integer(modI(av, bv));
}
inline bool fastIntEq(Val const& a, Val const& b) {
    if (a.k == K::Int && b.k == K::Int) return a.i == b.i;
    if (isExactIntVal(a) && isExactIntVal(b)) return compareExactIntVals(a, b) == 0;
    return valEq(a, b);
}
inline bool fastIntLt(Val const& a, Val const& b) {
    if (a.k == K::Int && b.k == K::Int) return a.i < b.i;
    if (isExactIntVal(a) && isExactIntVal(b)) return compareExactIntVals(a, b) < 0;
    return opLt(a, b);
}
inline bool fastIntLe(Val const& a, Val const& b) {
    if (a.k == K::Int && b.k == K::Int) return a.i <= b.i;
    if (isExactIntVal(a) && isExactIntVal(b)) return compareExactIntVals(a, b) <= 0;
    return opLe(a, b);
}
inline bool fastIntGt(Val const& a, Val const& b) {
    if (a.k == K::Int && b.k == K::Int) return a.i > b.i;
    if (isExactIntVal(a) && isExactIntVal(b)) return compareExactIntVals(a, b) > 0;
    return opGt(a, b);
}
inline bool fastIntGe(Val const& a, Val const& b) {
    if (a.k == K::Int && b.k == K::Int) return a.i >= b.i;
    if (isExactIntVal(a) && isExactIntVal(b)) return compareExactIntVals(a, b) >= 0;
    return opGe(a, b);
}
// Fused predicates avoid constructing a short-lived Val for common nested
// integer comparisons. Inputs and all fallback results remain Val-boxed;
// overflow and BigInt cases use the exact ordinary helper composition.
inline bool fastIntMulLe(Val const& a, Val const& b, Val const& limit) {
    if (a.k == K::Int && b.k == K::Int && limit.k == K::Int) {
        std::int64_t product;
        if (!mulOverflowI64(a.i, b.i, product)) return product <= limit.i;
    }
    return fastIntLe(fastIntMul(a, b), limit);
}
inline bool fastIntModZero(Val const& a, Val const& b) {
    if (a.k == K::Int && b.k == K::Int) {
        if (b.i == 0) pyError("ZeroDivisionError: integer division or modulo by zero");
        if (a.i == INT64_MIN && b.i == -1) return true;
        // Equality with zero is independent of Python's remainder sign
        // adjustment; avoid materializing a boxed remainder and its sign fix.
        return a.i % b.i == 0;
    }
    return fastIntEq(fastIntMod(a, b), Val::integer(0));
}
inline Val opPow(Val const& a, Val const& b) {
    Val r;
    if (tryDunderBinOp(a, b, "__pow__", r)) return r;
    if (tryDunderBinOp(b, a, "__rpow__", r)) return r;
    if (isComplexArith(a, b)) {
        double re, im;
        double exponentRe = complexRe(b), exponentIm = complexIm(b);
        // CPython uses repeated squaring only for real integral exponents
        // with magnitude <= 100. Larger integer exponents go through the
        // general C-complex path after conversion to double; that distinction
        // matters for large BigInts (and avoids narrowing them through long).
        if (exponentIm == 0.0 && std::isfinite(exponentRe) &&
            exponentRe == std::trunc(exponentRe) && std::fabs(exponentRe) <= 100.0)
            complexPowI(complexRe(a), complexIm(a), static_cast<std::int64_t>(exponentRe), re, im);
        else
            complexPowGeneral(complexRe(a), complexIm(a), exponentRe, exponentIm, re, im);
        return Val::complex_(re, im);
    }
    if (a.isNumeric() && b.isNumeric()) {
        bool bothIntegral = a.k != K::Float && b.k != K::Float;
        bool zeroBase = (a.k == K::Int || a.k == K::Bool || a.k == K::BigInt) ? a.asBigInt().isZero() : (a.k == K::Float && a.f == 0.0);
        bool negativeExponent = b.k == K::BigInt ? b.big->neg : (b.k == K::Float ? b.f < 0.0 : b.asInt() < 0);
        if (zeroBase && negativeExponent)
            pyError("ZeroDivisionError: 0.0 cannot be raised to a negative power");

        // Exponents wider than int64 are still straightforward for the
        // handful of bases whose result does not grow: 0, 1, and -1.
        // Other positive exponents would require an unmaterializable result
        // and may legitimately fail for resource exhaustion. For a huge
        // negative exponent, every integer base with magnitude >1 underflows
        // to 0.0; converting a huge base to float is still checked first, as
        // CPython does for (10**1000)**-1.
        if (bothIntegral && b.k == K::BigInt) {
            BigInt base = a.asBigInt();
            BigInt const& exp = *b.big;
            BigInt one = BigInt::fromI64(1), minusOne = BigInt::fromI64(-1);
            int baseVsOne = BigInt::compare(base, one);
            int baseVsMinusOne = BigInt::compare(base, minusOne);
            if (exp.neg) {
                if (baseVsOne == 0) return Val::floating(1.0);
                if (baseVsMinusOne == 0) return Val::floating(exp.isOdd() ? -1.0 : 1.0);
                (void)a.asDouble(); // preserve CPython's overflow when the base itself cannot become a float
                bool negativeUnderflow = base.neg && exp.isOdd();
                return Val::floating(std::copysign(0.0, negativeUnderflow ? -1.0 : 1.0));
            }
            if (base.isZero()) return Val::integer(0);
            if (baseVsOne == 0) return Val::integer(1);
            if (baseVsMinusOne == 0) return Val::integer(exp.isOdd() ? -1 : 1);
            pyError("OverflowError: exponent too large for `**` to compute (result exceeds available resources)");
        }

        // A negative integer exponent produces a float, not an int. The
        // zero-base case was handled above; converting a genuinely enormous
        // base to float may itself raise OverflowError, matching CPython.
        bool expNonNeg = b.k == K::BigInt ? !b.big->neg : (b.k == K::Float ? b.f >= 0.0 : b.asInt() >= 0);
        if (bothIntegral && expNonNeg) {
            std::int64_t exp = b.asInt();
            if (a.k == K::BigInt) return Val::bigint_(BigInt::pow(a.asBigInt(), exp));
            // Keep the common small-result case on checked machine
            // arithmetic, promoting to BigInt only when the exact result
            // leaves int64 range.
            std::int64_t base = a.asInt(), result = 1, temp = 0;
            bool overflowed = false;
            while (exp > 0 && !overflowed) {
                if (exp & 1) {
                    overflowed = mulOverflowI64(result, base, temp);
                    if (!overflowed) result = temp;
                }
                if (exp > 1 && !overflowed) {
                    overflowed = mulOverflowI64(base, base, temp);
                    if (!overflowed) base = temp;
                }
                exp >>= 1;
            }
            if (!overflowed) return Val::integer(result);
            return Val::bigint_(BigInt::pow(a.asBigInt(), b.asInt()));
        }
        double baseDouble = a.asDouble(), exponentDouble = b.asDouble();
        double result = std::pow(baseDouble, exponentDouble);
        if (std::isinf(result) && std::isfinite(baseDouble) && std::isfinite(exponentDouble))
            pyError("OverflowError: (34, 'Numerical result out of range')");
        return Val::floating(result);
    }
    PYRT_ENUM_PRIM_FALLBACK(opPow, a, b);
    typeErr("**", a, b);
}

// Bitwise operators: CPython requires BOTH operands be `int` (`bool`
// counts, as a subtype) - a `float` (or any other type) raises the same
// TypeError `+`/`-`/etc. use, via typeErr() below. Shifting by a negative
// count raises ValueError, matching CPython exactly. The dynamic `Val`
// operations promote to BigInt when a left shift exceeds int64; the helpers
// below are only the checked fixed-width native path. Right shifts of an
// int64 by >=64 bits use the defined Python-sign-extension result (0 or -1)
// rather than invoking C++ undefined behavior.
inline bool isIntish(Val const& v) { return v.k == K::Int || v.k == K::Bool || v.k == K::BigInt; }
inline std::int64_t shiftLeftI(std::int64_t a, std::int64_t n) {
    // Portable overflow check: avoid signed left-shift UB and compiler-
    // specific 128-bit integers so GCC, Clang, and MSVC share semantics.
    if (n < 0) pyError("ValueError: negative shift count");
    if (a == 0) return 0;
    if (n > 63) intOverflowErr();
    if (n == 63) {
        if (a == -1) return std::numeric_limits<std::int64_t>::min();
        intOverflowErr();
    }
    std::int64_t result;
    std::int64_t factor = std::int64_t{1} << static_cast<unsigned>(n);
    if (mulOverflowI64(a, factor, result)) intOverflowErr();
    return result;
}
inline std::int64_t shiftRightI(std::int64_t a, std::int64_t n) {
    if (n < 0) pyError("ValueError: negative shift count");
    if (n >= 64) return a < 0 ? -1 : 0;
    return a >> n; // arithmetic (sign-extending) shift for signed types is well-defined since C++20
}
// `&`/`|`/`^` preserve `bool` when BOTH operands are `bool` (CPython:
// `True & False` is `False`, not `0`) but widen to `int` the moment either
// side is a plain `int`; shifts always produce `int` regardless.
// Shared by opBitAnd/opBitOr/opBitXor below: if either operand is an
// `enum.Flag`/`IntFlag` member, returns its `.value`; if it's a plain
// int/bool, returns that; otherwise (any other type - including a
// non-Flag `Object`) returns `std::nullopt` so the caller falls through
// to its ordinary, non-Flag behavior (including the usual TypeError).
inline std::optional<BigInt> flagOrIntVal(Val const& v) {
    if (isFlagObject(v)) return flagValueOf(v);
    if (isIntish(v)) return v.asBigInt();
    return std::nullopt;
}
inline Val opBitAnd(Val const& a, Val const& b) {
    if (std::optional<Val> viewResult = dictViewSetOperation('&', a, b); viewResult.has_value()) return *viewResult;
    if (isFlagObject(a) || isFlagObject(b)) {
        auto av = flagOrIntVal(a), bv = flagOrIntVal(b);
        if (av && bv) return flagCombine(isFlagObject(a) ? a.className() : b.className(), BigInt::bitAnd(*av, *bv));
    }
    if (!isIntish(a) || !isIntish(b)) { PYRT_ENUM_PRIM_FALLBACK(opBitAnd, a, b); typeErr("&", a, b); }
    if (a.k == K::Bool && b.k == K::Bool) return Val::boolean(a.b && b.b);
    if (a.k == K::BigInt || b.k == K::BigInt) return Val::bigint_(BigInt::bitAnd(a.asBigInt(), b.asBigInt()));
    return Val::integer(a.asInt() & b.asInt());
}
inline Val opBitOr(Val const& a, Val const& b) {
    if (std::optional<Val> viewResult = dictViewSetOperation('|', a, b); viewResult.has_value()) return *viewResult;
    if (isFlagObject(a) || isFlagObject(b)) {
        auto av = flagOrIntVal(a), bv = flagOrIntVal(b);
        if (av && bv) return flagCombine(isFlagObject(a) ? a.className() : b.className(), BigInt::bitOr(*av, *bv));
    }
    if (!isIntish(a) || !isIntish(b)) { PYRT_ENUM_PRIM_FALLBACK(opBitOr, a, b); typeErr("|", a, b); }
    if (a.k == K::Bool && b.k == K::Bool) return Val::boolean(a.b || b.b);
    if (a.k == K::BigInt || b.k == K::BigInt) return Val::bigint_(BigInt::bitOr(a.asBigInt(), b.asBigInt()));
    return Val::integer(a.asInt() | b.asInt());
}
inline Val opBitXor(Val const& a, Val const& b) {
    if (std::optional<Val> viewResult = dictViewSetOperation('^', a, b); viewResult.has_value()) return *viewResult;
    if (isFlagObject(a) || isFlagObject(b)) {
        auto av = flagOrIntVal(a), bv = flagOrIntVal(b);
        if (av && bv) return flagCombine(isFlagObject(a) ? a.className() : b.className(), BigInt::bitXor(*av, *bv));
    }
    if (!isIntish(a) || !isIntish(b)) { PYRT_ENUM_PRIM_FALLBACK(opBitXor, a, b); typeErr("^", a, b); }
    if (a.k == K::Bool && b.k == K::Bool) return Val::boolean(a.b != b.b);
    if (a.k == K::BigInt || b.k == K::BigInt) return Val::bigint_(BigInt::bitXor(a.asBigInt(), b.asBigInt()));
    return Val::integer(a.asInt() ^ b.asInt());
}
inline Val opLShift(Val const& a, Val const& b) {
    if (!isIntish(a) || !isIntish(b)) { PYRT_ENUM_PRIM_FALLBACK(opLShift, a, b); typeErr("<<", a, b); }
    if (b.k == K::BigInt) {
        if (b.big->neg) pyError("ValueError: negative shift count");
        if (a.asBigInt().isZero()) return Val::integer(0); // Python: 0 << any non-negative count is still 0
        pyError("OverflowError: too many digits in integer");
    }
    std::int64_t n = b.asInt();
    if (n < 0) pyError("ValueError: negative shift count");
    if (a.k == K::BigInt) return Val::bigint_(BigInt::shiftLeft(*a.big, n));
    std::int64_t av = a.asInt();
    if (av == 0) return Val::integer(0);
    if (n < 63) {
        std::int64_t result;
        std::int64_t factor = std::int64_t{1} << static_cast<unsigned>(n);
        if (!mulOverflowI64(av, factor, result)) return Val::integer(result);
    }
    return Val::bigint_(BigInt::shiftLeft(BigInt::fromI64(av), n));
}
inline Val opRShift(Val const& a, Val const& b) {
    if (!isIntish(a) || !isIntish(b)) { PYRT_ENUM_PRIM_FALLBACK(opRShift, a, b); typeErr(">>", a, b); }
    if (b.k == K::BigInt) {
        if (b.big->neg) pyError("ValueError: negative shift count");
        BigInt value = a.asBigInt();
        return value.neg ? Val::integer(-1) : Val::integer(0);
    }
    std::int64_t n = b.asInt();
    if (a.k == K::BigInt) return Val::bigint_(BigInt::shiftRight(*a.big, n));
    return Val::integer(shiftRightI(a.asInt(), n));
}
inline Val opBitNot(Val const& a) {
    // `~member` for `Flag`/`IntFlag`: real CPython complements only
    // WITHIN the set of bits any canonical member actually uses (not a
    // full 64-bit two's-complement `~`) - i.e. XOR against the OR of
    // every canonical member's value - so `~Color.RED` (when `Color` is
    // `RED=1, GREEN=2, BLUE=4`) is `Color.GREEN|BLUE` (6), not some huge
    // negative number.
    if (isFlagObject(a)) {
        BigInt allBits;
        for (auto const& m : enumMembersOf(a.className()))
            allBits = BigInt::bitOr(allBits, flagValueOf(m));
        return flagCombine(a.className(), BigInt::bitXor(allBits, flagValueOf(a)));
    }
    if (a.k == K::BigInt) return Val::bigint_(BigInt::bitNot(*a.big));
    if (isIntish(a)) return Val::integer(~a.asInt());
    pyError(std::string("TypeError: bad operand type for unary ~: '") + a.typeName() + "'");
}
// Unary `-`/`+`. These used to be synthesized as `0 - x`/`0 + x` via
// opSub/opAdd for any non-native-fast-path operand - which is WRONG for
// `complex` (and, in principle, `float`) around signed zero: IEEE
// `0.0 - 0.0` is `0.0` (positive), not `-0.0`, so `-(0+0j)` would have
// incorrectly come out as `0j` instead of real Python's `-0j` (unary
// minus flips the sign bit directly, it doesn't subtract from zero).
// Dedicated functions that do a real per-component sign-flip (and
// consult `__neg__`/`__pos__` on a class instance, which `0 - obj` never
// correctly did either - it would have only ever tried `obj.__rsub__`)
// fix both issues at once.
inline Val opNeg(Val const& v) {
    if (v.k == K::Object) { if (ValFunc const* m = findMethod(v.className(), "__neg__")) { std::vector<Val> args{v}; return (*m)(std::move(args), {}); } }
    // Negating INT64_MIN produces 9223372036854775808, which is one past
    // INT64_MAX. The boxed Python-int path therefore promotes this result
    // to BigInt instead of overflowing or raising, matching Python exactly.
    if (v.k == K::Int) return v.i == INT64_MIN ? Val::bigint_(BigInt::negate(BigInt::fromI64(v.i))) : Val::integer(-v.i);
    if (v.k == K::BigInt) return Val::bigint_(BigInt::negate(*v.big));
    if (v.k == K::Bool) return Val::integer(v.b ? -1 : 0);
    if (v.k == K::Float) return Val::floating(-v.f);
    if (v.k == K::Complex) return Val::complex_(-v.f, -v.imag);
    pyError(std::format("TypeError: bad operand type for unary -: '{}'", v.typeName()));
}
inline Val opPos(Val const& v) {
    if (v.k == K::Object) { if (ValFunc const* m = findMethod(v.className(), "__pos__")) { std::vector<Val> args{v}; return (*m)(std::move(args), {}); } }
    if (v.k == K::Int) return Val::integer(v.i);
    if (v.k == K::BigInt) return v;
    if (v.k == K::Bool) return Val::integer(v.b ? 1 : 0);
    if (v.k == K::Float) return Val::floating(v.f);
    if (v.k == K::Complex) return Val::complex_(v.f, v.imag);
    pyError(std::format("TypeError: bad operand type for unary +: '{}'", v.typeName()));
}

inline Val Val::set_(ValList xs) {
    auto d = std::make_shared<ValDict>();
    d->isSet = true;
    for (auto& x : xs) d->set(x, Val::none());
    Val v; v.k = K::Set; v.dict = std::move(d);
    return v;
}
// `frozenset(iterable)` - an immutable set: same underlying storage/
// hashing/equality/iteration as `set` (see ValDict), just a distinct `K`
// tag so methodCall can reject every mutating method (`add`/`remove`/
// `discard`/`pop`/`clear`/`update`/...) with the same "object has no
// attribute" error real Python raises for a frozenset, and so it can be
// hashed (an ordinary mutable `set` can't be - see valHash's comment).
inline Val Val::frozenset_(ValList xs) {
    auto d = std::make_shared<ValDict>();
    d->isSet = true;
    for (auto& x : xs) d->set(x, Val::none());
    Val v; v.k = K::FrozenSet; v.dict = std::move(d);
    return v;
}
inline Val setFromIterable(Val const& source, bool frozen = false) {
    Val iterator = iterBuiltin(source);
    auto values = std::make_shared<ValDict>();
    values->isSet = true;
    for (;;) {
        Val item;
        try { item = nextBuiltin(iterator); }
        catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) break; throw; }
        values->set(item, Val::none());
    }
    Val result; result.k = frozen ? K::FrozenSet : K::Set; result.dict = std::move(values);
    return result;
}

inline ValList iterableToList(Val const& v); // fwd (defined in Builtins section below; needed early by containsVal's __contains__-less Object fallback)

// Strips the "__main__." prefix `pyrt::typeOf`/the Name-as-bare-class-
// value codegen path always add to a user class's K::Type `className()`
// text, giving back the bare name `classRegistry()` is actually keyed by
// (see `getAttr`'s identical, pre-existing stripping for the same
// reason).
inline std::string bareClassName(std::string const& full) {
    static std::string const kPrefix = "__main__.";
    return full.rfind(kPrefix, 0) == 0 ? full.substr(kPrefix.size()) : full;
}
// Every member of an `enum.Enum`/`IntEnum`/`StrEnum` class, in
// declaration order - see `Codegen::expandEnum`'s doc comment. Returns an
// empty list (rather than erroring) for a class that isn't actually a
// registered enum, since every caller below already guards on
// `ClassInfo::isEnum` first.
inline ValList enumMembersOf(std::string const& className) {
    ValList out;
    auto it = classRegistry().find(className);
    if (it == classRegistry().end()) return out;
    for (auto const& name : it->second.classAttrOrder) {
        auto ait = it->second.classAttrs.find(name);
        if (ait != it->second.classAttrs.end()) out.push_back(ait->second);
    }
    return out;
}
// `EnumClass(value)` (a single positional argument at the call site - see
// `Codegen::emitCall`'s enum special-case) - looks up the member whose
// `.value` equals `value`; raises the exact `ValueError` message real
// CPython raises (`"5 is not a valid Color"`) if none matches.
inline Val enumLookupByValue(std::string const& className, Val const& value) {
    for (auto const& member : enumMembersOf(className)) {
        auto f = member.dict->find(Val::str("value"));
        if (f && valEq((*member.dict)[*f].second, value)) return member;
    }
    // Real CPython: if no member matches, `EnumMeta.__call__` calls the
    // class's own `_missing_(cls, value)` classmethod (if it defines one)
    // as a fallback before giving up - typically used to normalize an
    // unusual input (e.g. case-insensitive string lookup) onto an
    // existing member, or to raise a custom error. A `None` return (real
    // CPython's own default `_missing_` implementation) falls through to
    // the same `ValueError` as if `_missing_` didn't exist at all.
    if (ValFunc const* mm = findMethod(className, "_missing_")) {
        std::vector<Val> boundArgs{Val::str(className), value};
        Val result = (*mm)(boundArgs, {});
        if (result.k != K::None) return result;
    }
    pyRaise("ValueError", toRepr(value) + " is not a valid " + className);
    return Val::none();
}
// `EnumClass['NAME']` (see `getItem`'s K::Type case) - looks up the
// member whose `.name` equals the given key; raises `KeyError: 'NAME'`
// (CPython's exact `EnumClass[key]` failure) if none matches.
inline Val enumLookupByName(std::string const& className, Val const& key) {
    for (auto const& member : enumMembersOf(className)) {
        auto f = member.dict->find(Val::str("name"));
        if (f && valEq((*member.dict)[*f].second, key)) return member;
    }
    pyErrorKeyError(key);
    return Val::none();
}

// This runtime stores Python `str` payloads as UTF-8 bytes. Keep the
// Unicode-code-point operations that Python exposes (`len`, indexing,
// iteration, and `ord`) separate from byte-oriented `bytes`/`bytearray`
// operations. Valid source text is valid UTF-8; malformed payload bytes
// are conservatively treated as one-byte characters rather than read past
// the end of the buffer.
inline std::size_t utf8CharWidthAt(std::string const& text, std::size_t offset) {
    if (offset >= text.size()) return 0;
    unsigned char lead = static_cast<unsigned char>(text[offset]);
    std::size_t width = (lead < 0x80) ? 1
                      : ((lead & 0xE0) == 0xC0) ? 2
                      : ((lead & 0xF0) == 0xE0) ? 3
                      : ((lead & 0xF8) == 0xF0) ? 4 : 1;
    if (width == 1 || offset + width > text.size()) return 1;
    for (std::size_t i = 1; i < width; ++i)
        if ((static_cast<unsigned char>(text[offset + i]) & 0xC0) != 0x80) return 1;
    return width;
}
inline std::int64_t utf8CharCount(std::string const& text) {
    std::int64_t count = 0;
    for (std::size_t offset = 0; offset < text.size(); ++count)
        offset += utf8CharWidthAt(text, offset);
    return count;
}
inline std::size_t utf8ByteOffset(std::string const& text, std::int64_t charIndex) {
    std::size_t offset = 0;
    for (std::int64_t i = 0; i < charIndex; ++i)
        offset += utf8CharWidthAt(text, offset);
    return offset;
}

inline bool containsVal(Val const& container, Val const& item) {
    switch (container.k) {
        case K::Str: {
            if (item.k != K::Str) pyError("TypeError: 'in <string>' requires string as left operand");
            return container.s->find(*item.s) != std::string::npos;
        }
        // `in` on `bytes`/`bytearray` accepts either an int (checks for
        // that single byte value, 0-255, present anywhere) or another
        // bytes-like object (substring search) - matching real Python's
        // two accepted forms exactly (`3 in b"abc"` / `b"a" in b"abc"`).
        case K::Bytes: case K::ByteArray: {
            if (std::optional<BigInt> integer = tryIndexBigInt(item)) {
                if (integer->neg || BigInt::compare(*integer, BigInt::fromI64(255)) > 0)
                    pyRaise("ValueError", "byte must be in range(0, 256)");
                std::int64_t needle = 0;
                (void)integer->toI64(needle);
                for (unsigned char c : *container.s) if (static_cast<std::int64_t>(c) == needle) return true;
                return false;
            }
            if (item.k == K::Bytes || item.k == K::ByteArray) return container.s->find(*item.s) != std::string::npos;
            pyError(std::format("TypeError: a bytes-like object or integer is required, not '{}'", item.typeName()));
        }
        case K::List: case K::Tuple:
            for (auto const& e : *container.list) if (valEq(e, item)) return true;
            return false;
        case K::Set: case K::FrozenSet:
            // Unhashable item -> real Python also raises TypeError here
            // (checking `in` on a set still has to hash the probe value).
            return container.dict->find(item).has_value();
        case K::Dict:
            return container.dict->find(item).has_value();
        // `__contains__` if the class defines it; otherwise real Python
        // falls back to scanning via the iterator protocol, stopping at the
        // first match rather than materializing/draining the whole source.
        case K::Object: {
            // `Color.RED in combined_flag_value` (PEP 435 `Flag`/
            // `IntFlag`'s bitwise-subset membership test, distinct from
            // `member in EnumClass` itself - see the `K::Type` case
            // below) - real CPython: true iff every bit of `item`'s value
            // is also set in `container`'s value.
            if (isFlagObject(container)) {
                BigInt need = isFlagObject(item) ? flagValueOf(item) : indexBigInt(item);
                BigInt have = flagValueOf(container);
                return BigInt::compare(BigInt::bitAnd(have, need), need) == 0;
            }
            if (ValFunc const* m = findMethod(container.className(), "__contains__")) {
                std::vector<Val> args{container, item};
                return (*m)(std::move(args), {}).truthy();
            }
            {
                Val iterator = iterBuiltin(container);
                for (;;) {
                    Val current;
                    try { current = nextBuiltin(iterator); }
                    catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) return false; throw; }
                    if (valEq(current, item)) return true;
                }
            }
        }
        // `member in EnumClass` - see `Codegen::expandEnum`'s doc comment.
        case K::Type: {
            std::string cls = bareClassName(container.className());
            auto it = classRegistry().find(cls);
            if (it != classRegistry().end() && it->second.isEnum) {
                for (auto const& e : enumMembersOf(cls)) if (valEq(e, item)) return true;
                return false;
            }
            pyError(std::format("TypeError: argument of type '{}' is not iterable", container.typeName()));
        }
        // `x in a_lazy_itertools_iterator` - real Python: drains the
        // iterator one element at a time (genuinely consuming/advancing
        // it, observable afterwards), stopping at the first match - a
        // faithful, non-materializing implementation here too, since
        // `K::Iterator` already is pull-based.
        case K::Iterator: {
            for (;;) {
                std::optional<Val> nv;
                try { nv = (*container.iterFn)(); }
                catch (PyException const& e) {
                    if (excIsA(e.type, "StopIteration")) return false;
                    throw;
                }
                if (!nv) return false;
                if (valEq(*nv, item)) return true;
            }
        }
        default:
            pyError(std::format("TypeError: argument of type '{}' is not iterable", container.typeName()));
    }
}

// =======================================================================
// Subscripting: container[index], container[index] = value, container[a:b:c]
// =======================================================================
inline Val sliceVal(Val const& container, Val startV, Val stopV, Val stepV);
inline Val getItem(Val const& container, Val const& index) {
    switch (container.k) {
        case K::List: case K::Tuple: {
            if (index.k == K::Slice) {
                if (!index.list || index.list->size() != 3) pyError("SystemError: malformed slice value");
                return sliceVal(container, (*index.list)[0], (*index.list)[1], (*index.list)[2]);
            }
            std::int64_t n = static_cast<std::int64_t>(container.list->size());
            std::int64_t idx = sequenceIndexAsI64(index, container.typeName(), true);
            if (idx < 0) idx += n;
            if (idx < 0 || idx >= n) pyError(std::format("IndexError: {} index out of range", container.typeName()));
            return (*container.list)[static_cast<std::size_t>(idx)];
        }
        case K::Str: {
            if (index.k == K::Slice) {
                if (!index.list || index.list->size() != 3) pyError("SystemError: malformed slice value");
                return sliceVal(container, (*index.list)[0], (*index.list)[1], (*index.list)[2]);
            }
            std::int64_t n = utf8CharCount(*container.s);
            std::int64_t idx = sequenceIndexAsI64(index, "string", false);
            if (idx < 0) idx += n;
            if (idx < 0 || idx >= n) pyError("IndexError: string index out of range");
            std::size_t offset = utf8ByteOffset(*container.s, idx);
            return Val::str(container.s->substr(offset, utf8CharWidthAt(*container.s, offset)));
        }
        // Unlike `str`, indexing a `bytes`/`bytearray` yields a plain
        // `int` (the byte's value, 0-255), not a length-1 bytes object -
        // matching real Python exactly (`b"abc"[0]` is `97`, not `b"a"`).
        case K::Bytes: case K::ByteArray: {
            if (index.k == K::Slice) {
                if (!index.list || index.list->size() != 3) pyError("SystemError: malformed slice value");
                return sliceVal(container, (*index.list)[0], (*index.list)[1], (*index.list)[2]);
            }
            std::int64_t n = static_cast<std::int64_t>(container.s->size());
            std::int64_t idx = sequenceIndexAsI64(index, container.k == K::Bytes ? "byte" : "bytearray", true);
            if (idx < 0) idx += n;
            if (idx < 0 || idx >= n) pyError(std::format("IndexError: {} index out of range", container.typeName()));
            return Val::integer(static_cast<unsigned char>((*container.s)[static_cast<std::size_t>(idx)]));
        }
        case K::Dict: {
            auto f = container.dict->find(index);
            if (f) return (*container.dict)[*f].second;
            pyErrorKeyError(index);
        }
        case K::Object: {
            if (ValFunc const* m = findMethod(container.className(), "__getitem__")) {
                std::vector<Val> args{container, index};
                return (*m)(std::move(args), {});
            }
            pyError(std::format("TypeError: '{}' object is not subscriptable", container.typeName()));
        }
        // `EnumClass['NAME']` - lookup by name, see `Codegen::expandEnum`'s
        // doc comment and `enumLookupByName`.
        case K::Type: {
            std::string cls = bareClassName(container.className());
            auto it = classRegistry().find(cls);
            if (it != classRegistry().end() && it->second.isEnum) return enumLookupByName(cls, index);
            pyError(std::format("TypeError: '{}' object is not subscriptable", container.typeName()));
        }
        default:
            pyError(std::format("TypeError: '{}' object is not subscriptable", container.typeName()));
    }
}

inline void setItem(Val const& container, Val const& index, Val const& value) {
    switch (container.k) {
        case K::List: {
            std::int64_t n = static_cast<std::int64_t>(container.list->size());
            std::int64_t idx = sequenceIndexAsI64(index, "list", true);
            if (idx < 0) idx += n;
            if (idx < 0 || idx >= n) pyError("IndexError: list assignment index out of range");
            (*container.list)[static_cast<std::size_t>(idx)] = value;
            return;
        }
        case K::Dict: {
            container.dict->set(index, value);
            return;
        }
        // `bytearray` is mutable (`bytes` is not - falls to the `default`
        // case below, same TypeError real Python raises for
        // `b"abc"[0] = 1`). The assigned value must be an int in 0-255,
        // exactly like CPython.
        case K::ByteArray: {
            std::int64_t n = static_cast<std::int64_t>(container.s->size());
            std::int64_t idx = sequenceIndexAsI64(index, "bytearray", true);
            if (idx < 0) idx += n;
            if (idx < 0 || idx >= n) pyError("IndexError: bytearray index out of range");
            std::int64_t byteVal = byteValueAsI64(value);
            (*container.s)[static_cast<std::size_t>(idx)] = static_cast<char>(static_cast<unsigned char>(byteVal));
            return;
        }
        case K::Object: {
            if (ValFunc const* m = findMethod(container.className(), "__setitem__")) {
                std::vector<Val> args{container, index, value};
                (*m)(std::move(args), {});
                return;
            }
            pyError(std::format("TypeError: '{}' object does not support item assignment", container.typeName()));
        }
        default:
            pyError(std::format("TypeError: '{}' object does not support item assignment", container.typeName()));
    }
}

inline void delItem(Val const& container, Val const& index) {
    switch (container.k) {
        case K::List: {
            std::int64_t n = static_cast<std::int64_t>(container.list->size());
            std::int64_t idx = sequenceIndexAsI64(index, "list", true);
            if (idx < 0) idx += n;
            if (idx < 0 || idx >= n) pyError("IndexError: list assignment index out of range");
            container.list->erase(container.list->begin() + idx);
            return;
        }
        case K::Dict: {
            if (!container.dict->erase(index)) pyErrorKeyError(index);
            return;
        }
        case K::ByteArray: {
            std::int64_t n = static_cast<std::int64_t>(container.s->size());
            std::int64_t idx = sequenceIndexAsI64(index, "bytearray", true);
            if (idx < 0) idx += n;
            if (idx < 0 || idx >= n) pyError("IndexError: bytearray assignment index out of range");
            container.s->erase(container.s->begin() + idx);
            return;
        }
        case K::Object: {
            if (ValFunc const* m = findMethod(container.className(), "__delitem__")) {
                std::vector<Val> args{container, index};
                (*m)(std::move(args), {});
                return;
            }
            pyError(std::format("TypeError: '{}' object doesn't support item deletion", container.typeName()));
        }
        default:
            pyError(std::format("TypeError: '{}' object doesn't support item deletion", container.typeName()));
    }
}

struct NormalizedSlice {
    std::int64_t start;
    std::int64_t stop;
    std::int64_t step;
};
inline NormalizedSlice normalizeSlice(Val const& startV, Val const& stopV,
                                      Val const& stepV, std::int64_t length) {
    BigInt stepBig = stepV.k == K::None ? BigInt::fromI64(1) : indexBigInt(stepV);
    std::int64_t step = clampSliceStep(stepBig, length);
    if (step > 0) {
        std::int64_t start = startV.k == K::None ? 0 : normalizeSliceBound(startV, length, 0, length);
        std::int64_t stop = stopV.k == K::None ? length : normalizeSliceBound(stopV, length, 0, length);
        return {start, stop, step};
    }
    std::int64_t start = startV.k == K::None ? length - 1 : normalizeSliceBound(startV, length, -1, length - 1);
    std::int64_t stop = stopV.k == K::None ? -1 : normalizeSliceBound(stopV, length, -1, length - 1);
    return {start, stop, step};
}

inline Val sliceVal(Val const& container, Val startV, Val stopV, Val stepV) {
    if (container.k == K::Str) {
        std::int64_t n = utf8CharCount(*container.s);
        NormalizedSlice bounds = normalizeSlice(startV, stopV, stepV, n);
        std::string out;
        auto appendChar = [&](std::int64_t idx) {
            std::size_t offset = utf8ByteOffset(*container.s, idx);
            out += container.s->substr(offset, utf8CharWidthAt(*container.s, offset));
        };
        if (bounds.step > 0) for (std::int64_t idx = bounds.start; idx < bounds.stop; idx += bounds.step) appendChar(idx);
        else for (std::int64_t idx = bounds.start; idx > bounds.stop; idx += bounds.step) appendChar(idx);
        return Val::str(std::move(out));
    }
    if (container.k == K::List || container.k == K::Tuple) {
        std::int64_t n = static_cast<std::int64_t>(container.list->size());
        NormalizedSlice bounds = normalizeSlice(startV, stopV, stepV, n);
        ValList out;
        if (bounds.step > 0) for (std::int64_t idx = bounds.start; idx < bounds.stop; idx += bounds.step) out.push_back((*container.list)[static_cast<std::size_t>(idx)]);
        else for (std::int64_t idx = bounds.start; idx > bounds.stop; idx += bounds.step) out.push_back((*container.list)[static_cast<std::size_t>(idx)]);
        return container.k == K::List ? Val::list_(std::move(out)) : Val::tuple_(std::move(out));
    }
    // Slicing `bytes`/`bytearray` yields another value of the SAME kind
    // (unlike indexing, which yields a plain int) - matching real Python
    // exactly (`b"abcde"[1:3]` is `b'bc'`, still a `bytes`).
    if (container.k == K::Bytes || container.k == K::ByteArray) {
        std::int64_t n = static_cast<std::int64_t>(container.s->size());
        NormalizedSlice bounds = normalizeSlice(startV, stopV, stepV, n);
        std::string out;
        if (bounds.step > 0) for (std::int64_t idx = bounds.start; idx < bounds.stop; idx += bounds.step) out += (*container.s)[static_cast<std::size_t>(idx)];
        else for (std::int64_t idx = bounds.start; idx > bounds.stop; idx += bounds.step) out += (*container.s)[static_cast<std::size_t>(idx)];
        return container.k == K::Bytes ? Val::bytes_(std::move(out)) : Val::bytearray_(std::move(out));
    }
    pyError(std::format("TypeError: '{}' object is not subscriptable", container.typeName()));
}

inline ValList iterableToList(Val const& v); // fwd (defined in Builtins section below; needed early by setSliceVal)

// Slice assignment: `container[start:stop:step] = value`. Only `list`
// supports this in Python (tuples/strings are immutable - raises
// TypeError, matching CPython). For step==1 (the common case), this is a
// splice that can change the list's length, e.g. `lst[1:3] = [9, 9, 9, 9]`.
// For any other step (an "extended slice"), the number of elements the
// slice selects must exactly match len(value) - no resizing is allowed
// there, matching CPython's own restriction.
inline void setSliceVal(Val const& container, Val const& startV, Val const& stopV, Val const& stepV, Val const& value) {
    if (container.k == K::Object) {
        setItem(container, Val::slice_({startV, stopV, stepV}), value);
        return;
    }
    if (container.k != K::List) {
        pyError(std::format("TypeError: '{}' object does not support item assignment", container.typeName()));
    }
    std::int64_t n = static_cast<std::int64_t>(container.list->size());
    NormalizedSlice bounds = normalizeSlice(startV, stopV, stepV, n);
    std::int64_t step = bounds.step, lo = bounds.start, hi = bounds.stop;
    if (step > 0 && hi < lo) hi = lo;
    ValList src = iterableToList(value);
    if (step == 1) {
        // Simple splice: replace [lo, hi) with all of `src` (length may differ).
        auto& v = *container.list;
        v.erase(v.begin() + lo, v.begin() + hi);
        v.insert(v.begin() + lo, src.begin(), src.end());
        return;
    }
    // Extended slice: count selected positions and require an exact length match.
    std::vector<std::int64_t> idxs;
    if (step > 0) for (std::int64_t idx = lo; idx < hi; idx += step) idxs.push_back(idx);
    else for (std::int64_t idx = lo; idx > hi; idx += step) idxs.push_back(idx);
    if (idxs.size() != src.size()) {
        pyError(std::format("ValueError: attempt to assign sequence of size {} to extended slice of size {}", src.size(), idxs.size()));
    }
    for (std::size_t i = 0; i < idxs.size(); ++i) (*container.list)[static_cast<std::size_t>(idxs[i])] = src[i];
}

// Slice deletion: `del container[start:stop:step]`. Only `list` supports
// this (matches CPython: tuples/sets/strings are immutable or unordered
// and raise TypeError; dict slicing isn't a meaningful operation at all).
inline void delSliceVal(Val const& container, Val const& startV, Val const& stopV, Val const& stepV) {
    if (container.k == K::Object) {
        delItem(container, Val::slice_({startV, stopV, stepV}));
        return;
    }
    if (container.k != K::List) {
        pyError(std::format("TypeError: '{}' object does not support item deletion", container.typeName()));
    }
    std::int64_t n = static_cast<std::int64_t>(container.list->size());
    NormalizedSlice bounds = normalizeSlice(startV, stopV, stepV, n);
    std::int64_t step = bounds.step, lo = bounds.start, hi = bounds.stop;
    if (step > 0 && hi < lo) hi = lo;
    if (step == 1) {
        auto& v = *container.list;
        v.erase(v.begin() + lo, v.begin() + hi);
        return;
    }
    std::vector<std::int64_t> idxs;
    if (step > 0) for (std::int64_t idx = lo; idx < hi; idx += step) idxs.push_back(idx);
    else for (std::int64_t idx = lo; idx > hi; idx += step) idxs.push_back(idx);
    // Erase in descending index order so earlier erasures don't shift the
    // positions of indices still to be removed.
    std::sort(idxs.begin(), idxs.end(), std::greater<>());
    for (auto idx : idxs) container.list->erase(container.list->begin() + idx);
}

// =======================================================================
// Container / string methods: recv.method(args...) for list/dict/set/str.
// Mutating methods (append, pop, add, update, ...) take recv by reference.
// =======================================================================

inline std::string strStrip(std::string const& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return s.substr(a, b - a);
}

using ValKwArgs = std::vector<std::pair<std::string, Val>>;
inline Val const* findKeyword(ValKwArgs const& kwargs, std::string const& name) {
    for (auto const& entry : kwargs) if (entry.first == name) return &entry.second;
    return nullptr;
}
inline void validateKeywords(ValKwArgs const& kwargs, std::initializer_list<std::string_view> accepted,
                             std::string const& functionName) {
    for (auto const& entry : kwargs) {
        if (std::find(accepted.begin(), accepted.end(), entry.first) == accepted.end())
            pyError(std::format("TypeError: {}() got an unexpected keyword argument '{}'", functionName, entry.first));
    }
}
inline std::string requireByteorder(Val const& value) {
    if (value.k != K::Str)
        pyError(std::format("TypeError: byteorder must be str, not {}", value.typeName()));
    if (*value.s != "big" && *value.s != "little")
        pyError("ValueError: byteorder must be either 'little' or 'big'");
    return *value.s;
}
inline Val intToBytes(Val const& value, std::vector<Val> const& args, ValKwArgs const& kwargs) {
    validateKeywords(kwargs, {"length", "byteorder", "signed"}, "to_bytes");
    if (args.size() > 2)
        pyError(std::format("TypeError: int.to_bytes() takes at most 2 positional arguments ({} given)", args.size()));
    if (!args.empty() && findKeyword(kwargs, "length"))
        pyError("TypeError: to_bytes() got multiple values for argument 'length'");
    if (args.size() > 1 && findKeyword(kwargs, "byteorder"))
        pyError("TypeError: to_bytes() got multiple values for argument 'byteorder'");
    Val lengthValue = !args.empty() ? args[0]
        : findKeyword(kwargs, "length") ? *findKeyword(kwargs, "length") : Val::integer(1);
    Val byteorderValue = args.size() > 1 ? args[1]
        : findKeyword(kwargs, "byteorder") ? *findKeyword(kwargs, "byteorder") : Val::str("big");
    std::string byteorder = requireByteorder(byteorderValue);
    bool isSigned = findKeyword(kwargs, "signed") ? findKeyword(kwargs, "signed")->truthy() : false;
    std::int64_t lengthSigned = indexAsI64(lengthValue, "OverflowError: Python int too large to convert to C ssize_t");
    if (lengthSigned < 0) pyError("OverflowError: can't convert negative int to unsigned");
    std::uint64_t length64 = static_cast<std::uint64_t>(lengthSigned);
    std::size_t maxBytes = std::string().max_size();
    if (length64 > static_cast<std::uint64_t>(maxBytes) ||
        length64 > static_cast<std::uint64_t>(INT64_MAX / 8))
        pyError("OverflowError: int too big to convert");
    std::size_t length = static_cast<std::size_t>(length64);
    BigInt integer = value.asBigInt();
    if (!isSigned && integer.neg)
        pyError("OverflowError: can't convert negative int to unsigned");
    BigInt magnitude = integer; magnitude.neg = false;
    if (length == 0) {
        if (!magnitude.isZero()) pyError("OverflowError: int too big to convert");
        return Val::bytes_("");
    }
    std::size_t bitLimit = length * 8u;
    std::size_t magnitudeBits = magnitude.bitLength();
    if (isSigned) {
        if (integer.neg) {
            if (magnitudeBits > bitLimit) pyError("OverflowError: int too big to convert");
            if (magnitudeBits == bitLimit) {
                // The signed negative boundary is exactly -2^(8*n-1);
                // recognize that one power-of-two magnitude without
                // allocating another potentially enormous BigInt.
                std::size_t signBit = bitLimit - 1;
                std::size_t signLimb = signBit / 32;
                std::uint32_t signMask = std::uint32_t{1} << (signBit % 32);
                bool exactMinimum = magnitude.limbs.size() == signLimb + 1 &&
                                    magnitude.limbs[signLimb] == signMask;
                for (std::size_t i = 0; exactMinimum && i < signLimb; ++i)
                    exactMinimum = magnitude.limbs[i] == 0;
                if (!exactMinimum) pyError("OverflowError: int too big to convert");
            }
        } else if (magnitudeBits >= bitLimit) {
            pyError("OverflowError: int too big to convert");
        }
    } else if (magnitudeBits > bitLimit) {
        pyError("OverflowError: int too big to convert");
    }
    std::string bytes(length, '\0'); // initially little-endian
    for (std::size_t i = 0; i < length && !magnitude.isZero(); ++i) {
        std::uint32_t remainder = 0;
        magnitude = BigInt::divmodSmall(magnitude, 256, remainder);
        bytes[i] = static_cast<char>(remainder);
    }
    if (!magnitude.isZero()) pyError("OverflowError: int too big to convert");
    if (integer.neg) {
        unsigned carry = 1;
        for (char& raw : bytes) {
            unsigned byte = (static_cast<unsigned char>(~raw)) + carry;
            raw = static_cast<char>(byte & 0xFFu);
            carry = byte >> 8;
            if (!carry) break;
        }
    }
    if (byteorder == "big") std::reverse(bytes.begin(), bytes.end());
    return Val::bytes_(std::move(bytes));
}
inline Val intFromBytes(Val const& data, Val const& byteorderValue, bool isSigned) {
    std::string bytes;
    if (data.k == K::Bytes || data.k == K::ByteArray) {
        bytes = *data.s;
    } else {
        if (data.k == K::Str) pyError("TypeError: cannot convert 'str' object to bytes");
        ValList items = iterableToList(data);
        bytes.reserve(items.size());
        for (Val const& item : items)
            bytes.push_back(static_cast<char>(byteValueAsI64(item, "ValueError: bytes must be in range(0, 256)")));
    }
    std::string byteorder = requireByteorder(byteorderValue);
    bool negative = isSigned && !bytes.empty() &&
        ((static_cast<unsigned char>(byteorder == "big" ? bytes.front() : bytes.back()) & 0x80u) != 0);
    if (negative) {
        unsigned carry = 1;
        for (std::size_t i = 0; i < bytes.size() && carry; ++i) {
            std::size_t index = byteorder == "big" ? bytes.size() - 1 - i : i;
            unsigned byte = (static_cast<unsigned char>(~bytes[index])) + carry;
            bytes[index] = static_cast<char>(byte & 0xFFu);
            carry = byte >> 8;
        }
    }
    BigInt result;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        std::size_t index = byteorder == "big" ? i : bytes.size() - 1 - i;
        result = BigInt::addSmall(BigInt::mulSmall(result, 256), static_cast<unsigned char>(bytes[index]));
    }
    result.neg = negative && !result.isZero();
    return Val::bigint_(std::move(result));
}
inline Val intFromBytesCall(std::vector<Val> const& args, ValKwArgs const& kwargs) {
    validateKeywords(kwargs, {"bytes", "byteorder", "signed"}, "from_bytes");
    if (args.size() > 2)
        pyError(std::format("TypeError: from_bytes() takes at most 2 positional arguments ({} given)", args.size()));
    if (!args.empty() && findKeyword(kwargs, "bytes"))
        pyError("TypeError: from_bytes() got multiple values for argument 'bytes'");
    if (args.size() > 1 && findKeyword(kwargs, "byteorder"))
        pyError("TypeError: from_bytes() got multiple values for argument 'byteorder'");
    Val const* data = !args.empty() ? &args[0] : findKeyword(kwargs, "bytes");
    if (!data) pyError("TypeError: from_bytes() missing required argument 'bytes' (pos 1)");
    Val byteorder = args.size() > 1 ? args[1]
        : findKeyword(kwargs, "byteorder") ? *findKeyword(kwargs, "byteorder") : Val::str("big");
    bool isSigned = findKeyword(kwargs, "signed") ? findKeyword(kwargs, "signed")->truthy() : false;
    return intFromBytes(*data, byteorder, isSigned);
}
inline Val intFromBytesCallForType(std::string const& className, std::vector<Val> const& args,
                                   ValKwArgs const& kwargs) {
    Val value = intFromBytesCall(args, kwargs);
    return className == "bool" ? Val::boolean(value.truthy()) : value;
}
inline Val intToBytesCallForType(std::vector<Val> const& args, ValKwArgs const& kwargs) {
    if (args.empty()) pyError("TypeError: unbound method int.to_bytes() needs an argument");
    Val self = unwrapEnumPrimitive(args.front());
    if (self.k != K::Int && self.k != K::Bool && self.k != K::BigInt)
        pyError(std::format("TypeError: descriptor 'to_bytes' for 'int' objects doesn't apply to a '{}' object", self.typeName()));
    std::vector<Val> methodArgs(args.begin() + 1, args.end());
    return intToBytes(self, methodArgs, kwargs);
}
inline Val callVal(Val const& f, std::vector<Val> args, std::vector<std::pair<std::string, Val>> kwargs); // fwd (defined below; needed early by methodCall's .sort(key=...))
inline void sortListByKeyInPlace(ValList& xs, Val const& keyFn, bool reverse); // fwd (defined below, next to sortedVal)
inline std::string applyFormatSpec(Val const& v, std::string const& spec); // fwd (defined below; needed early by methodCall's .format())

// `"...{}...{0}...{name}...".format(*args, **kwargs)` - supports
// auto-numbered (`{}`), explicit-positional (`{0}`, `{1}`), and keyword
// (`{name}`) replacement fields, each with an optional `:format_spec`
// (reusing the exact same format-spec mini-language f-strings already
// use). Auto-numbering and explicit indexing cannot be mixed within one
// call (matches CPython's own `ValueError` for that). Attribute/index
// access within a field (`{0.attr}`, `{0[key]}`) is not supported - a
// disclosed, deliberate narrowing (this engine has no general attribute
// access), nor is the `!conv` conversion flag form (`{!r}`) - use the
// already-supported f-string form for those.
inline std::string strFormatMethod(std::string const& tmpl, std::vector<Val> const& args, ValKwArgs const& kwargs) {
    std::string out;
    std::size_t autoIdx = 0;
    bool usedAuto = false, usedExplicit = false;
    for (std::size_t idx = 0; idx < tmpl.size(); ++idx) {
        char c = tmpl[idx];
        if (c == '{' && idx + 1 < tmpl.size() && tmpl[idx + 1] == '{') { out += '{'; ++idx; continue; }
        if (c == '}' && idx + 1 < tmpl.size() && tmpl[idx + 1] == '}') { out += '}'; ++idx; continue; }
        if (c != '{') { out += c; continue; }
        std::size_t close = tmpl.find('}', idx);
        if (close == std::string::npos) pyError("ValueError: Single '{' encountered in format string");
        std::string field = tmpl.substr(idx + 1, close - idx - 1);
        idx = close;
        std::string key = field;
        std::string spec;
        auto colonPos = field.find(':');
        if (colonPos != std::string::npos) { key = field.substr(0, colonPos); spec = field.substr(colonPos + 1); }
        Val const* v = nullptr;
        if (key.empty()) {
            if (usedExplicit) pyError("ValueError: cannot switch from manual field specification to automatic field numbering");
            usedAuto = true;
            if (autoIdx >= args.size()) pyError("IndexError: Replacement index " + std::to_string(autoIdx) + " out of range for positional args tuple");
            v = &args[autoIdx++];
        } else if (!key.empty() && std::isdigit(static_cast<unsigned char>(key[0]))) {
            if (usedAuto) pyError("ValueError: cannot switch from automatic field numbering to manual field specification");
            usedExplicit = true;
            std::size_t n = static_cast<std::size_t>(std::stoll(key));
            if (n >= args.size()) pyError("IndexError: Replacement index " + std::to_string(n) + " out of range for positional args tuple");
            v = &args[n];
        } else {
            for (auto const& kv : kwargs) if (kv.first == key) { v = &kv.second; break; }
            if (!v) pyErrorKeyError(Val::str(key));
        }
        out += applyFormatSpec(*v, spec);
    }
    return out;
}
// Full C3 linearization (the exact algorithm real CPython uses for
// `__mro__`) of `className`'s base hierarchy, memoized process-wide (a
// class hierarchy is fixed at program start - every ClassRegister
// statement runs once, before any class is ever used - so computing each
// class's MRO once, on first need, and caching it is always correct and
// avoids recomputing it on every single method lookup). An unknown class
// name (not present in classRegistry() - e.g. because it's the synthetic
// root beyond a class with no explicit base) linearizes to just itself.
// Reference-stability note: std::unordered_map never invalidates
// existing element references on insertion (only iterators), so it's
// safe to hold `cache.emplace(...)`'s returned reference across the
// recursive `classMRO(b)` calls made while still building this entry.
inline std::vector<std::string> const& classMRO(std::string const& className) {
    static std::unordered_map<std::string, std::vector<std::string>> cache;
    auto cit = cache.find(className);
    if (cit != cache.end()) return cit->second;
    auto it = classRegistry().find(className);
    if (it == classRegistry().end() || it->second.bases.empty()) {
        return cache.emplace(className, std::vector<std::string>{className}).first->second;
    }
    std::vector<std::vector<std::string>> sequences;
    for (auto const& b : it->second.bases) sequences.push_back(classMRO(b));
    sequences.push_back(it->second.bases);
    std::vector<std::string> result{className};
    while (true) {
        sequences.erase(std::remove_if(sequences.begin(), sequences.end(),
                                        [](auto const& s) { return s.empty(); }),
                         sequences.end());
        if (sequences.empty()) break;
        std::string candidate;
        bool found = false;
        for (auto const& seq : sequences) {
            candidate = seq.front();
            bool inTail = false;
            for (auto const& seq2 : sequences) {
                if (std::find(seq2.begin() + 1, seq2.end(), candidate) != seq2.end()) { inTail = true; break; }
            }
            if (!inTail) { found = true; break; }
        }
        if (!found) {
            pyError("TypeError: Cannot create a consistent method resolution order (MRO) for bases of class '" + className + "'");
        }
        result.push_back(candidate);
        for (auto& seq : sequences) {
            auto pos = std::find(seq.begin(), seq.end(), candidate);
            if (pos != seq.end()) seq.erase(pos);
        }
    }
    return cache.emplace(className, std::move(result)).first->second;
}
// Returns the real, CPython-matching set of slot-restricted attribute
// names for `className`, or `std::nullopt` if instances of this class
// have a real `__dict__` (no restriction applies) - exactly replicating
// CPython's actual rule: a class's instances get `__dict__` (and so can
// receive ANY attribute name, not just declared slots) unless EVERY
// class in its full MRO (except the implicit root `object`) explicitly
// declares `__slots__`. The moment even ONE ancestor doesn't declare
// `__slots__` (the overwhelmingly common case - most Python classes
// don't use `__slots__` at all), the whole hierarchy gets a `__dict__`
// and this correctly returns `nullopt`, matching the verified-against-
// CPython behavior in this fix's regression test (`class B(A): pass`
// with only `A` slotted still accepts arbitrary attributes on `B`
// instances). When it DOES apply, the result is the union of every
// class's own `slotNames` across the whole MRO (a subclass can both use
// its parent's slots AND declare its own additional ones). Memoized the
// same way `classMRO` is, for the same "class hierarchies are fixed
// after start-up" reason.
// Implements CPython's implicit hash-slot rule without needing a separate
// class-creation flag: walking the MRO, an explicit callable `__hash__`
// wins; otherwise the first class that declares `__eq__` (or an explicit
// `__hash__ = None`) disables hashing and masks every base implementation.
inline bool classHashDisabledByEq(std::string const& className) {
    for (auto const& cur : classMRO(className)) {
        auto it = classRegistry().find(cur);
        if (it == classRegistry().end()) continue;
        if (it->second.methods.find("__hash__") != it->second.methods.end()) return false;
        if (auto attr = it->second.classAttrs.find("__hash__"); attr != it->second.classAttrs.end()) {
            if (attr->second.k == K::None) return true;
            // Non-None class-level hash values are not a supported method
            // representation in this compiler; do not let a base hash
            // silently override the explicit declaration.
            return false;
        }
        if (it->second.methods.find("__eq__") != it->second.methods.end()) return true;
    }
    return false;
}
inline std::optional<std::unordered_set<std::string>> const& effectiveSlotNames(std::string const& className) {
    static std::unordered_map<std::string, std::optional<std::unordered_set<std::string>>> cache;
    auto cit = cache.find(className);
    if (cit != cache.end()) return cit->second;
    std::unordered_set<std::string> merged;
    bool allSlotted = true;
    for (auto const& cur : classMRO(className)) {
        auto it = classRegistry().find(cur);
        if (it == classRegistry().end()) continue; // synthetic root beyond a base-less class - contributes nothing, doesn't disqualify
        if (!it->second.slotNames.has_value()) { allSlotted = false; break; }
        merged.insert(it->second.slotNames->begin(), it->second.slotNames->end());
    }
    std::optional<std::unordered_set<std::string>> result;
    if (allSlotted) result = std::move(merged);
    return cache.emplace(className, std::move(result)).first->second;
}
// Walks `className`'s full C3 method-resolution order (supports multiple
// inheritance/diamonds, not just a single chain), returning the first
// matching method found (a more-derived class's own method always
// shadows a less-derived one of the same name, exactly like CPython's
// MRO), or nullptr if no class in the MRO defines it. Defined here
// (rather than up alongside ClassInfo/classRegistry()) because
// dereferencing a `ValFunc` forces `std::function<Val(...)>` to be fully
// instantiated, which needs `Val` to already be a complete type - see
// the comment left in ClassInfo's section above.
inline ValFunc const* findMethod(std::string const& className, std::string const& methodName,
                                  std::string* outOwner) {
    for (auto const& cur : classMRO(className)) {
        auto it = classRegistry().find(cur);
        if (it == classRegistry().end()) continue;
        auto mit = it->second.methods.find(methodName);
        if (mit != it->second.methods.end()) { if (outOwner) *outOwner = cur; return &mit->second; }
    }
    return nullptr;
}
inline ValFunc const* exceptionBaseMethod(std::string const& methodName) {
    // Minimal BaseException methods needed for correct custom subclass
    // behavior when `super()` reaches a builtin exception base that is not
    // itself represented by a user ClassInfo entry. Stored in static
    // std::functions so callers can safely retain their returned pointer.
    static const std::unordered_map<std::string, ValFunc> methods = [] {
        std::unordered_map<std::string, ValFunc> m;
        m.emplace("__init__", [](std::vector<Val> args, ValKwArgs kwargs) -> Val {
            if (!kwargs.empty()) pyError("TypeError: BaseException() takes no keyword arguments");
            if (args.empty() || args[0].k != K::Exception) pyError("TypeError: descriptor '__init__' requires a 'BaseException' object");
            Val self = args[0];
            if (!self.dict) pyError("RuntimeError: exception instance has no attribute dictionary");
            ValList initialArgs;
            initialArgs.reserve(args.size() - 1);
            for (std::size_t i = 1; i < args.size(); ++i) initialArgs.push_back(std::move(args[i]));
            self.dict->set(Val::str("args"), Val::tuple_(std::move(initialArgs)));
            return Val::none();
        });
        m.emplace("__str__", [](std::vector<Val> args, ValKwArgs kwargs) -> Val {
            (void)kwargs;
            if (args.empty() || args[0].k != K::Exception) pyError("TypeError: descriptor '__str__' requires a 'BaseException' object");
            return Val::str(excStrFromArgs(args[0].excType(), excArgsOf(args[0])));
        });
        m.emplace("__repr__", [](std::vector<Val> args, ValKwArgs kwargs) -> Val {
            (void)kwargs;
            if (args.empty() || args[0].k != K::Exception) pyError("TypeError: descriptor '__repr__' requires a 'BaseException' object");
            Val const& self = args[0];
            std::vector<Val> excArgs = excArgsOf(self);
            std::string out = self.excType() + "(";
            for (std::size_t i = 0; i < excArgs.size(); ++i) {
                if (i) out += ", ";
                out += toRepr(excArgs[i]);
            }
            return Val::str(out + ")");
        });
        return m;
    }();
    auto it = methods.find(methodName);
    return it == methods.end() ? nullptr : &it->second;
}
inline Val const* findClassAttr(std::string const& className, std::string const& name) {
    for (auto const& cur : classMRO(className)) {
        auto it = classRegistry().find(cur);
        if (it == classRegistry().end()) continue;
        auto ait = it->second.classAttrs.find(name);
        if (ait != it->second.classAttrs.end()) return &ait->second;
    }
    return nullptr;
}
// Like findMethod, but looks a property setter up in each MRO class's
// separate `propertySetterMethods` map (see ClassInfo's comment on why
// it isn't merged into `methods`) - used by `setAttr` for `obj.name =
// value` when `name` names a `@property` of the instance's class.
inline ValFunc const* findSetter(std::string const& className, std::string const& name) {
    for (auto const& cur : classMRO(className)) {
        auto it = classRegistry().find(cur);
        if (it == classRegistry().end()) continue;
        auto mit = it->second.propertySetterMethods.find(name);
        if (mit != it->second.propertySetterMethods.end()) return &mit->second;
    }
    return nullptr;
}
// True when `name` is a `@property` anywhere in `className`'s MRO (a
// data descriptor - must be checked, and take priority over the
// instance's own attribute dict, before any plain attribute read/write -
// see `getAttr`/`setAttr`).
inline bool classHasProperty(std::string const& className, std::string const& name) {
    for (auto const& cur : classMRO(className)) {
        auto it = classRegistry().find(cur);
        if (it != classRegistry().end() && it->second.properties.count(name)) return true;
    }
    return false;
}
// Like findMethod, but starts the search one step *after* `definingClassName`
// in `instanceClassName`'s MRO - used for `super().method(...)`, which
// must skip every class up to and including the one the currently-
// executing method is lexically defined in, then resolve cooperatively
// along the *actual instance's* full MRO (matching real CPython's
// `super()` semantics for multiple inheritance/diamonds, not just a
// single static base chain). If `definingClassName` isn't found in
// `instanceClassName`'s own MRO (e.g. a method called via an unrelated
// instance), falls back to `definingClassName`'s own MRO (excluding
// itself) so single-inheritance code keeps working exactly as before.
inline ValFunc const* findMethodFromBase(std::string const& instanceClassName, std::string const& definingClassName,
                                          std::string const& methodName) {
    auto const& mro = classMRO(instanceClassName);
    auto pos = std::find(mro.begin(), mro.end(), definingClassName);
    std::vector<std::string> const* searchMro = &mro;
    std::size_t startIdx = 0;
    if (pos != mro.end()) {
        startIdx = static_cast<std::size_t>(pos - mro.begin()) + 1;
    } else {
        searchMro = &classMRO(definingClassName);
        startIdx = 1; // skip definingClassName itself (always searchMro[0])
    }
    for (std::size_t i = startIdx; i < searchMro->size(); ++i) {
        auto it = classRegistry().find((*searchMro)[i]);
        if (it == classRegistry().end()) continue;
        auto mit = it->second.methods.find(methodName);
        if (mit != it->second.methods.end()) return &mit->second;
    }
    if (excIsA(instanceClassName, "BaseException")) return exceptionBaseMethod(methodName);
    return nullptr;
}
inline bool classIsA(std::string const& className, std::string const& target) {
    if (className == target) return true;
    for (auto const& c : classMRO(className)) if (c == target) return true;
    return false;
}

inline Val methodCall(Val& recv, std::string const& name, std::vector<Val>& args, ValKwArgs const& kwargs = {}) {
    auto argOr = [&](std::size_t idx, Val fallback) { return idx < args.size() ? args[idx] : fallback; };
    auto kwBool = [&](char const* kwName, bool fallback) {
        for (auto const& kv : kwargs) if (kv.first == kwName) return kv.second.truthy();
        return fallback;
    };
    auto kwGet = [&](char const* kwName) -> Val const* {
        for (auto const& kv : kwargs) if (kv.first == kwName) return &kv.second;
        return nullptr;
    };

    if (recv.k == K::Slice && name == "indices") {
        Val method = getAttr(recv, name);
        return callVal(method, args, kwargs);
    }
    if (recv.k == K::Iterator) {
        if (name == "send" && recv.genSendFn) {
            if (!kwargs.empty()) pyError("TypeError: generator.send() takes no keyword arguments");
            if (args.size() != 1) pyError(std::format(
                "TypeError: generator.send() takes exactly one argument ({} given)", args.size()));
            return (*recv.genSendFn)(args[0]);
        }
        if (name == "__iter__" && args.empty() && kwargs.empty()) return recv;
        if (name == "__next__" && args.empty() && kwargs.empty()) return nextBuiltin(recv);
    }
    if (recv.k == K::Object && recv.asyncGen) {
        if (name == "__aiter__" && args.empty() && kwargs.empty()) return recv;
        if (name == "__anext__" && args.empty() && kwargs.empty()) return asyncGenAnext(recv);
        if (name == "asend") {
            if (!kwargs.empty()) pyError("TypeError: async_generator.asend() takes no keyword arguments");
            if (args.size() != 1) pyError(std::format(
                "TypeError: async_generator.asend() takes exactly one argument ({} given)", args.size()));
            return asyncGenAsend(recv, args[0]);
        }
    }

    // `ClassName.method(...)` - calling a method THROUGH THE CLASS
    // itself rather than through an instance (e.g. the `itertools.chain.
    // from_iterable(...)` idiom, or the classic `ClassName.
    // some_staticmethod(...)` pattern). A `@staticmethod` is called
    // exactly as written, with no implicit first argument. A
    // `@classmethod` gets the class name (as a plain string - this
    // engine's disclosed `cls`-is-a-string narrowing, same as calling
    // one through an instance - see the `K::Object` branch below) passed
    // as its first argument. An ordinary (non-static/class) method
    // accessed this way is real Python's "unbound method call" form
    // (`ClassName.method(an_instance, *rest)` - the instance is simply
    // the method's already-explicit first positional argument, with NO
    // implicit self-binding), supported here for completeness by just
    // calling it exactly as given.
    if (recv.k == K::Type) {
        std::string const& full = recv.className();
        static std::string const kTypePrefix = "__main__.";
        std::string cls = full.rfind(kTypePrefix, 0) == 0 ? full.substr(kTypePrefix.size()) : full;
        if ((cls == "int" || cls == "bool") && name == "from_bytes") return intFromBytesCallForType(cls, args, kwargs);
        if ((cls == "int" || cls == "bool") && name == "to_bytes") return intToBytesCallForType(args, kwargs);
        if (ValFunc const* m = findMethod(cls, name)) {
            auto const& info = classRegistry().at(cls);
            if (info.staticMethods.count(name)) return (*m)(args, kwargs);
            if (info.classMethods.count(name)) {
                std::vector<Val> boundArgs; boundArgs.reserve(args.size() + 1);
                boundArgs.push_back(Val::str(cls));
                for (auto& a : args) boundArgs.push_back(a);
                return (*m)(std::move(boundArgs), kwargs);
            }
            return (*m)(args, kwargs);
        }
        if (Val const* ca = findClassAttr(cls, name)) { Val callee = *ca; return callVal(callee, args, kwargs); }
        pyError(std::format("AttributeError: type object '{}' has no attribute '{}'", cls, name));
    }

    if (recv.k == K::Object) {
        // `obj.method(args)` on a class instance: walk the single-
        // inheritance base chain (see findMethod) for the first class
        // that defines `name`, and call it with `recv` prepended as the
        // explicit `self` first argument (there's no special binding -
        // `self` is just an ordinary parameter, per this engine's
        // design). An attribute that exists in the instance's own dict
        // but isn't callable (e.g. `obj.x(...)` where `x` was set via
        // `self.x = 5`) is dispatched through `callVal` instead, which
        // raises the correct CPython-shaped "object is not callable"
        // TypeError rather than mis-reporting it as a missing attribute.
        // A `@property` getter is a data descriptor - checked (and wins
        // over the instance's own attribute dict, matching `getAttr`'s
        // own priority order) before anything else. `obj.name(args)`
        // where `name` is a property means "read the property, then call
        // whatever value it returns with `args`" in real Python - NOT
        // "call the getter method with `args` appended" (the getter
        // itself only ever takes `self`) - so this reads the property via
        // the ordinary zero-arg getAttr path, then dispatches the call
        // through callVal like any other callable value.
        if (classHasProperty(recv.className(), name)) {
            Val propVal = getAttr(recv, name);
            return callVal(propVal, args, kwargs);
        }
        if (auto f = recv.dict->find(Val::str(name))) {
            Val callee = (*recv.dict)[*f].second;
            return callVal(callee, args, kwargs);
        }
        {
            std::string owner;
            if (ValFunc const* m = findMethod(recv.className(), name, &owner)) {
                auto const& info = classRegistry().at(owner);
                if (info.staticMethods.count(name)) {
                    // `@staticmethod` - called exactly like a plain
                    // function, no implicit first argument at all.
                    return (*m)(args, kwargs);
                }
                std::vector<Val> boundArgs; boundArgs.reserve(args.size() + 1);
                if (info.classMethods.count(name)) {
                    // `@classmethod` - the first parameter (conventionally
                    // named `cls`) gets the *class name as a plain string*,
                    // not a real class/type object (this engine has no
                    // such model) - a disclosed narrowing: code that does
                    // `cls()` to construct a new instance, `cls.CONST`, or
                    // `isinstance(x, cls)` inside a classmethod body is
                    // not supported. `cls == "TheClassName"` and printing/
                    // using it as a plain label both work. Deliberately
                    // `recv.className()` (the receiver's ACTUAL runtime
                    // class), not `owner` (the class whose body the
                    // method was textually found in while walking the
                    // base chain) - matching CPython's own classmethod
                    // binding rule (`cls` is always `type(obj)` when
                    // called via an instance, so an overridden-or-not
                    // inherited classmethod still sees the real subclass
                    // when invoked through a subclass instance).
                    boundArgs.push_back(Val::str(recv.className()));
                } else {
                    boundArgs.push_back(recv);
                }
                for (auto& a : args) boundArgs.push_back(a);
                return (*m)(std::move(boundArgs), kwargs);
            }
        }
        // No method/attribute found anywhere in the MRO - last resort,
        // before giving up: if `recv` is an `IntEnum`/`StrEnum` member,
        // real Python would have found this as an ordinary inherited
        // `int`/`str` method (e.g. `Suit.HEARTS.upper()`) since those
        // really do multiply-inherit from the primitive type. Retry the
        // same call against the unwrapped `.value` instead of failing -
        // a no-op (falls straight through to the AttributeError below)
        // for a plain `Enum` member or any ordinary, non-enum object.
        {
            Val prim = unwrapEnumPrimitive(recv);
            if (prim.k != recv.k) return methodCall(prim, name, args, kwargs);
        }
        // Every real Python object - even one whose class defines NO
        // dunders of its own at all - still inherits real, directly
        // callable `object.__eq__`/`__ne__`/`__repr__`/`__str__`/
        // `__hash__` methods from `object` itself; calling them
        // explicitly as `instance.__eq__(other)` (rather than through the
        // `==`/`repr()`/etc. OPERATORS, which this engine's `valEq`/
        // `toRepr`/etc. already handle correctly via their own built-in
        // fallback behavior even with no class method registered) is
        // rare in real code but fully legal - confirmed via direct
        // CPython testing this previously raised a wrong `AttributeError`
        // instead. These exactly match CPython's real `object.__eq__`/
        // `__ne__` semantics (identity-based, returning the real
        // `NotImplemented` sentinel - NOT `False`/`True` - for anything
        // that isn't a perfect identity match, so `a.__eq__(b)` for two
        // unequal instances is `NotImplemented`, not `False`; only the
        // `==` OPERATOR itself, via `valEq`'s two-way-dispatch fallback,
        // ultimately resolves that down to the observable `False`) rather
        // than a simplified always-True/False stand-in.
        if (name == "__eq__" && args.size() == 1) {
            return isIdentical(recv, args[0]) ? Val::boolean(true) : Val::notImplemented();
        }
        if (name == "__ne__" && args.size() == 1) {
            if (isIdentical(recv, args[0])) return Val::boolean(false);
            return Val::notImplemented();
        }
        if (name == "__repr__" && args.empty()) return Val::str(toRepr(recv));
        if (name == "__str__" && args.empty()) return Val::str(toStr(recv));
        if (name == "__hash__" && classHashDisabledByEq(recv.className()))
            return callVal(Val::none(), args, kwargs);
        if (name == "__hash__" && args.empty()) return Val::integer(static_cast<std::int64_t>(valHash(recv)));
        pyError(std::format("AttributeError: '{}' object has no attribute '{}'", recv.className(), name));
    }
    if (recv.k == K::Exception) {
        std::string const cls = recv.excType();
        // Custom exception classes are genuine registered classes for
        // method lookup, while the instance itself remains K::Exception
        // so `except` and `isinstance` keep using exception semantics.
        if (classHasProperty(cls, name)) {
            Val propVal = getAttr(recv, name);
            return callVal(propVal, args, kwargs);
        }
        if (recv.dict) {
            if (auto f = recv.dict->find(Val::str(name))) {
                Val callee = (*recv.dict)[*f].second;
                return callVal(callee, args, kwargs);
            }
        }
        std::string owner;
        if (ValFunc const* m = findMethod(cls, name, &owner)) {
            auto const& info = classRegistry().at(owner);
            if (info.staticMethods.count(name)) return (*m)(args, kwargs);
            std::vector<Val> boundArgs; boundArgs.reserve(args.size() + 1);
            if (info.classMethods.count(name)) boundArgs.push_back(Val::str(cls));
            else boundArgs.push_back(recv);
            for (auto& a : args) boundArgs.push_back(a);
            return (*m)(std::move(boundArgs), kwargs);
        }
        if (ValFunc const* base = exceptionBaseMethod(name)) {
            std::vector<Val> boundArgs; boundArgs.reserve(args.size() + 1);
            boundArgs.push_back(recv);
            for (auto& a : args) boundArgs.push_back(a);
            return (*base)(std::move(boundArgs), kwargs);
        }
        pyError(std::format("AttributeError: '{}' object has no attribute '{}'", cls, name));
    }
    if (recv.k == K::List) {
        if (name == "append") { recv.list->push_back(args.at(0)); return Val::none(); }
        if (name == "extend") {
            Val const& source = args.at(0);
            if (source.k == K::List && source.list.get() == recv.list.get()) {
                ValList copy = *recv.list;
                recv.list->insert(recv.list->end(), copy.begin(), copy.end());
                return Val::none();
            }
            Val iterator = iterBuiltin(source);
            for (;;) {
                Val item;
                try { item = nextBuiltin(iterator); }
                catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) return Val::none(); throw; }
                recv.list->push_back(std::move(item));
            }
        }
        if (name == "insert") { std::int64_t idx = indexAsI64(args.at(0), "OverflowError: Python int too large to convert to C ssize_t"); auto& l = *recv.list;
            idx = std::max<std::int64_t>(0, std::min<std::int64_t>(idx, static_cast<std::int64_t>(l.size())));
            l.insert(l.begin() + idx, args.at(1)); return Val::none(); }
        if (name == "pop") {
            auto& l = *recv.list;
            if (l.empty()) pyError("IndexError: pop from empty list");
            std::int64_t idx = args.empty() ? static_cast<std::int64_t>(l.size()) - 1 : indexAsI64(args[0], "OverflowError: Python int too large to convert to C ssize_t");
            if (idx < 0) idx += static_cast<std::int64_t>(l.size());
            if (idx < 0 || idx >= static_cast<std::int64_t>(l.size())) pyError("IndexError: pop index out of range");
            Val v = l[static_cast<std::size_t>(idx)];
            l.erase(l.begin() + idx);
            return v;
        }
        if (name == "remove") { auto& l = *recv.list;
            for (std::size_t idx = 0; idx < l.size(); ++idx) if (valEq(l[idx], args.at(0))) { l.erase(l.begin() + static_cast<long>(idx)); return Val::none(); }
            pyError("ValueError: list.remove(x): x not in list"); }
        if (name == "index") { auto& l = *recv.list;
            for (std::size_t idx = 0; idx < l.size(); ++idx) if (valEq(l[idx], args.at(0))) return Val::integer(static_cast<std::int64_t>(idx));
            pyError("ValueError: not in list"); }
        if (name == "count") { std::int64_t c = 0; for (auto& e : *recv.list) if (valEq(e, args.at(0))) c++; return Val::integer(c); }
        if (name == "sort") {
            if (Val const* keyFn = kwGet("key")) {
                sortListByKeyInPlace(*recv.list, *keyFn, kwBool("reverse", false));
            } else if (kwBool("reverse", false)) {
                // See `sortedVal`'s comment for why this must be a direct
                // stable descending sort, not ascending-then-reverse.
                std::stable_sort(recv.list->begin(), recv.list->end(), [](Val const& a, Val const& b){ return opLt(b,a); });
            } else {
                std::stable_sort(recv.list->begin(), recv.list->end(), [](Val const& a, Val const& b){ return opLt(a,b); });
            }
            return Val::none(); }
        if (name == "reverse") { std::reverse(recv.list->begin(), recv.list->end()); return Val::none(); }
        if (name == "clear") { recv.list->clear(); return Val::none(); }
        if (name == "copy") { return Val::list_(*recv.list); }
    }
    if (recv.k == K::Dict) {
        if (name == "get") { auto f = recv.dict->find(args.at(0)); return f ? (*recv.dict)[*f].second : argOr(1, Val::none()); }
        if (name == "keys") return makeDictView(recv, "keys");
        if (name == "values") return makeDictView(recv, "values");
        if (name == "items") return makeDictView(recv, "items");
        if (name == "update") {
            if (args.size() > 1) pyError(std::format("TypeError: update expected at most 1 argument, got {}", args.size()));
            if (!args.empty()) dictInitFrom(*recv.dict, args.at(0));
            for (auto const& kv : kwargs) recv.dict->set(Val::str(kv.first), kv.second);
            return Val::none();
        }
        if (name == "pop") { auto f = recv.dict->find(args.at(0));
            if (f) { Val v = (*recv.dict)[*f].second; recv.dict->erase(args.at(0)); return v; }
            if (args.size() > 1) return args[1];
            pyErrorKeyError(args.at(0)); }
        if (name == "setdefault") { auto f = recv.dict->find(args.at(0)); if (f) return (*recv.dict)[*f].second;
            Val def = argOr(1, Val::none()); recv.dict->set(args.at(0), def); return def; }
        if (name == "clear") { recv.dict->clear(); return Val::none(); }
        if (name == "copy") { return Val::dict_(*recv.dict); }
    }
    if (recv.k == K::Set || recv.k == K::FrozenSet) {
        // Mutating methods only exist on a plain (mutable) `set` - calling
        // one on a `frozenset` raises the same AttributeError real Python
        // does (a frozenset object genuinely has no such attribute at
        // all).
        if (name == "add" || name == "remove" || name == "discard" || name == "clear" ||
            name == "update" || name == "pop" || name == "symmetric_difference_update" ||
            name == "intersection_update" || name == "difference_update") {
            if (recv.k == K::FrozenSet) pyError(std::format("AttributeError: 'frozenset' object has no attribute '{}'", name));
            if (name == "add") { recv.dict->set(args.at(0), Val::none()); return Val::none(); }
            if (name == "remove") { if (!recv.dict->erase(args.at(0))) pyErrorKeyError(args.at(0)); return Val::none(); }
            if (name == "discard") { recv.dict->erase(args.at(0)); return Val::none(); }
            if (name == "clear") { recv.dict->clear(); return Val::none(); }
            if (name == "update") {
                for (Val const& source : args) {
                    Val iterator = iterBuiltin(source);
                    for (;;) {
                        Val item;
                        try { item = nextBuiltin(iterator); }
                        catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) break; throw; }
                        recv.dict->set(item, Val::none());
                    }
                }
                return Val::none();
            }
            if (name == "pop") {
                if (recv.dict->empty()) pyError("KeyError: 'pop from an empty set'");
                Val first = recv.dict->entries.front().first;
                recv.dict->erase(first);
                return first;
            }
        }
        // `K::Set` stays `set`; `K::FrozenSet` stays `frozenset` - every
        // one of these derived-set operations preserves the receiver's
        // own kind, matching real Python (`frozenset(...).union(...)`
        // returns another `frozenset`, not a plain `set`).
        K outKind = recv.k;
        if (name == "copy") { auto d = std::make_shared<ValDict>(*recv.dict); Val v; v.k = outKind; v.dict = std::move(d); return v; }
        if (name == "union") {
            auto d = std::make_shared<ValDict>(*recv.dict);
            for (auto const& a : args) for (auto const& kv : *a.dict) d->set(kv.first, Val::none());
            Val v; v.k = outKind; v.dict = std::move(d); return v;
        }
        if (name == "intersection") {
            auto d = std::make_shared<ValDict>();
            d->isSet = true;
            for (auto const& kv : *recv.dict) if (args.at(0).dict->find(kv.first)) d->pushUnique(kv.first, Val::none());
            Val v; v.k = outKind; v.dict = std::move(d); return v;
        }
        if (name == "difference") {
            auto d = std::make_shared<ValDict>();
            d->isSet = true;
            for (auto const& kv : *recv.dict) if (!args.at(0).dict->find(kv.first)) d->pushUnique(kv.first, Val::none());
            Val v; v.k = outKind; v.dict = std::move(d); return v;
        }
        if (name == "symmetric_difference") {
            auto d = std::make_shared<ValDict>();
            d->isSet = true;
            for (auto const& kv : *recv.dict) if (!args.at(0).dict->find(kv.first)) d->pushUnique(kv.first, Val::none());
            for (auto const& kv : *args.at(0).dict) if (!recv.dict->find(kv.first)) d->pushUnique(kv.first, Val::none());
            Val v; v.k = outKind; v.dict = std::move(d); return v;
        }
        if (name == "issubset") {
            for (auto const& kv : *recv.dict) if (!args.at(0).dict->find(kv.first)) return Val::boolean(false);
            return Val::boolean(true);
        }
        if (name == "issuperset") {
            for (auto const& kv : *args.at(0).dict) if (!recv.dict->find(kv.first)) return Val::boolean(false);
            return Val::boolean(true);
        }
        if (name == "isdisjoint") {
            for (auto const& kv : *recv.dict) if (args.at(0).dict->find(kv.first)) return Val::boolean(false);
            return Val::boolean(true);
        }
    }
    if (recv.k == K::Int || recv.k == K::Bool || recv.k == K::BigInt) {
        if (name == "to_bytes") return intToBytes(recv, args, kwargs);
        if (name == "bit_length" || name == "bit_count") {
            if (!args.empty() || !kwargs.empty())
                pyError(std::format("TypeError: int.{}() takes no arguments ({} given)", name, args.size() + kwargs.size()));
            BigInt integer = recv.asBigInt();
            std::uint64_t count = 0;
            if (name == "bit_length") {
                std::size_t bits = integer.bitLength();
                if constexpr (sizeof(bits) > sizeof(count)) {
                    if (bits > std::numeric_limits<std::uint64_t>::max())
                        pyError("OverflowError: too many digits in integer");
                }
                count = static_cast<std::uint64_t>(bits);
            } else {
                for (std::uint32_t limb : integer.limbs) count += static_cast<std::uint64_t>(std::popcount(limb));
            }
            return Val::bigint_(BigInt::fromU64(count));
        }
        if (name == "conjugate") return recv;
    }
    if (recv.k == K::Str) {
        std::string const& s = *recv.s;
        if (name == "upper") { std::string o=s; for (auto& c:o) c=static_cast<char>(std::toupper(static_cast<unsigned char>(c))); return Val::str(o); }
        if (name == "lower") { std::string o=s; for (auto& c:o) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return Val::str(o); }
        if (name == "strip") return Val::str(strStrip(s));
        if (name == "title") { std::string o=s; bool start=true; for (auto& c: o) { if (std::isalpha(static_cast<unsigned char>(c))) { c = static_cast<char>(start?std::toupper((unsigned char)c):std::tolower((unsigned char)c)); start=false; } else start=true; } return Val::str(o); }
        if (name == "capitalize") { std::string o=s; for (auto& c:o) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c))); if(!o.empty()) o[0]=static_cast<char>(std::toupper((unsigned char)o[0])); return Val::str(o); }
        if (name == "startswith") { std::string const& p = *args.at(0).s; return Val::boolean(s.size()>=p.size() && s.compare(0,p.size(),p)==0); }
        if (name == "endswith") { std::string const& p = *args.at(0).s; return Val::boolean(s.size()>=p.size() && s.compare(s.size()-p.size(),p.size(),p)==0); }
        if (name == "find") { std::string const& p = *args.at(0).s; auto pos = s.find(p); return Val::integer(pos==std::string::npos ? -1 : static_cast<std::int64_t>(pos)); }
        // `str.rfind`/`str.rindex` - like `find`/`index` but searching
        // from the end (`std::string::rfind` already does exactly this,
        // finding the LAST occurrence - no `start`/`end` slicing
        // parameters, same disclosed narrowing already made for the
        // plain `find`/`index`/`count` above). `rindex` raises
        // `ValueError` on no match (matching real CPython's own
        // `index`/`rindex` - unlike `find`/`rfind`, which return `-1`).
        if (name == "rfind") { std::string const& p = *args.at(0).s; auto pos = s.rfind(p); return Val::integer(pos==std::string::npos ? -1 : static_cast<std::int64_t>(pos)); }
        if (name == "index") { std::string const& p = *args.at(0).s; auto pos = s.find(p); if (pos==std::string::npos) pyError("ValueError: substring not found"); return Val::integer(static_cast<std::int64_t>(pos)); }
        if (name == "rindex") { std::string const& p = *args.at(0).s; auto pos = s.rfind(p); if (pos==std::string::npos) pyError("ValueError: substring not found"); return Val::integer(static_cast<std::int64_t>(pos)); }
        if (name == "replace") { std::string o=s; std::string const& from=*args.at(0).s; std::string const& to=*args.at(1).s;
            if (!from.empty()) { std::size_t pos=0; while((pos=o.find(from,pos))!=std::string::npos){ o.replace(pos,from.size(),to); pos+=to.size(); } }
            return Val::str(o); }
        if (name == "split") {
            std::string sep = args.empty() ? "" : *args.at(0).s;
            ValList out;
            if (sep.empty()) {
                std::istringstream iss(s); std::string tok;
                while (iss >> tok) out.push_back(Val::str(tok));
            } else {
                std::size_t pos = 0, prev = 0;
                while ((pos = s.find(sep, prev)) != std::string::npos) { out.push_back(Val::str(s.substr(prev, pos - prev))); prev = pos + sep.size(); }
                out.push_back(Val::str(s.substr(prev)));
            }
            return Val::list_(std::move(out));
        }
        if (name == "join") { std::string out; auto parts = iterableToList(args.at(0));
            for (std::size_t idx = 0; idx < parts.size(); ++idx) { if (idx) out += s; out += toStr(parts[idx]); }
            return Val::str(out); }
        if (name == "count") { std::string const& p = *args.at(0).s; if (p.empty()) return Val::integer(0);
            std::int64_t c=0; std::size_t pos=0; while((pos=s.find(p,pos))!=std::string::npos){c++;pos+=p.size();} return Val::integer(c); }
        if (name == "isdigit") { if (s.empty()) return Val::boolean(false); for (char c: s) if (!std::isdigit((unsigned char)c)) return Val::boolean(false); return Val::boolean(true); }
        if (name == "isalpha") { if (s.empty()) return Val::boolean(false); for (char c: s) if (!std::isalpha((unsigned char)c)) return Val::boolean(false); return Val::boolean(true); }
        if (name == "format") return Val::str(strFormatMethod(s, args, kwargs));
        // `str.encode()` - this engine's `str` already stores its raw
        // source bytes verbatim (no separate internal Unicode
        // representation), so encoding is just a same-bytes copy into a
        // `bytes` value; the optional encoding-name argument (default
        // "utf-8") is accepted but has no effect - a disclosed narrowing
        // for any text containing characters outside what the requested
        // encoding would actually produce (ASCII/UTF-8 round-trips
        // correctly, which covers the overwhelming common case).
        if (name == "encode") return Val::bytes_(s);
    }
    if (recv.k == K::Complex) {
        // `complex.conjugate()` - the only `complex`-specific method real
        // Python exposes beyond the `.real`/`.imag` attributes (handled in
        // getAttr).
        if (name == "conjugate") return Val::complex_(recv.f, -recv.imag);
        pyError(std::format("AttributeError: 'complex' object has no attribute '{}'", name));
    }
    if (recv.k == K::Bytes || recv.k == K::ByteArray) {
        std::string const& s = *recv.s;
        // `bytes.decode()` - the inverse of `str.encode()` above: same-
        // bytes copy back into a `str` value (the optional encoding-name/
        // errors-handling arguments are accepted but have no effect -
        // same disclosed narrowing).
        if (name == "decode") return Val::str(s);
        if (name == "hex") { std::string out; for (unsigned char c : s) out += std::format("{:02x}", c); return Val::str(out); }
        if (name == "count" || name == "find" || name == "rfind" || name == "index" || name == "rindex") {
            if (!kwargs.empty())
                pyError(std::format("TypeError: {}.{}() takes no keyword arguments", recv.typeName(), name));
            if (args.empty()) pyError(std::format("TypeError: {} expected at least 1 argument, got 0", name));
            if (args.size() > 3)
                pyError(std::format("TypeError: {} expected at most 3 arguments, got {}", name, args.size()));
            std::string needle = bytesSearchNeedle(args[0]);
            std::int64_t length = static_cast<std::int64_t>(s.size());
            std::int64_t start = args.size() > 1 ? bytesSearchBound(args[1], length, 0) : 0;
            std::int64_t end = args.size() > 2 ? bytesSearchBound(args[2], length, length) : length;
            if (name == "count") {
                std::int64_t count = 0;
                if (start <= end) {
                    if (needle.empty()) count = end - start + 1;
                    else {
                        std::size_t pos = static_cast<std::size_t>(start);
                        std::size_t stop = static_cast<std::size_t>(end);
                        while (pos <= stop && needle.size() <= stop - pos) {
                            pos = s.find(needle, pos);
                            if (pos == std::string::npos || pos > stop || needle.size() > stop - pos) break;
                            ++count;
                            pos += needle.size();
                        }
                    }
                }
                return Val::integer(count);
            }
            std::optional<std::size_t> found;
            if (start <= end) {
                std::size_t lo = static_cast<std::size_t>(start);
                std::size_t hi = static_cast<std::size_t>(end);
                if (name == "find" || name == "index") {
                    if (needle.empty()) found = lo;
                    else {
                        std::size_t pos = s.find(needle, lo);
                        if (pos != std::string::npos && pos <= hi && needle.size() <= hi - pos) found = pos;
                    }
                } else if (needle.empty()) {
                    found = hi;
                } else if (needle.size() <= hi - lo) {
                    std::size_t pos = s.rfind(needle, hi - needle.size());
                    if (pos != std::string::npos && pos >= lo) found = pos;
                }
            }
            if (!found && (name == "index" || name == "rindex"))
                pyError("ValueError: subsection not found");
            return Val::integer(found ? static_cast<std::int64_t>(*found) : -1);
        }
        if (name == "join") { std::string out; auto parts = iterableToList(args.at(0));
            for (std::size_t idx = 0; idx < parts.size(); ++idx) { if (idx) out += s; out += *parts[idx].s; }
            return recv.k == K::Bytes ? Val::bytes_(out) : Val::bytearray_(out); }
        // Mutating methods - `bytearray` only (same AttributeError real
        // Python raises when called on an immutable `bytes`).
        if (name == "append" || name == "extend" || name == "clear" || name == "pop" || name == "insert") {
            if (recv.k == K::Bytes) pyError(std::format("AttributeError: 'bytes' object has no attribute '{}'", name));
            if (name == "append") { std::int64_t b = byteValueAsI64(args.at(0)); recv.s->push_back(static_cast<char>(static_cast<unsigned char>(b))); return Val::none(); }
            if (name == "extend") {
                Val const& source = args.at(0);
                if (source.k == K::ByteArray && source.s.get() == recv.s.get()) {
                    std::string copy = *recv.s;
                    recv.s->append(copy);
                    return Val::none();
                }
                Val iterator = iterBuiltin(source);
                std::string additions;
                for (;;) {
                    Val item;
                    try { item = nextBuiltin(iterator); }
                    catch (PyException const& e) {
                        if (excIsA(e.type, "StopIteration")) { recv.s->append(additions); return Val::none(); }
                        throw;
                    }
                    std::int64_t b = byteValueAsI64(item);
                    additions.push_back(static_cast<char>(static_cast<unsigned char>(b)));
                }
            }
            if (name == "clear") { recv.s->clear(); return Val::none(); }
            if (name == "pop") {
                if (recv.s->empty()) pyError("IndexError: pop from empty bytearray");
                std::int64_t n = static_cast<std::int64_t>(recv.s->size());
                std::int64_t idx = args.empty() ? n - 1 : indexAsI64(args[0], "OverflowError: Python int too large to convert to C ssize_t");
                if (idx < 0) idx += n;
                if (idx < 0 || idx >= n) pyError("IndexError: pop index out of range");
                unsigned char item = static_cast<unsigned char>((*recv.s)[static_cast<std::size_t>(idx)]);
                recv.s->erase(recv.s->begin() + idx);
                return Val::integer(static_cast<std::int64_t>(item));
            }
            if (name == "insert") {
                std::int64_t n = static_cast<std::int64_t>(recv.s->size());
                std::int64_t idx = indexAsI64(args.at(0), "OverflowError: Python int too large to convert to C ssize_t");
                if (idx < 0) idx += n;
                idx = std::max<std::int64_t>(0, std::min(idx, n));
                std::int64_t b = byteValueAsI64(args.at(1));
                recv.s->insert(recv.s->begin() + idx, static_cast<char>(static_cast<unsigned char>(b)));
                return Val::none();
            }
        }
    }
    pyError(std::format("AttributeError: '{}' object has no attribute '{}'", recv.typeName(), name));
}

// Plain `obj.name` read (not an immediate method call) on a class
// instance. Instance data (`self.x = ...`) always shadows a method of
// the same name (matching CPython's own instance-dict-before-class-dict
// attribute lookup order). A method found via the class chain is
// returned as a *bound method* value - a capture-by-copy closure over
// `recv` wrapped in the ordinary ValFunc calling convention - so
// `m = obj.method; m(1, 2)` works exactly like calling `obj.method(1,
// 2)` directly, not just the immediate-call call-site shape.
inline Val getAttr(Val const& recv, std::string const& name) {
    if (recv.k == K::Object && recv.asyncGen) {
        if (name == "__class__") return typeOf(recv);
        if (name == "__name__") return Val::str(asyncGeneratorName(recv));
        if (name == "ag_running") return Val::boolean(asyncGeneratorRunning(recv));
        if (name == "__aiter__" || name == "__anext__" || name == "asend") {
            Val bound = recv;
            return Val::func_([bound = std::move(bound), name](std::vector<Val> args,
                    std::vector<std::pair<std::string, Val>> kwargs) mutable -> Val {
                return methodCall(bound, name, args, kwargs);
            });
        }
    }
    if (recv.k == K::Slice) {
        if (name == "__class__") return typeOf(recv);
        if (name == "start" || name == "stop" || name == "step") {
            std::size_t index = name == "start" ? 0 : name == "stop" ? 1 : 2;
            return recv.list && index < recv.list->size() ? (*recv.list)[index] : Val::none();
        }
        if (name == "indices") {
            Val bound = recv;
            return Val::func_([bound = std::move(bound)](std::vector<Val> args,
                    std::vector<std::pair<std::string, Val>> kwargs) -> Val {
                if (!kwargs.empty()) pyError("TypeError: slice.indices() takes no keyword arguments");
                if (args.size() != 1) pyError(std::format("TypeError: slice.indices() takes exactly one argument ({} given)", args.size()));
                std::int64_t length = indexAsI64(args[0], "OverflowError: Python int too large to convert to C ssize_t");
                if (length < 0) pyError("ValueError: length should not be negative");
                Val none = Val::none();
                Val const& start = bound.list ? (*bound.list)[0] : none;
                Val const& stop = bound.list ? (*bound.list)[1] : none;
                Val const& step = bound.list ? (*bound.list)[2] : none;
                NormalizedSlice normalized = normalizeSlice(start, stop, step, length);
                return Val::tuple_({Val::integer(normalized.start), Val::integer(normalized.stop), Val::integer(normalized.step)});
            });
        }
        pyError(std::format("AttributeError: 'slice' object has no attribute '{}'", name));
    }
    if (recv.k == K::Iterator &&
        (name == "__iter__" || name == "__next__" || (name == "send" && recv.genSendFn))) {
        Val bound = recv;
        return Val::func_([bound = std::move(bound), name](std::vector<Val> args,
                std::vector<std::pair<std::string, Val>> kwargs) mutable -> Val {
            return methodCall(bound, name, args, kwargs);
        });
    }
    // `.real`/`.imag` - every numeric builtin type has them in real Python
    // (`(3).real == 3`, `(3.5).imag == 0.0`), not just `complex` - added
    // here (rather than narrowly only for K::Complex) for that same
    // completeness, since it costs nothing extra once `complex` itself
    // needs this special-cased pre-K::Object attribute path anyway.
    if (recv.k == K::Complex) {
        if (name == "real") return Val::floating(recv.f);
        if (name == "imag") return Val::floating(recv.imag);
    } else if (recv.k == K::Int || recv.k == K::Bool || recv.k == K::BigInt || recv.k == K::Float) {
        if (name == "real") {
            if (recv.k == K::Float) return Val::floating(recv.f);
            if (recv.k == K::BigInt) return recv;
            return Val::integer(recv.asInt());
        }
        if (name == "imag") return recv.k == K::Float ? Val::floating(0.0) : Val::integer(0);
        if (name == "numerator" && recv.k != K::Float) {
            if (recv.k == K::BigInt) return recv;
            return Val::integer(recv.asInt());
        }
        if (name == "denominator" && recv.k != K::Float) return Val::integer(1);
        if (name == "to_bytes" && recv.k != K::Float) {
            Val bound = recv;
            return Val::func_([bound = std::move(bound)](std::vector<Val> args,
                                                         std::vector<std::pair<std::string, Val>> kwargs) mutable -> Val {
                return intToBytes(bound, args, kwargs);
            });
        }
        if ((name == "bit_length" || name == "bit_count") && recv.k != K::Float) {
            Val bound = recv;
            return Val::func_([bound = std::move(bound), name](std::vector<Val> args,
                                                               std::vector<std::pair<std::string, Val>> kwargs) mutable -> Val {
                return methodCall(bound, name, args, kwargs);
            });
        }
    }
    // `ClassName.X` - a class-level attribute accessed through the class
    // itself rather than an instance (`recv` is the `K::Type` value a bare
    // reference to a user-defined class's own name compiles to - see
    // codegen.cpp's `emitExpr`'s `ExprKind::Name` case). Only a class
    // attribute lookup is supported this way (not an unbound-method
    // reference, which real Python also supports via `ClassName.method` -
    // a disclosed, narrower subset); strips the "__main__." module prefix
    // `typeOf`/that codegen case both add before every user class name.
    if (recv.k == K::Type) {
        std::string const& full = recv.className();
        static std::string const kPrefix = "__main__.";
        std::string cls = full.rfind(kPrefix, 0) == 0 ? full.substr(kPrefix.size()) : full;
        // `SomeType.__name__` - works for both a builtin type object
        // (`type(5).__name__ == "int"`) and a user-defined class
        // referenced either directly (`Point.__name__`) or via `type(obj)`
        // - matches CPython exactly in stripping any module-qualification
        // (CPython's own `__name__` is likewise the bare class name, not
        // `__main__.Point`).
        if (name == "__name__") return Val::str(cls);
        if ((cls == "int" || cls == "bool") && name == "from_bytes") {
            return Val::func_([cls](std::vector<Val> args,
                                    std::vector<std::pair<std::string, Val>> kwargs) -> Val {
                return intFromBytesCallForType(cls, args, kwargs);
            });
        }
        if ((cls == "int" || cls == "bool") && name == "to_bytes") {
            return Val::func_([](std::vector<Val> args,
                                 std::vector<std::pair<std::string, Val>> kwargs) -> Val {
                return intToBytesCallForType(args, kwargs);
            });
        }
        if (name == "__hash__" && classHashDisabledByEq(cls)) return Val::none();
        if (Val const* ca = findClassAttr(cls, name)) {
            // General descriptor protocol, accessed through the class
            // itself rather than an instance (`SomeClass.attr`, not
            // `instance.attr`) - real CPython calls `__get__(None, owner)`
            // (the "instance" argument is `None` in this form, letting a
            // descriptor's `__get__` distinguish the two call shapes).
            if (ca->k == K::Object) {
                if (ValFunc const* g = findMethod(ca->className(), "__get__")) {
                    std::vector<Val> args{*ca, Val::none(), recv};
                    return (*g)(std::move(args), {});
                }
            }
            return *ca;
        }
        // `ClassName.method` referenced as a plain VALUE (not immediately
        // called) - e.g. `f = itertools.chain.from_iterable` then calling
        // `f(...)` later. Wrapped into an ordinary callable `ValFunc` so
        // it behaves exactly like any other first-class function value;
        // the actual static-vs-classmethod-vs-plain dispatch logic is
        // shared with the immediate-call case (see `methodCall`'s own
        // K::Type branch, which this mirrors) by simply reusing
        // `methodCall` itself under the hood.
        if (ValFunc const* m = findMethod(cls, name)) {
            (void)m;
            Val clsVal = recv;
            return Val::func_([clsVal, name](std::vector<Val> callArgs, std::vector<std::pair<std::string, Val>> callKwargs) mutable -> Val {
                return methodCall(clsVal, name, callArgs, callKwargs);
            });
        }
        pyError(std::format("AttributeError: type object '{}' has no attribute '{}'", cls, name));
    }
    // BaseException's fixed data attributes plus ordinary user-class
    // instance lookup for a custom exception subclass. `dict` stores the
    // real type-preserving args tuple, chaining fields, and any attributes
    // assigned by the subclass's `__init__`/later user code.
    if (recv.k == K::Exception) {
        if (name == "__class__") return typeOf(recv);
        if (name == "__dict__") {
            ValDict userAttrs;
            if (recv.dict) {
                for (auto const& kv : *recv.dict) {
                    if (kv.first.k == K::Str && kv.first.s &&
                        (*kv.first.s == "args" || *kv.first.s == "__cause__" || *kv.first.s == "__context__" || *kv.first.s == "__suppress_context__" ||
                         (*kv.first.s == "value" && excIsA(recv.excType(), "StopIteration")))) continue;
                    userAttrs.set(kv.first, kv.second);
                }
            }
            return Val::dict_(std::move(userAttrs));
        }
        if (name == "args") return Val::tuple_(excArgsOf(recv));
        if (name == "value" && excIsA(recv.excType(), "StopIteration")) {
            if (recv.dict) {
                if (auto f = recv.dict->find(Val::str("value"))) return (*recv.dict)[*f].second;
            }
            std::vector<Val> stopArgs = excArgsOf(recv);
            return stopArgs.empty() ? Val::none() : stopArgs.front();
        }
        if (name == "__cause__" || name == "__context__" || name == "__suppress_context__") {
            if (recv.dict) { if (auto f = recv.dict->find(Val::str(name))) return (*recv.dict)[*f].second; }
            return name == "__suppress_context__" ? Val::boolean(false) : Val::none();
        }
        std::string const cls = recv.excType();
        if (classHasProperty(cls, name)) {
            if (ValFunc const* getter = findMethod(cls, name)) return (*getter)({recv}, {});
        }
        if (recv.dict) {
            if (auto f = recv.dict->find(Val::str(name))) return (*recv.dict)[*f].second;
        }
        if (ValFunc const* method = findMethod(cls, name)) {
            Val self = recv;
            return Val::func_([self, method](std::vector<Val> args, std::vector<std::pair<std::string, Val>> kwargs) -> Val {
                std::vector<Val> boundArgs; boundArgs.reserve(args.size() + 1);
                boundArgs.push_back(self);
                for (auto& a : args) boundArgs.push_back(std::move(a));
                return (*method)(std::move(boundArgs), kwargs);
            });
        }
        if (ValFunc const* method = exceptionBaseMethod(name)) {
            Val self = recv;
            return Val::func_([self, method](std::vector<Val> args, std::vector<std::pair<std::string, Val>> kwargs) -> Val {
                std::vector<Val> boundArgs; boundArgs.reserve(args.size() + 1);
                boundArgs.push_back(self);
                for (auto& a : args) boundArgs.push_back(std::move(a));
                return (*method)(std::move(boundArgs), kwargs);
            });
        }
        if (Val const* ca = findClassAttr(cls, name)) return *ca;
        pyError(std::format("AttributeError: '{}' object has no attribute '{}'", cls, name));
    }
    // A function VALUE's own introspection/custom attributes (`f.__name__`/
    // `f.__doc__`/arbitrary `f.custom = ...` - see `Val::func_`'s doc
    // comment on the one disclosed narrowing: a bare, freshly-rewrapped
    // reference to a plain top-level `def`'s raw function pointer gets a
    // FRESH, empty dict each time it's wrapped, so a custom attribute
    // written that way won't be visible on a LATER separate reference to
    // the same top-level name - but `__name__`/`__doc__` themselves are
    // always correct even then, since `Codegen` bakes those in as static
    // metadata at the exact point a named function becomes a value - see
    // `Val::funcNamed_`/codegen.cpp's bare-function-name-as-value case).
    if (recv.k == K::Func) {
        if (auto f = recv.dict->find(Val::str(name))) return (*recv.dict)[*f].second;
        if (name == "__name__") return Val::str("<lambda>");
        if (name == "__doc__") return Val::none();
        pyError(std::format("AttributeError: 'function' object has no attribute '{}'", name));
    }
    // `cls.X` / `cls.method` inside a `@classmethod` body, where `cls` is
    // this engine's plain-`Val::str`-holding-the-class-name representation
    // (see `methodCall`'s own classmethod-binding comment) - mirrors the
    // `K::Type` branch above exactly (a registered class's own class
    // attributes/methods), just keyed off a real string value rather than
    // a `K::Type` one. Only fires when the string actually names a
    // REGISTERED class (never for an ordinary unrelated string value) -
    // same disclosed narrowing/trade-off as `callVal`'s `cls()`-construct
    // special case just above.
    if (recv.k == K::Str && recv.s && classRegistry().count(*recv.s)) {
        std::string const& cls = *recv.s;
        if (name == "__name__") return Val::str(cls);
        if (Val const* ca = findClassAttr(cls, name)) {
            if (ca->k == K::Object) {
                if (ValFunc const* g = findMethod(ca->className(), "__get__")) {
                    std::vector<Val> args{*ca, Val::none(), Val::type_("__main__." + cls)};
                    return (*g)(std::move(args), {});
                }
            }
            return *ca;
        }
        if (findMethod(cls, name)) {
            // Routed through an actual `K::Type` value (NOT `recv` itself,
            // which is `K::Str`) so this reuses `methodCall`'s own
            // `K::Type` class-method-dispatch branch above rather than
            // its unrelated `K::Str` built-in-string-method branch
            // further below.
            Val typeVal = Val::type_("__main__." + cls);
            return Val::func_([typeVal, name](std::vector<Val> callArgs, std::vector<std::pair<std::string, Val>> callKwargs) mutable -> Val {
                return methodCall(typeVal, name, callArgs, callKwargs);
            });
        }
        pyError(std::format("AttributeError: type object '{}' has no attribute '{}'", cls, name));
    }
    if (recv.k != K::Object) {
        pyError(std::format("AttributeError: '{}' object has no attribute '{}'", recv.typeName(), name));
    }
    // `obj.__dict__` - real CPython exposes the instance's actual,
    // LIVE attribute dict this way (mutating the returned dict mutates
    // the instance, and vice versa) UNLESS every class in the instance's
    // MRO declares a resolved `__slots__` (see `effectiveSlotNames`), in
    // which case there is truly no `__dict__` at all and this is a plain
    // AttributeError, exactly like any other undeclared attribute. Since
    // this engine already stores every instance's own attributes in a
    // real `ValDict` behind a `shared_ptr` (`recv.dict`), handing back a
    // `K::Dict` Val that shares that exact same `shared_ptr` gives
    // genuinely live, two-way-aliased semantics for free - not a
    // disconnected snapshot copy (contrast `vars()`, which deliberately
    // documents itself as a one-time copy).
    if (name == "__dict__") {
        if (!effectiveSlotNames(recv.className()).has_value()) {
            Val dictView; dictView.k = K::Dict; dictView.dict = recv.dict;
            return dictView;
        }
        pyError(std::format("AttributeError: '{}' object has no attribute '__dict__'", recv.className()));
    }
    // A `@property` getter is a data descriptor - checked (and wins over
    // the instance's own attribute dict) before anything else, exactly
    // like CPython's own attribute lookup order for descriptors.
    if (classHasProperty(recv.className(), name)) {
        if (ValFunc const* m = findMethod(recv.className(), name)) {
            std::vector<Val> args{recv};
            return (*m)(std::move(args), {});
        }
    }
    // General descriptor protocol (PEP 252/`__get__`/`__set__`): a class-
    // level attribute (`class Foo: x = SomeDescriptor()`) whose own class
    // defines BOTH `__get__` and `__set__` is a "data descriptor" - it
    // wins over the instance's own `__dict__` too, exactly like a
    // `@property` (CPython's own `property` is itself just a built-in
    // data descriptor - this is the same protocol, generalized to any
    // user-defined class). A descriptor with only `__get__` (a "non-data
    // descriptor") does NOT win here - checked further below, only after
    // the instance dict, matching real Python's exact priority order.
    if (Val const* dca = findClassAttr(recv.className(), name); dca && dca->k == K::Object) {
        if (ValFunc const* g = findMethod(dca->className(), "__get__")) {
            if (findMethod(dca->className(), "__set__")) {
                std::vector<Val> args{*dca, recv, typeOf(recv)};
                return (*g)(std::move(args), {});
            }
        }
    }
    if (auto f = recv.dict->find(Val::str(name))) return (*recv.dict)[*f].second;
    if (name == "__hash__" && classHashDisabledByEq(recv.className())) return Val::none();
    if (ValFunc const* m = findMethod(recv.className(), name)) {
        Val self = recv;
        ValFunc bound = [self, m](std::vector<Val> args, std::vector<std::pair<std::string, Val>> kwargs) -> Val {
            std::vector<Val> boundArgs; boundArgs.reserve(args.size() + 1);
            boundArgs.push_back(self);
            for (auto& a : args) boundArgs.push_back(std::move(a));
            return (*m)(std::move(boundArgs), kwargs);
        };
        return Val::func_(bound);
    }
    // Class-level attribute (`class Foo: X = 1`), shared by every instance
    // that hasn't shadowed it with its own same-named instance attribute -
    // checked only after both of the above fail, matching CPython's own
    // instance-dict-then-class-attribute lookup order. A plain (non-data,
    // `__get__`-only) descriptor is also handled here, for the same
    // reason - it only applies once the instance dict has already missed.
    if (Val const* ca = findClassAttr(recv.className(), name)) {
        if (ca->k == K::Object) {
            if (ValFunc const* g = findMethod(ca->className(), "__get__")) {
                std::vector<Val> args{*ca, recv, typeOf(recv)};
                return (*g)(std::move(args), {});
            }
        }
        return *ca;
    }
    pyError(std::format("AttributeError: '{}' object has no attribute '{}'", recv.className(), name));
}

// `obj.name = value` on a class instance - always writes into the
// instance's own attribute dict (there's no shared/class-level attribute
// namespace in this engine's model - see ClassDef's AST comment). Also
// handles `some_func.attr = value` (a plain function value's own custom
// attribute dict - see `Val::func_`'s doc comment on why this only
// reliably PERSISTS when `some_func` is itself a real, stably-stored
// Val, e.g. a variable/closure/decorator-returned wrapper, not a bare,
// freshly-rewrapped reference to a plain top-level `def`'s raw C++
// function pointer every single time it's named). Takes `recv` by const
// reference (rather than a mutable `Val&`) specifically so this also
// works directly on an rvalue Val temporary (e.g. `pyrt::Val::func_(fn_f)`,
// synthesized fresh at the call site for a bare top-level function
// reference) - never needed to mutate the `Val` handle itself anyway,
// only to write through its already-allocated `dict`'s `shared_ptr`.
inline void setAttr(Val const& recv, std::string const& name, Val value) {
    if (recv.k == K::Func) {
        recv.dict->set(Val::str(name), std::move(value));
        return;
    }
    // `ClassName.attr = value` - a class-level attribute/method write
    // through the class ITSELF (`recv` is the `K::Type` value a bare
    // class-name reference compiles to), not through any instance. Only
    // needed for a narrow but real use case: a decorator that receives a
    // class and monkey-patches a method onto it (e.g. `functools.
    // total_ordering` filling in the missing rich-comparison dunders via
    // `cls.__le__ = some_func`). Writes a `K::Func` value into the
    // class's own method table (so every existing/future instance's
    // ordinary dunder/method dispatch - `findMethod` - picks it up
    // immediately, matching CPython's live, shared-`__dict__` class
    // mutation semantics); any other value kind is instead stored as a
    // plain class attribute (`ClassName.X = 5`-style), appending to
    // `classAttrOrder` only the first time a given name is written.
    if (recv.k == K::Type) {
        std::string const& full = recv.className();
        static std::string const kPrefix = "__main__.";
        std::string cls = full.rfind(kPrefix, 0) == 0 ? full.substr(kPrefix.size()) : full;
        auto it = classRegistry().find(cls);
        if (it == classRegistry().end()) {
            pyError(std::format("AttributeError: type object '{}' has no attribute '{}'", cls, name));
        }
        if (value.k == K::Func) {
            it->second.methods[name] = *value.func;
        } else {
            if (!it->second.classAttrs.count(name)) it->second.classAttrOrder.push_back(name);
            it->second.classAttrs[name] = std::move(value);
        }
        return;
    }
    // `cls.X = value` inside a `@classmethod` body (e.g. the classic
    // singleton idiom's `cls._instance = ...`) - mirrors the `K::Type`
    // branch above exactly, just keyed off `cls`'s plain-string
    // representation - see `getAttr`'s matching `K::Str` branch for the
    // read side of this same narrowing.
    if (recv.k == K::Str && recv.s && classRegistry().count(*recv.s)) {
        auto it = classRegistry().find(*recv.s);
        if (value.k == K::Func) {
            it->second.methods[name] = *value.func;
        } else {
            if (!it->second.classAttrs.count(name)) it->second.classAttrOrder.push_back(name);
            it->second.classAttrs[name] = std::move(value);
        }
        return;
    }
    if (recv.k == K::Exception) {
        std::string const cls = recv.excType();
        if (name == "__dict__") {
            if (value.k != K::Dict) pyError(std::format("TypeError: __dict__ must be set to a dictionary, not a '{}'", value.typeName()));
            if (!recv.dict) pyError("RuntimeError: exception instance has no attribute dictionary");
            std::vector<Val> eraseKeys;
            for (auto const& kv : *recv.dict) {
                bool const internal = kv.first.k == K::Str && kv.first.s &&
                    (*kv.first.s == "args" || *kv.first.s == "__cause__" || *kv.first.s == "__context__" || *kv.first.s == "__suppress_context__" ||
                     (*kv.first.s == "value" && excIsA(cls, "StopIteration")));
                if (!internal) eraseKeys.push_back(kv.first);
            }
            for (auto const& key : eraseKeys) recv.dict->erase(key);
            if (value.dict) for (auto const& kv : *value.dict) {
                if (excIsA(cls, "StopIteration") && kv.first.k == K::Str && kv.first.s && *kv.first.s == "value") continue;
                recv.dict->set(kv.first, kv.second);
            }
            return;
        }
        if (name == "__cause__" || name == "__context__") {
            if (value.k != K::None && value.k != K::Exception) {
                pyError(std::format("TypeError: exception {} must be None or derive from BaseException", name == "__cause__" ? "cause" : "context"));
            }
            if (recv.dict) recv.dict->set(Val::str(name), std::move(value));
            return;
        }
        if (name == "__suppress_context__") {
            if (recv.dict) recv.dict->set(Val::str(name), Val::boolean(value.truthy()));
            return;
        }
        if (name == "args") {
            if (recv.dict) recv.dict->set(Val::str("args"), std::move(value));
            return;
        }
        if (name == "value" && excIsA(cls, "StopIteration")) {
            if (recv.dict) recv.dict->set(Val::str("value"), std::move(value));
            return;
        }
        if (classHasProperty(cls, name)) {
            if (ValFunc const* setter = findSetter(cls, name)) {
                std::vector<Val> setterArgs{recv, std::move(value)};
                (*setter)(std::move(setterArgs), {});
                return;
            }
            pyError(std::format("AttributeError: property '{}' of '{}' object has no setter", name, cls));
        }
        if (!recv.dict) pyError("RuntimeError: exception instance has no attribute dictionary");
        recv.dict->set(Val::str(name), std::move(value));
        return;
    }
    if (recv.k != K::Object) {
        pyError(std::format("AttributeError: '{}' object has no attribute '{}'", recv.typeName(), name));
    }
    if (classHasProperty(recv.className(), name)) {
        if (ValFunc const* setter = findSetter(recv.className(), name)) {
            std::vector<Val> args{recv, std::move(value)};
            (*setter)(std::move(args), {});
            return;
        }
        pyError(std::format("AttributeError: property '{}' of '{}' object has no setter", name, recv.className()));
    }
    // General descriptor protocol: a class-level attribute whose own
    // class defines `__set__` is a data descriptor - `obj.name = value`
    // calls `descriptor.__set__(obj, value)` instead of writing into the
    // instance's own `__dict__` at all, exactly matching `getAttr`'s
    // mirrored `__get__` handling right above (see its doc comment).
    if (Val const* ca = findClassAttr(recv.className(), name); ca && ca->k == K::Object) {
        if (ValFunc const* s = findMethod(ca->className(), "__set__")) {
            std::vector<Val> args{*ca, recv, std::move(value)};
            (*s)(std::move(args), {});
            return;
        }
    }
    // Real `__slots__` storage restriction (see `ClassInfo::slotNames`/
    // `effectiveSlotNames`'s doc comments for the exact MRO-wide rule).
    // When every class in this instance's MRO declares a resolved
    // `__slots__`, only an attribute NAME actually listed somewhere in
    // that union may ever be written - exactly matching real CPython's
    // behavior, including its exact message wording, for assigning an
    // undeclared attribute on a fully slotted instance (there genuinely
    // is no `__dict__` to fall back to in that case).
    std::string const setAttrClassName = recv.className();
    if (auto const& slots = effectiveSlotNames(setAttrClassName); slots.has_value() && !slots->count(name)) {
        pyError(std::format("AttributeError: '{}' object has no attribute '{}' and no __dict__ for setting new attributes", setAttrClassName, name));
    }
    recv.dict->set(Val::str(name), std::move(value));
}

// Called once, at class-registration time, for every class-level
// attribute (`class Foo: x = SomeDescriptor()`) whose value's own class
// defines `__set_name__` - matching real CPython's automatic
// `type.__new__` hook (PEP 487) that lets a descriptor learn its own
// attribute name/owning class without the user having to repeat it
// manually (`x = SomeDescriptor('x')`). A plain, non-descriptor class
// attribute (or any non-`K::Object` value) is simply left alone - this is
// a pure no-op for the overwhelming majority of class attributes.
inline void maybeCallSetName(Val const& attrVal, std::string const& ownerClassName, std::string const& attrName) {
    if (attrVal.k != K::Object) return;
    if (ValFunc const* sn = findMethod(attrVal.className(), "__set_name__")) {
        std::vector<Val> args{attrVal, Val::type_("__main__." + ownerClassName), Val::str(attrName)};
        (*sn)(std::move(args), {});
    }
}

// Shared by the getattr/setattr/hasattr/delattr builtins below: their
// `name` argument is a general expression (not necessarily a string
// literal), so it arrives as a `Val` that must be type-checked at
// runtime, exactly like real Python raising TypeError for a non-str
// attribute name.
inline std::string attrNameFromVal(Val const& v) {
    if (v.k != K::Str) pyError(std::format("TypeError: attribute name must be string, not '{}'", v.typeName()));
    return *v.s;
}
// `getattr(obj, name)` / `getattr(obj, name, default)` builtins - thin
// wrappers over `getAttr` that additionally catch the AttributeError and
// substitute `default` for the 3-argument form (real Python never raises
// through a 3-argument `getattr` call for a missing attribute).
inline Val getattrBuiltin(Val const& obj, Val const& nameVal) { return getAttr(obj, attrNameFromVal(nameVal)); }
inline Val getattrBuiltin(Val const& obj, Val const& nameVal, Val defaultVal) {
    try { return getAttr(obj, attrNameFromVal(nameVal)); } catch (PyException const&) { return defaultVal; }
}
// `setattr(obj, name, value)` builtin - thin wrapper over `setAttr`. Takes
// `obj` by const reference even though it logically mutates it: an
// instance's attribute dict lives behind a `shared_ptr` (`Val::dict`), so
// writing through it never needs a non-const `Val&` to the handle itself
// - this also lets `setattr(...)` be called with a non-lvalue first
// argument (e.g. the result of a function call), matching every other
// builtin's calling convention here.
inline void setattrBuiltin(Val const& obj, Val const& nameVal, Val value) {
    Val mutableObj = obj; // shares the same underlying attribute dict (shared_ptr)
    setAttr(mutableObj, attrNameFromVal(nameVal), std::move(value));
}
// `hasattr(obj, name)` builtin - true iff `getAttr` would succeed.
inline bool hasattrBuiltin(Val const& obj, Val const& nameVal) {
    try { getAttr(obj, attrNameFromVal(nameVal)); return true; } catch (PyException const&) { return false; }
}
// `delattr(obj, name)` builtin - removes `name` from the instance's own
// attribute dict (methods/properties aren't instance attributes in this
// engine's model, so `delattr` only ever applies to plain `self.x = ...`-
// style instance data, matching the common real-world use of this
// builtin).
inline void delattrBuiltin(Val const& obj, Val const& nameVal) {
    std::string name = attrNameFromVal(nameVal);
    if (obj.k != K::Object) pyError(std::format("TypeError: '{}' object has no attribute '{}'", obj.typeName(), name));
    if (!obj.dict->erase(Val::str(name))) {
        // Real `__slots__` restriction note: CPython's actual message for
        // deleting a never-DECLARED attribute name on a fully slotted
        // instance reuses the exact same "...and no __dict__ for setting
        // new attributes" wording as the SET side (see `setAttr`) - this
        // matches that. (One further, narrower CPython quirk this does
        // NOT replicate: deleting an already-declared-but-currently-UNSET
        // slot raises `AttributeError` with the bare slot NAME as its
        // only argument, e.g. `str(exc) == "x"` rather than a full
        // sentence - an obscure implementation detail of CPython's
        // member-descriptor `__delete__`, disclosed here rather than
        // silently claimed as matched.)
        std::string const delClassName = obj.className();
        if (auto const& slots = effectiveSlotNames(delClassName); slots.has_value() && !slots->count(name)) {
            pyError(std::format("AttributeError: '{}' object has no attribute '{}' and no __dict__ for setting new attributes", delClassName, name));
        }
        pyError(std::format("AttributeError: '{}' object has no attribute '{}'", delClassName, name));
    }
}
// `vars(obj)` builtin - a shallow copy of the instance's own attribute
// dict (real Python's `vars()` returns the actual `__dict__` object
// itself, so mutating the result would mutate the instance too - this
// engine's objects have no directly-exposed `__dict__` value to return,
// so a copy is handed back instead; a disclosed, deliberate narrowing
// that only matters if calling code mutates the returned dict expecting
// it to alias the instance).
inline Val varsBuiltin(Val const& obj) {
    if (obj.k == K::Exception) return getAttr(obj, "__dict__");
    if (obj.k != K::Object) pyError("TypeError: vars() argument must have __dict__ attribute");
    return Val::dict_(ValDict(*obj.dict));
}

// Real CPython's `ABCMeta`/`__abstractmethods__` enforcement: walks
// `className`'s full MRO collecting every method name EVER declared
// `@abstractmethod` anywhere in the hierarchy, then - for each such name -
// checks whether the MOST-DERIVED definition of that name (exactly what
// `findMethod` itself would resolve to, i.e. real attribute-lookup order)
// is STILL the abstract one, or whether some more-derived class already
// overrode it with a concrete implementation. Only the former are
// "outstanding" - exactly matching real Python's `__abstractmethods__`
// frozenset semantics (not just "any abstractmethod anywhere in the
// hierarchy", which would incorrectly keep flagging an already-overridden
// method as abstract forever). Returned pre-sorted alphabetically, since
// that's the exact order real CPython's own error message lists them in.
inline std::vector<std::string> outstandingAbstractMethods(std::string const& className) {
    std::unordered_set<std::string> candidateNames;
    for (auto const& cur : classMRO(className)) {
        auto it = classRegistry().find(cur);
        if (it == classRegistry().end()) continue;
        for (auto const& nm : it->second.declaredAbstractMethods) candidateNames.insert(nm);
    }
    std::vector<std::string> out;
    for (auto const& nm : candidateNames) {
        std::string owner;
        if (!findMethod(className, nm, &owner)) continue; // shouldn't happen - declared somewhere means it exists
        auto ownerIt = classRegistry().find(owner);
        if (ownerIt != classRegistry().end() && ownerIt->second.declaredAbstractMethods.count(nm)) {
            out.push_back(nm);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// A fresh, blank instance of `className` - no `__new__` lookup, no
// `__init__` call, just the empty-attribute-dict allocation itself. This
// is exactly what real CPython's own `object.__new__(cls)` does (and
// also matches `object()` called directly - see `emitCall`'s `object`
// special case in codegen.cpp) - the universal base case every
// `__new__` override chain eventually bottoms out at. Also used directly
// by `instantiate` below for the common case of a class with no
// `__new__` override anywhere in its MRO.
inline Val blankInstantiate(std::string const& className) { return Val::object_(className); }

// `ClassName(args)` - construct a new instance via CPython's real
// two-phase protocol: first `__new__(cls, *args, **kwargs)` (which
// allocates - and may fully initialize, or even return some entirely
// different pre-existing object, e.g. the classic singleton idiom - the
// instance), THEN, only if `__new__` returned an instance of `className`
// itself (or one if its subclasses - approximated here via `classIsA`,
// since this engine has no separate runtime subclass-instance check),
// `__init__(self, *args, **kwargs)` on that same result. If no class in
// the MRO defines a custom `__new__`, this is exactly equivalent to the
// previous simpler behavior (allocate a blank instance, then call
// `__init__` if present) - so the overwhelming majority of classes with
// no `__new__` override see no behavior change at all.
inline Val instantiate(std::string const& className, std::vector<Val> args, std::vector<std::pair<std::string, Val>> kwargs) {
    if (auto outstanding = outstandingAbstractMethods(className); !outstanding.empty()) {
        std::string joined;
        for (std::size_t i = 0; i < outstanding.size(); ++i) {
            if (i) joined += ", ";
            joined += "'" + outstanding[i] + "'";
        }
        pyError(std::format("TypeError: Can't instantiate abstract class {} without an implementation for abstract method{} {}",
                             className, outstanding.size() > 1 ? "s" : "", joined));
    }
    Val self;
    if (ValFunc const* newFn = findMethod(className, "__new__")) {
        std::vector<Val> newArgs; newArgs.reserve(args.size() + 1);
        newArgs.push_back(Val::str(className)); // `cls` - see the classmethod `cls`-is-a-string narrowing
        for (auto& a : args) newArgs.push_back(a);
        self = (*newFn)(std::move(newArgs), kwargs);
    } else {
        self = blankInstantiate(className);
    }
    // CPython's own rule (`type.__call__`): `__init__` only runs if
    // `__new__`'s result actually IS an instance of the class being
    // constructed (or a subclass) - a factory `__new__` that returns some
    // unrelated object (e.g. caching/pooling patterns) skips `__init__`
    // entirely. A blank/no-override allocation is trivially always "an
    // instance of its own class", so this is never a visible behavior
    // change for the common no-`__new__` case.
    if (self.k == K::Object && classIsA(self.className(), className)) {
        if (ValFunc const* init = findMethod(className, "__init__")) {
            std::vector<Val> boundArgs; boundArgs.reserve(args.size() + 1);
            boundArgs.push_back(self);
            for (auto& a : args) boundArgs.push_back(std::move(a));
            (*init)(std::move(boundArgs), kwargs);
        } else if (!args.empty() || !kwargs.empty()) {
            pyError(std::format("TypeError: {}() takes no arguments", className));
        }
    }
    return self;
}

// `type(x)` - a user-defined class instance shows as `<class
// '__main__.Dog'>`, matching CPython's own module-qualified repr for a
// top-level script's classes (this engine has no real module system, but
// every user program is its own `__main__`, so the prefix is always
// correct); every other kind keeps the plain unqualified name exactly as
// before (`<class 'int'>`, not `<class 'builtins.int'>` - also matching
// CPython, which doesn't qualify its own builtins either).
// Backing implementation of every `await EXPR` (see parsePower's doc
// comment for why this exists as a real runtime call rather than being
// elided at parse time). For the overwhelming majority of values - the
// result of calling one of this engine's `async def` functions, which
// already ran to completion synchronously - this is a pure identity
// pass-through, since there is nothing left to "unwrap". The one
// exception: the `asyncio` shim module's synthetic `Task`/`Future`
// classes (see `builtinShimModuleSource` in codegen.cpp) are real object
// values representing "a coroutine's eventual result", and a genuine
// `await` on one of those must yield the wrapped result, not the
// Task/Future object itself - mirrored here by calling its `.result()`
// method. Harmless/idempotent if called on an already-plain value or
// even on an already-unwrapped result (handles `await await x`).
inline Val awaitVal(Val const& v) {
    if (v.k == K::Object) {
        std::string const& cn = v.className();
        if (cn == "Task" || cn == "Future") {
            if (ValFunc const* m = findMethod(cn, "result")) {
                std::vector<Val> args{v};
                return (*m)(std::move(args), {});
            }
        }
    }
    return v;
}

inline Val typeOf(Val const& v) {
    if (v.k == K::Exception) {
        auto it = classRegistry().find(v.excType());
        if (it != classRegistry().end() && it->second.isExceptionClass) {
            return Val::type_("__main__." + v.excType());
        }
    }
    // An internal builtin helper "class" (its registry name wrapped in
    // `<...>`, e.g. `<list_iterator>` - see ensureBuiltinIteratorClassRegistered's
    // comment, used for both iter()'s return value and every generator
    // function's eagerly-materialized result) is never a real user-defined
    // `__main__`-module class, so it must not get that prefix - this also
    // happens to land on the exact same `<class 'list_iterator'>` text
    // real CPython itself prints for `type(iter([...]))`.
    if (v.k == K::Object) {
        std::string const& cn = v.className();
        // `NotImplemented`'s reserved className doesn't literally match
        // its real Python type name the way every other internal-class
        // name (`<ellipsis>` -> `ellipsis`, `<list_iterator>` ->
        // `list_iterator`, etc.) does by just stripping the `<...>` -
        // CPython calls it `NotImplementedType`, not `not-implemented` -
        // so this needs its own special case, mirroring typeName()'s own
        // (see its doc comment).
        if (cn == "<not-implemented>") return Val::type_("NotImplementedType");
        bool isInternal = !cn.empty() && cn.front() == '<' && cn.back() == '>';
        return Val::type_(isInternal ? cn.substr(1, cn.size() - 2) : "__main__." + cn);
    }
    return Val::type_(std::string(v.typeName()));
}

// =======================================================================
// Builtins: len(), int(), float(), str(), bool(), list(), dict(), set(),
// tuple(), abs(), min(), max(), sum(), sorted(), range(), input()
// =======================================================================

// `id(x)` - CPython's real id() is the object's memory address, which no
// transpiler could ever reproduce; this instead returns a value that's
// merely *consistent* (same logical value -> same id every time it's
// computed, different values usually -> different ids), which is exactly
// what the overwhelmingly common real-world use of id() actually checks
// (`id(a) == id(b)` as an identity probe) - a disclosed, deliberate
// approximation, not literal CPython id-value parity (see
// DOCUMENTATION.md).
inline Val idOf(Val const& v) {
    std::uintptr_t p = 0;
    switch (v.k) {
        case K::Str: case K::Bytes: case K::ByteArray: p = reinterpret_cast<std::uintptr_t>(v.s.get()); break;
        case K::List: case K::Tuple: p = reinterpret_cast<std::uintptr_t>(v.list.get()); break;
        case K::Dict: case K::Set: case K::FrozenSet: p = reinterpret_cast<std::uintptr_t>(v.dict.get()); break;
        case K::Func: p = reinterpret_cast<std::uintptr_t>(v.func.get()); break;
        case K::Exception: case K::Type: p = reinterpret_cast<std::uintptr_t>(v.s.get()); break;
        case K::Object: p = reinterpret_cast<std::uintptr_t>(v.dict.get()); break;
        case K::None: p = 1; break;
        case K::Bool: p = v.b ? 3u : 2u; break;
        case K::Int: p = static_cast<std::uintptr_t>(v.i) * 8u + 17u; break;
        case K::BigInt: p = reinterpret_cast<std::uintptr_t>(v.big.get()); break;
        case K::Float: p = static_cast<std::uintptr_t>(std::hash<double>{}(v.f)); break;
        case K::Complex: p = static_cast<std::uintptr_t>(hashCombine(std::hash<double>{}(v.f), std::hash<double>{}(v.imag))); break;
        case K::Iterator: p = reinterpret_cast<std::uintptr_t>(v.iterFn.get()); break;
        case K::Coroutine: p = reinterpret_cast<std::uintptr_t>(v.awaitable.get()); break;
        case K::Slice: p = reinterpret_cast<std::uintptr_t>(v.list.get()); break;
    }
    return Val::integer(static_cast<std::int64_t>(p));
}

inline std::int64_t lenOf(Val const& v) {
    switch (v.k) {
        case K::Str: return utf8CharCount(*v.s);
        case K::Bytes: case K::ByteArray: return static_cast<std::int64_t>(v.s->size());
        case K::List: case K::Tuple: return static_cast<std::int64_t>(v.list->size());
        case K::Set: case K::FrozenSet: case K::Dict: return static_cast<std::int64_t>(v.dict->size());
        case K::Object: {
            if (ValFunc const* m = findMethod(v.className(), "__len__")) {
                std::vector<Val> args{v};
                BigInt length = indexBigInt((*m)(std::move(args), {}));
                if (length.neg) pyError("ValueError: __len__() should return >= 0");
                std::int64_t narrowed = 0;
                if (!length.toI64(narrowed)) pyError("OverflowError: cannot fit 'int' into an index-sized integer");
                return narrowed;
            }
            pyError(std::format("TypeError: object of type '{}' has no len()", v.typeName()));
        }
        // `len(EnumClass)` - see `Codegen::expandEnum`'s doc comment.
        case K::Type: {
            std::string cls = bareClassName(v.className());
            auto it = classRegistry().find(cls);
            if (it != classRegistry().end() && it->second.isEnum) return static_cast<std::int64_t>(enumMembersOf(cls).size());
            pyError(std::format("TypeError: object of type '{}' has no len()", v.typeName()));
        }
        default: pyError(std::format("TypeError: object of type '{}' has no len()", v.typeName()));
    }
}

inline Val toIntConv(Val const& v) {
    // `int(an IntEnum/IntFlag member)` - real Python: trivially `True`
    // since `IntEnum`/`IntFlag` already ARE `int` (no conversion needed
    // at all); this engine represents them as `K::Object` instead, so
    // unwrap to the underlying `.value` first.
    if (Val prim = unwrapEnumPrimitive(v); prim.k != v.k) return toIntConv(prim);
    if (v.k == K::Int || v.k == K::BigInt) return v;
    if (v.k == K::Bool) return Val::integer(v.b ? 1 : 0);
    if (v.k == K::Float) {
        if (std::isnan(v.f)) pyError("ValueError: cannot convert float NaN to integer");
        if (!std::isfinite(v.f)) pyError("OverflowError: cannot convert float infinity to integer");
        BigInt integer;
        (void)exactDoubleToBigInt(std::trunc(v.f), integer); // finite truncation is an exact integral double
        return Val::bigint_(std::move(integer));
    }
    if (v.k == K::Str) {
        // `int("...")` on a string whose digits describe a value outside
        // int64 range (e.g. `int("123456789012345678901234567890")`) must
        // produce the exact arbitrary-precision value, not raise/truncate
        // - trimming whitespace and an optional leading sign first, then
        // trying the fast `std::stoll` path, and only falling to
        // `BigInt::fromDigits` (which needs an unsigned digit string) if
        // that overflows, so the overwhelmingly common in-range case pays
        // no extra cost.
        std::string trimmed = *v.s;
        std::size_t b = 0, e = trimmed.size();
        while (b < e && std::isspace(static_cast<unsigned char>(trimmed[b]))) ++b;
        while (e > b && std::isspace(static_cast<unsigned char>(trimmed[e - 1]))) --e;
        std::string core = trimmed.substr(b, e - b);
        bool neg = false;
        std::string digitsOnly = core;
        if (!digitsOnly.empty() && (digitsOnly[0] == '+' || digitsOnly[0] == '-')) {
            neg = digitsOnly[0] == '-';
            digitsOnly = digitsOnly.substr(1);
        }
        bool allDigits = !digitsOnly.empty() && std::all_of(digitsOnly.begin(), digitsOnly.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
        if (allDigits) {
            try {
                std::size_t pos = 0;
                std::int64_t r = std::stoll(core, &pos);
                if (pos == core.size()) return Val::integer(r);
            } catch (std::out_of_range const&) {
                BigInt mag = BigInt::fromDigits(digitsOnly, 10);
                mag.neg = neg;
                mag.trim();
                return Val::bigint_(mag);
            } catch (...) { /* fall through to the ValueError below */ }
        }
        pyError(std::format("ValueError: invalid literal for int() with base 10: {}", reprString(*v.s)));
    }
    if (v.k == K::Object) {
        if (ValFunc const* method = findMethod(v.className(), "__int__")) {
            std::vector<Val> args{v};
            Val result = (*method)(std::move(args), {});
            Val primitive = unwrapEnumPrimitive(result);
            if (primitive.k == K::Int || primitive.k == K::Bool || primitive.k == K::BigInt)
                return Val::bigint_(primitive.asBigInt());
            pyError(std::format("TypeError: __int__ returned non-int (type '{}')", result.typeName()));
        }
        if (std::optional<BigInt> index = tryIndexBigInt(v))
            return Val::bigint_(std::move(*index));
    }
    pyError(std::format("TypeError: int() argument must be a string, a bytes-like object or a real number, not '{}'", v.typeName()));
}
inline Val toFloatConv(Val const& v) {
    if (Val prim = unwrapEnumPrimitive(v); prim.k != v.k) return toFloatConv(prim);
    if (v.k == K::Float) return v;
    if (v.k == K::Int) return Val::floating(static_cast<double>(v.i));
    if (v.k == K::BigInt) return Val::floating(v.big->toDouble());
    if (v.k == K::Bool) return Val::floating(v.b ? 1.0 : 0.0);
    if (v.k == K::Str) {
        try { return Val::floating(std::stod(*v.s)); }
        catch (...) { pyError(std::format("ValueError: could not convert string to float: {}", reprString(*v.s))); }
    }
    pyError(std::format("TypeError: float() argument must be a string or a real number, not '{}'", v.typeName()));
}
inline Val toBoolConv(Val const& v) { return Val::boolean(v.truthy()); }
inline Val toStrConv(Val const& v) { return Val::str(toStr(v)); }

inline Val absVal(Val const& v) {
    if (v.k == K::Int) {
        if (v.i == INT64_MIN) return Val::bigint_(BigInt::negate(BigInt::fromI64(v.i)));
        return Val::integer(v.i < 0 ? -v.i : v.i);
    }
    if (v.k == K::BigInt) { BigInt r = *v.big; r.neg = false; return Val::bigint_(r); }
    if (v.k == K::Float) return Val::floating(std::fabs(v.f));
    if (v.k == K::Bool) return Val::integer(v.b ? 1 : 0);
    if (v.k == K::Complex) return Val::floating(std::hypot(v.f, v.imag)); // magnitude - matches CPython's abs(complex) exactly (same hypot())
    pyError(std::format("TypeError: bad operand type for abs(): '{}'", v.typeName()));
}

inline ValList iterableToList(Val const& v) {
    Val iterator = iterBuiltin(v);
    ValList out;
    for (;;) {
        try {
            out.push_back(nextBuiltin(iterator));
        } catch (PyException const& e) {
            if (excIsA(e.type, "StopIteration")) return out;
            throw;
        }
    }
}

// The read-modify-write lowering for `container[start:stop:step] += rhs`
// first obtains a fresh slice value. If that value is a list, Python's
// `list.__iadd__` accepts any iterable (unlike ordinary `list + list`,
// which requires another list), so extend a private slice copy with the
// iterable before assigning it back. Non-list values use the ordinary
// augmented-operation fallback; they will either combine normally or
// raise before the subsequent slice-store, matching the operation order.
inline Val listAugmentedAdd(Val const& left, Val const& right) {
    if (left.k != K::List) return opAdd(left, right);
    Val result = left; // the slice is a fresh list, not an alias of the original container
    ValList additions = iterableToList(right);
    result.list->insert(result.list->end(), additions.begin(), additions.end());
    return result;
}

// Real `dict(x)` single-positional-argument construction semantics
// (used by the `dict(...)` builtin call - see emitBuiltinCall's "dict"
// case): `x` may be an existing mapping (every key/value copied as-is,
// same as `dictMergeInto`), OR any iterable of exactly-2-element
// key/value pairs (`dict([("a", 1), ("b", 2)])`, `dict(zip(keys,
// vals))`, `dict(some_dict.items())`, ...) - matching real CPython's own
// two accepted forms for this argument exactly. Raises the same general
// shape of error CPython gives for a malformed pair element.
inline void dictInitFrom(ValDict& dst, Val const& src) {
    if (src.k == K::Dict) { for (auto const& kv : *src.dict) dst.set(kv.first, kv.second); return; }
    Val iterator = iterBuiltin(src);
    for (;;) {
        Val item;
        try { item = nextBuiltin(iterator); }
        catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) return; throw; }
        ValList pair = iterableToList(item);
        if (pair.size() != 2) {
            pyError(std::format("ValueError: dictionary update sequence element has length {}; 2 is required", pair.size()));
        }
        dst.set(pair[0], pair[1]);
    }
}

// =======================================================================
// `re` module support - backs `builtinShimModuleSource`'s "re" entry.
//
// Design: only the two pieces of behavior that genuinely need a real
// regex ENGINE (compiling a pattern and running it against a string;
// escaping a literal string) are implemented here, natively, on top of
// `<regex>`'s ECMAScript grammar. Every other piece of real `re` module
// behavior - `findall`, `finditer`, `sub`/`subn`, `split`, and the
// `Match` object's own `.group()`/`.groups()`/`.groupdict()`/`.span()`
// methods - is implemented in ordinary Python inside the shim itself,
// built on top of just `reMatchRaw`/`reFinditerRaw` returning a plain
// dict of primitive values (not a native "Match" object of its own) -
// exactly the same "native hook backs a pure-Python wrapper" shape
// `math`/`sys` already use elsewhere in this file.
//
// Disclosed, deliberate scope narrowings versus full Python `re` syntax
// (`std::regex`'s ECMAScript grammar is the hard ceiling here):
//   - Lookbehind (`(?<=...)`/`(?<!...)`) is NOT supported - raises a
//     clear `re.error` rather than silently mismatching. Lookahead
//     (`(?=...)`/`(?!...)`) IS supported (ECMAScript has it natively).
//   - `re.VERBOSE`/`re.X` (whitespace/comment-insensitive patterns) is
//     NOT supported - raises a clear `re.error` if an inline `(?x)` flag
//     group is seen; the `re.VERBOSE` flag CONSTANT itself is still
//     exported (for `flags & re.VERBOSE`-style code to at least parse),
//     it just has no effect if actually passed to `compile`/`match`/etc.
//   - `(?P=name)` named backreferences are not retranslated to their
//     numeric form - plain numbered backreferences (`\1`-`\9`) work
//     unchanged (ECMAScript's own backreference syntax already matches
//     Python's one-to-one for single-digit group numbers).
//   - Inline flag groups (`(?i)`, `(?im)`, ...) are only recognized as a
//     literal PREFIX of the whole pattern (the overwhelmingly common
//     real-world placement); a scoped form (`(?i:...)`) is not supported.
//   - `pos`/`endpos` only `pos` is supported (`endpos` is not).
// =======================================================================
struct ReCompiled {
    std::regex rx;
    std::unordered_map<std::string, int> groupNames; // name -> 1-based group index
};

// Translates a Python regex pattern into the ECMAScript syntax
// `std::regex` understands, tracking each named group's 1-based index
// (Python numbers every capturing group - named or not - in left-to-
// right order of its opening parenthesis) and folding any leading inline
// flag group into `flags` along the way. See this section's own doc
// comment above for every disclosed narrowing this simplification makes.
inline std::string reTranslate(std::string const& pat, std::unordered_map<std::string,int>& names, std::uint64_t& flags) {
    std::string out; out.reserve(pat.size() + 8);
    std::size_t i = 0;
    int capIdx = 0;
    bool inClass = false;
    if (pat.size() >= 3 && pat[0] == '(' && pat[1] == '?') {
        std::size_t j = 2;
        std::string flagChars;
        while (j < pat.size() && (pat[j]=='i'||pat[j]=='m'||pat[j]=='s'||pat[j]=='x'||pat[j]=='a'||pat[j]=='u'||pat[j]=='L')) { flagChars += pat[j]; ++j; }
        if (j < pat.size() && pat[j] == ')' && !flagChars.empty()) {
            for (char c : flagChars) {
                if (c=='i') flags |= 2;
                else if (c=='m') flags |= 8;
                else if (c=='s') flags |= 16;
                else if (c=='x') pyError("re.error: inline VERBOSE flag '(?x)' is not supported by this engine's `re` shim");
            }
            i = j + 1;
        }
    }
    bool dotall = (flags & 16) != 0;
    for (; i < pat.size(); ++i) {
        char c = pat[i];
        if (inClass) {
            out += c;
            if (c == '\\' && i + 1 < pat.size()) { out += pat[++i]; continue; }
            if (c == ']') inClass = false;
            continue;
        }
        if (c == '\\' && i + 1 < pat.size()) {
            char n = pat[i+1];
            if (n == 'A') { out += '^'; ++i; continue; }
            if (n == 'Z') { out += '$'; ++i; continue; }
            out += c; out += n; ++i; continue;
        }
        if (c == '[') { inClass = true; out += c; continue; }
        if (c == '.' && dotall) { out += "[\\s\\S]"; continue; }
        if (c == '(') {
            if (i + 3 < pat.size() && pat[i+1] == '?' && pat[i+2] == 'P' && pat[i+3] == '<') {
                std::size_t close = pat.find('>', i + 4);
                if (close == std::string::npos) pyError("re.error: missing >, unterminated name");
                names[pat.substr(i + 4, close - (i + 4))] = ++capIdx;
                out += '('; i = close; continue;
            }
            if (i + 2 < pat.size() && pat[i+1] == '?' && pat[i+2] == '#') {
                std::size_t close = pat.find(')', i + 3);
                if (close == std::string::npos) pyError("re.error: missing ), unterminated comment");
                i = close; continue;
            }
            if (i + 3 < pat.size() && pat[i+1] == '?' && pat[i+2] == '<' && (pat[i+3] == '=' || pat[i+3] == '!')) {
                pyError("re.error: lookbehind assertions are not supported by this engine's `re` shim");
            }
            if (i + 1 < pat.size() && pat[i+1] == '?') { out += c; continue; } // non-capturing / lookahead / etc - unchanged
            ++capIdx;
            out += c;
            continue;
        }
        out += c;
    }
    return out;
}

inline ReCompiled reCompileFor(std::string const& pattern, std::int64_t flagsIn) {
    std::uint64_t flags = static_cast<std::uint64_t>(flagsIn);
    ReCompiled rc;
    std::string translated = reTranslate(pattern, rc.groupNames, flags);
    auto opts = std::regex::ECMAScript;
    if (flags & 2) opts |= std::regex::icase;
    if (flags & 8) opts |= std::regex::multiline;
    try {
        rc.rx = std::regex(translated, opts);
    } catch (std::regex_error const& e) {
        pyError(std::format("re.error: {}", e.what()));
    }
    return rc;
}

inline Val reBuildMatchDict(ReCompiled const& rc, std::smatch const& m, std::string const& text, std::size_t base) {
    ValList groups; ValList spans;
    for (std::size_t g = 0; g < m.size(); ++g) {
        if (m[g].matched) {
            groups.push_back(Val::str(m[g].str()));
            auto start = static_cast<std::int64_t>(base) + static_cast<std::int64_t>(m.position(g));
            auto stop = start + static_cast<std::int64_t>(m.length(g));
            spans.push_back(Val::tuple_({Val::integer(start), Val::integer(stop)}));
        } else {
            groups.push_back(Val::none());
            spans.push_back(Val::none());
        }
    }
    // Inserted in ascending group-index order (not `rc.groupNames`'
    // native hash-map iteration order) so the resulting dict's insertion
    // order - which this engine's dict faithfully preserves and iterates
    // in, exactly like real CPython - matches the order the named groups
    // were actually declared in the pattern, exactly like real CPython's
    // own `Match.groupdict()` does.
    std::vector<std::pair<std::string,int>> orderedNames(rc.groupNames.begin(), rc.groupNames.end());
    std::sort(orderedNames.begin(), orderedNames.end(), [](auto const& a, auto const& b) { return a.second < b.second; });
    ValDict namesDict;
    for (auto const& kv : orderedNames) namesDict.set(Val::str(kv.first), Val::integer(kv.second));
    ValDict result;
    result.set(Val::str("groups"), Val::list_(std::move(groups)));
    result.set(Val::str("spans"), Val::list_(std::move(spans)));
    result.set(Val::str("names"), Val::dict_(std::move(namesDict)));
    result.set(Val::str("string"), Val::str(text));
    return Val::dict_(std::move(result));
}

inline std::int64_t reFlagsAsI32(Val const& value) {
    Val flags = unwrapEnumPrimitive(value);
    if (flags.k != K::Int && flags.k != K::Bool && flags.k != K::BigInt)
        pyError(std::format("TypeError: unsupported operand type(s) for &: '{}' and 'int'", flags.typeName()));
    BigInt exact = flags.asBigInt();
    std::int64_t narrowed = 0;
    if (!exact.toI64(narrowed) || narrowed < std::numeric_limits<int>::min() ||
        narrowed > std::numeric_limits<int>::max())
        pyError("OverflowError: Python int too large to convert to C int");
    return narrowed;
}
inline std::string const& reRequirePattern(Val const& pattern) {
    if (pattern.k == K::Str) return *pattern.s;
    if (pattern.k == K::Bytes || pattern.k == K::ByteArray)
        pyError("TypeError: bytes patterns are not supported by this engine's re shim");
    pyError("TypeError: first argument must be string or compiled pattern");
}
inline std::string const& reRequireText(Val const& text) {
    if (text.k == K::Str) return *text.s;
    if (text.k == K::Bytes || text.k == K::ByteArray)
        pyError("TypeError: cannot use a string pattern on a bytes-like object");
    pyError(std::format("TypeError: expected string or bytes-like object, got '{}'", text.typeName()));
}
// `mode`: 0 = `match` (anchored at `pos`, may stop before the end of the
// string), 1 = `search` (scans forward from `pos`), 2 = `fullmatch`
// (anchored at `pos` AND must consume all the way to the end of the
// string). Returns `Val::none()` on no match, matching real `re.match`/
// `search`/`fullmatch`'s own "`None` on failure" return convention
// exactly (the shim's `Pattern` class passes this straight through
// unwrapped rather than ever raising).
inline Val reMatchRaw(Val const& patternV, Val const& flagsV, Val const& textV, Val const& posV, Val const& modeV) {
    std::string const& text = reRequireText(textV);
    std::string const& pattern = reRequirePattern(patternV);
    std::int64_t pos = indexAsI64(posV, "OverflowError: Python int too large to convert to C ssize_t");
    std::int64_t mode = modeV.asInt();
    if (pos < 0) pos = 0;
    if (pos > static_cast<std::int64_t>(text.size())) return Val::none();
    ReCompiled rc = reCompileFor(pattern, reFlagsAsI32(flagsV));
    std::string sub = text.substr(static_cast<std::size_t>(pos));
    std::smatch m;
    auto mf = std::regex_constants::match_default;
    if (pos > 0) mf |= std::regex_constants::match_prev_avail;
    if (mode == 1) {
        if (!std::regex_search(sub, m, rc.rx, mf)) return Val::none();
        return reBuildMatchDict(rc, m, text, static_cast<std::size_t>(pos));
    }
    if (!std::regex_search(sub, m, rc.rx, mf | std::regex_constants::match_continuous)) return Val::none();
    if (mode == 2 && static_cast<std::size_t>(m.position(0) + m.length(0)) != sub.size()) return Val::none();
    return reBuildMatchDict(rc, m, text, static_cast<std::size_t>(pos));
}

// All non-overlapping matches scanning left to right from the very start
// of `text` (empty matches correctly advance by one position rather than
// looping forever - `std::sregex_iterator` already handles this exactly
// like real Python's `re.finditer` does). Backs `findall`/`finditer`/
// `sub`/`subn`/`split`, all implemented in the shim's own Python source
// purely by stitching these raw match dicts back together against the
// original string - see this section's top doc comment.
inline Val reFinditerRaw(Val const& patternV, Val const& flagsV, Val const& textV) {
    std::string const& text = reRequireText(textV);
    std::string const& pattern = reRequirePattern(patternV);
    ReCompiled rc = reCompileFor(pattern, reFlagsAsI32(flagsV));
    ValList out;
    auto begin = std::sregex_iterator(text.begin(), text.end(), rc.rx);
    auto end = std::sregex_iterator();
    for (auto it = begin; it != end; ++it) out.push_back(reBuildMatchDict(rc, *it, text, 0));
    return Val::list_(std::move(out));
}

inline Val reEscapeVal(Val const& v) {
    std::string const& s = *v.s;
    std::string out; out.reserve(s.size() * 2);
    static std::string const special = "()[]{}?*+-|^$\\.&~# \t\n\r\v\f";
    for (char c : s) {
        if (special.find(c) != std::string::npos) out += '\\';
        out += c;
    }
    return Val::str(std::move(out));
}

// =======================================================================
// Real, OS-backed filesystem primitives - back the `pathlib` pseudo-
// module's pure-Python `Path` class (see `builtinShimModuleSource`'s
// "pathlib" entry) for every operation that genuinely needs to touch the
// filesystem (existence/type checks, reading/writing file contents,
// creating/removing directories and files, listing a directory's
// entries, resolving an absolute/real path). All pure path-STRING
// manipulation (joining components, `.name`/`.stem`/`.suffix`/`.parent`/
// `.parts`, `.with_name`/`.with_suffix`, ...) is instead implemented
// directly in the shim's own Python source - it's ordinary string
// splitting/joining, already well within this engine's existing feature
// set, with no native primitive needed at all.
//
// Every operation here raises a real, correctly-typed Python exception
// (via the same `pyError("ExceptionType: message")` convention used
// throughout this file) on failure, exactly matching which exception
// type real CPython's `pathlib`/`os` raise for the same failure (e.g. a
// missing file for `read_text()` raises `FileNotFoundError`, not a
// generic `OSError`), so `try`/`except FileNotFoundError:` in user code
// built on top of this shim works correctly. Disclosed narrowing: the
// exception MESSAGE text is this engine's own (not guaranteed
// byte-for-byte identical to CPython's own OS-error strings) - only the
// exception TYPE and the fact that an error occurred at all are
// guaranteed, same disclosed narrowing already made for `json`'s
// `JSONDecodeError` above.
inline std::filesystem::path toFsPath(Val const& v) { return std::filesystem::path(*v.s); }

inline Val fsExists(Val const& p) {
    std::error_code ec;
    return Val::boolean(std::filesystem::exists(toFsPath(p), ec));
}
inline Val fsIsFile(Val const& p) {
    std::error_code ec;
    return Val::boolean(std::filesystem::is_regular_file(toFsPath(p), ec));
}
inline Val fsIsDir(Val const& p) {
    std::error_code ec;
    return Val::boolean(std::filesystem::is_directory(toFsPath(p), ec));
}
inline Val fsIsSymlink(Val const& p) {
    std::error_code ec;
    return Val::boolean(std::filesystem::is_symlink(toFsPath(p), ec));
}
inline Val fsIsAbsolute(Val const& p) {
    return Val::boolean(toFsPath(p).is_absolute());
}
// `std::filesystem::absolute` only textually prepends the current
// working directory (no symlink resolution, matching `Path.absolute()`
// exactly); `std::filesystem::canonical` additionally resolves symlinks
// and requires the path to actually exist (matching `Path.resolve()`'s
// real CPython behavior of raising on a nonexistent path only under
// `strict=True` - `resolve()`'s default, `strict=False`, instead falls
// back to the same textual-only resolution `absolute()` uses whenever
// the path doesn't exist, which is exactly what happens here too since
// the shim only ever calls the canonical form when it already knows
// the path exists).
inline Val fsAbsolute(Val const& p) {
    std::error_code ec;
    auto r = std::filesystem::absolute(toFsPath(p), ec);
    if (ec) pyError("OSError: " + ec.message());
    return Val::str(r.lexically_normal().string());
}
inline Val fsCanonical(Val const& p) {
    std::error_code ec;
    auto r = std::filesystem::canonical(toFsPath(p), ec);
    if (ec) pyError("OSError: " + ec.message());
    return Val::str(r.string());
}
inline Val fsCwd() {
    std::error_code ec;
    auto r = std::filesystem::current_path(ec);
    if (ec) pyError("OSError: " + ec.message());
    return Val::str(r.string());
}
inline Val fsHome() {
    char const* h = std::getenv("HOME");
    if (!h) h = std::getenv("USERPROFILE"); // Windows fallback
    if (!h) pyError("RuntimeError: could not determine home directory");
    return Val::str(std::string(h));
}
// Returns the raw bytes of `p`'s file contents as a `bytes` `Val` -
// `read_text()` in the shim decodes this itself (this engine's strings
// are plain UTF-8 throughout, so a valid-UTF-8 file's bytes are already a
// valid Python `str`'s backing storage with zero extra work; an actually
// invalid-UTF-8 file is a disclosed narrowing - CPython would raise
// `UnicodeDecodeError` under its own default `encoding`, this engine
// instead passes the raw bytes through unchanged).
inline Val fsReadBytes(Val const& p) {
    std::ifstream f(toFsPath(p), std::ios::binary);
    if (!f) pyError("FileNotFoundError: [Errno 2] No such file or directory: " + reprString(*p.s));
    std::ostringstream ss; ss << f.rdbuf();
    return Val::bytes_(ss.str());
}
inline Val fsWriteBytes(Val const& p, Val const& data) {
    std::ofstream f(toFsPath(p), std::ios::binary | std::ios::trunc);
    if (!f) pyError("OSError: [Errno 2] could not open for writing: " + reprString(*p.s));
    std::string const& raw = *data.s;
    f.write(raw.data(), static_cast<std::streamsize>(raw.size()));
    if (!f) pyError("OSError: write failed: " + reprString(*p.s));
    return Val::integer(static_cast<std::int64_t>(raw.size()));
}
inline Val fsWriteText(Val const& p, Val const& text) {
    return fsWriteBytes(p, Val::bytes_(*text.s));
}
inline Val fsMkdir(Val const& p, Val const& parentsV, Val const& existOkV) {
    bool parents = parentsV.truthy(), existOk = existOkV.truthy();
    std::error_code ec;
    std::filesystem::path fp = toFsPath(p);
    if (parents) {
        std::filesystem::create_directories(fp, ec);
        if (ec) pyError("OSError: " + ec.message());
        return Val::none();
    }
    bool created = std::filesystem::create_directory(fp, ec);
    if (ec) pyError("OSError: " + ec.message());
    if (!created) {
        if (existOk && std::filesystem::is_directory(fp)) return Val::none();
        pyError("FileExistsError: [Errno 17] File exists: " + reprString(*p.s));
    }
    return Val::none();
}
inline Val fsRmdir(Val const& p) {
    std::error_code ec;
    std::filesystem::path fp = toFsPath(p);
    if (!std::filesystem::exists(fp, ec)) pyError("FileNotFoundError: [Errno 2] No such file or directory: " + reprString(*p.s));
    if (!std::filesystem::remove(fp, ec) || ec) pyError("OSError: " + (ec ? ec.message() : std::string("directory not empty")));
    return Val::none();
}
inline Val fsUnlink(Val const& p, Val const& missingOkV) {
    bool missingOk = missingOkV.truthy();
    std::error_code ec;
    std::filesystem::path fp = toFsPath(p);
    if (!std::filesystem::exists(std::filesystem::symlink_status(fp, ec))) {
        if (missingOk) return Val::none();
        pyError("FileNotFoundError: [Errno 2] No such file or directory: " + reprString(*p.s));
    }
    std::filesystem::remove(fp, ec);
    if (ec) pyError("OSError: " + ec.message());
    return Val::none();
}
inline Val fsRename(Val const& src, Val const& dst) {
    std::error_code ec;
    std::filesystem::rename(toFsPath(src), toFsPath(dst), ec);
    if (ec) pyError("OSError: " + ec.message());
    return Val::none();
}
// Returns a plain sorted `list` of `str` entry names (not full paths -
// the shim joins each back onto the parent `Path` itself) directly
// inside `p` (non-recursive, matching `Path.iterdir()`'s own shallow
// behavior) - sorted for deterministic, reproducible output, since real
// directory-entry enumeration order is OS/filesystem-dependent and
// genuine CPython `iterdir()` itself makes no ordering guarantee either
// (programs that depend on a specific order already have to sort
// explicitly against real CPython too).
inline Val fsListDir(Val const& p) {
    std::error_code ec;
    std::filesystem::path fp = toFsPath(p);
    if (!std::filesystem::exists(fp, ec)) pyError("FileNotFoundError: [Errno 2] No such file or directory: " + reprString(*p.s));
    if (!std::filesystem::is_directory(fp, ec)) pyError("NotADirectoryError: [Errno 20] Not a directory: " + reprString(*p.s));
    std::vector<std::string> names;
    for (auto const& entry : std::filesystem::directory_iterator(fp, ec)) names.push_back(entry.path().filename().string());
    if (ec) pyError("OSError: " + ec.message());
    std::sort(names.begin(), names.end());
    ValList out; out.reserve(names.size());
    for (auto& n : names) out.push_back(Val::str(std::move(n)));
    return Val::list_(std::move(out));
}
inline Val fsFileSize(Val const& p) {
    std::error_code ec;
    auto sz = std::filesystem::file_size(toFsPath(p), ec);
    if (ec) pyError("FileNotFoundError: [Errno 2] No such file or directory: " + reprString(*p.s));
    return Val::integer(static_cast<std::int64_t>(sz));
}
inline Val fsMtime(Val const& p) {
    std::error_code ec;
    auto t = std::filesystem::last_write_time(toFsPath(p), ec);
    if (ec) pyError("FileNotFoundError: [Errno 2] No such file or directory: " + reprString(*p.s));
    // `file_time_type`'s epoch isn't guaranteed to be the Unix epoch
    // before C++20's `clock_cast` - converting through `system_clock`
    // (itself Unix-epoch-based on every real target this engine runs on)
    // gives a portable, real wall-clock Unix timestamp matching what
    // `Path.stat().st_mtime` reports in CPython.
    auto sctp = std::chrono::clock_cast<std::chrono::system_clock>(t);
    double secs = std::chrono::duration<double>(sctp.time_since_epoch()).count();
    return Val::floating(secs);
}

// Forward declaration: real definition is further below, in this file's
// async-engine section (needs `NativeAwaitable`/`AsyncTask`/`EventLoop`
// complete) - only the plain `Val -> Val` signature is needed up here.
inline Val awaitSync(Val const& v);
inline Val asyncGenAnext(Val const& generator);
inline Val asyncGenAsend(Val const& generator, Val const& sentValue);

// Async counterpart to iterBuiltin/nextBuiltin. `__aiter__` is resolved
// once, and async-for/comprehension code pulls and awaits exactly one
// `__anext__` result per body iteration instead of draining ahead.
inline Val asyncIterBuiltin(Val const& v) {
    if (v.k == K::Object && v.asyncGen) return v;
    if (v.k != K::Object) pyError(std::format("TypeError: '{}' object is not an async iterator", v.typeName()));
    ValFunc const* iterM = findMethod(v.className(), "__aiter__");
    if (!iterM) pyError(std::format("TypeError: '{}' object is not an async iterator", v.typeName()));
    Val iterObj = awaitSync((*iterM)({v}, {}));
    if (iterObj.k != K::Object || (!iterObj.asyncGen && !findMethod(iterObj.className(), "__anext__")))
        pyError(std::format("TypeError: __aiter__() returned non-async-iterator of type '{}'", iterObj.typeName()));
    return iterObj;
}
inline Val asyncNextAwaitableBuiltin(Val const& iterator) {
    if (iterator.k == K::Object && iterator.asyncGen) return asyncGenAnext(iterator);
    if (iterator.k != K::Object) pyError(std::format("TypeError: '{}' object is not an async iterator", iterator.typeName()));
    ValFunc const* nextM = findMethod(iterator.className(), "__anext__");
    if (!nextM) pyError(std::format("TypeError: '{}' object is not an async iterator", iterator.typeName()));
    return (*nextM)({iterator}, {});
}
inline Val asyncNextBuiltin(Val const& iterator) {
    return awaitSync(asyncNextAwaitableBuiltin(iterator));
}
inline ValList asyncIterableToList(Val const& v) {
    Val iterator = asyncIterBuiltin(v);
    ValList out;
    for (;;) {
        try { out.push_back(asyncNextBuiltin(iterator)); }
        catch (PyException const& e) { if (e.type == "StopAsyncIteration") return out; throw; }
    }
}

// bytes(...)/bytearray(...) constructor, covering every CPython call shape
// this engine supports: zero-arg (empty), single int (zero-filled of that
// length), single str (TypeError - real Python requires an explicit
// encoding, and this engine never silently guesses one), str+encoding
// (encoding name is accepted but ignored - a disclosed narrowing, safe
// because this engine has no internal Unicode representation so ASCII/
// UTF-8 text already round-trips byte-for-byte), another bytes-like value
// (copies its content, converting between bytes/bytearray as requested),
// or any other iterable (must yield ints in 0..255, else ValueError -
// matches CPython's `bytes must be in range(0, 256)`).
inline Val bytesConstruct(bool mutableResult) {
    return mutableResult ? Val::bytearray_(std::string()) : Val::bytes_(std::string());
}
inline Val bytesConstruct(Val const& a, bool mutableResult) {
    std::string out;
    if (a.k == K::Str) {
        pyRaise("TypeError", "string argument without an encoding");
    }
    if (std::optional<BigInt> count = tryIndexBigInt(a)) {
        std::int64_t length = 0;
        if (!count->toI64(length))
            pyError("OverflowError: cannot fit 'int' into an index-sized integer");
        if (length < 0) pyRaise("ValueError", "negative count");
        if (static_cast<std::uint64_t>(length) > static_cast<std::uint64_t>(out.max_size()))
            pyRaise("MemoryError", "cannot allocate memory for bytes object");
        out.assign(static_cast<std::size_t>(length), '\0');
    } else if (a.k == K::Bytes || a.k == K::ByteArray) {
        out = *a.s;
    } else {
        Val iterator = iterBuiltin(a);
        for (;;) {
            Val item;
            try { item = nextBuiltin(iterator); }
            catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) break; throw; }
            // The bytes constructor consumes each item through Python's
            // index protocol, not by requiring an exact built-in int.
            // `byteValueAsI64` accepts `__index__` and raises the same
            // TypeError for a non-indexable item.
            std::int64_t byte = byteValueAsI64(item, "ValueError: bytes must be in range(0, 256)");
            out.push_back(static_cast<char>(static_cast<unsigned char>(byte)));
        }
    }
    return mutableResult ? Val::bytearray_(std::move(out)) : Val::bytes_(std::move(out));
}
inline Val bytesConstruct(Val const& s, Val const& encoding, bool mutableResult) {
    if (s.k != K::Str) pyRaise("TypeError", "encoding without a string argument");
    (void)encoding; // accepted-but-ignored, see function comment above
    return mutableResult ? Val::bytearray_(*s.s) : Val::bytes_(*s.s);
}

// `complex("...")` - parses CPython's accepted textual forms: an optional
// surrounding whitespace and/or a single matching pair of parentheses,
// then a real part, an imaginary part (ending in `j`/`J`), or both
// concatenated with an explicit `+`/`-` between them (e.g. "3+4j",
// "-3-4j", "4j", "-4j", "3", "(3+4j)") - matching CPython's exact
// malformed-string rejection (`ValueError: complex() arg is a malformed
// string`) for anything else (embedded spaces, a trailing non-'j'
// character, two numbers not separated by a recognized sign, etc.).
inline Val complexFromString(std::string s) {
    auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; };
    std::size_t b = 0, e = s.size();
    while (b < e && isSpace(s[b])) b++;
    while (e > b && isSpace(s[e - 1])) e--;
    s = s.substr(b, e - b);
    auto malformed = []() -> Val { pyRaise("ValueError", "complex() arg is a malformed string"); };
    if (s.empty()) return malformed();
    if (s.front() == '(' && s.back() == ')') {
        s = s.substr(1, s.size() - 2);
        if (s.empty()) return malformed();
    }
    bool hasJ = (s.back() == 'j' || s.back() == 'J');
    std::string body = hasJ ? s.substr(0, s.size() - 1) : s;
    if (body.empty() && !hasJ) return malformed(); // shouldn't happen (s was non-empty) but keeps this self-contained
    // Scan from the right for a top-level '+'/'-' splitting a real part
    // from an imaginary part - skipping position 0 (a leading sign is
    // part of the first number, not a split) and any sign immediately
    // after 'e'/'E' (a float exponent's sign, e.g. "1e+10", not a split).
    long splitPos = -1;
    for (long idx = static_cast<long>(body.size()) - 1; idx >= 1; --idx) {
        char c = body[static_cast<std::size_t>(idx)];
        char prev = body[static_cast<std::size_t>(idx) - 1];
        if ((c == '+' || c == '-') && prev != 'e' && prev != 'E') { splitPos = idx; break; }
    }
    auto parseD = [&](std::string t) -> double {
        if (t.empty() || t == "+") t = "1";
        else if (t == "-") t = "-1";
        std::size_t pos = 0;
        double v;
        try { v = std::stod(t, &pos); } catch (...) { throw std::invalid_argument("bad"); }
        while (pos < t.size() && isSpace(t[pos])) pos++;
        if (pos != t.size()) throw std::invalid_argument("trailing");
        return v;
    };
    try {
        if (splitPos < 0) {
            double v = parseD(body);
            return hasJ ? Val::complex_(0.0, v) : Val::complex_(v, 0.0);
        }
        if (!hasJ) return malformed(); // two number parts without a trailing 'j' is never valid
        std::string realStr = body.substr(0, static_cast<std::size_t>(splitPos));
        std::string imagStr = body.substr(static_cast<std::size_t>(splitPos));
        double re = parseD(realStr);
        double im = parseD(imagStr);
        return Val::complex_(re, im);
    } catch (...) {
        return malformed();
    }
}
// `complex(...)` constructor, covering every CPython call shape this
// engine supports: zero-arg (0j), a single string (parsed via
// `complexFromString`), a single number or complex (copied/promoted),
// and the two-argument `complex(real, imag)` form - where each of
// `real`/`imag` may itself already be complex, combined via the exact
// same formula CPython's own `complex_new_impl` uses (`result = real +
// imag*1j`, i.e. `result.real = real.real - imag.imag; result.imag =
// real.imag + imag.real`) rather than naively requiring plain numbers -
// so e.g. `complex(1+2j, 3)` correctly gives `(1+5j)`, matching CPython
// exactly (this is intentionally permissive, not a narrowing).
inline Val complexConstruct() { return Val::complex_(0.0, 0.0); }
inline Val complexConstruct(Val const& a) {
    if (a.k == K::Str) return complexFromString(*a.s);
    if (a.k == K::Complex) return a;
    if (a.isNumeric()) return Val::complex_(a.asDouble(), 0.0);
    pyError(std::format("TypeError: complex() first argument must be a string or a number, not '{}'", a.typeName()));
}
inline Val complexConstruct(Val const& realArg, Val const& imagArg) {
    if (realArg.k == K::Str) pyRaise("TypeError", "complex() can't take second arg if first is a string");
    if (!(realArg.k == K::Complex || realArg.isNumeric())) pyError(std::format("TypeError: complex() first argument must be a string or a number, not '{}'", realArg.typeName()));
    if (imagArg.k == K::Str) pyRaise("TypeError", "complex() second arg can't be a string");
    if (!(imagArg.k == K::Complex || imagArg.isNumeric())) pyError(std::format("TypeError: complex() second argument must be a number, not '{}'", imagArg.typeName()));
    double rr = realArg.k == K::Complex ? realArg.f : realArg.asDouble();
    double ri = realArg.k == K::Complex ? realArg.imag : 0.0;
    double ir = imagArg.k == K::Complex ? imagArg.f : imagArg.asDouble();
    double ii = imagArg.k == K::Complex ? imagArg.imag : 0.0;
    return Val::complex_(rr - ii, ri + ir);
}

// Tuple/list-unpack assignment support (`a, b = ...`, `a, *b, c = ...`,
// `for a, b in ...`). Materializes any iterable into a real vector and
// validates its length up front, raising CPython's exact ValueError
// wording - this is what makes unpacking an iterable of the wrong length
// a loud, correctly-typed error instead of a silent truncation (too many
// values) or the wrong exception type (too few values).
// Dynamic call dispatch for a first-class function value - what a `lambda`
// (or any plain variable/list/dict element holding a callable, once
// assigned from one) actually invokes through at a call site like `f(5)`
// where `f` is a variable rather than a statically-known `def` name. Top-
// level `def`s and nested `def`s keep their much faster direct-call /
// closure-call codegen paths entirely unchanged - this is only reached
// for the "callee is a dynamic value" case.
inline Val callVal(Val const& f, std::vector<Val> args, std::vector<std::pair<std::string, Val>> kwargs) {
    if (f.k == K::Exception) {
        if (ValFunc const* m = findMethod(f.excType(), "__call__")) {
            std::vector<Val> boundArgs; boundArgs.reserve(args.size() + 1);
            boundArgs.push_back(f);
            for (auto& a : args) boundArgs.push_back(std::move(a));
            return (*m)(std::move(boundArgs), std::move(kwargs));
        }
    }
    if (f.k == K::Object) {
        // `obj(...)` on a class instance - dispatch to its `__call__`
        // method (prepending `obj` itself as the implicit `self`, exactly
        // like any other instance method call), making any class that
        // defines `__call__` a first-class callable value wherever a
        // function value would be accepted (passed as `key=`, stored in a
        // list/dict, etc. - not just the `obj(...)` call-site shape).
        if (ValFunc const* m = findMethod(f.className(), "__call__")) {
            std::vector<Val> boundArgs; boundArgs.reserve(args.size() + 1);
            boundArgs.push_back(f);
            for (auto& a : args) boundArgs.push_back(std::move(a));
            return (*m)(std::move(boundArgs), std::move(kwargs));
        }
    }
    // Calling one of the four builtin TYPE objects this engine represents
    // as a real K::Type value (see emitBuiltinAsValue's comment in
    // codegen.cpp - `int`/`float`/`str`/`bool` used as a plain value,
    // e.g. `sorted(xs, key=int)`, rather than written as an immediate
    // `int(...)` call expression, which bypasses this function entirely
    // via its own dedicated codegen). Exactly like calling the real
    // CPython type constructs an instance, so this must behave
    // identically to that direct call-expression form.
    if (f.k == K::Type && f.s) {
        // Zero-argument form (`int()` -> 0, `float()` -> 0.0, `str()` ->
        // "", `bool()` -> False) matches real CPython's own no-argument
        // defaults for these four types exactly - this is the shape
        // `collections.defaultdict(int)`/`defaultdict(list)`-style
        // `default_factory()` zero-arg invocation needs (same reasoning
        // as `emitBuiltinAsValue`'s `list`/`tuple`/`set`/`dict`
        // container-factory support, just for these four instead).
        if (args.empty() && kwargs.empty()) {
            if (*f.s == "int") return Val::integer(0);
            if (*f.s == "float") return Val::floating(0.0);
            if (*f.s == "str") return Val::str("");
            if (*f.s == "bool") return Val::boolean(false);
        }
        if (*f.s != "int" && *f.s != "float" && *f.s != "str" && *f.s != "bool") {
            // Not one of the four fake builtin K::Type values above - a
            // bare user-defined class NAME used as a value and then
            // called (`t = Foo; x = t(1, 2)`; see the `ExprKind::Name`
            // comment in codegen.cpp for why this is `Val::type_(
            // "__main__.Foo")`, prefixed exactly like `type(instance)`'s
            // own repr) - strip the same prefix and construct exactly
            // like the direct `Foo(1, 2)` call-expression form would.
            static std::string const kTypePrefix = "__main__.";
            std::string cls = f.s->rfind(kTypePrefix, 0) == 0 ? f.s->substr(kTypePrefix.size()) : *f.s;
            if (auto it = classRegistry().find(cls); it != classRegistry().end()) {
                if (it->second.isExceptionClass) return constructExcVal(cls, std::move(args), std::move(kwargs));
                return instantiate(cls, std::move(args), std::move(kwargs));
            }
            if (isBuiltinExceptionType(cls)) return constructExcVal(cls, std::move(args), std::move(kwargs));
            pyError(std::format("TypeError: '{}' object is not callable", f.typeName()));
        }
        if (args.size() != 1 || !kwargs.empty()) pyError(std::format("TypeError: {}() takes exactly one argument", *f.s));
        if (*f.s == "int") return toIntConv(args[0]);
        if (*f.s == "float") return toFloatConv(args[0]);
        if (*f.s == "str") return toStrConv(args[0]);
        if (*f.s == "bool") return toBoolConv(args[0]);
        pyError(std::format("TypeError: '{}' object is not callable", f.typeName()));
    }
    // `cls()` inside a `@classmethod` body (the common alternative-
    // constructor/factory-method idiom, e.g. `return cls(...)`) - `cls`
    // is bound as a plain `Val::str(...)` holding the real runtime class
    // name (this engine's disclosed classmethod `cls`-is-a-string
    // narrowing - see the `K::Type` branch in `findMethod`'s caller/
    // `emitMethodCall`'s own comment on classmethod binding), so an
    // ordinary string value that happens to equal a REGISTERED class
    // name is treated as "construct that class" here, exactly like
    // calling the class by its literal name would. This can't misfire on
    // an unrelated plain string that merely happens to share a user
    // class's name (`"Dog"()` from an ordinary `str` variable) in any
    // program that doesn't already rely on that string being
    // uncallable - a narrow, disclosed trade-off favored over a much
    // larger audit/rewrite of every `cls`-handling call site to use a
    // separate, distinct Val representation.
    if (f.k == K::Str && f.s) {
        if (auto it = classRegistry().find(*f.s); it != classRegistry().end()) {
            if (it->second.isExceptionClass) return constructExcVal(*f.s, std::move(args), std::move(kwargs));
            return instantiate(*f.s, std::move(args), std::move(kwargs));
        }
    }
    if (f.k != K::Func) pyError(std::format("TypeError: '{}' object is not callable", f.typeName()));
    return (*f.func)(std::move(args), std::move(kwargs));
}

// =======================================================================
// `iter()` / `next()` / `callable()` builtins.
//
// `iter()` calls a user class's `__iter__` once, validates the returned
// iterator, and then every pull dispatches to its `__next__`; generated
// loops, comprehensions, `yield from`, `any`/`all`, membership fallback,
// and fixed-arity unpacking preserve pull/short-circuit behavior instead
// of draining the custom iterator first. Consumers that inherently build
// a complete result (for example `list()`/`tuple()`/`sorted()`) still
// exhaust the source, as CPython does.
// Built-in iterators are stateful objects holding the original shared
// container, not snapshots: list/bytearray iterators reread current
// contents by index, while dict/set iterators detect size changes and
// dictionary key/value/item views stay live across non-structural updates.
// `except* Type as name:` (PEP 654, Python 3.11+) support. Registers a
// real, user-visible `ExceptionGroup` class (not an internal `<...>`-
// bracketed helper name like the iterator class below - `type(eg).
// __name__`, `isinstance(eg, ExceptionGroup)`, etc. all see a normal
// class) exposing `.message` (str) and `.exceptions` (tuple), with
// `__repr__`/`__str__` matching CPython's exact `ExceptionGroup(message,
// exceptions)` / `"{message} ({n} sub-exception{s})"` formatting.
// Disclosed, deliberate scope narrowing vs. real PEP 654: this engine's
// exceptions are plain string type-tags (see `emitRaise`), so there is no
// way to construct a real *multi*-member group via `raise
// ExceptionGroup("msg", [e1, e2])` (a raise with more than one argument
// is already rejected elsewhere with a clear diagnostic) - only the
// single-exception-auto-wrapped case `except*` itself produces is
// supported, which is however exactly what the overwhelming majority of
// real `except*` code actually exercises (a single plain exception
// propagating through a `try`/`except*` block, auto-wrapped exactly like
// real CPython does). True PEP 654 "split" semantics across multiple
// `except*` clauses on a genuinely multi-member group is NOT modeled.
// PEP 695 `type NAME = expr` (and `type NAME[T] = expr`) statement
// support. The aliased expression itself is parsed (for syntax
// validation) and then discarded at compile time - this engine already
// erases every type annotation/hint everywhere else, and a type alias
// exists purely for static type-checkers in the overwhelming majority of
// real code, so there is no runtime value to actually compute. What IS
// modeled is `NAME` becoming a real, defined, bare-referenceable name
// (previously a confirmed gap: referencing it outside of annotation
// position hard-failed with a spurious "name not defined") bound to a
// value that matches real CPython's `typing.TypeAliasType` in the two
// ways real code can actually observe it at runtime: printing/`str()`ing
// it shows just the bare alias name (`IntList`, not `<class 'IntList'>`
// or any other wrapping), and calling it like a function raises the
// exact same `TypeError: 'typing.TypeAliasType' object is not callable`
// real CPython raises (a type alias is explicitly NOT callable, even
// though it superficially reads like a constructor reference) - achieved
// for free by registering one shared class literally named
// `"typing.TypeAliasType"` (so `f.typeName()`, used by the generic
// not-callable diagnostic, already produces the exact right text) and
// giving each alias its own instance carrying just its own name for
// `__repr__`/`__str__` to read back out.
inline bool ensureTypeAliasClassRegistered() {
    if (classRegistry().count("typing.TypeAliasType")) return true;
    ClassInfo info;
    info.methods["__repr__"] = [](std::vector<Val> args, std::vector<std::pair<std::string, Val>>) -> Val {
        Val const& self = args.at(0);
        return (*self.dict)[*self.dict->find(Val::str("__alias_name__"))].second;
    };
    info.methods["__str__"] = info.methods["__repr__"];
    classRegistry()["typing.TypeAliasType"] = std::move(info);
    return true;
}
// Builds the value a `type NAME = ...` statement binds `NAME` to - see
// `ensureTypeAliasClassRegistered`'s doc comment for the full scope.
inline Val makeTypeAlias(std::string name) {
    ensureTypeAliasClassRegistered();
    Val v = Val::object_("typing.TypeAliasType");
    v.dict->set(Val::str("__alias_name__"), Val::str(std::move(name)));
    return v;
}

inline bool ensureExceptionGroupClassRegistered() {
    if (classRegistry().count("ExceptionGroup")) return true;
    ClassInfo info;
    info.methods["__repr__"] = [](std::vector<Val> args, std::vector<std::pair<std::string, Val>>) -> Val {
        Val const& self = args.at(0);
        Val msg = (*self.dict)[*self.dict->find(Val::str("message"))].second;
        Val excs = (*self.dict)[*self.dict->find(Val::str("exceptions"))].second;
        return Val::str("ExceptionGroup(" + reprString(*msg.s) + ", " + toRepr(excs) + ")");
    };
    info.methods["__str__"] = [](std::vector<Val> args, std::vector<std::pair<std::string, Val>>) -> Val {
        Val const& self = args.at(0);
        Val msg = (*self.dict)[*self.dict->find(Val::str("message"))].second;
        Val excs = (*self.dict)[*self.dict->find(Val::str("exceptions"))].second;
        std::size_t n = excs.list->size();
        return Val::str(*msg.s + " (" + std::to_string(n) + " sub-exception" + (n == 1 ? "" : "s") + ")");
    };
    classRegistry()["ExceptionGroup"] = std::move(info);
    return true;
}
// Builds the `ExceptionGroup` value an `except* Type as name:` clause
// binds `name` to, wrapping the single underlying `PyException` this
// engine ever actually has in flight at once - see
// `ensureExceptionGroupClassRegistered`'s doc comment for the full scope.
inline Val wrapSingleExceptionGroup(PyException const& e) {
    ensureExceptionGroupClassRegistered();
    Val holder = Val::object_("ExceptionGroup");
    holder.dict->set(Val::str("message"), Val::str(std::string()));
    holder.dict->set(Val::str("exceptions"), Val::tuple_({excToVal(e)}));
    return holder;
}

inline Val instanceField(Val const& self, std::string const& name) {
    if (!self.dict) pyError("RuntimeError: object has no instance dictionary");
    auto f = self.dict->find(Val::str(name));
    if (!f) pyError("RuntimeError: missing internal iterator/view field '" + name + "'");
    return (*self.dict)[*f].second;
}
inline void setInstanceField(Val const& self, std::string const& name, Val value) {
    if (!self.dict) pyError("RuntimeError: object has no instance dictionary");
    self.dict->set(Val::str(name), value);
}
inline bool seenEntryId(Val const& seen, std::uint64_t id) {
    std::int64_t needle = static_cast<std::int64_t>(id);
    for (Val const& item : *seen.list) if (item.asInt() == needle) return true;
    return false;
}
inline bool seenSetItem(Val const& seen, Val const& value) {
    for (Val const& item : *seen.list) if (valEq(item, value)) return true;
    return false;
}
inline Val builtinIteratorNext(std::vector<Val> args, std::vector<std::pair<std::string, Val>>) {
    Val self = args.at(0);
    if (instanceField(self, "_done").truthy()) pyRaise("StopIteration");
    Val container = instanceField(self, "_container");
    std::int64_t pos = instanceField(self, "_pos").asInt();
    std::string const& kind = self.className();
    auto stop = [&]() -> void {
        setInstanceField(self, "_done", Val::boolean(true));
        pyRaise("StopIteration");
    };
    if (kind == "<list_iterator>" || kind == "<tuple_iterator>") {
        if (pos >= static_cast<std::int64_t>(container.list->size())) stop();
        Val item = (*container.list)[static_cast<std::size_t>(pos)];
        setInstanceField(self, "_pos", Val::integer(pos + 1));
        return item;
    }
    if (kind == "<str_ascii_iterator>" || kind == "<str_iterator>") {
        if (pos >= static_cast<std::int64_t>(container.s->size())) stop();
        std::size_t bytePos = static_cast<std::size_t>(pos);
        std::size_t width = utf8CharWidthAt(*container.s, bytePos);
        Val item = Val::str(container.s->substr(bytePos, width));
        setInstanceField(self, "_pos", Val::integer(pos + static_cast<std::int64_t>(width)));
        return item;
    }
    if (kind == "<bytes_iterator>" || kind == "<bytearray_iterator>") {
        if (pos >= static_cast<std::int64_t>(container.s->size())) stop();
        unsigned char byte = static_cast<unsigned char>((*container.s)[static_cast<std::size_t>(pos)]);
        setInstanceField(self, "_pos", Val::integer(pos + 1));
        return Val::integer(static_cast<std::int64_t>(byte));
    }
    if (kind == "<list_reverseiterator>") {
        if (pos < 0 || pos >= static_cast<std::int64_t>(container.list->size())) stop();
        Val item = (*container.list)[static_cast<std::size_t>(pos)];
        setInstanceField(self, "_pos", Val::integer(pos - 1));
        return item;
    }
    if (kind == "<reversed>") {
        if (container.k == K::Tuple) {
            if (pos < 0 || pos >= static_cast<std::int64_t>(container.list->size())) stop();
            Val item = (*container.list)[static_cast<std::size_t>(pos)];
            setInstanceField(self, "_pos", Val::integer(pos - 1));
            return item;
        }
        if (container.k == K::Str) {
            std::int64_t n = utf8CharCount(*container.s);
            if (pos < 0 || pos >= n) stop();
            std::size_t offset = utf8ByteOffset(*container.s, pos);
            Val item = Val::str(container.s->substr(offset, utf8CharWidthAt(*container.s, offset)));
            setInstanceField(self, "_pos", Val::integer(pos - 1));
            return item;
        }
        if (container.k == K::Bytes || container.k == K::ByteArray) {
            if (pos < 0 || pos >= static_cast<std::int64_t>(container.s->size())) stop();
            unsigned char byte = static_cast<unsigned char>((*container.s)[static_cast<std::size_t>(pos)]);
            setInstanceField(self, "_pos", Val::integer(pos - 1));
            return Val::integer(static_cast<std::int64_t>(byte));
        }
    }
    if (kind == "<dict_keyiterator>" || kind == "<dict_valueiterator>" || kind == "<dict_itemiterator>" ||
        kind == "<dict_reversekeyiterator>" || kind == "<dict_reversevalueiterator>" || kind == "<dict_reverseitemiterator>") {
        std::int64_t expected = instanceField(self, "_initial_size").asInt();
        if (static_cast<std::int64_t>(container.dict->size()) != expected)
            pyError("RuntimeError: dictionary changed size during iteration");
        Val seen = instanceField(self, "_seen_ids");
        std::int64_t remaining = instanceField(self, "_remaining").asInt();
        bool reverse = kind == "<dict_reversekeyiterator>" || kind == "<dict_reversevalueiterator>" || kind == "<dict_reverseitemiterator>";
        auto returnEntry = [&](ValPair const& entry) -> Val {
            if (kind == "<dict_keyiterator>" || kind == "<dict_reversekeyiterator>") return entry.first;
            if (kind == "<dict_valueiterator>" || kind == "<dict_reversevalueiterator>") return entry.second;
            return Val::tuple_({entry.first, entry.second});
        };
        if (!reverse) {
            for (std::size_t idx = 0; idx < container.dict->size(); ++idx) {
                std::uint64_t id = container.dict->entryIds[idx];
                if (seenEntryId(seen, id)) continue;
                if (remaining <= 0) pyError("RuntimeError: dictionary keys changed during iteration");
                seen.list->push_back(Val::integer(static_cast<std::int64_t>(id)));
                setInstanceField(self, "_remaining", Val::integer(remaining - 1));
                return returnEntry((*container.dict)[idx]);
            }
            if (remaining > 0) pyError("RuntimeError: dictionary keys changed during iteration");
            stop();
        }
        for (std::int64_t idx = pos; idx >= 0; --idx) {
            setInstanceField(self, "_pos", Val::integer(idx - 1));
            if (idx >= static_cast<std::int64_t>(container.dict->size())) continue;
            std::uint64_t id = container.dict->entryIds[static_cast<std::size_t>(idx)];
            if (seenEntryId(seen, id)) continue;
            if (remaining <= 0) pyError("RuntimeError: dictionary keys changed during iteration");
            seen.list->push_back(Val::integer(static_cast<std::int64_t>(id)));
            setInstanceField(self, "_remaining", Val::integer(remaining - 1));
            return returnEntry((*container.dict)[static_cast<std::size_t>(idx)]);
        }
        stop();
    }
    if (kind == "<set_iterator>") {
        std::int64_t expected = instanceField(self, "_initial_size").asInt();
        if (static_cast<std::int64_t>(container.dict->size()) != expected)
            pyError("RuntimeError: Set changed size during iteration");
        Val seen = instanceField(self, "_seen_values");
        for (ValPair const& entry : *container.dict) {
            if (seenSetItem(seen, entry.first)) continue;
            seen.list->push_back(entry.first);
            return entry.first;
        }
        stop();
    }
    pyError("RuntimeError: invalid built-in iterator type");
}

inline ValList dictViewContents(Val const& view) {
    Val mapping = instanceField(view, "_mapping");
    ValList out;
    out.reserve(mapping.dict->size());
    for (ValPair const& entry : *mapping.dict) {
        if (view.className() == "<dict_keys>") out.push_back(entry.first);
        else if (view.className() == "<dict_values>") out.push_back(entry.second);
        else out.push_back(Val::tuple_({entry.first, entry.second}));
    }
    return out;
}
inline bool dictViewContains(Val const& view, Val const& item) {
    Val mapping = instanceField(view, "_mapping");
    if (view.className() == "<dict_keys>") return mapping.dict->find(item).has_value();
    if (view.className() == "<dict_values>") {
        for (ValPair const& entry : *mapping.dict) if (valEq(entry.second, item)) return true;
        return false;
    }
    if (item.k != K::Tuple || item.list->size() != 2) return false;
    auto found = mapping.dict->find((*item.list)[0]);
    return found && valEq((*mapping.dict)[*found].second, (*item.list)[1]);
}
inline bool isDictViewValue(Val const& v) {
    return v.k == K::Object && (v.className() == "<dict_keys>" ||
           v.className() == "<dict_values>" || v.className() == "<dict_items>");
}
inline bool isDictViewSetLike(Val const& v) {
    return v.k == K::Object && (v.className() == "<dict_keys>" || v.className() == "<dict_items>");
}
inline bool isSetLikeOperand(Val const& v) {
    return v.k == K::Set || v.k == K::FrozenSet || isDictViewSetLike(v);
}
inline Val materializeSetLike(Val const& v) {
    if (v.k == K::Set || v.k == K::FrozenSet) {
        ValList values;
        values.reserve(v.dict->size());
        for (ValPair const& entry : *v.dict) values.push_back(entry.first);
        return Val::set_(std::move(values));
    }
    return Val::set_(dictViewContents(v));
}
inline std::optional<bool> dictViewEquality(Val const& a, Val const& b) {
    bool aView = isDictViewValue(a), bView = isDictViewValue(b);
    if (!aView && !bView) return std::nullopt;
    if (aView && bView && a.className() == "<dict_values>" && b.className() == "<dict_values>")
        return a.dict.get() == b.dict.get();
    if (aView && bView && a.className() == "<dict_items>" && b.className() == "<dict_items>") {
        Val ma = instanceField(a, "_mapping"), mb = instanceField(b, "_mapping");
        if (ma.dict->size() != mb.dict->size()) return false;
        for (ValPair const& entry : *ma.dict) {
            auto found = mb.dict->find(entry.first);
            if (!found || !valEq(entry.second, (*mb.dict)[*found].second)) return false;
        }
        return true;
    }
    if (aView && bView && a.className() == "<dict_keys>" && b.className() == "<dict_keys>") {
        Val sa = Val::set_(dictViewContents(a)), sb = Val::set_(dictViewContents(b));
        return setEq(*sa.dict, *sb.dict);
    }
    if (aView && bView) return false;
    Val const& view = aView ? a : b;
    Val const& other = aView ? b : a;
    if (!isDictViewSetLike(view) || (other.k != K::Set && other.k != K::FrozenSet)) return false;
    Val values = Val::set_(dictViewContents(view));
    return setEq(*values.dict, *other.dict);
}
inline std::optional<Val> dictViewSetOperation(char op, Val const& a, Val const& b) {
    if (!isDictViewSetLike(a)) return std::nullopt;
    Val left = Val::set_(dictViewContents(a));
    ValList rightItems = iterableToList(b);
    Val right = Val::set_(std::move(rightItems));
    ValList result;
    if (op == '|') {
        result.reserve(left.dict->size() + right.dict->size());
        for (ValPair const& entry : *left.dict) result.push_back(entry.first);
        for (ValPair const& entry : *right.dict) if (!left.dict->find(entry.first)) result.push_back(entry.first);
    } else {
        for (ValPair const& entry : *left.dict) {
            bool inRight = right.dict->find(entry.first).has_value();
            if ((op == '&' && inRight) || ((op == '-' || op == '^') && !inRight)) result.push_back(entry.first);
        }
        if (op == '^') for (ValPair const& entry : *right.dict)
            if (!left.dict->find(entry.first)) result.push_back(entry.first);
    }
    return Val::set_(std::move(result));
}
inline std::optional<bool> dictViewSetComparison(char op, Val const& a, Val const& b) {
    if (!isSetLikeOperand(a) || !isSetLikeOperand(b)) return std::nullopt;
    Val left = materializeSetLike(a), right = materializeSetLike(b);
    bool subset = left.dict->size() <= right.dict->size();
    if (op == '<' && left.dict->size() >= right.dict->size()) return false;
    if ((op == 'l' || op == '<') && !subset) return false;
    if (op == '>' && left.dict->size() <= right.dict->size()) return false;
    if ((op == 'g' || op == '>') && left.dict->size() < right.dict->size()) return false;
    bool allLeft = true;
    for (ValPair const& entry : *left.dict) if (!right.dict->find(entry.first)) { allLeft = false; break; }
    if (op == '<') return allLeft && left.dict->size() < right.dict->size();
    if (op == 'l') return allLeft;
    if (op == '>') {
        bool allRight = true;
        for (ValPair const& entry : *right.dict) if (!left.dict->find(entry.first)) { allRight = false; break; }
        return allRight && left.dict->size() > right.dict->size();
    }
    bool allRight = true;
    for (ValPair const& entry : *right.dict) if (!left.dict->find(entry.first)) { allRight = false; break; }
    return allRight;
}
inline std::string dictViewIteratorClass(std::string const& viewClass) {
    if (viewClass == "<dict_keys>") return "<dict_keyiterator>";
    if (viewClass == "<dict_values>") return "<dict_valueiterator>";
    return "<dict_itemiterator>";
}

inline void ensureBuiltinIteratorClassRegistered() {
    static const std::vector<std::string> iteratorClasses = {
        "<list_iterator>", "<tuple_iterator>", "<str_ascii_iterator>",
        "<str_iterator>", "<bytes_iterator>", "<bytearray_iterator>",
        "<list_reverseiterator>", "<reversed>",
        "<dict_keyiterator>", "<dict_valueiterator>", "<dict_itemiterator>",
        "<dict_reversekeyiterator>", "<dict_reversevalueiterator>", "<dict_reverseitemiterator>",
        "<set_iterator>"
    };
    for (auto const& name : iteratorClasses) {
        if (classRegistry().count(name)) continue;
        ClassInfo info;
        info.methods["__iter__"] = [](std::vector<Val> args, std::vector<std::pair<std::string, Val>>) -> Val {
            return args.at(0);
        };
        info.methods["__next__"] = builtinIteratorNext;
        classRegistry()[name] = std::move(info);
    }
    for (auto const& name : {std::string("<dict_keys>"), std::string("<dict_values>"), std::string("<dict_items>")}) {
        if (classRegistry().count(name)) continue;
        ClassInfo info;
        info.methods["__iter__"] = [](std::vector<Val> args, std::vector<std::pair<std::string, Val>>) -> Val {
            Val const& self = args.at(0);
            return makeBuiltinIterator(instanceField(self, "_mapping"), dictViewIteratorClass(self.className()));
        };
        info.methods["__len__"] = [](std::vector<Val> args, std::vector<std::pair<std::string, Val>>) -> Val {
            Val mapping = instanceField(args.at(0), "_mapping");
            return Val::integer(static_cast<std::int64_t>(mapping.dict->size()));
        };
        info.methods["__contains__"] = [](std::vector<Val> args, std::vector<std::pair<std::string, Val>>) -> Val {
            return Val::boolean(dictViewContains(args.at(0), args.at(1)));
        };
        auto repr = [name](std::vector<Val> args, std::vector<std::pair<std::string, Val>>) -> Val {
            std::string label = name == "<dict_keys>" ? "dict_keys" : name == "<dict_values>" ? "dict_values" : "dict_items";
            return Val::str(label + "(" + toRepr(Val::list_(dictViewContents(args.at(0)))) + ")");
        };
        info.methods["__repr__"] = repr;
        info.methods["__str__"] = repr;
        info.classAttrs["__hash__"] = Val::none();
        info.classAttrOrder.push_back("__hash__");
        classRegistry()[name] = std::move(info);
    }
}

inline Val makeBuiltinIterator(Val const& container, std::string const& iteratorClass) {
    ensureBuiltinIteratorClassRegistered();
    Val iterator = Val::object_(iteratorClass);
    iterator.dict->set(Val::str("_container"), container);
    std::int64_t pos = 0;
    if (iteratorClass == "<list_reverseiterator>" || iteratorClass == "<reversed>") {
        std::int64_t length = container.k == K::Str ? utf8CharCount(*container.s)
                              : (container.k == K::List || container.k == K::Tuple) ? static_cast<std::int64_t>(container.list->size())
                              : static_cast<std::int64_t>(container.s->size());
        pos = length - 1;
    }
    if (iteratorClass == "<dict_reversekeyiterator>" || iteratorClass == "<dict_reversevalueiterator>" || iteratorClass == "<dict_reverseitemiterator>")
        pos = static_cast<std::int64_t>(container.dict->size()) - 1;
    iterator.dict->set(Val::str("_pos"), Val::integer(pos));
    iterator.dict->set(Val::str("_done"), Val::boolean(false));
    if (container.k == K::Dict || container.k == K::Set || container.k == K::FrozenSet) {
        iterator.dict->set(Val::str("_initial_size"), Val::integer(static_cast<std::int64_t>(container.dict->size())));
        if (container.k == K::Dict) {
            iterator.dict->set(Val::str("_remaining"), Val::integer(static_cast<std::int64_t>(container.dict->size())));
            iterator.dict->set(Val::str("_seen_ids"), Val::list_({}));
        } else {
            iterator.dict->set(Val::str("_seen_values"), Val::list_({}));
        }
    }
    return iterator;
}
inline Val makeDictView(Val const& mapping, std::string const& kind) {
    ensureBuiltinIteratorClassRegistered();
    std::string cls = kind == "keys" ? "<dict_keys>" : kind == "values" ? "<dict_values>" : "<dict_items>";
    Val view = Val::object_(cls);
    view.dict->set(Val::str("_mapping"), mapping);
    return view;
}
// ---------------------------------------------------------------------
// True lazy generators, backed by a genuine C++20 stackful-per-frame
// coroutine (NOT by eagerly running the whole function body up front and
// collecting results into a vector, which was this engine's original,
// now-replaced generator model - see DOCUMENTATION.md's generators
// section for the before/after writeup). A generator `def` is compiled
// (see Codegen::emitFunctionBody/emitNestedFunctionDef in codegen.cpp)
// into an ordinary `pyrt::Val`-returning entry point exactly like every
// other function (so it remains a perfectly normal first-class callable
// value, usable anywhere any other function value is), whose body is
// just: bind parameters, build one `GenTask` coroutine-lambda capturing
// those bound parameters by value, and return `makeGenIterator` of
// calling it - which produces a plain `K::Iterator` Val (see its own doc
// comment above `Val::iterator_`), so every existing `K::Iterator`
// consumer (the `for`-loop's lazy pull-based branch in emitFor, `next()`,
// `list()`/`iterableToList`, `zip`/`map`/`filter`, etc.) already handles
// a generator's result with ZERO additional code - genuinely lazy,
// pull-one-at-a-time, and capable of representing an infinite sequence
// (e.g. `while True: yield x`) because nothing ever tries to drain it
// into a vector up front; a caller that only ever pulls a bounded prefix
// (`break`s out of a `for` loop, calls `next()` a fixed number of times,
// uses `itertools.islice`, ...) only ever resumes the coroutine that many
// times and leaves the rest of its body never executed, identical to
// real CPython.
//
// `GenTask::promise_type::yield_value` takes the yielded `pyrt::Val` by
// value (a `yield x` in the source). `yield from other_iterable` is
// lowered in codegen by pulling and re-`co_yield`-ing one element at a
// time; when the delegate raises StopIteration, codegen also reads its
// `.value` so the expression result can feed an assignment or the
// enclosing generator's return payload. This preserves laziness through
// multiple delegation levels too (e.g. `yield from itertools.count()`)
// while propagating PEP 380 completion values.
//
// Exceptions raised inside a generator body propagate out of the
// *consuming* `(*iterFn)()`/`next()` call (i.e. at the point the
// generator is RESUMED to produce its next value) exactly like real
// Python - `unhandled_exception` captures it via `std::current_exception`
// and `resumeNext` re-throws it from the resuming thread, so an ordinary
// `try`/`except` wrapped around a `for x in gen():` loop or a `next(it)`
// call sees it precisely where CPython's own generator-resume semantics
// would deliver it.
//
// Scope/disclosed narrowing vs. real CPython: `.send(value)` is supported
// and its value is returned by an ordinary source-level `yield` expression;
// `.throw()` and `.close()` are not implemented. The pull-based `yield from`
// lowering does not forward a sent value into its delegate. `GeneratorExit`
// is not injected into a never-fully-consumed generator when it is destroyed
// (its destructor simply destroys the coroutine frame, running any live
// stack-unwinding of local C++ objects, but does NOT run Python-level
// `GeneratorExit` semantics at the suspended `yield` point) - in practice
// this matters for generators relying on `finally:` to clean up when
// garbage-collected after being abandoned mid-iteration.
struct GenReturn {
    bool hasValue = false;
    Val value = Val::none();
};

struct GenTask {
    struct promise_type {
        Val currentValue;
        Val sentValue = Val::none();
        bool hasYielded = false;
        GenReturn returnInfo;
        std::exception_ptr exception;
        GenTask get_return_object() { return GenTask{std::coroutine_handle<promise_type>::from_promise(*this)}; }
        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        struct YieldAwaiter {
            promise_type* promise;
            bool await_ready() const noexcept { return false; }
            void await_suspend(std::coroutine_handle<promise_type>) const noexcept {}
            Val await_resume() const { return promise->sentValue; }
        };
        YieldAwaiter yield_value(Val v) {
            currentValue = std::move(v);
            hasYielded = true;
            return YieldAwaiter{this};
        }
        void return_value(GenReturn result) noexcept { returnInfo = std::move(result); }
        void unhandled_exception() { exception = std::current_exception(); }
    };
    std::coroutine_handle<promise_type> h;
    bool started = false;
    explicit GenTask(std::coroutine_handle<promise_type> handle) : h(handle) {}
    GenTask(GenTask&& o) noexcept : h(o.h), started(o.started) { o.h = nullptr; }
    GenTask& operator=(GenTask&& o) noexcept { if (this != &o) { if (h) h.destroy(); h = o.h; started = o.started; o.h = nullptr; } return *this; }
    GenTask(GenTask const&) = delete;
    GenTask& operator=(GenTask const&) = delete;
    ~GenTask() { if (h) h.destroy(); }
    // Resumes the coroutine until its next `co_yield` (or until it runs
    // to completion). Returns true iff a new value is now available via
    // `value()`; returns false (and never calls `value()`) once the
    // generator body has fully finished. The value passed to `send()` is
    // returned by the corresponding source-level `yield` expression;
    // ordinary next()/for pulls resume with None. Re-throws any exception
    // that escaped the generator body during this resumption.
    bool resumeNext(Val sent = Val::none()) {
        if (!h || h.done()) return false;
        if (!started && sent.k != K::None)
            pyError("TypeError: can't send non-None value to a just-started generator");
        started = true;
        promise_type& p = h.promise();
        p.sentValue = std::move(sent);
        p.hasYielded = false;
        h.resume();
        if (p.exception) {
            std::exception_ptr ex = p.exception;
            p.exception = nullptr;
            std::rethrow_exception(ex);
        }
        return p.hasYielded;
    }
    Val& value() { return h.promise().currentValue; }
};

// A generator's explicit `return value` is reported by Python's iterator
// protocol as `StopIteration(value)`. CPython treats `return None` the same
// as a bare return here, so only a non-None payload is placed in `.args`;
// the StopIteration.value property then reads the first argument (or None).
[[noreturn]] inline void raiseGeneratorReturn(GenReturn result) {
    std::vector<Val> args;
    if (result.hasValue && result.value.k != K::None) args.push_back(std::move(result.value));
    throwExc(makeRaisedExc("StopIteration", std::move(args), nullptr));
}

// Builds a `K::Iterator` Val directly from the capturing coroutine-lambda
// ITSELF (not an already-invoked `GenTask`) - `genLambda` is codegen's
// `[=]`-capturing `[]() mutable -> pyrt::GenTask { ... }` closure, passed
// here still uninvoked. This (rather than just calling it and wrapping
// the resulting `GenTask`) matters for a subtle but critical correctness
// reason: when a capturing lambda's own `operator()` IS the coroutine,
// the C++ standard only copies the lambda's *hidden `this` pointer*
// (i.e. the address of the closure object itself) into the coroutine's
// heap frame - not a deep copy of its captured members - so every
// `captured_var` access inside the coroutine body actually compiles to
// `this->captured_var`, dereferencing that stored pointer EVERY time the
// coroutine is resumed, including long after the original call. If the
// closure object were just a short-lived C++ temporary/local (as it
// would be from `makeGenIterator(lambdaExpr())` or an `auto tmp =
// lambdaExpr(); makeGenIterator(tmp())`), it would be destroyed the
// moment the enclosing (non-coroutine) wrapper function returns - long
// before a consumer ever calls `next()` a first time - leaving every
// later resume dereferencing a dangling pointer (silent memory
// corruption/UB, not a clean crash every time, which is what made this
// bug intermittently look like "it reads None/garbage instead of the
// real captured value" during development rather than a deterministic
// segfault). The fix: heap-allocate the CLOSURE OBJECT ITSELF (not just
// the `GenTask`) via `std::make_shared`, invoke `operator()` on that
// heap-resident lvalue (so the frame's stored `this` now points at
// heap, not stack, memory), and keep that `shared_ptr` alive for exactly
// as long as the returned `K::Iterator` Val (and therefore the
// `GenTask`/coroutine frame reachable from it) is alive, by capturing it
// alongside the `GenTask` itself in the returned pull-closure below.
template <class GenLambda>
inline Val makeGenIterator(GenLambda&& genLambda) {
    auto owner = std::make_shared<std::decay_t<GenLambda>>(std::forward<GenLambda>(genLambda));
    auto task = std::make_shared<GenTask>((*owner)());
    Val generator = Val::iterator_([owner, task]() -> std::optional<Val> {
        if (task->resumeNext()) return task->value();
        raiseGeneratorReturn(task->h.promise().returnInfo);
    }, "generator");
    generator.genSendFn = std::make_shared<std::function<Val(Val)>>(
        [owner, task](Val sent) -> Val {
            if (task->resumeNext(std::move(sent))) return task->value();
            raiseGeneratorReturn(task->h.promise().returnInfo);
        });
    return generator;
}

// =======================================================================
// Real async engine: a genuine single-threaded cooperative event loop
// plus a true suspendable C++20 coroutine type (`AsyncTask`) backing
// every `async def` function, REPLACING the engine's previous
// synchronous-passthrough async model (see this file's git history /
// DOCUMENTATION.md's async/await section for the before/after writeup -
// the old model ran an `async def` body to completion eagerly at call
// time and made `await`/`asyncio.sleep`/`asyncio.gather`/`create_task`
// pure value-passthrough shims with zero real scheduling, which is
// exactly what is being replaced here).
//
// Architecture, in one paragraph: calling an `async def` function no
// longer runs its body - exactly like calling a generator function
// doesn't run ITS body either (see `GenTask`'s doc comment above, which
// this deliberately mirrors) - it instead builds one `AsyncTask`
// coroutine-lambda (suspended at `initial_suspend`) and wraps it in a
// `NativeAwaitable` (the shared "completion/waiter" record every kind of
// awaitable this engine has - a real coroutine, an `asyncio.Future`, a
// `sleep()` delay, or a `wait_for()` race - ultimately boils down to),
// returned as a `K::Coroutine` `Val`. Nothing about that coroutine's body
// executes until something actually drives it: `asyncio.run(...)`
// (`runCoroutine` below) starts it and pumps the global `EventLoop` until
// it finishes; `asyncio.create_task(...)` (`scheduleCoroutine` below)
// starts it WITHOUT waiting, letting it run concurrently with whatever
// called `create_task`; a bare `await some_coro()` (`AsyncAwaiter`'s
// `Kind::Pending` case below) starts it (if not already started) and
// suspends the AWAITING coroutine until it finishes. Every suspension
// point - a nested coroutine await, an `asyncio.sleep(delay)`, or an
// `asyncio.wait_for(..., timeout)` race - registers a resume callback
// with the `EventLoop` (either "run this as soon as the loop is next
// idle" for immediate/zero-delay cases, or "run this once real wall-
// clock time `delay` has elapsed" via a timer min-heap) and returns
// control to the loop, which is what lets two concurrently-running tasks
// (e.g. two differently-timed `asyncio.sleep` calls under one
// `asyncio.gather`) actually interleave their side effects in real,
// observably-different order depending on their relative delays -
// genuine concurrency, not sequential left-to-right argument evaluation
// dressed up to look concurrent.
//
// Disclosed, deliberate narrowings vs. real CPython `asyncio` (documented
// in full in DOCUMENTATION.md's async/await section):
//   - Single-threaded cooperative concurrency only - no real OS-level
//     I/O multiplexing (no sockets/selectors/subprocess transports);
//     `asyncio.sleep` is the only real suspension source, backed by
//     actual wall-clock `std::chrono::steady_clock` timers (so overlapping
//     sleeps under `gather`/`create_task` really do run concurrently in
//     real time, not instantly/fake-concurrently).
//   - `Task.cancel()` remains a disclosed no-op (always returns False) -
//     real cancellation requires injecting `CancelledError` at a task's
//     current suspension point, a further, not-yet-implemented extension
//     of this engine.
//   - An abandoned (never awaited, never `create_task`d, garbage-
//     collected) coroutine's C++ frame is destroyed outright (exactly
//     like `GenTask`'s own documented abandonment behavior above) rather
//     than having `GeneratorExit`-equivalent semantics injected - in
//     practice this only matters for a coroutine relying on a `finally:`
//     block to run cleanup at GC time after being dropped mid-flight, an
//     already rare, non-deterministic-timing pattern in real Python too.
//   - Once started (via `await`, `create_task`, or `asyncio.run`), a
//     coroutine's underlying state is kept alive for its entire in-flight
//     lifetime regardless of whether any Python-level `Task`/coroutine
//     reference to it still exists (see `scheduleResume`'s doc comment
//     below) - a deliberately SAFER deviation from real asyncio (which
//     documents letting an unreferenced `Task` be garbage-collected
//     mid-flight as a known footgun) at the cost of not reproducing that
//     footgun's behavior.
// =======================================================================

// The shared completion/waiter record behind every `K::Coroutine` `Val`:
//   - `coro` non-null: this IS (or wraps) a real coroutine - the result
//     of calling an `async def` function, or an `asyncio.create_task(...)`
//     wrapping one. `started` becomes true exactly once, the first time
//     anything (an `await`, `create_task`, or `asyncio.run`) actually
//     needs it to begin running (see `startIfNeeded` below) - matching
//     real Python's "calling a coroutine function doesn't run anything
//     yet" semantics.
//   - `coro` null: this is a manually-constructed `asyncio.Future` (see
//     `makeFuture`/`futureSetResult` below) - nothing ever "starts" it;
//     `resolve`/`resolveException` are instead called directly in
//     response to `future.set_result(...)`/`future.set_exception(...)`.
// Either way, once `isDone` becomes true (via `resolve`/`resolveException`,
// called from `AsyncTask::promise_type::FinalAwaiter` for a real
// coroutine, or directly for a manual Future), every registered waiter
// callback fires exactly once, each scheduled onto the `EventLoop`'s
// ready queue (never called synchronously/inline - see `AsyncAwaiter`'s
// own doc comment below for why that matters).
struct AsyncTask; // forward-declared; defined just below (needs NativeAwaitable complete for its promise_type's `state` member)
struct NativeAwaitable {
    bool isDone = false;
    bool started = false;
    Val value = Val::none();
    std::exception_ptr exception;
    std::vector<std::function<void()>> waiters;
    std::shared_ptr<AsyncTask> coro;
    // Keeps the coroutine-lambda CLOSURE OBJECT ITSELF alive for exactly
    // as long as this state (and therefore the coroutine frame reachable
    // from `coro`) is alive - the identical by-value-capturing-lambda
    // dangling-`this`-pointer hazard `makeGenIterator`'s own doc comment
    // above explains in full; `makeCoroutine` below applies the exact
    // same heap-allocate-the-closure fix.
    std::shared_ptr<void> ownerKeepAlive;

    void addWaiter(std::function<void()> cb) {
        if (isDone) { cb(); return; }
        waiters.push_back(std::move(cb));
    }
    void resolve(Val v) {
        if (isDone) return;
        isDone = true;
        value = std::move(v);
        auto ws = std::move(waiters);
        waiters.clear();
        for (auto& w : ws) w();
    }
    void resolveException(std::exception_ptr ex) {
        if (isDone) return;
        isDone = true;
        exception = ex;
        auto ws = std::move(waiters);
        waiters.clear();
        for (auto& w : ws) w();
    }
};

struct AsyncGenTask;
// Shared state for one lazy async-generator object. The C++ coroutine frame
// only keeps a weak reference back to this state, avoiding a state -> frame
// -> state ownership cycle. A scheduled resume locks that weak reference and
// captures it until the resume callback finishes; the active __anext__/asend
// driver also owns the state while it is awaiting the next yielded value.
struct AsyncGeneratorState {
    std::shared_ptr<void> ownerKeepAlive; // heap-resident coroutine-lambda closure
    std::shared_ptr<AsyncGenTask> coro;
    std::shared_ptr<NativeAwaitable> currentNext;
    Val sentValue = Val::none();
    std::string functionName;
    bool started = false;
    bool running = false;
    bool closed = false;

    void yield(Val value);
    void finish(std::exception_ptr exception);
};

// The real C++20 coroutine type every `async def` function body compiles
// into (see `Codegen::emitFunctionBody`'s async-handling block, which
// mirrors its generator-handling block just above it) - structurally
// almost identical to `GenTask` above (lazy, `initial_suspend` ==
// `suspend_always`, same abandon-on-destroy semantics), with two real
// differences: (1) it produces exactly ONE final value via `co_return`
// (`return_value`, not `GenTask`'s repeated `co_yield`s via
// `yield_value`) - a real Python coroutine runs to completion and hands
// back one result, unlike a generator's many yielded values; (2) its
// `final_suspend` awaiter (below) is where a completed coroutine's
// result/exception gets published into its `NativeAwaitable` and every
// waiter gets woken - the actual "something just finished, resume
// whoever was waiting on it" handoff this whole engine is built around.
struct AsyncTask {
    struct promise_type {
        Val resultValue = Val::none();
        std::exception_ptr exception;
        // Set once, immediately after this coroutine object is created
        // (see `makeCoroutine` below) - cleared (see `FinalAwaiter`
        // below) the moment this coroutine finishes, which is what
        // breaks the `NativeAwaitable::coro` <-> `promise_type::state`
        // reference cycle those two fields would otherwise form forever
        // (a real, if harmless-for-a-short-lived-process, memory leak
        // this engine deliberately avoids rather than silently living
        // with).
        std::shared_ptr<NativeAwaitable> state;
        AsyncTask get_return_object() { return AsyncTask{std::coroutine_handle<promise_type>::from_promise(*this)}; }
        std::suspend_always initial_suspend() noexcept { return {}; }
        struct FinalAwaiter {
            bool await_ready() noexcept { return false; }
            void await_suspend(std::coroutine_handle<promise_type> h) noexcept {
                auto& p = h.promise();
                std::shared_ptr<NativeAwaitable> state = std::move(p.state);
                p.state = nullptr;
                if (state) {
                    if (p.exception) state->resolveException(p.exception);
                    else state->resolve(p.resultValue);
                }
            }
            void await_resume() noexcept {}
        };
        FinalAwaiter final_suspend() noexcept { return {}; }
        void return_value(Val v) { resultValue = std::move(v); }
        void unhandled_exception() { exception = std::current_exception(); }
    };
    std::coroutine_handle<promise_type> h;
    explicit AsyncTask(std::coroutine_handle<promise_type> handle) : h(handle) {}
    AsyncTask(AsyncTask&& o) noexcept : h(o.h) { o.h = nullptr; }
    AsyncTask& operator=(AsyncTask&& o) noexcept { if (this != &o) { if (h) h.destroy(); h = o.h; o.h = nullptr; } return *this; }
    AsyncTask(AsyncTask const&) = delete;
    AsyncTask& operator=(AsyncTask const&) = delete;
    ~AsyncTask() { if (h) h.destroy(); }
};

// A lazy C++20 coroutine frame for an async generator. Unlike AsyncTask,
// each `co_yield` hands one value to the currently-awaited __anext__/asend
// request and leaves this frame suspended for the next request; normal
// completion signals StopAsyncIteration through the same one-shot request.
struct AsyncGenTask {
    struct promise_type {
        std::weak_ptr<AsyncGeneratorState> generator;
        std::exception_ptr exception;
        AsyncGenTask get_return_object() {
            return AsyncGenTask{std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always initial_suspend() noexcept { return {}; }
        struct FinalAwaiter {
            bool await_ready() noexcept { return false; }
            void await_suspend(std::coroutine_handle<promise_type> h) noexcept {
                promise_type& p = h.promise();
                std::shared_ptr<AsyncGeneratorState> state = p.generator.lock();
                p.generator.reset();
                if (state) state->finish(p.exception);
            }
            void await_resume() noexcept {}
        };
        FinalAwaiter final_suspend() noexcept { return {}; }
        struct YieldAwaiter {
            std::weak_ptr<AsyncGeneratorState> generator;
            Val value;
            bool await_ready() const noexcept { return false; }
            void await_suspend(std::coroutine_handle<promise_type>) const {
                if (auto state = generator.lock()) state->yield(value);
                else pyError("RuntimeError: async generator state was released while running");
            }
            Val await_resume() const {
                if (auto state = generator.lock()) return state->sentValue;
                return Val::none();
            }
        };
        YieldAwaiter yield_value(Val value) { return YieldAwaiter{generator, std::move(value)}; }
        void return_void() noexcept {}
        void unhandled_exception() { exception = std::current_exception(); }
    };
    std::coroutine_handle<promise_type> h;
    explicit AsyncGenTask(std::coroutine_handle<promise_type> handle) : h(handle) {}
    AsyncGenTask(AsyncGenTask&& other) noexcept : h(other.h) { other.h = nullptr; }
    AsyncGenTask& operator=(AsyncGenTask&& other) noexcept {
        if (this != &other) { if (h) h.destroy(); h = other.h; other.h = nullptr; }
        return *this;
    }
    AsyncGenTask(AsyncGenTask const&) = delete;
    AsyncGenTask& operator=(AsyncGenTask const&) = delete;
    ~AsyncGenTask() { if (h) h.destroy(); }
};

template <class AsyncGenLambda>
inline Val makeAsyncGenerator(AsyncGenLambda&& generatorLambda, std::string functionName = "<async_generator>") {
    auto owner = std::make_shared<std::decay_t<AsyncGenLambda>>(std::forward<AsyncGenLambda>(generatorLambda));
    auto task = std::make_shared<AsyncGenTask>((*owner)());
    auto state = std::make_shared<AsyncGeneratorState>();
    state->ownerKeepAlive = owner;
    state->coro = task;
    state->functionName = std::move(functionName);
    task->h.promise().generator = state;
    Val generator = Val::object_("<async_generator>");
    generator.asyncGen = std::move(state);
    return generator;
}

// The global (single, process-wide - matching the single-threaded
// cooperative model this engine targets) scheduler: a FIFO "ready to run
// right now" queue plus a min-heap of "run this once real wall-clock time
// `when` has passed" timers. `asyncio.run(...)` is the only thing that
// ever calls `runUntil` at the true top level; every other suspension
// point just pushes a callback here and returns control to whichever
// `runUntil` call is currently pumping (there is at most one truly
// "outermost" one per program, since nested `asyncio.run()` calls aren't
// supported any more than real Python supports them - calling
// `asyncio.run()` from inside already-running async code is a user error
// this engine doesn't specifically detect/diagnose, a disclosed gap).
struct EventLoop {
    using Clock = std::chrono::steady_clock;
    std::deque<std::function<void()>> ready_;
    struct TimerEntry {
        Clock::time_point when;
        std::function<void()> cb;
    };
    struct TimerLess {
        bool operator()(TimerEntry const& a, TimerEntry const& b) const { return a.when > b.when; }
    };
    std::priority_queue<TimerEntry, std::vector<TimerEntry>, TimerLess> timers_;

    void scheduleReady(std::function<void()> cb) { ready_.push_back(std::move(cb)); }
    void scheduleAfter(double seconds, std::function<void()> cb) {
        if (seconds <= 0.0) { scheduleReady(std::move(cb)); return; }
        timers_.push(TimerEntry{Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds)), std::move(cb)});
    }
    // Pumps ready callbacks (FIFO) and, once the ready queue is empty,
    // sleeps the whole process (nothing else to do single-threadedly
    // anyway) until the earliest pending timer is due, repeating until
    // `doneFlag` becomes true. A coroutine that suspends without
    // registering anything here at all (should be unreachable given
    // every `AsyncAwaiter` branch below always registers exactly one
    // wake-up source before suspending) would otherwise hang this loop
    // forever - reported as a diagnosable `RuntimeError` instead of a
    // silent hang, per this project's "report precise blockers" rule.
    void runUntil(bool const& doneFlag) {
        while (!doneFlag) {
            if (!ready_.empty()) {
                std::function<void()> cb = std::move(ready_.front());
                ready_.pop_front();
                cb();
                continue;
            }
            if (!timers_.empty()) {
                auto when = timers_.top().when;
                auto now = Clock::now();
                if (when > now) std::this_thread::sleep_until(when);
                now = Clock::now();
                while (!timers_.empty() && timers_.top().when <= now) {
                    std::function<void()> cb = std::move(const_cast<TimerEntry&>(timers_.top()).cb);
                    timers_.pop();
                    ready_.push_back(std::move(cb));
                }
                continue;
            }
            pyError("RuntimeError: asyncio event loop stalled - a coroutine suspended without registering anything to ever wake it back up");
        }
    }
};
inline EventLoop& eventLoop() { static EventLoop loop; return loop; }

// The ONE place a coroutine handle is handed to the event loop for later
// resumption. Keep the coroutine's owning Python-level state alive across
// the scheduled callback. The templated handle preserves its promise type:
// ordinary AsyncTask frames own a NativeAwaitable strongly, while
// AsyncGenTask frames hold a weak async-generator state that is locked here.
template <class Promise>
inline void scheduleResume(std::coroutine_handle<Promise> h) {
    if (!h) return;
    std::shared_ptr<void> keepAlive;
    if constexpr (requires(Promise& p) { p.generator.lock(); }) {
        keepAlive = h.promise().generator.lock();
    } else if constexpr (requires(Promise& p) { p.state; }) {
        keepAlive = h.promise().state;
    }
    eventLoop().scheduleReady([h, keepAlive]() { if (h && !h.done()) h.resume(); });
}
// Begins running `state`'s backing coroutine exactly once, the first
// time anything actually needs it to (an `await`, `asyncio.create_task`,
// or `asyncio.run`) - a no-op every subsequent time (`started` latches),
// and a no-op entirely for a manual `asyncio.Future` (`coro == nullptr`),
// which nothing ever "starts" - see `NativeAwaitable`'s own doc comment.
inline void startIfNeeded(std::shared_ptr<NativeAwaitable> const& state) {
    if (state && state->coro && !state->started) {
        state->started = true;
        scheduleResume(state->coro->h);
    }
}

inline std::exception_ptr makeStopAsyncIterationException() {
    try { pyRaise("StopAsyncIteration"); }
    catch (...) { return std::current_exception(); }
}
inline std::exception_ptr normalizeAsyncGeneratorException(std::exception_ptr exception) {
    if (!exception) return exception;
    try {
        std::rethrow_exception(exception);
    } catch (PyException const& e) {
        if (excIsA(e.type, "StopAsyncIteration")) {
            return std::make_exception_ptr(PyException{
                "RuntimeError", "async generator raised StopAsyncIteration",
                "RuntimeError: async generator raised StopAsyncIteration",
                nullptr, nullptr, false, 0});
        }
    } catch (...) {}
    return exception;
}
inline void AsyncGeneratorState::yield(Val value) {
    running = false;
    std::shared_ptr<NativeAwaitable> request = std::move(currentNext);
    if (!request) pyError("RuntimeError: async generator yielded without a pending __anext__ request");
    request->resolve(std::move(value));
}
inline void AsyncGeneratorState::finish(std::exception_ptr exception) {
    running = false;
    closed = true;
    std::shared_ptr<NativeAwaitable> request = std::move(currentNext);
    if (!request) return;
    if (exception) request->resolveException(normalizeAsyncGeneratorException(std::move(exception)));
    else request->resolveException(makeStopAsyncIterationException());
}
inline std::string asyncGeneratorName(Val const& generator) {
    return generator.asyncGen ? generator.asyncGen->functionName : std::string("<async_generator>");
}
inline bool asyncGeneratorRunning(Val const& generator) {
    return generator.asyncGen && generator.asyncGen->running;
}

// Heap-allocates the async-lambda CLOSURE (not just the `AsyncTask`) for
// exactly the same reason, and via exactly the same technique, as
// `makeGenIterator` above (see its doc comment in full) - builds the
// `NativeAwaitable` state alongside it and links the two together, then
// wraps the whole thing as a `K::Coroutine` `Val`: a real, not-yet-
// started Python coroutine object, exactly matching what calling a real
// `async def` function returns in CPython.
template <class AsyncLambda>
inline Val makeCoroutine(AsyncLambda&& asyncLambda) {
    auto owner = std::make_shared<std::decay_t<AsyncLambda>>(std::forward<AsyncLambda>(asyncLambda));
    auto task = std::make_shared<AsyncTask>((*owner)());
    auto state = std::make_shared<NativeAwaitable>();
    state->coro = task;
    state->ownerKeepAlive = owner;
    task->h.promise().state = state;
    return Val::coroutine_(state);
}

// The ONE awaiter type `co_await`-ed at every `await EXPR` inside a real
// async function body (see `Codegen`'s `inAsyncBody_`-gated codegen for
// `__awaitVal` calls) - a single C++ type covering all four shapes a
// real `await` can suspend on in this engine, since `co_await`'s operand
// expression must have one static C++ type no matter which Python-level
// kind of awaitable is actually present at runtime (the branch below,
// `awaitAsync`, does that runtime-kind dispatch and returns the
// appropriately-configured instance):
//   - `Immediate`  - the awaited value is already a plain, fully-
//                    resolved value (covers both ordinary non-awaitable
//                    values reaching `await` and an already-finished
//                    coroutine/Task/Future) - `await_ready()` is always
//                    true, so no real suspension happens at all.
//   - `Pending`    - a not-yet-finished coroutine/Task/Future: starts it
//                    if needed, registers this await point as a waiter,
//                    and suspends.
//   - `Sleep`      - `asyncio.sleep(delay, result)` - always suspends at
//                    least once (even for `delay <= 0`, matching real
//                    `asyncio.sleep(0)`'s documented "yield control once"
//                    behavior), resuming after `delay` real seconds via
//                    the `EventLoop`'s timer heap.
//   - `Race`       - `asyncio.wait_for(aw, timeout)`'s backing: races the
//                    real task against a timeout timer, whichever fires
//                    first "wins" (the loser's callback is a no-op, see
//                    the shared `decided` flag below) - raises
//                    `TimeoutError` from `await_resume()` if the timer
//                    won, otherwise returns/re-raises the task's own
//                    outcome, exactly like real `asyncio.wait_for`.
// Every `await_suspend` branch below schedules its resume callback onto
// the `EventLoop` (via `scheduleResume`/`scheduleAfter`) rather than
// calling `outer.resume()` synchronously/inline from within
// `NativeAwaitable::resolve`'s waiter-firing loop - this deliberately
// decouples "X just finished" from "immediately, recursively resume
// whoever awaited X on the current C++ call stack", which keeps the
// C++ call-stack depth bounded (one `EventLoop::runUntil` frame) no
// matter how many coroutines are chained/awaiting each other, instead of
// growing one stack frame per chained await - the exact same "resume via
// the loop, never inline" discipline real `asyncio` itself follows via
// `call_soon`.
struct AsyncAwaiter {
    enum class Kind { Immediate, Pending, Sleep, Race };
    Kind kind = Kind::Immediate;
    Val immediateValue;
    std::shared_ptr<NativeAwaitable> state;      // Kind::Pending
    double sleepSeconds = 0.0;
    Val sleepResult;                              // Kind::Sleep
    std::shared_ptr<NativeAwaitable> raceState;   // Kind::Race
    double raceTimeoutSeconds = 0.0;
    std::shared_ptr<bool> raceTimedOut;           // set up in await_suspend; left null if await_ready() short-circuited (meaning: not timed out)

    [[nodiscard]] bool await_ready() const {
        switch (kind) {
            case Kind::Immediate: return true;
            case Kind::Pending: return state->isDone;
            case Kind::Sleep: return false;
            case Kind::Race: return raceState->isDone;
        }
        return true;
    }
    template <class Promise>
    void await_suspend(std::coroutine_handle<Promise> outer) {
        switch (kind) {
            case Kind::Pending: {
                startIfNeeded(state);
                state->addWaiter([outer]() { scheduleResume(outer); });
                break;
            }
            case Kind::Sleep: {
                eventLoop().scheduleAfter(sleepSeconds, [outer]() { scheduleResume(outer); });
                break;
            }
            case Kind::Race: {
                startIfNeeded(raceState);
                auto decided = std::make_shared<bool>(false);
                raceTimedOut = std::make_shared<bool>(false);
                std::shared_ptr<bool> timedOutFlag = raceTimedOut;
                raceState->addWaiter([decided, outer]() {
                    if (*decided) return;
                    *decided = true;
                    scheduleResume(outer);
                });
                eventLoop().scheduleAfter(raceTimeoutSeconds, [decided, timedOutFlag, outer]() {
                    if (*decided) return;
                    *decided = true;
                    *timedOutFlag = true;
                    scheduleResume(outer);
                });
                break;
            }
            case Kind::Immediate: break; // unreachable - await_ready() is always true for this kind
        }
    }
    Val await_resume() {
        switch (kind) {
            case Kind::Immediate: return immediateValue;
            case Kind::Pending:
                if (state->exception) { std::exception_ptr ex = state->exception; std::rethrow_exception(ex); }
                return state->value;
            case Kind::Sleep: return sleepResult;
            case Kind::Race:
                if (raceTimedOut && *raceTimedOut) pyRaise("TimeoutError");
                if (raceState->exception) { std::exception_ptr ex = raceState->exception; std::rethrow_exception(ex); }
                return raceState->value;
        }
        return Val::none();
    }
};

// Runtime-kind dispatch for every `await EXPR` inside a real async
// function body - see `AsyncAwaiter`'s own doc comment just above for
// what each `Kind` means. Recognizes: a real coroutine (`K::Coroutine`
// with `coro` set), a manual `Future`/an already-`create_task`-wrapped
// `Task` (both expose their shared `NativeAwaitable` via a `_state`
// attribute - see the `asyncio` shim module source in codegen.cpp), the
// internal sleep-awaitable/race-awaitable marker objects
// `makeSleepAwaitable`/`makeRaceAwaitable` below construct, and - the
// fallback - any other plain value (including an already-finished
// coroutine/Future, and technically `await`ing a non-awaitable value at
// all, which real Python rejects with a TypeError this engine doesn't
// specifically re-diagnose - a disclosed narrow gap, matching how
// `awaitVal`'s old synchronous-model equivalent above also never
// validated its argument).
inline AsyncAwaiter awaitAsync(Val const& v) {
    if (v.k == K::Coroutine) {
        AsyncAwaiter a;
        a.kind = AsyncAwaiter::Kind::Pending;
        a.state = v.awaitable;
        return a;
    }
    if (v.k == K::Object) {
        std::string const& cn = v.className();
        if (cn == "<sleep-awaitable>") {
            AsyncAwaiter a;
            a.kind = AsyncAwaiter::Kind::Sleep;
            auto df = v.dict->find(Val::str("_delay"));
            auto rf = v.dict->find(Val::str("_result"));
            a.sleepSeconds = df ? (*v.dict)[*df].second.asDouble() : 0.0;
            a.sleepResult = rf ? (*v.dict)[*rf].second : Val::none();
            return a;
        }
        if (cn == "<race-awaitable>") {
            AsyncAwaiter a;
            a.kind = AsyncAwaiter::Kind::Race;
            auto sf = v.dict->find(Val::str("_state"));
            auto tf = v.dict->find(Val::str("_timeout"));
            if (sf && (*v.dict)[*sf].second.k == K::Coroutine) a.raceState = (*v.dict)[*sf].second.awaitable;
            a.raceTimeoutSeconds = tf ? (*v.dict)[*tf].second.asDouble() : 0.0;
            if (!a.raceState) pyError("RuntimeError: internal race-awaitable is missing its backing state");
            return a;
        }
        if (cn == "Task" || cn == "Future") {
            auto sf = v.dict->find(Val::str("_state"));
            if (sf && (*v.dict)[*sf].second.k == K::Coroutine) {
                AsyncAwaiter a;
                a.kind = AsyncAwaiter::Kind::Pending;
                a.state = (*v.dict)[*sf].second.awaitable;
                return a;
            }
        }
    }
    AsyncAwaiter a;
    a.kind = AsyncAwaiter::Kind::Immediate;
    a.immediateValue = v;
    return a;
}

struct AsyncGenNextAwaiter {
    std::shared_ptr<AsyncGeneratorState> generator;
    Val sentValue = Val::none();
    std::string operation = "anext()";
    std::shared_ptr<NativeAwaitable> request;

    bool await_ready() const noexcept { return generator->closed; }
    template <class Promise>
    void await_suspend(std::coroutine_handle<Promise> outer) {
        request = std::make_shared<NativeAwaitable>();
        request->addWaiter([outer]() { scheduleResume(outer); });
        if (generator->running) {
            request->resolveException(std::make_exception_ptr(PyException{
                "RuntimeError", operation + ": asynchronous generator is already running",
                "RuntimeError: " + operation + ": asynchronous generator is already running",
                nullptr, nullptr, false, 0}));
            return;
        }
        if (!generator->started && sentValue.k != K::None) {
            request->resolveException(std::make_exception_ptr(PyException{
                "TypeError", "can't send non-None value to a just-started async generator",
                "TypeError: can't send non-None value to a just-started async generator",
                nullptr, nullptr, false, 0}));
            return;
        }
        if (!generator->coro || !generator->coro->h) {
            request->resolveException(std::make_exception_ptr(PyException{
                "RuntimeError", "async generator has no coroutine frame",
                "RuntimeError: async generator has no coroutine frame",
                nullptr, nullptr, false, 0}));
            return;
        }
        generator->currentNext = request;
        generator->sentValue = std::move(sentValue);
        generator->started = true;
        generator->running = true;
        scheduleResume(generator->coro->h);
    }
    Val await_resume() {
        if (!request) pyRaise("StopAsyncIteration");
        if (request->exception) {
            std::exception_ptr exception = request->exception;
            std::rethrow_exception(exception);
        }
        return request->value;
    }
};

inline Val asyncGenNextAwaitable(std::shared_ptr<AsyncGeneratorState> generator,
                                 Val sentValue, std::string operation) {
    auto nextImpl = [generator = std::move(generator), sentValue = std::move(sentValue),
                     operation = std::move(operation)]() mutable -> AsyncTask {
        co_return co_await AsyncGenNextAwaiter{generator, sentValue, operation, nullptr};
    };
    return makeCoroutine(std::move(nextImpl));
}
inline Val asyncGenAnext(Val const& generator) {
    if (generator.k != K::Object || !generator.asyncGen)
        pyError(std::format("TypeError: '{}' object is not an async generator", generator.typeName()));
    return asyncGenNextAwaitable(generator.asyncGen, Val::none(), "anext()");
}
inline Val asyncGenAsend(Val const& generator, Val const& sentValue) {
    if (generator.k != K::Object || !generator.asyncGen)
        pyError(std::format("TypeError: '{}' object is not an async generator", generator.typeName()));
    return asyncGenNextAwaitable(generator.asyncGen, sentValue, "asend()");
}
inline Val asyncAnextBuiltin(Val const& iterator, std::optional<Val> defaultValue = std::nullopt) {
    auto anextImpl = [iterator, defaultValue = std::move(defaultValue)]() mutable -> AsyncTask {
        try {
            co_return co_await awaitAsync(asyncNextAwaitableBuiltin(iterator));
        } catch (PyException const& exception) {
            if (defaultValue && excIsA(exception.type, "StopAsyncIteration"))
                co_return *defaultValue;
            throw;
        }
    };
    return makeCoroutine(std::move(anextImpl));
}

// `asyncio.run(coro)`'s real backing: starts the root coroutine and
// pumps the `EventLoop` - the only call site, in a correctly-written
// program, where the TOP-LEVEL (outermost) pump of the event loop
// happens; everything else just registers callbacks and lets this one
// keep driving them.
inline Val runCoroutine(Val const& coroVal) {
    if (coroVal.k != K::Coroutine) {
        pyError(std::format("TypeError: a coroutine was expected, got {}", coroVal.typeName()));
    }
    std::shared_ptr<NativeAwaitable> state = coroVal.awaitable;
    startIfNeeded(state);
    eventLoop().runUntil(state->isDone);
    if (state->exception) { std::exception_ptr ex = state->exception; std::rethrow_exception(ex); }
    return state->value;
}
// `asyncio.create_task(coro)`/`ensure_future(coro)`'s real backing:
// starts `coro` running concurrently right away (without blocking the
// caller) and hands back the SAME `K::Coroutine` value (now `started`),
// which the `asyncio` shim's `Task.__init__` stores as `self._state` -
// see `awaitAsync`'s `Task`/`Future` branch above for how a later
// `await task` finds its way back to this exact state.
inline Val scheduleCoroutine(Val const& coroVal) {
    if (coroVal.k != K::Coroutine) {
        pyError(std::format("TypeError: a coroutine was expected, got {}", coroVal.typeName()));
    }
    startIfNeeded(coroVal.awaitable);
    return coroVal;
}
// `asyncio.sleep(delay, result)`'s real backing - just builds the
// lightweight marker object `awaitAsync` above recognizes; the actual
// real-time suspension happens there (so calling `sleep(...)` without
// `await`ing it - a real Python no-op/warning case - is similarly inert
// here: a `sleep-awaitable` object that does nothing on its own until
// `await`-ed).
inline Val makeSleepAwaitable(double delaySeconds, Val result) {
    Val v = Val::object_("<sleep-awaitable>");
    v.dict->set(Val::str("_delay"), Val::floating(delaySeconds));
    v.dict->set(Val::str("_result"), std::move(result));
    return v;
}
// `asyncio.wait_for(aw, timeout)`'s racing-marker constructor - see the
// `asyncio` shim's own `wait_for` source (codegen.cpp) for how `state`
// (an already-`create_task`-started coroutine/Task's `_state`) and
// `timeout` get here, and `AsyncAwaiter`'s `Kind::Race` branch above for
// the actual race logic.
inline Val makeRaceAwaitable(Val state, double timeoutSeconds) {
    Val v = Val::object_("<race-awaitable>");
    v.dict->set(Val::str("_state"), std::move(state));
    v.dict->set(Val::str("_timeout"), Val::floating(timeoutSeconds));
    return v;
}
// `asyncio.Future()`'s real backing: a `NativeAwaitable` with no backing
// coroutine at all (`coro` stays null) - nothing ever "starts" it;
// `futureSetResult`/`futureSetException` below are the only things that
// ever resolve it, exactly mirroring real asyncio's manually-resolved
// `Future`.
inline Val makeFuture() { return Val::coroutine_(std::make_shared<NativeAwaitable>()); }
inline Val futureSetResult(Val const& stateVal, Val value) {
    if (stateVal.k != K::Coroutine) pyError("RuntimeError: set_result() called on an invalid Future");
    stateVal.awaitable->resolve(std::move(value));
    return Val::none();
}
inline Val futureSetException(Val const& stateVal, Val const& excVal) {
    if (stateVal.k != K::Coroutine) pyError("RuntimeError: set_exception() called on an invalid Future");
    if (excVal.k == K::Exception) {
        stateVal.awaitable->resolveException(std::make_exception_ptr(valToRaisedExc(excVal, nullptr)));
    } else {
        stateVal.awaitable->resolveException(std::make_exception_ptr(PyException{"TypeError", "exceptions must derive from BaseException", "TypeError: exceptions must derive from BaseException", nullptr, nullptr, false, 0}));
    }
    return Val::none();
}
inline Val awaitableDone(Val const& stateVal) {
    if (stateVal.k != K::Coroutine) return Val::boolean(false);
    return Val::boolean(stateVal.awaitable->isDone);
}
inline Val awaitableResult(Val const& stateVal) {
    if (stateVal.k != K::Coroutine || !stateVal.awaitable->isDone) pyRaise("InvalidStateError", "Result is not set.");
    NativeAwaitable& st = *stateVal.awaitable;
    if (st.exception) { std::exception_ptr ex = st.exception; std::rethrow_exception(ex); }
    return st.value;
}
inline Val awaitableException(Val const& stateVal) {
    if (stateVal.k != K::Coroutine || !stateVal.awaitable->isDone) pyRaise("InvalidStateError", "Exception is not set.");
    NativeAwaitable& st = *stateVal.awaitable;
    if (st.exception) {
        try { std::rethrow_exception(st.exception); }
        catch (PyException const& e) { return excToVal(e); }
    }
    return Val::none();
}
// Used by `asyncIterBuiltin`/`asyncNextBuiltin` (and the optional
// `asyncIterableToList` materializer) to await one async-protocol result -
// a BLOCKING, synchronous "run the event loop until this one specific
// value (if it's a real coroutine) finishes" helper, for the narrow
// internal spots that call a Python-level dunder method expected to
// return an already-resolved value but which, now that `async def`
// really suspends, might instead hand back a not-yet-finished
// `K::Coroutine`. Reentrant-safe (pumps the SAME shared `EventLoop` the
// outermost `asyncio.run` may already be pumping further up the C++
// call stack) but NOT perfectly fair - it can let unrelated,
// concurrently-scheduled work belonging to that outer pump run earlier
// than a fully "proper" implementation would, a disclosed narrowing kept
// deliberately simple because `async for`/`async with` over a custom
// `__aiter__`/`__anext__`/`__aenter__`/`__aexit__` protocol is a far
// rarer real-world pattern than `async def`/`await`/`asyncio.run`/
// `gather`/`create_task`/`sleep`, which this engine's design centers on.
inline Val awaitSync(Val const& v) {
    if (v.k != K::Coroutine) return v;
    std::shared_ptr<NativeAwaitable> state = v.awaitable;
    startIfNeeded(state);
    eventLoop().runUntil(state->isDone);
    if (state->exception) { std::exception_ptr ex = state->exception; std::rethrow_exception(ex); }
    return state->value;
}

inline Val iterBuiltin(Val const& v) {
    if (v.k == K::Iterator) return v;
    if (v.k == K::Object) {
        if (ValFunc const* m = findMethod(v.className(), "__iter__")) {
            Val iter = (*m)({v}, {});
            if (iter.k == K::Iterator) return iter;
            if (iter.k == K::Object && findMethod(iter.className(), "__next__")) return iter;
            pyError(std::format("TypeError: {}.__iter__() must return an iterator, not {}",
                                v.className(), iter.typeName()));
        }
        // Legacy sequence iteration is still part of CPython's protocol:
        // when `__iter__` is absent, repeatedly call `__getitem__(0, 1, …)`
        // and end only at IndexError. Keep it pull-based so this fallback
        // does not materialize a user sequence before a loop or next().
        if (findMethod(v.className(), "__getitem__")) {
            return Val::iterator_([v, index = std::int64_t{0}, done = false]() mutable -> std::optional<Val> {
                if (done) return std::nullopt;
                try { return getItem(v, Val::integer(index++)); }
                catch (PyException const& e) { if (e.type == "IndexError") { done = true; return std::nullopt; } throw; }
            }, "iterator");
        }
        pyError(std::format("TypeError: '{}' object is not iterable", v.typeName()));
    }
    switch (v.k) {
        case K::List: return makeBuiltinIterator(v, "<list_iterator>");
        case K::Tuple: return makeBuiltinIterator(v, "<tuple_iterator>");
        case K::Str: {
            bool ascii = std::all_of(v.s->begin(), v.s->end(), [](unsigned char c) { return c < 0x80; });
            return makeBuiltinIterator(v, ascii ? "<str_ascii_iterator>" : "<str_iterator>");
        }
        case K::Bytes: return makeBuiltinIterator(v, "<bytes_iterator>");
        case K::ByteArray: return makeBuiltinIterator(v, "<bytearray_iterator>");
        case K::Dict: return makeBuiltinIterator(v, "<dict_keyiterator>");
        case K::Set: case K::FrozenSet: return makeBuiltinIterator(v, "<set_iterator>");
        case K::Type: {
            std::string cls = bareClassName(v.className());
            auto it = classRegistry().find(cls);
            if (it != classRegistry().end() && it->second.isEnum)
                return makeBuiltinIterator(Val::list_(enumMembersOf(cls)), "<list_iterator>");
            pyError(std::format("TypeError: '{}' object is not iterable", v.typeName()));
        }
        default:
            pyError(std::format("TypeError: '{}' object is not iterable", v.typeName()));
    }
}
inline Val nextBuiltin(Val const& v) {
    if (v.k == K::Iterator) {
        std::optional<Val> nv = (*v.iterFn)();
        if (!nv) pyRaise("StopIteration");
        return *nv;
    }
    if (v.k != K::Object) pyError(std::format("TypeError: '{}' object is not an iterator", v.typeName()));
    ValFunc const* m = findMethod(v.className(), "__next__");
    if (!m) pyError(std::format("TypeError: '{}' object is not an iterator", v.typeName()));
    std::vector<Val> args{v};
    return (*m)(std::move(args), {});
}
inline Val nextBuiltin(Val const& v, Val const& defaultVal) {
    try {
        return nextBuiltin(v);
    } catch (PyException const& e) {
        if (excIsA(e.type, "StopIteration")) return defaultVal;
        throw;
    }
}
inline bool isCallable(Val const& v) {
    if (v.k == K::Func) return true;
    if (v.k == K::Object) return findMethod(v.className(), "__call__") != nullptr;
    if (v.k == K::Exception) return findMethod(v.excType(), "__call__") != nullptr;
    return false;
}

inline ValList unpackExact(Val const& src, std::size_t n) {
    Val iterator = iterBuiltin(src);
    ValList out;
    out.reserve(n);
    while (out.size() < n) {
        try { out.push_back(nextBuiltin(iterator)); }
        catch (PyException const& e) {
            if (excIsA(e.type, "StopIteration"))
                pyError(std::format("ValueError: not enough values to unpack (expected {}, got {})", n, out.size()));
            throw;
        }
    }
    try {
        (void)nextBuiltin(iterator);
    } catch (PyException const& e) {
        if (excIsA(e.type, "StopIteration")) return out;
        throw;
    }
    pyError(std::format("ValueError: too many values to unpack (expected {})", n));
}
inline ValList unpackStar(Val const& src, std::size_t numBefore, std::size_t numAfter) {
    ValList v = iterableToList(src);
    std::size_t minN = numBefore + numAfter;
    if (v.size() < minN) pyError(std::format("ValueError: not enough values to unpack (expected at least {}, got {})", minN, v.size()));
    return v;
}

inline Val minVal(ValList const& xs) {
    if (xs.empty()) pyError("ValueError: min() arg is an empty sequence");
    Val best = xs[0];
    for (std::size_t idx = 1; idx < xs.size(); ++idx) if (opLt(xs[idx], best)) best = xs[idx];
    return best;
}
inline Val maxVal(ValList const& xs) {
    if (xs.empty()) pyError("ValueError: max() arg is an empty sequence");
    Val best = xs[0];
    for (std::size_t idx = 1; idx < xs.size(); ++idx) if (opGt(xs[idx], best)) best = xs[idx];
    return best;
}
inline Val sumVal(ValList const& xs, Val start = Val::integer(0)) {
    Val acc = start;
    for (auto const& x : xs) acc = opAdd(acc, x);
    return acc;
}
inline Val sumIterable(Val const& iterable, Val start = Val::integer(0)) {
    Val acc = std::move(start);
    Val iterator = iterBuiltin(iterable);
    for (;;) {
        Val item;
        try { item = nextBuiltin(iterator); }
        catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) return acc; throw; }
        acc = opAdd(acc, item);
    }
}
inline Val minIterable(Val const& iterable) {
    Val iterator = iterBuiltin(iterable);
    Val best;
    try { best = nextBuiltin(iterator); }
    catch (PyException const& e) {
        if (excIsA(e.type, "StopIteration")) pyError("ValueError: min() arg is an empty sequence");
        throw;
    }
    for (;;) {
        Val item;
        try { item = nextBuiltin(iterator); }
        catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) return best; throw; }
        if (opLt(item, best)) best = std::move(item);
    }
}
inline Val maxIterable(Val const& iterable) {
    Val iterator = iterBuiltin(iterable);
    Val best;
    try { best = nextBuiltin(iterator); }
    catch (PyException const& e) {
        if (excIsA(e.type, "StopIteration")) pyError("ValueError: max() arg is an empty sequence");
        throw;
    }
    for (;;) {
        Val item;
        try { item = nextBuiltin(iterator); }
        catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) return best; throw; }
        if (opGt(item, best)) best = std::move(item);
    }
}
inline Val sortedVal(ValList xs, bool reverse = false) {
    // `reverse=True` must be a genuinely stable DESCENDING sort (ties stay
    // in their original relative order) - sorting ascending and then
    // reversing the whole result (the naive-looking alternative) is WRONG
    // and was a real latent bug here: that additionally flips the
    // relative order of every tied run, whereas real CPython's `reverse=`
    // only flips the overall ordering direction, never tie order. Driving
    // the comparator itself with the swapped operand order keeps
    // `std::stable_sort`'s stability working in the correct direction.
    if (reverse) std::stable_sort(xs.begin(), xs.end(), [](Val const& a, Val const& b) { return opLt(b, a); });
    else std::stable_sort(xs.begin(), xs.end(), [](Val const& a, Val const& b) { return opLt(a, b); });
    return Val::list_(std::move(xs));
}

// `key=` variants (`sorted(xs, key=f)`, `.sort(key=f)`, `min(xs, key=f)`,
// `max(xs, key=f)`): decorate-sort-undecorate, so `f` is called exactly
// once per element (matching CPython's own cost profile) rather than
// recomputed on every comparison.
inline ValList decorateSortByKey(ValList xs, Val const& keyFn, bool reverse) {
    std::vector<std::pair<Val, Val>> decorated; // (key, original-element)
    decorated.reserve(xs.size());
    for (auto& x : xs) {
        Val k = callVal(keyFn, {x}, {});
        decorated.emplace_back(std::move(k), std::move(x));
    }
    // See `sortedVal`'s comment just above for why `reverse=True` must
    // drive the comparator directly (descending, still stable) rather
    // than sort-ascending-then-reverse-the-whole-array (which wrongly
    // flips tied elements' relative order too).
    if (reverse) std::stable_sort(decorated.begin(), decorated.end(), [](auto const& a, auto const& b) { return opLt(b.first, a.first); });
    else std::stable_sort(decorated.begin(), decorated.end(), [](auto const& a, auto const& b) { return opLt(a.first, b.first); });
    ValList out; out.reserve(decorated.size());
    for (auto& d : decorated) out.push_back(std::move(d.second));
    return out;
}
inline Val sortedValKey(ValList xs, bool reverse, Val const& keyFn) {
    return Val::list_(decorateSortByKey(std::move(xs), keyFn, reverse));
}
inline void sortListByKeyInPlace(ValList& xs, Val const& keyFn, bool reverse) {
    xs = decorateSortByKey(std::move(xs), keyFn, reverse);
}
inline Val minValKey(ValList const& xs, Val const& keyFn) {
    if (xs.empty()) pyError("ValueError: min() arg is an empty sequence");
    bool useKey = keyFn.k != K::None;
    Val best = xs[0];
    Val bestKey = useKey ? callVal(keyFn, {xs[0]}, {}) : xs[0];
    for (std::size_t idx = 1; idx < xs.size(); ++idx) {
        Val k = useKey ? callVal(keyFn, {xs[idx]}, {}) : xs[idx];
        if (opLt(k, bestKey)) { bestKey = std::move(k); best = xs[idx]; }
    }
    return best;
}
inline Val maxValKey(ValList const& xs, Val const& keyFn) {
    if (xs.empty()) pyError("ValueError: max() arg is an empty sequence");
    bool useKey = keyFn.k != K::None;
    Val best = xs[0];
    Val bestKey = useKey ? callVal(keyFn, {xs[0]}, {}) : xs[0];
    for (std::size_t idx = 1; idx < xs.size(); ++idx) {
        Val k = useKey ? callVal(keyFn, {xs[idx]}, {}) : xs[idx];
        if (opGt(k, bestKey)) { bestKey = std::move(k); best = xs[idx]; }
    }
    return best;
}
inline Val minIterableKey(Val const& iterable, Val const& keyFn) {
    Val iterator = iterBuiltin(iterable);
    Val best;
    try { best = nextBuiltin(iterator); }
    catch (PyException const& e) {
        if (excIsA(e.type, "StopIteration")) pyError("ValueError: min() arg is an empty sequence");
        throw;
    }
    bool useKey = keyFn.k != K::None;
    Val bestKey = useKey ? callVal(keyFn, {best}, {}) : best;
    for (;;) {
        Val item;
        try { item = nextBuiltin(iterator); }
        catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) return best; throw; }
        Val itemKey = useKey ? callVal(keyFn, {item}, {}) : item;
        if (opLt(itemKey, bestKey)) { bestKey = std::move(itemKey); best = std::move(item); }
    }
}
inline Val maxIterableKey(Val const& iterable, Val const& keyFn) {
    Val iterator = iterBuiltin(iterable);
    Val best;
    try { best = nextBuiltin(iterator); }
    catch (PyException const& e) {
        if (excIsA(e.type, "StopIteration")) pyError("ValueError: max() arg is an empty sequence");
        throw;
    }
    bool useKey = keyFn.k != K::None;
    Val bestKey = useKey ? callVal(keyFn, {best}, {}) : best;
    for (;;) {
        Val item;
        try { item = nextBuiltin(iterator); }
        catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) return best; throw; }
        Val itemKey = useKey ? callVal(keyFn, {item}, {}) : item;
        if (opGt(itemKey, bestKey)) { bestKey = std::move(itemKey); best = std::move(item); }
    }
}

inline BigInt rangeIndex(Val const& v) { return indexBigInt(v); }
inline bool rangeHasNext(BigInt const& current, BigInt const& stop, BigInt const& step) {
    return step.neg ? BigInt::compare(current, stop) > 0 : BigInt::compare(current, stop) < 0;
}
// Range loops whose normalized bounds and step fit int64 can avoid BigInt
// arithmetic on every iteration. The generated loop still falls back to the
// BigInt path for larger inputs. If advancing an in-range int64 counter would
// overflow, no later value can still lie before an int64 stop bound, so mark
// the loop done rather than wrapping or raising an exception.
inline bool rangeHasNextI64(std::int64_t current, std::int64_t stop, std::int64_t step) {
    return step > 0 ? current < stop : current > stop;
}
inline std::int64_t rangeNextI64(std::int64_t current, std::int64_t step, bool& done) {
    std::int64_t next;
    if (addOverflowI64(current, step, next)) { done = true; return current; }
    return next;
}
inline ValList rangeList(Val const& startV, Val const& stopV, Val const& stepV) {
    BigInt start = rangeIndex(startV), stop = rangeIndex(stopV), step = rangeIndex(stepV);
    if (step.isZero()) pyError("ValueError: range() arg 3 must not be zero");
    ValList out;
    BigInt current = start;
    while (rangeHasNext(current, stop, step)) {
        out.push_back(Val::bigint_(current));
        current = BigInt::add(current, step);
    }
    return out;
}
inline ValList rangeList(std::int64_t start, std::int64_t stop, std::int64_t step) {
    return rangeList(Val::integer(start), Val::integer(stop), Val::integer(step));
}

// ---------------------------------------------------------------------
// Additional builtins batch: any/all/enumerate/zip/reversed/round/divmod/
// pow/chr/ord/bin/hex/oct/repr/hash. Iterator consumers (`any`, `all`,
// `sum`, `min`, `max`) pull and process one item at a time; iterator
// producers (`enumerate`, `zip`, `map`, `filter`, `reversed`) return lazy
// iterators. Explicit materializers such as `list`, `tuple`, and `sorted`
// still exhaust their inputs, as CPython does.
inline bool anyVal(Val const& iterable) {
    Val iterator = iterBuiltin(iterable);
    for (;;) {
        Val item;
        try { item = nextBuiltin(iterator); }
        catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) return false; throw; }
        if (item.truthy()) return true;
    }
}
inline bool allVal(Val const& iterable) {
    Val iterator = iterBuiltin(iterable);
    for (;;) {
        Val item;
        try { item = nextBuiltin(iterator); }
        catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) return true; throw; }
        if (!item.truthy()) return false;
    }
}

// Iterator-producing builtins are pull-based. Creating `map`/`filter`/
// `enumerate`/`zip` obtains their source iterators immediately, as CPython
// does, but does not advance them until the returned iterator is consumed.
// This lets `next`, `break`, short-circuiting consumers, and mutations
// between pulls observe the same incremental behavior as hand-written
// iterators and generators.
inline Val mapVal(Val const& fn, std::vector<Val> const& sources) {
    if (sources.empty()) pyError("TypeError: map() must have at least two arguments.");
    std::vector<Val> iterators;
    iterators.reserve(sources.size());
    for (Val const& source : sources) iterators.push_back(iterBuiltin(source));
    return Val::iterator_([fn, iterators = std::move(iterators)]() mutable -> std::optional<Val> {
        ValList args;
        args.reserve(iterators.size());
        for (Val const& iterator : iterators) {
            try { args.push_back(nextBuiltin(iterator)); }
            catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) return std::nullopt; throw; }
        }
        return callVal(fn, std::move(args), {});
    }, "map");
}
inline Val filterVal(Val const& fn, Val const& source) {
    Val iterator = iterBuiltin(source);
    bool fnIsNone = (fn.k == K::None);
    return Val::iterator_([fn, iterator = std::move(iterator), fnIsNone]() mutable -> std::optional<Val> {
        for (;;) {
            Val item;
            try { item = nextBuiltin(iterator); }
            catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) return std::nullopt; throw; }
            bool keep = fnIsNone ? item.truthy() : callVal(fn, {item}, {}).truthy();
            if (keep) return item;
        }
    }, "filter");
}
inline Val enumerateVal(Val const& source, Val start = Val::integer(0)) {
    Val iterator = iterBuiltin(source);
    return Val::iterator_([iterator = std::move(iterator), index = std::move(start)]() mutable -> std::optional<Val> {
        Val item;
        try { item = nextBuiltin(iterator); }
        catch (PyException const& e) { if (excIsA(e.type, "StopIteration")) return std::nullopt; throw; }
        Val current = index;
        index = opAdd(index, Val::integer(1));
        return Val::tuple_({std::move(current), std::move(item)});
    }, "enumerate");
}
inline Val zipVal(std::vector<Val> const& sources, bool strict = false) {
    std::vector<Val> iterators;
    iterators.reserve(sources.size());
    for (Val const& source : sources) iterators.push_back(iterBuiltin(source));
    return Val::iterator_([iterators = std::move(iterators), strict]() mutable -> std::optional<Val> {
        if (iterators.empty()) return std::nullopt;
        ValList row;
        row.reserve(iterators.size());
        for (std::size_t i = 0; i < iterators.size(); ++i) {
            try { row.push_back(nextBuiltin(iterators[i])); }
            catch (PyException const& e) {
                if (!excIsA(e.type, "StopIteration")) throw;
                if (!strict) return std::nullopt;
                if (i == 0) {
                    for (std::size_t j = 1; j < iterators.size(); ++j) {
                        try {
                            (void)nextBuiltin(iterators[j]);
                            pyError(std::format("ValueError: zip() argument {} is longer than argument 1", j + 1));
                        } catch (PyException const& longer) {
                            if (excIsA(longer.type, "StopIteration")) continue;
                            throw;
                        }
                    }
                    return std::nullopt;
                }
                if (i == 1) pyError("ValueError: zip() argument 2 is shorter than argument 1");
                pyError(std::format("ValueError: zip() argument {} is shorter than arguments 1-{}", i + 1, i));
            }
        }
        return Val::tuple_(std::move(row));
    }, "zip");
}

inline Val reversedVal(Val const& v) {
    if (v.k == K::List) return makeBuiltinIterator(v, "<list_reverseiterator>");
    if (v.k == K::Tuple || v.k == K::Str || v.k == K::Bytes || v.k == K::ByteArray)
        return makeBuiltinIterator(v, "<reversed>");
    if (v.k == K::Dict) return makeBuiltinIterator(v, "<dict_reversekeyiterator>");
    if (isDictViewValue(v)) {
        Val mapping = instanceField(v, "_mapping");
        std::string kind = v.className() == "<dict_keys>" ? "<dict_reversekeyiterator>"
                         : v.className() == "<dict_values>" ? "<dict_reversevalueiterator>"
                         : "<dict_reverseitemiterator>";
        return makeBuiltinIterator(mapping, kind);
    }
    if (v.k == K::Object) {
        if (ValFunc const* reverse = findMethod(v.className(), "__reversed__")) return (*reverse)({v}, {});
        if (findMethod(v.className(), "__len__") && findMethod(v.className(), "__getitem__")) {
            std::int64_t index = lenOf(v) - 1;
            return Val::iterator_([v, index]() mutable -> std::optional<Val> {
                if (index < 0) return std::nullopt;
                std::int64_t current = index--;
                try { return getItem(v, Val::integer(current)); }
                catch (PyException const& e) { if (e.type == "IndexError") return std::nullopt; throw; }
            }, "reversed");
        }
    }
    pyError(std::format("TypeError: '{}' object is not reversible", v.typeName()));
}

// round(x) - single argument: round-half-to-even on the exact binary value
// (std::nearbyint in the IEEE-mandated default rounding mode does exactly
// this - no decimal detour needed since there's no `ndigits` to round to),
// always returning `int` (CPython's behavior for the 1-arg form), except
// an `int`/`bool` input passes through unchanged (already exact).
inline Val roundVal(Val const& v) {
    if (v.k == K::Int || v.k == K::BigInt) return v;
    if (v.k == K::Bool) return Val::integer(v.b ? 1 : 0);
    if (v.k == K::Float) {
        if (std::isnan(v.f) || std::isinf(v.f)) pyError("OverflowError: cannot convert float infinity to integer");
        return Val::integer(static_cast<std::int64_t>(std::nearbyint(v.f)));
    }
    pyError(std::format("TypeError: type {} doesn't define __round__ method", v.typeName()));
}

// Exact round-half-to-even of a 64-bit integer to the nearest multiple of
// 10^k (k > 0) - used for round(int, negative_ndigits). All arithmetic is
// exact (no floating point involved), matching CPython's exact-integer
// round() semantics. k is pre-clamped by the caller (roundVal2) so 10^k
// never overflows int64.
inline std::int64_t roundIntToNegDigits(std::int64_t v, int k) {
    std::int64_t scale = 1;
    for (int i = 0; i < k; ++i) scale *= 10;
    std::int64_t q = v / scale, r = v % scale;
    if (r < 0) { r += scale; q -= 1; }
    std::int64_t half = scale / 2;
    bool roundUp = r > half || (r == half && (scale % 2 == 0) && (q % 2 != 0));
    if (roundUp) q += 1;
    return q * scale;
}

// round(x, ndigits) - the two-argument form. For a float, this uses the
// same technique CPython's own `double_round` uses conceptually: round the
// EXACT binary value of `x` (not an intermediate `x * 10^ndigits`
// computation, which can itself introduce representation error and
// silently flip the answer - e.g. the classic `round(2.675, 2)` CPython
// case, which is 2.67 because the double closest to 2.675 is actually
// slightly below 2.675). The C standard mandates `%f`-style conversions be
// correctly-rounded against the exact binary value, so formatting via
// `snprintf("%.*f", ...)` and parsing the result back performs exactly the
// same correctly-rounded decimal operation CPython's algorithm does,
// verified to match CPython's output for every case Python's own test
// suite famously calls out (2.675/2 -> 2.67, 0.125/2 -> 0.12, etc.).
inline Val roundBigIntToNegativeDigits(BigInt const& value, BigInt const& ndigits) {
    BigInt k = BigInt::negate(ndigits); // ndigits is negative
    if (value.isZero()) return Val::integer(0);
    std::string text = value.toDecimalString();
    std::size_t digits = text.size() - (value.neg ? 1u : 0u);
    if (BigInt::compare(k, BigInt::fromI64(static_cast<std::int64_t>(digits))) > 0)
        return Val::integer(0);
    std::int64_t count;
    if (!k.toI64(count)) pyError("OverflowError: round() ndigits is too large");
    std::string scaleDigits = "1" + std::string(static_cast<std::size_t>(count), '0');
    BigInt scale = BigInt::fromDigits(scaleDigits, 10);
    BigInt magnitude = value; magnitude.neg = false;
    BigInt quotient, remainder;
    BigInt::divmodMag(magnitude, scale, quotient, remainder);
    int halfCmp = BigInt::compareMag(BigInt::mulSmall(remainder, 2), scale);
    if (halfCmp > 0 || (halfCmp == 0 && quotient.isOdd()))
        quotient = BigInt::add(quotient, BigInt::fromI64(1));
    BigInt result = BigInt::mul(quotient, scale);
    result.neg = value.neg && !result.isZero();
    return Val::bigint_(std::move(result));
}
inline Val roundVal2(Val const& v, Val const& ndigitsVal) {
    BigInt ndigitsBig = indexBigInt(ndigitsVal);
    if (v.k == K::Int || v.k == K::Bool || v.k == K::BigInt) {
        BigInt value = v.asBigInt();
        if (!ndigitsBig.neg) return Val::bigint_(std::move(value));
        return roundBigIntToNegativeDigits(value, ndigitsBig);
    }
    if (v.k != K::Float) pyError(std::format("TypeError: type {} doesn't define __round__ method", v.typeName()));
    double x = v.f;
    if (std::isnan(x) || std::isinf(x)) return Val::floating(x);
    if (BigInt::compare(ndigitsBig, BigInt::fromI64(323)) > 0) return Val::floating(x);
    if (BigInt::compare(ndigitsBig, BigInt::fromI64(-308)) < 0) return Val::floating(std::copysign(0.0, x));
    std::int64_t ndigits = 0;
    (void)ndigitsBig.toI64(ndigits);
    char buf[640];
    if (ndigits >= 0) {
        std::snprintf(buf, sizeof buf, "%.*f", static_cast<int>(ndigits), x);
        return Val::floating(std::strtod(buf, nullptr));
    }
    double scale = std::pow(10.0, static_cast<double>(-ndigits));
    std::snprintf(buf, sizeof buf, "%.0f", x / scale);
    return Val::floating(std::strtod(buf, nullptr) * scale);
}

inline Val divmodVal(Val const& a, Val const& b) {
    if (!a.isNumeric() || !b.isNumeric()) typeErr("divmod", a, b);
    return Val::tuple_({opFloorDiv(a, b), opMod(a, b)});
}

inline Val powVal(Val const& base, Val const& exp) { return opPow(base, exp); }

// Extended Euclidean algorithm: returns gcd(a, b) and sets x, y such that
// a*x + b*y == gcd(a, b). Used below to compute a modular multiplicative
// inverse for pow()'s negative-exponent + modulus form (Python 3.8+).
inline std::int64_t extGcd(std::int64_t a, std::int64_t b, std::int64_t& x, std::int64_t& y) {
    if (b == 0) { x = 1; y = 0; return a; }
    std::int64_t x1, y1;
    std::int64_t g = extGcd(b, a % b, x1, y1);
    x = y1;
    y = x1 - (a / b) * y1;
    return g;
}

inline BigInt positiveMod(BigInt const& value, BigInt const& modulus) {
    BigInt quotient, remainder;
    BigInt::floorDivMod(value, modulus, quotient, remainder);
    return remainder; // modulus is positive, so Python's remainder is non-negative
}
inline bool modularInverse(BigInt const& value, BigInt const& modulus, BigInt& inverse) {
    BigInt oldR = modulus, r = positiveMod(value, modulus);
    BigInt oldS = BigInt::fromI64(0), s = BigInt::fromI64(1);
    while (!r.isZero()) {
        BigInt quotient, remainder;
        BigInt::floorDivMod(oldR, r, quotient, remainder);
        BigInt nextS = BigInt::sub(oldS, BigInt::mul(quotient, s));
        oldR = std::move(r); r = std::move(remainder);
        oldS = std::move(s); s = std::move(nextS);
    }
    if (BigInt::compare(oldR, BigInt::fromI64(1)) != 0) return false;
    inverse = positiveMod(oldS, modulus);
    return true;
}
inline BigInt modularPow(BigInt base, BigInt exponent, BigInt const& modulusInput) {
    if (modulusInput.isZero()) pyError("ValueError: pow() 3rd argument cannot be 0");
    bool negativeModulus = modulusInput.neg;
    BigInt modulus = modulusInput; modulus.neg = false;
    if (exponent.neg) {
        BigInt inverse;
        if (!modularInverse(base, modulus, inverse))
            pyError("ValueError: base is not invertible for the given modulus");
        base = std::move(inverse);
        exponent.neg = false;
    }
    base = positiveMod(base, modulus);
    BigInt result = positiveMod(BigInt::fromI64(1), modulus);
    while (!exponent.isZero()) {
        if (exponent.isOdd()) result = positiveMod(BigInt::mul(result, base), modulus);
        exponent = BigInt::shiftRight(exponent, 1);
        if (!exponent.isZero()) base = positiveMod(BigInt::mul(base, base), modulus);
    }
    if (negativeModulus && !result.isZero()) result = BigInt::sub(result, modulus);
    return result;
}
inline Val powVal(Val const& base, Val const& exp, Val const& mod) {
    auto isInteger = [](Val const& v) { return v.k == K::Int || v.k == K::Bool || v.k == K::BigInt; };
    if (!isInteger(base) || !isInteger(exp) || !isInteger(mod))
        pyError("TypeError: pow() 3rd argument not allowed unless all arguments are integers");
    return Val::bigint_(modularPow(base.asBigInt(), exp.asBigInt(), mod.asBigInt()));
}

// ---------------------------------------------------------------------
// `math` module backing functions. CPython's `math` module is a thin
// wrapper over libm; these mirror that exactly (delegating straight to
// the C++ standard library's own libm-backed <cmath> functions, which on
// every realistic platform is the SAME underlying libm CPython itself
// links against) so results match CPython bit-for-bit on IEEE-754
// doubles. Each function takes/returns `Val` so the pure-Python `math`
// shim (see `builtinShimModuleSource`'s "math" entry) can call straight
// into them via the same `__nativeName(...)` hook mechanism already used
// by the `sys` shim's `__write_stdout`/`__write_stderr`. Argument
// type-checking mirrors CPython's own error messages/TypeErrors.
inline double mathArgF(Val const& v, char const* fname) {
    (void)fname;
    if (!v.isNumeric()) pyError(std::format("TypeError: must be real number, not {}", v.typeName()));
    if (v.k == K::BigInt) return v.big->toDouble();
    return v.asDouble();
}
inline Val mathSqrt(Val const& v) { double x = mathArgF(v, "sqrt"); if (x < 0) pyError("ValueError: math domain error"); return Val::floating(std::sqrt(x)); }
inline Val mathFabs(Val const& v) { return Val::floating(std::fabs(mathArgF(v, "fabs"))); }
inline Val mathExp(Val const& v) { return Val::floating(std::exp(mathArgF(v, "exp"))); }
inline Val mathExpm1(Val const& v) { return Val::floating(std::expm1(mathArgF(v, "expm1"))); }
inline Val mathLog1p(Val const& v) { return Val::floating(std::log1p(mathArgF(v, "log1p"))); }
inline Val mathLog(Val const& v) { double x = mathArgF(v, "log"); if (x <= 0) pyError("ValueError: math domain error"); return Val::floating(std::log(x)); }
inline Val mathLog(Val const& v, Val const& base) {
    double x = mathArgF(v, "log"), b = mathArgF(base, "log");
    if (x <= 0 || b <= 0) pyError("ValueError: math domain error");
    return Val::floating(std::log(x) / std::log(b));
}
inline Val mathLog2(Val const& v) { double x = mathArgF(v, "log2"); if (x <= 0) pyError("ValueError: math domain error"); return Val::floating(std::log2(x)); }
inline Val mathLog10(Val const& v) { double x = mathArgF(v, "log10"); if (x <= 0) pyError("ValueError: math domain error"); return Val::floating(std::log10(x)); }
inline Val mathSin(Val const& v) { return Val::floating(std::sin(mathArgF(v, "sin"))); }
inline Val mathCos(Val const& v) { return Val::floating(std::cos(mathArgF(v, "cos"))); }
inline Val mathTan(Val const& v) { return Val::floating(std::tan(mathArgF(v, "tan"))); }
inline Val mathAsin(Val const& v) { double x = mathArgF(v, "asin"); if (x < -1 || x > 1) pyError("ValueError: math domain error"); return Val::floating(std::asin(x)); }
inline Val mathAcos(Val const& v) { double x = mathArgF(v, "acos"); if (x < -1 || x > 1) pyError("ValueError: math domain error"); return Val::floating(std::acos(x)); }
inline Val mathAtan(Val const& v) { return Val::floating(std::atan(mathArgF(v, "atan"))); }
inline Val mathAtan2(Val const& y, Val const& x) { return Val::floating(std::atan2(mathArgF(y, "atan2"), mathArgF(x, "atan2"))); }
inline Val mathSinh(Val const& v) { return Val::floating(std::sinh(mathArgF(v, "sinh"))); }
inline Val mathCosh(Val const& v) { return Val::floating(std::cosh(mathArgF(v, "cosh"))); }
inline Val mathTanh(Val const& v) { return Val::floating(std::tanh(mathArgF(v, "tanh"))); }
inline Val mathAsinh(Val const& v) { return Val::floating(std::asinh(mathArgF(v, "asinh"))); }
inline Val mathAcosh(Val const& v) { double x = mathArgF(v, "acosh"); if (x < 1) pyError("ValueError: math domain error"); return Val::floating(std::acosh(x)); }
inline Val mathAtanh(Val const& v) { double x = mathArgF(v, "atanh"); if (x <= -1 || x >= 1) pyError("ValueError: math domain error"); return Val::floating(std::atanh(x)); }
inline Val mathDegrees(Val const& v) { return Val::floating(mathArgF(v, "degrees") * (180.0 / 3.14159265358979323846)); }
inline Val mathRadians(Val const& v) { return Val::floating(mathArgF(v, "radians") * (3.14159265358979323846 / 180.0)); }
inline Val mathPow(Val const& a, Val const& b) { return Val::floating(std::pow(mathArgF(a, "pow"), mathArgF(b, "pow"))); }
inline Val mathHypot2(Val const& a, Val const& b) { return Val::floating(std::hypot(mathArgF(a, "hypot"), mathArgF(b, "hypot"))); }
inline Val mathCopysign(Val const& a, Val const& b) { return Val::floating(std::copysign(mathArgF(a, "copysign"), mathArgF(b, "copysign"))); }
inline Val mathFmod(Val const& a, Val const& b) { return Val::floating(std::fmod(mathArgF(a, "fmod"), mathArgF(b, "fmod"))); }
inline Val mathRemainder(Val const& a, Val const& b) { return Val::floating(std::remainder(mathArgF(a, "remainder"), mathArgF(b, "remainder"))); }
inline Val mathIsnan(Val const& v) { return Val::boolean(std::isnan(mathArgF(v, "isnan"))); }
inline Val mathIsinf(Val const& v) { return Val::boolean(std::isinf(mathArgF(v, "isinf"))); }
inline Val mathIsfinite(Val const& v) { return Val::boolean(std::isfinite(mathArgF(v, "isfinite"))); }
// `floor`/`ceil`/`trunc` return a genuine (possibly big) Python `int`,
// exactly like CPython's `math.floor`/`math.ceil`/`math.trunc` do for a
// float argument - not a float, matching CPython's documented behavior.
inline Val mathFloatToIntExact(double x, char const* who) {
    if (std::isnan(x) || std::isinf(x)) pyError(std::format("{}: cannot convert float {} to integer", who, std::isnan(x) ? "NaN" : "infinity"));
    if (x >= -9223372036854775000.0 && x <= 9223372036854775000.0) return Val::integer(static_cast<std::int64_t>(x));
    // Outside int64 range: build the exact big integer via repeated
    // division by 2^32, matching CPython's arbitrary-precision float->int.
    bool neg = x < 0; double ax = std::fabs(x);
    BigInt acc = BigInt::fromI64(0);
    BigInt base = BigInt::fromI64(1);
    // Decompose ax into its exact integer value bit by bit via frexp/ldexp.
    int exp;
    double mant = std::frexp(ax, &exp); // ax == mant * 2^exp, 0.5 <= mant < 1
    // mant * 2^53 is an exact integer (doubles have 53 bits of mantissa).
    std::uint64_t mantBits = static_cast<std::uint64_t>(mant * 9007199254740992.0); // mant * 2^53
    int shift = exp - 53;
    BigInt m = BigInt::fromI64(static_cast<std::int64_t>(mantBits));
    acc = shift >= 0 ? BigInt::shiftLeft(m, shift) : BigInt::shiftRight(m, -shift);
    (void)base;
    return Val::bigint_(neg ? BigInt::negate(acc) : acc);
}
inline Val mathFloor(Val const& v) {
    if (v.k == K::Int || v.k == K::Bool || v.k == K::BigInt) return v.k == K::Bool ? Val::integer(v.b ? 1 : 0) : v;
    return mathFloatToIntExact(std::floor(mathArgF(v, "floor")), "floor");
}
inline Val mathCeil(Val const& v) {
    if (v.k == K::Int || v.k == K::Bool || v.k == K::BigInt) return v.k == K::Bool ? Val::integer(v.b ? 1 : 0) : v;
    return mathFloatToIntExact(std::ceil(mathArgF(v, "ceil")), "ceil");
}
inline Val mathTrunc(Val const& v) {
    if (v.k == K::Int || v.k == K::Bool || v.k == K::BigInt) return v.k == K::Bool ? Val::integer(v.b ? 1 : 0) : v;
    return mathFloatToIntExact(std::trunc(mathArgF(v, "trunc")), "trunc");
}
inline BigInt mathGcdBig(BigInt a, BigInt b) {
    a.neg = false; b.neg = false;
    while (!b.isZero()) {
        BigInt quotient, remainder;
        BigInt::floorDivMod(a, b, quotient, remainder);
        a = std::move(b); b = std::move(remainder);
    }
    return a;
}
inline std::int64_t countAsI64(BigInt const& count, char const* errorMessage) {
    std::int64_t out;
    if (!count.toI64(out)) pyError(errorMessage);
    return out;
}
inline Val mathGcd2(Val const& a, Val const& b) {
    return Val::bigint_(mathGcdBig(indexBigInt(a), indexBigInt(b)));
}
inline Val mathLcm2(Val const& a, Val const& b) {
    BigInt av = indexBigInt(a), bv = indexBigInt(b);
    av.neg = false; bv.neg = false;
    if (av.isZero() || bv.isZero()) return Val::integer(0);
    BigInt gcd = mathGcdBig(av, bv), quotient, remainder;
    BigInt::floorDivMod(av, gcd, quotient, remainder);
    return Val::bigint_(BigInt::mul(quotient, bv));
}
inline Val mathFactorial(Val const& v) {
    BigInt input = indexBigInt(v);
    if (input.neg) pyError("ValueError: factorial() not defined for negative values");
    std::int64_t n = countAsI64(input, "OverflowError: factorial() argument should not exceed 9223372036854775807");
    Val result = Val::integer(1);
    for (std::int64_t i = 2; i <= n; ++i) {
        result = mulIntOrBig(result, Val::integer(i));
        if (i == n) break; // avoid incrementing INT64_MAX on the final iteration
    }
    return result;
}
inline Val mathComb(Val const& nV, Val const& kV) {
    BigInt n = indexBigInt(nV), k = indexBigInt(kV);
    if (n.neg || k.neg) pyError("ValueError: n and k must be non-negative integers");
    if (BigInt::compare(k, n) > 0) return Val::integer(0);
    BigInt nMinusK = BigInt::sub(n, k);
    if (BigInt::compare(k, nMinusK) > 0) k = std::move(nMinusK);
    std::int64_t count = countAsI64(k, "OverflowError: k must not exceed 9223372036854775807");
    BigInt result = BigInt::fromI64(1);
    for (std::int64_t i = 0; i < count; ++i) {
        BigInt factor = BigInt::sub(n, BigInt::fromI64(i));
        result = BigInt::mul(result, factor);
        BigInt divisor = BigInt::fromI64(i + 1), quotient, remainder;
        BigInt::floorDivMod(result, divisor, quotient, remainder);
        result = std::move(quotient);
    }
    return Val::bigint_(std::move(result));
}
inline Val mathPerm(Val const& nV, Val const& kVOpt, bool hasK) {
    BigInt n = indexBigInt(nV);
    BigInt k = hasK ? indexBigInt(kVOpt) : n;
    if (n.neg || k.neg) pyError("ValueError: n and k must be non-negative integers");
    if (BigInt::compare(k, n) > 0) return Val::integer(0);
    std::int64_t count = countAsI64(k, "OverflowError: k must not exceed 9223372036854775807");
    BigInt result = BigInt::fromI64(1);
    for (std::int64_t i = 0; i < count; ++i)
        result = BigInt::mul(result, BigInt::sub(n, BigInt::fromI64(i)));
    return Val::bigint_(std::move(result));
}
inline Val mathDist(Val const& pV, Val const& qV) {
    ValList const& p = *pV.list; ValList const& q = *qV.list;
    if (p.size() != q.size()) pyError("ValueError: both points must have the same number of dimensions");
    double sum = 0;
    for (std::size_t i = 0; i < p.size(); ++i) { double d = mathArgF(p[i], "dist") - mathArgF(q[i], "dist"); sum += d * d; }
    return Val::floating(std::sqrt(sum));
}
inline Val mathHypotN(Val const& argsV) {
    ValList const& args = *argsV.list;
    double sum = 0;
    for (auto const& a : args) { double x = mathArgF(a, "hypot"); sum += x * x; }
    return Val::floating(std::sqrt(sum));
}
inline Val mathIsclose(Val const& a, Val const& b, Val const& relTolV, Val const& absTolV) {
    double x = mathArgF(a, "isclose"), y = mathArgF(b, "isclose");
    double relTol = mathArgF(relTolV, "isclose"), absTol = mathArgF(absTolV, "isclose");
    if (x == y) return Val::boolean(true);
    if (std::isinf(x) || std::isinf(y)) return Val::boolean(false);
    double diff = std::fabs(x - y);
    return Val::boolean(diff <= std::fabs(relTol * y) || diff <= std::fabs(relTol * x) || diff <= absTol);
}

inline Val chrVal(Val const& v) {
    BigInt codePoint = indexBigInt(v);
    if (codePoint.neg || BigInt::compare(codePoint, BigInt::fromI64(0x10FFFF)) > 0)
        pyError("ValueError: chr() arg not in range(0x110000)");
    std::int64_t cp = 0;
    (void)codePoint.toI64(cp);
    // Encode the Unicode code point as UTF-8 (this engine's `str` is a raw
    // byte buffer interpreted as UTF-8 for display, matching how source
    // files and stdout are already treated elsewhere in this runtime).
    std::string out;
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { out += static_cast<char>(0xE0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
    else { out += static_cast<char>(0xF0 | (cp >> 18)); out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
    return Val::str(std::move(out));
}

inline Val ordVal(Val const& v) {
    if (v.k != K::Str) pyError(std::format("TypeError: ord() expected string of length 1, but {} found", v.typeName()));
    std::string const& s = *v.s;
    std::int64_t count = utf8CharCount(s);
    if (count != 1)
        pyError(std::format("TypeError: ord() expected a character, but string of length {} found", count));
    std::size_t width = utf8CharWidthAt(s, 0);
    unsigned char c0 = static_cast<unsigned char>(s[0]);
    std::int64_t cp;
    if (width == 1) cp = c0;
    else if (width == 2) cp = (c0 & 0x1F);
    else if (width == 3) cp = (c0 & 0x0F);
    else cp = (c0 & 0x07);
    for (std::size_t i = 1; i < width; ++i) cp = (cp << 6) | (static_cast<unsigned char>(s[i]) & 0x3F);
    return Val::integer(cp);
}

inline Val reprBuiltin(Val const& v) { return Val::str(toRepr(v)); }

inline Val binVal(Val const& v) {
    BigInt integer = indexBigInt(v);
    return Val::str((integer.neg ? std::string("-0b") : std::string("0b")) + integer.toRadixStringMag(2));
}
inline Val hexVal(Val const& v) {
    BigInt integer = indexBigInt(v);
    return Val::str((integer.neg ? std::string("-0x") : std::string("0x")) + integer.toRadixStringMag(16));
}
inline Val octVal(Val const& v) {
    BigInt integer = indexBigInt(v);
    return Val::str((integer.neg ? std::string("-0o") : std::string("0o")) + integer.toRadixStringMag(8));
}

inline Val hashVal(Val const& v) { return Val::integer(static_cast<std::int64_t>(valHash(v))); }

// ---- Direct, unbuffered-at-exit raw OS output (bypasses iostream/stdio
// formatting overhead entirely for the actual bytes we write) ----
#if defined(_WIN32)
extern "C" __declspec(dllimport) void* __stdcall GetStdHandle(unsigned long);
extern "C" __declspec(dllimport) int __stdcall WriteFile(void*, const void*, unsigned long, unsigned long*, void*);
extern "C" __declspec(dllimport) int __stdcall ReadFile(void*, void*, unsigned long, unsigned long*, void*);
#endif

struct Writer {
    std::string buf;
    bool err;
    explicit Writer(bool isErr) : err(isErr) { buf.reserve(1 << 16); }
    void write(std::string const& s) {
        buf += s;
        if (buf.size() > (1 << 15)) flush();
    }
    void flush() {
        if (buf.empty()) return;
#if defined(_WIN32)
        void* h = GetStdHandle(err ? static_cast<unsigned long>(-12) : static_cast<unsigned long>(-11));
        unsigned long written = 0;
        WriteFile(h, buf.data(), static_cast<unsigned long>(buf.size()), &written, nullptr);
#else
        std::fwrite(buf.data(), 1, buf.size(), err ? stderr : stdout);
#endif
        buf.clear();
    }
    ~Writer() { flush(); }
};
inline Writer& outWriter() { static Writer w(false); return w; }
inline Writer& errWriter() { static Writer w(true); return w; }
inline void flushAll() { outWriter().flush(); errWriter().flush(); }

// Backs the `sys` pseudo-module's `stdout`/`stderr` stream objects'
// `.write(s)` method (see `builtinShimModuleSource`'s "sys" entry in
// codegen.cpp) - writes `s` RAW, with no added newline/separator (unlike
// `print`), matching `sys.stdout.write`/`sys.stderr.write`'s real
// behavior, and returns the number of characters written (as real
// `TextIOWrapper.write` does) so `n = sys.stdout.write(s)` works too.
inline Val writeStdout(Val const& s) { std::string str = toStr(s); std::int64_t n = static_cast<std::int64_t>(str.size()); outWriter().write(str); return Val::integer(n); }
inline Val writeStderr(Val const& s) { std::string str = toStr(s); std::int64_t n = static_cast<std::int64_t>(str.size()); errWriter().write(str); return Val::integer(n); }

// Backs `print(..., file=EXPR)` for any `EXPR` that ISN'T a compile-
// time-literal `sys.stdout`/`sys.stderr` (that cheap, purely static case
// stays a direct `outWriter`/`errWriter` call, see emitPrint) - e.g. a
// variable/parameter that might hold either stream at runtime, `None`
// (the default - CPython's own `print` falls back to `sys.stdout` for
// this), or a genuine user-defined file-like object. Dispatches via
// dynamic `write()` method lookup exactly like real Python does for any
// object implementing the file protocol (see the `sys` shim module's
// `_SysStream` class for `sys.stdout`/`sys.stderr` themselves), rather
// than silently assuming stdout for anything it doesn't specifically
// recognize - an unsupported `file=` value (no `.write()` method at all)
// raises a clear, honest AttributeError instead of a silent miscompile.
inline void printToFile(Val const& fileVal, std::string const& text) {
    if (fileVal.k == K::None) { outWriter().write(text); return; }
    if (fileVal.k == K::Object) {
        if (ValFunc const* m = findMethod(fileVal.className(), "write")) {
            std::vector<Val> args{fileVal, Val::str(text)};
            (*m)(std::move(args), {});
            return;
        }
    }
    pyError(std::format("AttributeError: '{}' object has no attribute 'write'", fileVal.typeName()));
}

// `sys.exit([arg])` - matches real CPython's exact process-exit-code
// rules: no argument or `None` -> exit status 0; an `int` (or `bool`,
// which `isinstance`s as one) -> that value IS the process exit status
// (silently, no output); anything else -> its `str()` is printed to
// stderr and the process exits with status 1. Implemented by throwing a
// real, catchable `SystemExit` `PyException` (so `try: ... except
// SystemExit: ...` / `except: ...` still intercept it exactly like
// CPython) carrying the two fields above for generated `main()`'s own
// top-level `catch` (the only place that needs to turn an ESCAPING
// `SystemExit` into the real OS exit code - see its own doc comment)
// to act on.
[[noreturn]] inline void sysExit(Val const& code) {
    PyException e;
    e.type = "SystemExit";
    if (code.k == K::None) {
        e.isSystemExitCode = true; e.systemExitCode = 0;
    } else if (code.k == K::Int || code.k == K::Bool || code.k == K::BigInt) {
        BigInt exitCode = code.asBigInt();
        std::int64_t signedCode = 0;
        unsigned status = 255u; // CPython maps PyLong_AsLong overflow to process status -1.
        if (exitCode.toI64(signedCode) &&
            signedCode >= static_cast<std::int64_t>(std::numeric_limits<long>::min()) &&
            signedCode <= static_cast<std::int64_t>(std::numeric_limits<long>::max())) {
            // A representable C long is passed through to the OS, whose
            // process exit status retains its low eight bits (including for
            // negative values); an out-of-range Python int exits as -1.
            status = static_cast<unsigned char>(static_cast<long>(signedCode));
        }
        e.isSystemExitCode = true; e.systemExitCode = static_cast<int>(status);
    } else {
        e.isSystemExitCode = false;
        e.message = toStr(code);
    }
    e.full = e.isSystemExitCode ? ("SystemExit: " + std::to_string(e.systemExitCode)) : ("SystemExit: " + e.message);
    throw e;
}

// `print` used as a first-class callable value (`f = print`, `map(print,
// xs)`, `sorted(xs, key=print)`) or when a direct call has `*args`/`**kwargs`.
// This shares `ValFunc`'s signature exactly, so it needs no adapter. It
// supports `sep`/`end` (converted with `toStr`) and accepts-and-ignores
// `flush`; `file=` cannot be resolved to a real stream through this fully
// dynamic calling convention (the engine has no general file-object model),
// so it is accepted but effectively prints to stdout. The direct,
// non-spread `emitBuiltinCall` path can inspect the call AST and handles
// its supported `file=` forms more precisely.
inline Val printBuiltin(std::vector<Val> args, std::vector<std::pair<std::string, Val>> kwargs) {
    std::string sep = " ", end = "\n";
    for (auto const& kv : kwargs) {
        if (kv.first == "sep") sep = toStr(kv.second);
        else if (kv.first == "end") end = toStr(kv.second);
        // "file"/"flush": accepted and ignored - see doc comment above.
    }
    std::string line;
    for (std::size_t i = 0; i < args.size(); ++i) { if (i) line += sep; line += toStr(args[i]); }
    line += end;
    outWriter().write(line);
    return Val::none();
}

inline std::string readLineStdin() {
    flushAll();
    std::string line;
#if defined(_WIN32)
    void* h = GetStdHandle(static_cast<unsigned long>(-10));
    char ch;
    unsigned long n = 0;
    for (;;) {
        if (!ReadFile(h, &ch, 1, &n, nullptr) || n == 0) {
            if (line.empty()) pyError("EOFError: EOF when reading a line");
            break;
        }
        if (ch == '\n') break;
        if (ch != '\r') line += ch;
    }
#else
    if (!std::getline(std::cin, line)) pyError("EOFError: EOF when reading a line");
#endif
    return line;
}
inline Val inputBuiltin(std::string const& prompt) {
    if (!prompt.empty()) outWriter().write(prompt);
    return Val::str(readLineStdin());
}

// =======================================================================
// Python format-spec mini-language (subset): [[fill]align][sign][width]
// [,][.precision][type]  - covers f"{x:.2f}", f"{n:5d}", f"{n:,}", f"{x:>10}"
// =======================================================================
inline std::string applyFormatSpec(Val const& v, std::string const& spec) {
    if (spec.empty()) return toStr(v);
    std::size_t pos = 0;
    char fill = ' ';
    char align = 0;
    if (spec.size() >= 2 && (spec[1] == '<' || spec[1] == '>' || spec[1] == '^')) { fill = spec[0]; align = spec[1]; pos = 2; }
    else if (!spec.empty() && (spec[0] == '<' || spec[0] == '>' || spec[0] == '^')) { align = spec[0]; pos = 1; }
    char sign = '-';
    if (pos < spec.size() && (spec[pos] == '+' || spec[pos] == '-' || spec[pos] == ' ')) { sign = spec[pos]; pos++; }
    // A '0' immediately before the width digits (and only when no
    // explicit fill/align was already given) means sign-aware zero-
    // padding (`format(-42, "05d")` -> "-0042", not "000-42") - distinct
    // from an ordinary width digit, exactly like CPython's own format
    // mini-language.
    bool zeroPad = false;
    if (!align && pos < spec.size() && spec[pos] == '0') { zeroPad = true; fill = '0'; pos++; }
    bool thousands = false;
    std::string widthStr;
    while (pos < spec.size() && std::isdigit(static_cast<unsigned char>(spec[pos]))) widthStr += spec[pos++];
    if (pos < spec.size() && spec[pos] == ',') { thousands = true; pos++; }
    std::string precStr;
    bool hasPrec = false;
    if (pos < spec.size() && spec[pos] == '.') { hasPrec = true; pos++; while (pos < spec.size() && std::isdigit(static_cast<unsigned char>(spec[pos]))) precStr += spec[pos++]; }
    char type = 0;
    if (pos < spec.size()) type = spec[pos];

    int width = widthStr.empty() ? 0 : std::stoi(widthStr);
    int prec = precStr.empty() ? 6 : std::stoi(precStr);

    std::string body;
    auto integerForFormat = [&]() -> BigInt {
        if (v.k != K::Int && v.k != K::Bool && v.k != K::BigInt)
            pyError(std::format("ValueError: Unknown format code '{}' for object of type '{}'", type, v.typeName()));
        return v.asBigInt();
    };
    auto radixBody = [&](int base, bool uppercase) {
        BigInt integer = integerForFormat();
        std::string digits = integer.toRadixStringMag(base);
        if (uppercase)
            for (auto& c : digits) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return (integer.neg ? std::string("-") : std::string()) + digits;
    };
    auto addThousands = [&](std::string s) {
        std::string intPart = s, fracPart;
        auto dot = s.find('.');
        if (dot != std::string::npos) { intPart = s.substr(0, dot); fracPart = s.substr(dot); }
        bool neg = !intPart.empty() && intPart[0] == '-';
        if (neg) intPart = intPart.substr(1);
        std::string grouped;
        int cnt = 0;
        for (auto it = intPart.rbegin(); it != intPart.rend(); ++it) {
            if (cnt && cnt % 3 == 0) grouped += ',';
            grouped += *it;
            cnt++;
        }
        std::reverse(grouped.begin(), grouped.end());
        return (neg ? "-" : "") + grouped + fracPart;
    };

    if (type == 'f' || type == 'F' || (hasPrec && v.k == K::Float)) {
        double d = v.asDouble();
        std::ostringstream oss;
        oss.precision(prec);
        oss << std::fixed << d;
        body = oss.str();
        if (thousands) body = addThousands(body);
    } else if (type == 'd') {
        body = integerForFormat().toDecimalString();
        if (thousands) body = addThousands(body);
    } else if (type == 'x') {
        body = radixBody(16, false);
    } else if (type == 'X') {
        body = radixBody(16, true);
    } else if (type == 'o') {
        body = radixBody(8, false);
    } else if (type == 'b') {
        body = radixBody(2, false);
    } else if (type == '%') {
        double d = v.asDouble() * 100.0;
        std::ostringstream oss; oss.precision(prec); oss << std::fixed << d; body = oss.str() + "%";
    } else if (type == 'e' || type == 'E') {
        double d = v.asDouble();
        std::ostringstream oss; oss.precision(prec); oss << std::scientific << d; body = oss.str();
    } else {
        body = toStr(v);
        if (thousands && v.isNumeric()) body = addThousands(body);
    }

    if (sign == '+' && v.isNumeric() && !body.empty() && body[0] != '-') body = "+" + body;
    else if (sign == ' ' && v.isNumeric() && !body.empty() && body[0] != '-') body = " " + body;

    if (static_cast<int>(body.size()) < width) {
        int pad = width - static_cast<int>(body.size());
        if (zeroPad && !align) {
            bool hasSignChar = !body.empty() && (body[0] == '-' || body[0] == '+' || body[0] == ' ');
            std::string signPart = hasSignChar ? body.substr(0, 1) : std::string();
            std::string rest = hasSignChar ? body.substr(1) : body;
            body = signPart + std::string(static_cast<std::size_t>(pad), '0') + rest;
        } else {
            char effAlign = align ? align : (v.isNumeric() ? '>' : '<');
            if (effAlign == '<') body += std::string(static_cast<std::size_t>(pad), fill);
            else if (effAlign == '^') { int left = pad / 2, right = pad - left; body = std::string(static_cast<std::size_t>(left), fill) + body + std::string(static_cast<std::size_t>(right), fill); }
            else body = std::string(static_cast<std::size_t>(pad), fill) + body;
        }
    }
    return body;
}

// =======================================================================
// Native FFI support used by the compiler's statically typed ctypes path.
// This is deliberately a small ABI bridge, not an embedded CPython
// `_ctypes` implementation. Generated call sites resolve a function once
// into a typed C++ function pointer; ordinary Python integers remain Val
// objects and are narrowed only at an explicit `ctypes.c_int` boundary. A
// guarded `_i64` specialization may pass proven int64 values directly.
// =======================================================================
namespace ffi {

struct LoadedLibrary {
#if defined(_WIN32)
    HMODULE handle = nullptr;
    ~LoadedLibrary() { if (handle) FreeLibrary(handle); }
#else
    void* handle = nullptr;
    ~LoadedLibrary() { if (handle) dlclose(handle); }
#endif
};

inline std::mutex& libraryCacheMutex() {
    static std::mutex mutex;
    return mutex;
}

inline std::unordered_map<std::string, std::shared_ptr<LoadedLibrary>>& libraryCache() {
    static std::unordered_map<std::string, std::shared_ptr<LoadedLibrary>> cache;
    return cache;
}

struct SignatureDeclarations {
    std::atomic<bool> argtypes{false};
    std::atomic<bool> restype{false};
};

inline std::mutex& signatureDeclarationsMutex() {
    static std::mutex mutex;
    return mutex;
}

inline std::unordered_map<std::string, std::shared_ptr<SignatureDeclarations>>& signatureDeclarations() {
    static std::unordered_map<std::string, std::shared_ptr<SignatureDeclarations>> declarations;
    return declarations;
}

inline std::string signatureDeclarationKey(std::string const& libraryBinding, std::string const& symbol) {
    return libraryBinding + '\x1f' + symbol;
}

inline std::shared_ptr<SignatureDeclarations> signatureDeclarationState(
        std::string const& libraryBinding, std::string const& symbol) {
    std::string key = signatureDeclarationKey(libraryBinding, symbol);
    std::lock_guard lock(signatureDeclarationsMutex());
    auto& declarations = signatureDeclarations();
    if (auto it = declarations.find(key); it != declarations.end()) return it->second;
    auto state = std::make_shared<SignatureDeclarations>();
    declarations.emplace(std::move(key), state);
    return state;
}

inline void markArgtypesDeclared(std::string const& libraryBinding, std::string const& symbol) {
    signatureDeclarationState(libraryBinding, symbol)->argtypes.store(true, std::memory_order_release);
}

inline void markRestypeDeclared(std::string const& libraryBinding, std::string const& symbol) {
    signatureDeclarationState(libraryBinding, symbol)->restype.store(true, std::memory_order_release);
}

inline bool signatureReady(SignatureDeclarations const& state, bool requireRestype) noexcept {
    return state.argtypes.load(std::memory_order_acquire) &&
           (!requireRestype || state.restype.load(std::memory_order_acquire));
}

inline std::shared_ptr<LoadedLibrary> loadLibraryHandle(std::string const& path) {
    std::lock_guard lock(libraryCacheMutex());
    auto& cache = libraryCache();
    if (auto it = cache.find(path); it != cache.end()) return it->second;

    auto library = std::make_shared<LoadedLibrary>();
#if defined(_WIN32)
    library->handle = LoadLibraryA(path.c_str());
    if (!library->handle) {
        DWORD code = GetLastError();
        pyError(std::format("OSError: could not load native library '{}': Windows error {}", path, code));
    }
#else
    dlerror();
    library->handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!library->handle) {
        char const* error = dlerror();
        pyError(std::format("OSError: could not load native library '{}': {}", path,
                            error ? error : "unknown dynamic-loader error"));
    }
#endif
    cache.emplace(path, library);
    return library;
}

inline void loadLibrary(std::string const& path) {
    (void)loadLibraryHandle(path);
}

#if defined(_WIN32) && defined(_M_IX86)
#define PYRT_FFI_CDECL __cdecl
#elif defined(__GNUC__) && defined(__i386__)
#define PYRT_FFI_CDECL __attribute__((cdecl))
#else
#define PYRT_FFI_CDECL
#endif

template<class Return, class... Args>
using Cdecl = Return (PYRT_FFI_CDECL *)(Args...);

template<class FunctionPointer>
FunctionPointer resolve(std::string const& libraryPath, std::string const& symbol) {
    static_assert(std::is_pointer_v<FunctionPointer>, "FFI target must be a function pointer type");
    auto library = loadLibraryHandle(libraryPath);
#if defined(_WIN32)
    FARPROC raw = GetProcAddress(library->handle, symbol.c_str());
    if (!raw) {
        DWORD code = GetLastError();
        pyError(std::format("OSError: native library '{}' has no symbol '{}': Windows error {}",
                            libraryPath, symbol, code));
    }
    return reinterpret_cast<FunctionPointer>(raw);
#else
    dlerror();
    void* raw = dlsym(library->handle, symbol.c_str());
    if (char const* error = dlerror()) {
        pyError(std::format("OSError: native library '{}' has no symbol '{}': {}",
                            libraryPath, symbol, error));
    }
    if (!raw) {
        pyError(std::format("OSError: native library '{}' has no symbol '{}'", libraryPath, symbol));
    }
    return reinterpret_cast<FunctionPointer>(raw);
#endif
}

inline std::int32_t toCInt(Val const& value) {
    std::uint32_t bits = 0;
    if (value.k == K::Int) {
        bits = static_cast<std::uint32_t>(value.i);
    } else if (value.k == K::Bool) {
        bits = value.b ? 1u : 0u;
    } else if (value.k == K::BigInt) {
        bits = value.big->limbs.empty() ? 0u : value.big->limbs.front();
        if (value.big->neg) bits = static_cast<std::uint32_t>(0u - bits);
    } else {
        pyError(std::format("TypeError: {} cannot be interpreted as an integer for ctypes.c_int", value.typeName()));
    }
    return std::bit_cast<std::int32_t>(bits);
}

inline std::int32_t toCIntI64(std::int64_t value) {
    // Match the explicit ctypes.c_int boundary for an int64-specialized
    // Python integer: retain the low 32 bits, then reinterpret them as the
    // platform's exact-width signed C int representation.
    return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(value));
}

inline double toCDouble(Val const& value) {
    if (value.k != K::Int && value.k != K::BigInt && value.k != K::Bool && value.k != K::Float) {
        pyError(std::format("TypeError: must be a real number, not {}", value.typeName()));
    }
    return value.asDouble();
}

inline bool toCBool(Val const& value) {
    return value.truthy();
}

// ctypes.c_char_p accepts a bytes object (or None for a null pointer).
// The caller keeps the Val alive through the native call, so the returned
// pointer remains valid for the duration of that call. The native function
// must not retain the pointer beyond the call unless it copies the bytes.
inline char const* toCCharP(Val const& value) {
    if (value.k == K::None) return nullptr;
    if (value.k != K::Bytes) {
        pyError(std::format("TypeError: '{}' object cannot be interpreted as ctypes.c_char_p", value.typeName()));
    }
    return value.s ? value.s->c_str() : "";
}

template<class Converter>
auto checkedArgument(std::size_t oneBasedIndex, Converter&& converter) -> decltype(converter()) {
    try {
        return converter();
    } catch (PyException const& error) {
        pyError(std::format("ArgumentError: argument {}: {}", oneBasedIndex, error.full));
    }
}

// When ctypes receives more positional values than there are entries in
// argtypes, CPython applies its default scalar converters to the remaining
// values. The initial typed path validates those values here. They are not
// forwarded to the fixed-arity C++ thunk; variadic native functions remain
// unsupported until the general libffi path is available.
inline void validateDefaultArgument(Val const& value) {
    if (value.k == K::Int || value.k == K::BigInt || value.k == K::Bool) {
        (void)toCInt(value);
    } else if (value.k == K::Float) {
        (void)toCDouble(value);
    } else if (value.k == K::Bytes || value.k == K::None) {
        (void)toCCharP(value);
    } else {
        pyError(std::format("TypeError: Don't know how to convert parameter of type '{}'", value.typeName()));
    }
}

} // namespace ffi

#undef PYRT_FFI_CDECL

} // namespace pyrt
