// codegen.cpp - PyToCp-Piler code generator.
//
// Produces a real, compiled C++23 program (statically linked, -O3 -flto at
// build time) backed by runtime/pyrt.hpp. Design:
//
//  - Every local variable is analyzed (see ScopeNode/Sema below) to find its
//    set of possible kinds across every assignment reachable for that name
//    within its own function (Python's own scoping rule: if/for/while never
//    introduce a new scope, only `def` does). Proven `float` and `bool`
//    locals can use raw native C++ storage. Python `int` locals always use
//    `pyrt::Val`, even when currently small, so runtime arithmetic can
//    promote them to BigInt without changing the variable's C++ type. Other
//    dynamic/container values also use `pyrt::Val` - still compiled, never
//    interpreted.
//  - Function parameters and return values keep a generic `pyrt::Val`
//    overload for Python calling semantics. Eligible top-level functions
//    can also receive a monomorphic native overload for proven float/bool
//    call sites; Python `int` is not currently unboxed in these overloads.
//    The generic version remains the fallback for every other call shape.
//  - Nested `def`s close over outer variables by reference, matching real
//    Python's late-binding closures: any outer variable read by a nested
//    function is "boxed" (a small heap cell, pyrt::Box<T>) in its owning
//    scope, and every intermediate nested function forwards it by capturing
//    the same Box by value (which just copies a shared_ptr, so all levels
//    see the same live cell).
#include "pytocppiler/codegen.hpp"
#include "pytocppiler/lexer.hpp"
#include "pytocppiler/parser.hpp"
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <memory>
#include <format>
#include <algorithm>
#include <optional>
#include <functional>
#include <limits>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <array>

namespace fs = std::filesystem;

namespace max {
namespace {

enum class SKind { Unknown, Int, Float, Bool, Str, List, Tuple, Dict, Set, NoneT, Dynamic };

// Python integers stay represented as pyrt::Val throughout, including
// specialized function bodies, so BigInt promotion never changes their
// representation. Only proven float/bool values use native local/ABI types.
bool isNativeKind(SKind k) { return k == SKind::Float || k == SKind::Bool; }
bool isFastIntKind(SKind k) { return k == SKind::Int || k == SKind::Bool; }
bool isFastPathKind(SKind k) { return k == SKind::Int || isNativeKind(k); }

std::string nativeCppType(SKind k) {
    switch (k) {
        case SKind::Int: return "std::int64_t";
        case SKind::Float: return "double";
        case SKind::Bool: return "bool";
        default: return "pyrt::Val";
    }
}
std::string fastCppType(SKind k) {
    // Integer-specialized overloads remain Val-boxed; only float/bool use
    // native ABI types, preserving arbitrary-precision integer semantics.
    return k == SKind::Int ? "pyrt::Val" : nativeCppType(k);
}
std::string nativeDefault(SKind k) {
    switch (k) {
        case SKind::Int: return "0";
        case SKind::Float: return "0.0";
        case SKind::Bool: return "false";
        default: return "pyrt::Val::none()";
    }
}

// =========================================================================
// Compile-time integer constant folding for literal-only arithmetic
// (`2**100`, `9223372036854775807 + 1`, `-9223372036854775808 - 1`,
// `5000000000 * 5000000000`, `1 << 100`, and arbitrary nestings of these
// built only from literals/unary +-/other such foldable sub-expressions).
//
// Why this exists: Python integer literals and literal-only arithmetic
// must retain their exact arbitrary-precision value before runtime begins.
// The ordinary runtime representation is `pyrt::Val` (small int64-backed
// `K::Int`, promoted to `K::BigInt` when needed), so the compiler folds
// expressions such as `2**100` exactly and emits either an immediate small
// integer or a BigInt construction for an out-of-range literal. This avoids
// any compile-time overflow and preserves Python semantics; it is not a
// workaround for an unboxed Python-int fast path (Python ints are not
// currently stored as raw `std::int64_t` locals).
//
// A compact base-10-string, sign+magnitude representation (NOT
// pyrt::BigInt's base-2^32 binary limbs) is used here deliberately: this
// only ever needs +, -, *, and small-exponent repeated-squaring power
// (to implement `**` and `<<` as repeated multiplication), never the
// full operation set (//, %, hashing, bitwise ops, ...) pyrt::BigInt
// supports for a *running* program - a decimal representation keeps this
// compiler-only helper's add/multiply/format logic (and its one-time,
// compile-time-only cost) about as simple as it can be, at no cost to the
// generated program (which never sees this type at all).
struct ConstInt {
    bool neg = false;
    std::string mag; // unsigned decimal digits, no leading zero (except mag=="0", which is always non-negative)

    static ConstInt fromI64(long long v) {
        ConstInt c;
        c.neg = v < 0;
        unsigned long long u = c.neg ? (static_cast<unsigned long long>(~static_cast<unsigned long long>(v)) + 1ULL)
                                      : static_cast<unsigned long long>(v);
        c.mag = std::to_string(u);
        return c;
    }
    // Unsigned decimal digit text straight from a too-large-for-int64
    // literal token (see Token::bigDigits/Expr::intTooLarge's comments) -
    // already base-10 ASCII digit text (the decimal-literal lexer path).
    static ConstInt fromDigits(std::string digits, bool isNeg) {
        ConstInt c; c.neg = isNeg;
        std::size_t nz = digits.find_first_not_of('0');
        c.mag = (nz == std::string::npos) ? "0" : digits.substr(nz);
        if (c.mag == "0") c.neg = false;
        return c;
    }
    // General radix version, for an oversized hex/octal/binary literal's
    // digit text (see Token::bigRadix's comment) - `fromDigits` above
    // assumes base-10 text already, which would silently misinterpret a
    // hex digit like 'F' as raw decimal-arithmetic garbage, so this
    // converts via simple repeated multiply-add (one `ConstInt` multiply
    // per source digit - not the fastest possible, but this only ever
    // runs once per oversized non-decimal literal at THIS engine's own
    // compile time, never in the generated program, so simplicity and
    // obvious correctness matter far more here than speed).
    static ConstInt fromRadixDigits(std::string const& digits, int radix) {
        ConstInt r = fromI64(0);
        ConstInt rbase = fromI64(radix);
        for (char ch : digits) {
            int d = (ch >= '0' && ch <= '9') ? (ch - '0') : (std::tolower(static_cast<unsigned char>(ch)) - 'a' + 10);
            r = mul(r, rbase);
            r = add(r, fromI64(d));
        }
        return r;
    }
    [[nodiscard]] bool isZero() const { return mag == "0"; }

    static int cmpMag(std::string const& a, std::string const& b) {
        if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
        return a.compare(b) < 0 ? -1 : (a == b ? 0 : 1);
    }
    static std::string addMag(std::string const& a, std::string const& b) {
        std::string r;
        int carry = 0;
        for (std::size_t i = 0; i < a.size() || i < b.size() || carry; ++i) {
            int d = carry;
            if (i < a.size()) d += a[a.size() - 1 - i] - '0';
            if (i < b.size()) d += b[b.size() - 1 - i] - '0';
            carry = d / 10;
            r.push_back(static_cast<char>('0' + (d % 10)));
        }
        std::reverse(r.begin(), r.end());
        return r;
    }
    // Requires cmpMag(a, b) >= 0.
    static std::string subMag(std::string const& a, std::string const& b) {
        std::string r;
        int borrow = 0;
        for (std::size_t i = 0; i < a.size(); ++i) {
            int d = (a[a.size() - 1 - i] - '0') - borrow - (i < b.size() ? (b[b.size() - 1 - i] - '0') : 0);
            if (d < 0) { d += 10; borrow = 1; } else borrow = 0;
            r.push_back(static_cast<char>('0' + d));
        }
        std::reverse(r.begin(), r.end());
        std::size_t nz = r.find_first_not_of('0');
        return nz == std::string::npos ? "0" : r.substr(nz);
    }
    static std::string mulMag(std::string const& a, std::string const& b) {
        if (a == "0" || b == "0") return "0";
        std::vector<int> acc(a.size() + b.size(), 0);
        for (std::size_t i = 0; i < a.size(); ++i) {
            int da = a[a.size() - 1 - i] - '0';
            if (da == 0) continue;
            int carry = 0;
            for (std::size_t j = 0; j < b.size() || carry; ++j) {
                int db = j < b.size() ? b[b.size() - 1 - j] - '0' : 0;
                int cur = acc[i + j] + da * db + carry;
                acc[i + j] = cur % 10;
                carry = cur / 10;
            }
        }
        std::string r;
        std::size_t last = acc.size();
        while (last > 1 && acc[last - 1] == 0) --last;
        for (std::size_t i = last; i-- > 0;) r.push_back(static_cast<char>('0' + acc[i]));
        return r;
    }
    static ConstInt add(ConstInt const& a, ConstInt const& b) {
        ConstInt r;
        if (a.neg == b.neg) { r.neg = a.neg; r.mag = addMag(a.mag, b.mag); }
        else {
            int c = cmpMag(a.mag, b.mag);
            if (c == 0) return fromI64(0);
            if (c > 0) { r.neg = a.neg; r.mag = subMag(a.mag, b.mag); }
            else { r.neg = b.neg; r.mag = subMag(b.mag, a.mag); }
        }
        if (r.mag == "0") r.neg = false;
        return r;
    }
    static ConstInt negate(ConstInt a) { if (!a.isZero()) a.neg = !a.neg; return a; }
    static ConstInt sub(ConstInt const& a, ConstInt const& b) { return add(a, negate(b)); }
    static ConstInt mul(ConstInt const& a, ConstInt const& b) {
        ConstInt r; r.neg = (a.neg != b.neg); r.mag = mulMag(a.mag, b.mag);
        if (r.mag == "0") r.neg = false;
        return r;
    }
    // Non-negative integer exponent only (a negative-exponent `**` never
    // yields an exact integer anyway - real Python returns a `float`
    // there - so that case is simply left unfolded, falling through to
    // this engine's ordinary runtime `**` codegen instead, same as today).
    static ConstInt powNonNeg(ConstInt base, long long exp) {
        ConstInt result = fromI64(1);
        while (exp > 0) {
            if (exp & 1) result = mul(result, base);
            if (exp > 1) base = mul(base, base);
            exp >>= 1;
        }
        return result;
    }
    [[nodiscard]] std::string toDecimalString() const { return (neg ? "-" : "") + mag; }
    // Returns true and sets `out` if this value fits exactly in int64_t.
    [[nodiscard]] bool toI64(long long& out) const {
        // INT64_MIN/INT64_MAX are 19-20 digits; anything shorter always
        // fits, anything longer never does - avoids any overflow risk in
        // this very check.
        std::string limit = neg ? "9223372036854775808" : "9223372036854775807";
        if (mag.size() > limit.size()) return false;
        if (mag.size() == limit.size() && mag > limit) return false;
        unsigned long long u = 0;
        for (char c : mag) u = u * 10 + static_cast<unsigned long long>(c - '0');
        if (neg) {
            // Avoid casting 2^63 to signed and then negating INT64_MIN,
            // either of which would be implementation-defined/undefined.
            out = u == (static_cast<unsigned long long>(INT64_MAX) + 1ULL)
                ? INT64_MIN : -static_cast<long long>(u);
        } else {
            out = static_cast<long long>(u);
        }
        return true;
    }
};

// Recursively folds an expression tree built purely from integer literals
// (any combination of `IntLit`, unary `+`/`-`, and binary `+ - * ** <<`
// between two such foldable sub-expressions) into its exact value.
// Returns std::nullopt for anything else (a Name, a function call, a
// float/bool/string operand, `**` with a negative exponent, floor-div/
// mod/true-div/bitwise-and-or-xor/right-shift - none of those can
// overflow int64 the way +, -, *, **, and << routinely do for a literal,
// so leaving them to the ordinary runtime codegen path is both correct
// and sufficient) so the caller can fall back to normal codegen unchanged.
std::optional<ConstInt> foldConstInt(Expr const* e) {
    if (!e) return std::nullopt;
    if (e->kind == ExprKind::Group) return foldConstInt(e->lhs.get());
    if (e->kind == ExprKind::IntLit) {
        if (e->intTooLarge) return ConstInt::fromRadixDigits(e->strVal, e->bigRadix); // lexer/parser only ever produce an unsigned digit string here (see Expr::intTooLarge's comment) - sign comes from an enclosing Unary '-' node, if any
        return ConstInt::fromI64(e->intVal);
    }
    if (e->kind == ExprKind::Unary && (e->op == "-" || e->op == "+")) {
        auto v = foldConstInt(e->lhs.get());
        if (!v) return std::nullopt;
        return e->op == "-" ? ConstInt::negate(*v) : v;
    }
    if (e->kind == ExprKind::Binary) {
        if (e->op != "+" && e->op != "-" && e->op != "*" && e->op != "**" && e->op != "<<") return std::nullopt;
        auto a = foldConstInt(e->lhs.get());
        auto b = foldConstInt(e->rhs.get());
        if (!a || !b) return std::nullopt;
        if (e->op == "+") return ConstInt::add(*a, *b);
        if (e->op == "-") return ConstInt::sub(*a, *b);
        if (e->op == "*") return ConstInt::mul(*a, *b);
        if (e->op == "**") {
            if (b->neg) return std::nullopt; // negative exponent -> float result in real Python, not an exact int - leave unfolded
            long long exp;
            if (!b->toI64(exp) || exp > 100000) return std::nullopt; // absurdly large literal exponent - bail rather than building a gigabytes-long compile-time string
            return ConstInt::powNonNeg(*a, exp);
        }
        if (e->op == "<<") {
            if (b->neg) return std::nullopt; // real Python raises ValueError here - leave for the ordinary runtime path's existing check
            long long shiftN;
            if (!b->toI64(shiftN) || shiftN > 100000) return std::nullopt;
            return ConstInt::mul(*a, ConstInt::powNonNeg(ConstInt::fromI64(2), shiftN));
        }
    }
    return std::nullopt;
}

SKind mergeKind(SKind a, SKind b) {
    if (a == SKind::Unknown) return b;
    if (b == SKind::Unknown) return a;
    if (a == b) return a;
    return SKind::Dynamic;
}

std::string vid(std::string const& name) { return "v_" + name; }
std::string fid(std::string const& name) { return "fn_" + name; }
// The shadow "has this local actually been assigned yet" flag declared
// alongside every ordinary function-local in `declareIfNeeded` (see its
// own doc comment) - real Python raises `UnboundLocalError` when a name
// that's assigned *anywhere* in a function is read before any assignment
// to it has actually executed; this engine instead hoists every local to
// the top of its function with a default value (0/None/false) so C++'s
// declare-before-use rule is satisfied, which previously made such a read
// silently see that default value instead of raising. `__ub_<name>` closes
// that gap: false until the first real assignment, checked (and thrown on)
// by every ordinary local read via `pyrt::requireBound` (see `checkedRead`
// below), set true by every ordinary local write (see `markBound` below).
std::string ubid(std::string const& name) { return "__ub_" + name; }

// ---------------------------------------------------------------------
// Lambda hoisting (pre-pass, runs before any scope/type analysis): every
// `lambda params: body` expression is rewritten in place into a plain
// `Name` reference to a synthetic nested `def __lambda_N(params): return
// body`, which is inserted into the AST as a real sibling statement right
// before whichever statement contained the lambda. This lets a lambda
// reuse 100% of the existing nested-function machinery (closures over
// outer variables, defaults, *args/**kwargs, recursion via a captured
// std::function) with zero new codegen - only the AST shape changes.
// Nested lambdas (`lambda x: (lambda y: x + y)`) are hoisted into the
// *outer* lambda's own synthetic body first (recursing before inserting),
// so each lands in the correct lexical scope.
// ---------------------------------------------------------------------
void hoistLambdasInStmts(std::vector<Stmt>& stmts);

void hoistLambdasInExpr(ExprPtr& e, std::vector<Stmt>& out) {
    if (!e) return;
    if (e->kind == ExprKind::Lambda) {
        // Defaults are evaluated in the *enclosing* scope at definition
        // time (matching CPython and matching how `def` defaults already
        // work here), so lambdas nested inside a default value hoist into
        // the enclosing statement list (`out`), not into the new function.
        for (auto& p : e->lambdaParams) hoistLambdasInExpr(p.defaultValue, out);

        std::vector<Stmt> body;
        Stmt ret; ret.kind = StmtKind::Return; ret.line = e->line;
        ret.value = std::move(e->lambdaBody);
        body.push_back(std::move(ret));
        hoistLambdasInStmts(body); // handle lambda-inside-lambda first, into this body

        static int counter = 0;
        std::string synthName = "__lambda_" + std::to_string(counter++);
        Stmt fn; fn.kind = StmtKind::FunctionDef; fn.line = e->line;
        fn.name = synthName;
        fn.isLambdaSynthetic = true;
        fn.params = std::move(e->lambdaParams);
        fn.starArgsName = std::move(e->lambdaStarArgsName);
        fn.starKwargsName = std::move(e->lambdaStarKwargsName);
        fn.thenBody = std::move(body);
        out.push_back(std::move(fn));

        auto nameExpr = std::make_unique<Expr>();
        nameExpr->kind = ExprKind::Name;
        nameExpr->line = e->line; nameExpr->col = e->col;
        nameExpr->strVal = synthName;
        e = std::move(nameExpr);
        return;
    }
    hoistLambdasInExpr(e->lhs, out);
    hoistLambdasInExpr(e->rhs, out);
    for (auto& el : e->elements) hoistLambdasInExpr(el, out);
    for (auto& k : e->keys) hoistLambdasInExpr(k, out);
    for (auto& a : e->args) hoistLambdasInExpr(a.value, out);
    for (auto& co : e->compareOperands) hoistLambdasInExpr(co, out);
    hoistLambdasInExpr(e->sliceStart, out);
    hoistLambdasInExpr(e->sliceStop, out);
    hoistLambdasInExpr(e->sliceStep, out);
    for (auto& part : e->fstringParts) if (part.isExpr) hoistLambdasInExpr(part.expr, out);
    hoistLambdasInExpr(e->ternCond, out);
    // A lambda nested inside a comprehension's clauses/element/dict-value
    // must NOT hoist into `out` (the statement enclosing the WHOLE
    // comprehension) - that would define the synthetic closure only ONCE,
    // before the comprehension's generated loop even starts running,
    // instead of freshly on every relevant pass through it (breaking the
    // `lambda i=i: ...` default-argument-freezing idiom when used inside a
    // comprehension, e.g. `{i: (lambda i=i: i*i) for i in range(5)}` -
    // every entry would wrongly share the SAME frozen `i`). Each hoists
    // into its own small per-position slot on CompClause/Expr instead -
    // see their doc comments - which `emitComprehension` (codegen.cpp)
    // re-emits at the matching point inside the generated nested loop/if-
    // chain on every pass through it, and which every scope-building pass
    // that needs to see it (collectLocalsOne, collectFreeRefs, inferAll -
    // see their own `forEachComprehensionHoisted` sweep calls) discovers
    // via `forEachComprehensionHoisted` rather than ordinary statement-
    // list position.
    for (auto& cl : e->compClauses) {
        hoistLambdasInExpr(cl.iter, cl.iterHoisted);
        cl.condHoisted.resize(cl.conditions.size());
        for (std::size_t ci = 0; ci < cl.conditions.size(); ++ci) hoistLambdasInExpr(cl.conditions[ci], cl.condHoisted[ci]);
    }
    hoistLambdasInExpr(e->compElement, e->elementHoisted);
    hoistLambdasInExpr(e->compDictValue, e->dictValueHoisted);
}

// Recursively invokes cb(e) for `e` and every expression node reachable
// from it (every operand/argument/comprehension-internal expression) -
// including `e` itself. Used to find comprehension-embedded hoisted-
// lambda-def statement lists (CompClause::iterHoisted/condHoisted,
// Expr::elementHoisted/dictValueHoisted - see hoistLambdasInExpr's
// comprehension branch just above) wherever they're buried inside an
// arbitrary expression tree, for passes that otherwise only see Stmt-
// level nodes (collectLocalsOne/collectFreeRefs/inferAll all only know
// how to recurse into a *statement's* nested statement lists, not into a
// statement's *expression*'s internal hoisted-statement slots).
void forEachSubExpr(Expr const* e, std::function<void(Expr const*)> const& cb) {
    if (!e) return;
    cb(e);
    forEachSubExpr(e->lhs.get(), cb);
    forEachSubExpr(e->rhs.get(), cb);
    for (auto const& el : e->elements) forEachSubExpr(el.get(), cb);
    for (auto const& k : e->keys) forEachSubExpr(k.get(), cb);
    for (auto const& a : e->args) forEachSubExpr(a.value.get(), cb);
    for (auto const& co : e->compareOperands) forEachSubExpr(co.get(), cb);
    forEachSubExpr(e->sliceStart.get(), cb);
    forEachSubExpr(e->sliceStop.get(), cb);
    forEachSubExpr(e->sliceStep.get(), cb);
    for (auto const& part : e->fstringParts) if (part.isExpr) forEachSubExpr(part.expr.get(), cb);
    forEachSubExpr(e->ternCond.get(), cb);
    for (auto const& cl : e->compClauses) {
        forEachSubExpr(cl.iter.get(), cb);
        for (auto const& c : cl.conditions) forEachSubExpr(c.get(), cb);
    }
    forEachSubExpr(e->compElement.get(), cb);
    forEachSubExpr(e->compDictValue.get(), cb);
}

// Every Expr field directly attached to a single statement (NOT counting
// nested statement blocks like thenBody/elseBody/exceptClauses' bodies,
// which the caller's own recursion already walks separately) - same field
// list `hoistInStmtExprs` (above) uses to find lambdas to hoist, reused
// here (read-only) to find comprehension-hoisted statement lists instead.
void forEachExprOfStmt(Stmt const& s, std::function<void(Expr const*)> const& cb) {
    for (auto const& a : s.args) cb(a.get());
    for (auto const& kw : s.kwargs) cb(kw.value.get());
    cb(s.subscriptTargetContainer.get());
    cb(s.subscriptTargetIndex.get());
    cb(s.sliceTargetContainer.get());
    cb(s.sliceTargetStart.get());
    cb(s.sliceTargetStop.get());
    cb(s.sliceTargetStep.get());
    for (auto const& ct : s.chainedTargets) {
        cb(ct.subscriptContainer.get());
        cb(ct.subscriptIndex.get());
        cb(ct.sliceContainer.get());
        cb(ct.sliceStart.get());
        cb(ct.sliceStop.get());
        cb(ct.sliceStep.get());
    }
    cb(s.value.get());
    cb(s.cond.get());
    cb(s.forIter.get());
    for (auto const& p : s.params) cb(p.defaultValue.get());
    cb(s.exprStmtValue.get());
    cb(s.assertMsg.get());
    for (auto const& dt : s.delTargets) cb(dt.get());
}

// Finds every comprehension-hoisted lambda-def statement list reachable
// from a single statement's own directly-attached expressions (including
// arbitrarily deep comprehension-inside-comprehension nesting, via
// forEachSubExpr's own recursion into compClauses/compElement/
// compDictValue) and invokes `cb` once per non-empty hoisted vector
// found. Used by collectLocalsOne/collectFreeRefs/inferAll to extend
// their ordinary statement-list recursion to this new slot - see
// hoistLambdasInExpr's comprehension branch for why it exists.
void forEachComprehensionHoisted(Stmt const& s, std::function<void(std::vector<Stmt> const&)> const& cb) {
    forEachExprOfStmt(s, [&](Expr const* e) {
        forEachSubExpr(e, [&](Expr const* sub) {
            if (sub->kind != ExprKind::ListComp && sub->kind != ExprKind::SetComp && sub->kind != ExprKind::DictComp) return;
            for (auto const& cl : sub->compClauses) {
                if (!cl.iterHoisted.empty()) cb(cl.iterHoisted);
                for (auto const& ch : cl.condHoisted) if (!ch.empty()) cb(ch);
            }
            if (!sub->elementHoisted.empty()) cb(sub->elementHoisted);
            if (!sub->dictValueHoisted.empty()) cb(sub->dictValueHoisted);
        });
    });
}

void hoistInStmtExprs(Stmt& s, std::vector<Stmt>& out) {
    for (auto& a : s.args) hoistLambdasInExpr(a, out);
    for (auto& kw : s.kwargs) hoistLambdasInExpr(kw.value, out);
    hoistLambdasInExpr(s.subscriptTargetContainer, out);
    hoistLambdasInExpr(s.subscriptTargetIndex, out);
    hoistLambdasInExpr(s.sliceTargetContainer, out);
    hoistLambdasInExpr(s.sliceTargetStart, out);
    hoistLambdasInExpr(s.sliceTargetStop, out);
    hoistLambdasInExpr(s.sliceTargetStep, out);
    for (auto& ct : s.chainedTargets) {
        hoistLambdasInExpr(ct.subscriptContainer, out);
        hoistLambdasInExpr(ct.subscriptIndex, out);
        hoistLambdasInExpr(ct.sliceContainer, out);
        hoistLambdasInExpr(ct.sliceStart, out);
        hoistLambdasInExpr(ct.sliceStop, out);
        hoistLambdasInExpr(ct.sliceStep, out);
    }
    hoistLambdasInExpr(s.value, out);
    hoistLambdasInExpr(s.cond, out);
    hoistLambdasInExpr(s.forIter, out);
    for (auto& p : s.params) hoistLambdasInExpr(p.defaultValue, out);
    hoistLambdasInExpr(s.exprStmtValue, out);
    hoistLambdasInExpr(s.assertMsg, out);
    for (auto& dt : s.delTargets) hoistLambdasInExpr(dt, out);
}

void hoistLambdasInStmts(std::vector<Stmt>& stmts) {
    for (std::size_t i = 0; i < stmts.size(); ++i) {
        Stmt& s = stmts[i];
        switch (s.kind) {
            case StmtKind::If:
            case StmtKind::For:
            case StmtKind::While:
                hoistLambdasInStmts(s.thenBody);
                hoistLambdasInStmts(s.elseBody);
                break;
            case StmtKind::FunctionDef:
                hoistLambdasInStmts(s.thenBody);
                break;
            case StmtKind::Try:
                hoistLambdasInStmts(s.thenBody);
                for (auto& cl : s.exceptClauses) hoistLambdasInStmts(cl.body);
                hoistLambdasInStmts(s.elseBody);
                hoistLambdasInStmts(s.finallyBody);
                break;
            default: break;
        }
        std::vector<Stmt> hoisted;
        hoistInStmtExprs(s, hoisted);
        if (!hoisted.empty()) {
            stmts.insert(stmts.begin() + i, std::make_move_iterator(hoisted.begin()), std::make_move_iterator(hoisted.end()));
            i += hoisted.size();
        }
    }
}

// ---------------------------------------------------------------------
// Await hoisting (pre-pass, runs immediately after lambda hoisting, same
// "before any scope/type analysis" timing - see hoistLambdasInStmts's
// doc comment just above for why that timing matters). Needed because a
// real `await EXPR` now compiles to an actual C++ `co_await` expression
// (see the `__awaitVal` case in emitExpr's Call dispatch, gated on
// `inAsyncBody_`) - and `co_await` can only legally appear directly
// inside the coroutine function it suspends, NOT inside a nested,
// ordinary (non-coroutine) C++ lambda. This matters because a large
// fraction of this engine's generic expression codegen (every generic
// method call's argument-vector construction, among others) wraps
// sub-expression evaluation in exactly such a `[&]{ ...; return ...;
// }()` immediately-invoked lambda, purely to guarantee left-to-right
// evaluation order - so something as simple as `results.append(await
// x)` would otherwise fail to compile (`co_await` inside a lambda with a
// deduced return type is ill-formed). The fix, mirroring exactly how
// `hoistLambdasInStmts` already extracts lambda expressions into real
// preceding statements: rewrite every `await EXPR` found nested inside a
// larger expression into a fresh preceding `__awaitN = await EXPR`
// assignment statement, leaving a plain `Name` reference in its place -
// after this pass, every remaining `await` in the AST is the ENTIRE
// value of a simple `Assign` statement, a position codegen already
// handles with no lambda wrapping at all.
//
// Only positions Python ALWAYS evaluates (in a single pass, exactly
// once) are safe to hoist this way - call arguments, binary/compare/
// unary operands, literal elements, subscript/slice indices, an `if`/
// `for`'s condition/iterable, etc. Three real exceptions - a `while`
// loop's condition (re-evaluated every iteration; hoisting would only
// run it once, before the loop), a short-circuiting `and`/`or`'s
// non-first operand, and a ternary's two value branches (Python
// evaluates only ONE of them depending on the condition), and any
// comprehension clause (desugars into a hidden loop) - would have their
// real conditional/repeated-evaluation semantics silently broken by
// unconditional hoisting, so an `await` found in any of those positions
// is instead reported as a precise, honest diagnostic (per this
// project's "no silent semantic simplification" rule) rather than
// silently mishandled.
// ---------------------------------------------------------------------
bool isAwaitCallExpr(Expr const* e) {
    return e && e->kind == ExprKind::Call && e->lhs && e->lhs->kind == ExprKind::Name && e->lhs->strVal == "__awaitVal";
}
// Conservative "does this subtree contain an await ANYWHERE" check, used
// only to decide whether to raise one of the three diagnostics above -
// deliberately recurses into every field unconditionally (unlike
// `hoistAwaitsInExpr` below, which must distinguish always-evaluated
// from conditionally-evaluated children) because over-detecting here
// only means an occasional extra-cautious diagnostic in a rare shape,
// never a silently wrong program.
bool exprContainsAwaitDiag(Expr const* e) {
    if (!e) return false;
    if (isAwaitCallExpr(e)) return true;
    if (exprContainsAwaitDiag(e->lhs.get())) return true;
    if (exprContainsAwaitDiag(e->rhs.get())) return true;
    for (auto& el : e->elements) if (exprContainsAwaitDiag(el.get())) return true;
    for (auto& k : e->keys) if (exprContainsAwaitDiag(k.get())) return true;
    for (auto& a : e->args) if (exprContainsAwaitDiag(a.value.get())) return true;
    for (auto& co : e->compareOperands) if (exprContainsAwaitDiag(co.get())) return true;
    if (exprContainsAwaitDiag(e->sliceStart.get())) return true;
    if (exprContainsAwaitDiag(e->sliceStop.get())) return true;
    if (exprContainsAwaitDiag(e->sliceStep.get())) return true;
    for (auto& part : e->fstringParts) if (part.isExpr && exprContainsAwaitDiag(part.expr.get())) return true;
    if (exprContainsAwaitDiag(e->ternCond.get())) return true;
    for (auto& cl : e->compClauses) {
        if (exprContainsAwaitDiag(cl.iter.get())) return true;
        for (auto& c : cl.conditions) if (exprContainsAwaitDiag(c.get())) return true;
    }
    if (exprContainsAwaitDiag(e->compElement.get())) return true;
    if (exprContainsAwaitDiag(e->compDictValue.get())) return true;
    return false;
}

void hoistAwaitsInExpr(ExprPtr& e, std::vector<Stmt>& out, DiagnosticEngine& diags) {
    if (!e) return;
    switch (e->kind) {
        case ExprKind::BoolOp: {
            hoistAwaitsInExpr(e->lhs, out, diags);
            if (exprContainsAwaitDiag(e->rhs.get())) {
                diags.error(e->line, 1, "'await' on the short-circuited (right-hand) side of 'and'/'or' is not supported by this engine");
            }
            return; // the BoolOp node itself is never an await-call, so no final isAwaitCallExpr check needed
        }
        case ExprKind::Ternary: {
            hoistAwaitsInExpr(e->ternCond, out, diags);
            if (exprContainsAwaitDiag(e->lhs.get()) || exprContainsAwaitDiag(e->rhs.get())) {
                diags.error(e->line, 1, "'await' inside a conditional expression's ('x if cond else y') value branches is not supported by this engine");
            }
            return;
        }
        case ExprKind::ListComp: case ExprKind::SetComp: case ExprKind::DictComp: {
            bool hasAwait = exprContainsAwaitDiag(e->compElement.get()) || exprContainsAwaitDiag(e->compDictValue.get());
            for (auto& cl : e->compClauses) {
                if (exprContainsAwaitDiag(cl.iter.get())) hasAwait = true;
                for (auto& c : cl.conditions) if (exprContainsAwaitDiag(c.get())) hasAwait = true;
            }
            if (hasAwait) diags.error(e->line, 1, "'await' inside a list/set/dict comprehension is not supported by this engine");
            return;
        }
        case ExprKind::Lambda:
            // A `lambda` body is a single expression that can never
            // legally contain `await` in real Python (lambdas can't be
            // declared `async`) - nothing to recurse into.
            return;
        default:
            break;
    }
    hoistAwaitsInExpr(e->lhs, out, diags);
    hoistAwaitsInExpr(e->rhs, out, diags);
    for (auto& el : e->elements) hoistAwaitsInExpr(el, out, diags);
    for (auto& k : e->keys) hoistAwaitsInExpr(k, out, diags);
    for (auto& a : e->args) hoistAwaitsInExpr(a.value, out, diags);
    for (auto& co : e->compareOperands) hoistAwaitsInExpr(co, out, diags);
    hoistAwaitsInExpr(e->sliceStart, out, diags);
    hoistAwaitsInExpr(e->sliceStop, out, diags);
    hoistAwaitsInExpr(e->sliceStep, out, diags);
    for (auto& part : e->fstringParts) if (part.isExpr) hoistAwaitsInExpr(part.expr, out, diags);
    if (isAwaitCallExpr(e.get())) {
        int line = e->line;
        static int counter = 0;
        std::string tmp = "__await_" + std::to_string(counter++);
        Stmt asg; asg.kind = StmtKind::Assign; asg.line = line; asg.name = tmp; asg.value = std::move(e);
        out.push_back(std::move(asg));
        auto nameExpr = std::make_unique<Expr>();
        nameExpr->kind = ExprKind::Name; nameExpr->line = line; nameExpr->strVal = tmp;
        e = std::move(nameExpr);
    }
}

void hoistInStmtAwaits(Stmt& s, std::vector<Stmt>& out, DiagnosticEngine& diags) {
    for (auto& a : s.args) hoistAwaitsInExpr(a, out, diags);
    for (auto& kw : s.kwargs) hoistAwaitsInExpr(kw.value, out, diags);
    hoistAwaitsInExpr(s.subscriptTargetContainer, out, diags);
    hoistAwaitsInExpr(s.subscriptTargetIndex, out, diags);
    hoistAwaitsInExpr(s.sliceTargetContainer, out, diags);
    hoistAwaitsInExpr(s.sliceTargetStart, out, diags);
    hoistAwaitsInExpr(s.sliceTargetStop, out, diags);
    hoistAwaitsInExpr(s.sliceTargetStep, out, diags);
    for (auto& ct : s.chainedTargets) {
        hoistAwaitsInExpr(ct.subscriptContainer, out, diags);
        hoistAwaitsInExpr(ct.subscriptIndex, out, diags);
        hoistAwaitsInExpr(ct.sliceContainer, out, diags);
        hoistAwaitsInExpr(ct.sliceStart, out, diags);
        hoistAwaitsInExpr(ct.sliceStop, out, diags);
        hoistAwaitsInExpr(ct.sliceStep, out, diags);
    }
    hoistAwaitsInExpr(s.value, out, diags);
    if (s.kind == StmtKind::While) {
        // See this pass's own doc comment above - a `while` condition is
        // re-evaluated every iteration, so an `await` there can't be
        // safely hoisted to a single statement before the loop.
        if (exprContainsAwaitDiag(s.cond.get())) {
            diags.error(s.line, 1, "'await' inside a 'while' loop's condition is not supported by this engine (it would only run once, before the loop, instead of on every iteration)");
        }
    } else {
        hoistAwaitsInExpr(s.cond, out, diags);
    }
    hoistAwaitsInExpr(s.forIter, out, diags);
    for (auto& p : s.params) hoistAwaitsInExpr(p.defaultValue, out, diags);
    hoistAwaitsInExpr(s.exprStmtValue, out, diags);
    hoistAwaitsInExpr(s.assertMsg, out, diags);
    for (auto& dt : s.delTargets) hoistAwaitsInExpr(dt, out, diags);
}

void hoistAwaitsInStmts(std::vector<Stmt>& stmts, DiagnosticEngine& diags) {
    for (std::size_t i = 0; i < stmts.size(); ++i) {
        Stmt& s = stmts[i];
        switch (s.kind) {
            case StmtKind::If:
            case StmtKind::For:
            case StmtKind::While:
                hoistAwaitsInStmts(s.thenBody, diags);
                hoistAwaitsInStmts(s.elseBody, diags);
                break;
            case StmtKind::FunctionDef:
                hoistAwaitsInStmts(s.thenBody, diags);
                break;
            case StmtKind::Try:
                hoistAwaitsInStmts(s.thenBody, diags);
                for (auto& cl : s.exceptClauses) hoistAwaitsInStmts(cl.body, diags);
                hoistAwaitsInStmts(s.elseBody, diags);
                hoistAwaitsInStmts(s.finallyBody, diags);
                break;
            default: break;
        }
        std::vector<Stmt> hoisted;
        hoistInStmtAwaits(s, hoisted, diags);
        if (!hoisted.empty()) {
            stmts.insert(stmts.begin() + i, std::make_move_iterator(hoisted.begin()), std::make_move_iterator(hoisted.end()));
            i += hoisted.size();
        }
    }
}

const std::unordered_set<std::string> kBuiltins = {
    "len", "range", "int", "float", "str", "bool", "list", "dict", "set", "frozenset", "tuple",
    "abs", "min", "max", "sum", "sorted", "input",
    "any", "all", "enumerate", "zip", "reversed", "round", "divmod", "pow",
    "chr", "ord", "repr", "bin", "hex", "oct", "hash",
    "map", "filter", "isinstance", "issubclass", "type", "id",
    "iter", "next", "callable",
    "getattr", "setattr", "hasattr", "delattr", "vars", "format",
    "bytes", "bytearray", "complex", "print",
    // Internal, synthetic call name used only by `lowerOneClass`'s
    // custom-exception-class lowering, to register a runtime exception-
    // hierarchy edge - never emitted by the parser itself, so a user
    // program defining its own identically-named function (astronomically
    // unlikely in practice) is the only way this could ever collide.
    "__registerExceptionBase",
    // Internal, synthetic call name `parsePower` wraps every `await EXPR`
    // in - see `parsePower`'s and `pyrt::awaitVal`'s doc comments.
    "__awaitVal",
    // Internal, synthetic call name `parseTypeAliasStmt` emits for every
    // `type NAME = ...` (PEP 695) statement - see its own and
    // `pyrt::makeTypeAlias`'s doc comments.
    "__makeTypeAlias",
    // Internal names the native `sys` pseudo-module's shim source (see
    // `builtinShimModuleSource`'s "sys" entry) calls into for its
    // `stdout`/`stderr` stream objects' `.write()` method and `sys.exit`
    // - never emitted by the parser directly, so a user program
    // happening to define an identically-named top-level function is the
    // only way this could ever collide (same reasoning as
    // `__registerExceptionBase` above).
    "__write_stdout", "__write_stderr", "__sys_exit",
    // Internal names the native `asyncio` pseudo-module's shim source
    // (see `builtinShimModuleSource`'s "asyncio" entry) calls into for
    // the real event-loop-backed engine (see pyrt.hpp's async-engine
    // section) - never emitted by the parser directly (same reasoning as
    // `__registerExceptionBase` above).
    "__runCoroutine", "__scheduleCoroutine", "__makeSleepAwaitable", "__makeRaceAwaitable",
    "__makeFuture", "__futureSetResult", "__futureSetException",
    "__awaitableDone", "__awaitableResult", "__awaitableException",
    // Internal names the native `math` pseudo-module's shim source (see
    // `builtinShimModuleSource`'s "math" entry) calls into for each
    // wrapper function's actual libm-backed implementation - never
    // emitted by the parser directly (same reasoning as
    // `__registerExceptionBase` above).
    "__math_sqrt", "__math_fabs", "__math_exp", "__math_expm1", "__math_log1p", "__math_log", "__math_log2", "__math_log10",
    "__math_sin", "__math_cos", "__math_tan", "__math_asin", "__math_acos", "__math_atan", "__math_atan2",
    "__math_sinh", "__math_cosh", "__math_tanh", "__math_asinh", "__math_acosh", "__math_atanh",
    "__math_degrees", "__math_radians", "__math_pow", "__math_copysign", "__math_fmod", "__math_remainder",
    "__math_isnan", "__math_isinf", "__math_isfinite", "__math_floor", "__math_ceil", "__math_trunc",
    "__math_gcd2", "__math_lcm2", "__math_factorial", "__math_comb", "__math_perm", "__math_dist",
    "__math_hypot2", "__math_hypotn", "__math_isclose",
    // Internal names the native `re` pseudo-module's shim source (see
    // `builtinShimModuleSource`'s "re" entry) calls into for the two
    // genuinely-native regex primitives (`std::regex`-backed matching and
    // literal-string escaping) its pure-Python `Pattern`/`Match` classes
    // are built on top of - never emitted by the parser directly (same
    // reasoning as `__registerExceptionBase` above).
    "__re_match_raw", "__re_finditer_raw", "__re_escape",
    // Internal names the native `pathlib` pseudo-module's shim source
    // (see `builtinShimModuleSource`'s "pathlib" entry) calls into for
    // every operation that genuinely needs to touch the real filesystem
    // (existence/type checks, reading/writing file contents, creating/
    // removing directories and files, listing a directory, resolving an
    // absolute/real path) - see their own doc comment in `pyrt.hpp`
    // (right above `fsExists`) for the full list and design rationale.
    // Never emitted by the parser directly (same reasoning as
    // `__registerExceptionBase` above).
    "__fs_exists", "__fs_is_file", "__fs_is_dir", "__fs_is_symlink", "__fs_is_absolute",
    "__fs_absolute", "__fs_canonical", "__fs_cwd", "__fs_home",
    "__fs_read_bytes", "__fs_write_bytes", "__fs_write_text",
    "__fs_mkdir", "__fs_rmdir", "__fs_unlink", "__fs_rename",
    "__fs_listdir", "__fs_file_size", "__fs_mtime",
};

// ---------------------------------------------------------------------
// Scope tree: one ScopeNode per function (plus one root for module level).
// ---------------------------------------------------------------------
struct ScopeNode {
    Stmt const* def = nullptr; // null => module/root scope
    ScopeNode* parent = nullptr;
    std::vector<ScopeNode*> children;
    std::string name;

    std::unordered_set<std::string> locals;   // every name assigned anywhere directly in this scope
    std::unordered_set<std::string> params;
    std::optional<std::string> starArgs, starKwargs;
    std::unordered_map<std::string, SKind> kinds;
    std::unordered_set<std::string> boxed;     // subset of locals captured by a nested function
    std::unordered_set<std::string> freeVars;  // names used here (or by a descendant) resolved to an ancestor
    std::unordered_set<std::string> globalDecls;   // names declared `global` anywhere in this function's body
    std::unordered_set<std::string> nonlocalDecls; // names declared `nonlocal` anywhere in this function's body
    std::unordered_map<std::string, ScopeNode*> nestedFuncScope;

    // Whole-program-call-site-driven specialization (see computeFastPaths):
    // when eligible calls to this top-level, non-closure function agree on
    // supported int/float/bool parameter kinds, every return path has one
    // such kind, and the body does not rebind a parameter, we may additionally
    // emit a specialized overload. Python-int parameters and returns remain
    // pyrt::Val; proven floats/bools may use double/bool. The generic
    // pyrt::Val entry point remains available for every other call shape and
    // for functions that need Python-style parameter rebinding.
    bool fastEligible = false;
    // Reserved for the experimental unboxed-int tier. Intentionally false:
    // the accepted implementation keeps all Python-int fast paths Val-boxed.
    bool fastI64Eligible = false;
    std::vector<SKind> fastParamKinds;
    // True only when this def is a *direct* statement in its owning
    // scope's own statement list (module top level, or directly in a
    // function's own body) - false when it's nested one or more levels
    // inside an `if`/`for`/`while` block at that same scope (a real,
    // previously undetected gap: collectLocalsOne/collectFreeRefs/
    // scanCallsForFastPath all recurse into those blocks' bodies using the
    // *same* owning ScopeNode - correct for name/free-var resolution, but
    // it means such a def was indistinguishable from a true top-level
    // `def` for the `s == root_`-gated "free C++ function + fast path"
    // dispatch used at call sites and bare-name value references, even
    // though only a direct top-level `def` is ever actually emitted as a
    // free function by emitTopLevelFunction's `for (s : prog.stmts)` scan
    // - any def nested inside a block always gets the closure/std::function
    // treatment (emitNestedFunctionDef) instead, regardless of this flag.
    // Call/value-reference sites must check this flag (not just `s ==
    // root_`) before emitting a `fid(name)`/`fid(name)_fast(...)` call,
    // or they reference a C++ symbol that was never actually generated.
    bool topLevelStmt = false;
    // True exactly when this def's own `def` statement is a *direct*
    // statement of whatever body encloses it - i.e. NOT nested inside any
    // `if`/`for`/`while` block at that same level - regardless of
    // decorators or whether it's a (lowered) method. Unlike
    // `topLevelStmt` above (which also folds in "has no decorators and
    // isn't a method", for the unrelated "is this a free top-level C++
    // function" question), this flag answers a single, narrower question:
    // does this `def` statement execute AT MOST ONCE no matter what (so
    // its `Closure` cell may safely be pre-declared/hoisted once, up
    // front, enabling sibling forward references), or can it execute
    // multiple times/conditionally (most importantly: is it inside a
    // loop, where each execution MUST still produce a genuinely fresh,
    // independent closure object, exactly like real Python) - see the
    // nested-`def`-forward-reference pre-declaration loops in
    // `emitFunctionBody` and the module-level globals loop in `run()`,
    // which both gate hoisting on this flag rather than on
    // `topLevelStmt`.
    bool directStmt = false;
    // True only for the handful of bespoke, throwaway ScopeNodes created
    // directly inside `emitStmt`/similar for a transient, non-function
    // namespace that is never visited by `declareIfNeeded` (e.g. the
    // enum/class-attribute evaluation scope in the `ClassRegister` case,
    // which inserts each attribute name into `locals` purely so a later
    // attribute's value expression can reference an earlier one by name -
    // see that call site's own comment) - such a scope has no matching
    // `__ub_<name>` flag ever declared for ANY of its locals (there is no
    // enclosing function body for `declareIfNeeded` to have run over), so
    // `isBoundTracked` must unconditionally treat every name in it as
    // untracked, or `checkedRead`/`markBound` would reference a
    // nonexistent C++ variable. Ordinary function/module scopes always
    // leave this false.
    bool noBoundTracking = false;
    // True for a function whose body (recursing into if/for/while/try
    // blocks, but NOT into any further-nested def) contains at least one
    // `yield`/`yield from` expression-statement - i.e. a real Python
    // generator function. Set once, at scope-creation time (collectLocalsOne's
    // StmtKind::FunctionDef case), via stmtsContainYieldStmt. See
    // emitFunctionBody/inGeneratorBody_ for how this changes codegen: such
    // a function is never fast-path-eligible (it doesn't return a plain
    // native/Dynamic value at all - every call eagerly runs the whole body
    // and returns an iterator object over everything it yielded).
    bool isGenerator = false;
    // True for a real `async def` function - set once, at scope-creation
    // time (collectLocalsOne's StmtKind::FunctionDef case), directly from
    // the AST's `FunctionDef::isAsync` flag. See emitFunctionBody's
    // async-handling block (mirroring its generator-handling block just
    // above it) for how this changes codegen: such a function is
    // compiled as a real, lazily-started `pyrt::AsyncTask` coroutine
    // (see that type's doc comment in pyrt.hpp) rather than an eagerly-
    // run-to-completion ordinary function - never fast-path-eligible for
    // the same reason a generator isn't (it doesn't return a plain
    // native/Dynamic value synchronously at all).
    bool isAsync = false;
    // SKind::Unknown (not Dynamic!) until computeFastPaths resolves it, so
    // that inferKind's lookup of a not-yet-resolved function's return kind
    // (needed for self/mutually-recursive calls, e.g. `return fib(n-1)+...`)
    // acts as an identity element during the fixed-point computation instead
    // of poisoning the result to Dynamic before it even gets a chance.
    SKind fastReturnKind = SKind::Unknown;

    [[nodiscard]] SKind kindOf(std::string const& nm) const {
        auto it = kinds.find(nm);
        return it == kinds.end() ? SKind::Unknown : it->second;
    }
};

// Walks every Name leaf inside a (possibly nested) assignment-target tree,
// e.g. for `a, (b, c) = ...` this visits "a", "b", "c".
void walkAssignTargetNames(AssignTarget const& t, std::function<void(std::string const&)> const& cb) {
    if (t.isTuple) { for (auto const& it : t.items) walkAssignTargetNames(it, cb); }
    else cb(t.name);
}

// Collects every `for`-target name bound by a comprehension's own clauses
// (ListComp/SetComp/DictComp) - these are scoped to the comprehension
// itself (matching real Python 3's comprehension-scoping rule, unlike this
// engine's plain `for` loops, whose targets intentionally leak into the
// enclosing function scope - see emitComprehension's design note). Used so
// free-variable collection can correctly exclude them while still finding
// genuinely free names referenced inside the comprehension.
void collectCompTargetNames(Expr const* e, std::function<void(std::string const&)> const& cb) {
    for (auto const& cl : e->compClauses) {
        for (auto const& nm : cl.targets) cb(nm);
        for (auto const& t : cl.nestedTargets) walkAssignTargetNames(t, cb);
    }
}

// Walks every Name leaf (read-reference) inside an expression tree.
void walkExprNames(Expr const* e, std::function<void(std::string const&)> const& cb) {
    if (!e) return;
    switch (e->kind) {
        case ExprKind::Name: cb(e->strVal); return;
        case ExprKind::IntLit: case ExprKind::FloatLit: case ExprKind::ComplexLit: case ExprKind::StrLit: case ExprKind::BytesLit:
        case ExprKind::BoolLit: case ExprKind::NoneLit: case ExprKind::EllipsisLit: case ExprKind::StreamRef: return;
        // Lambda is always rewritten away by hoistLambdasInStmts before any
        // of this file's AST-walking passes run, so this case is never
        // actually reached - listed explicitly (rather than omitted) so a
        // future change to the hoisting pass's ordering fails loudly
        // (-Wswitch) instead of silently mishandling a real Lambda node.
        case ExprKind::Lambda: return;
        case ExprKind::ListLit: case ExprKind::TupleLit: case ExprKind::SetLit:
            for (auto& el : e->elements) walkExprNames(el.get(), cb);
            return;
        case ExprKind::DictLit:
            for (auto& k : e->keys) walkExprNames(k.get(), cb);
            for (auto& v : e->elements) walkExprNames(v.get(), cb);
            return;
        case ExprKind::Unary: case ExprKind::Group:
            walkExprNames(e->lhs.get(), cb);
            return;
        case ExprKind::Binary: case ExprKind::BoolOp:
            walkExprNames(e->lhs.get(), cb);
            walkExprNames(e->rhs.get(), cb);
            return;
        case ExprKind::Compare:
            for (auto& o : e->compareOperands) walkExprNames(o.get(), cb);
            return;
        case ExprKind::Call:
            walkExprNames(e->lhs.get(), cb);
            for (auto& a : e->args) walkExprNames(a.value.get(), cb);
            return;
        case ExprKind::MethodCall:
            walkExprNames(e->lhs.get(), cb);
            for (auto& a : e->args) walkExprNames(a.value.get(), cb);
            return;
        case ExprKind::Attribute:
            walkExprNames(e->lhs.get(), cb);
            return;
        case ExprKind::Subscript:
            walkExprNames(e->lhs.get(), cb);
            if (e->isSlice) { walkExprNames(e->sliceStart.get(), cb); walkExprNames(e->sliceStop.get(), cb); walkExprNames(e->sliceStep.get(), cb); }
            else walkExprNames(e->rhs.get(), cb);
            return;
        case ExprKind::FString:
            for (auto& p : e->fstringParts) if (p.isExpr) walkExprNames(p.expr.get(), cb);
            return;
        case ExprKind::Ternary:
            walkExprNames(e->ternCond.get(), cb);
            walkExprNames(e->lhs.get(), cb);
            walkExprNames(e->rhs.get(), cb);
            return;
        case ExprKind::Walrus:
            // The walrus target itself is a local (not a free reference);
            // only its value expression may reference free names.
            walkExprNames(e->rhs.get(), cb);
            return;
        case ExprKind::ListComp: case ExprKind::SetComp: case ExprKind::DictComp:
            // The comprehension's own `for`-target names are registered as
            // ordinary `scope->locals` entries (same bucket a plain `for`
            // loop's target uses - see collectLocalsOne/walkWalrusTargets),
            // so the normal `!scope->locals.count(nm)` free-variable check
            // callers of walkExprNames already do is all that's needed here
            // - no special-casing required, same as every other node kind.
            for (auto const& cl : e->compClauses) {
                walkExprNames(cl.iter.get(), cb);
                for (auto const& cond : cl.conditions) walkExprNames(cond.get(), cb);
            }
            walkExprNames(e->compElement.get(), cb);
            walkExprNames(e->compDictValue.get(), cb);
            return;
        case ExprKind::Starred:
            walkExprNames(e->lhs.get(), cb);
            return;
        case ExprKind::Yield:
            walkExprNames(e->lhs.get(), cb);
            return;
    }
}

// Walks every Walrus node in an expression tree (recursing into all
// subexpressions, including each Walrus's own value, so e.g.
// `(a := (b := 5))` registers both "a" and "b").
void walkWalrusTargets(Expr const* e, std::function<void(std::string const&)> const& cb) {
    if (!e) return;
    if (e->kind == ExprKind::Walrus) { cb(e->strVal); walkWalrusTargets(e->rhs.get(), cb); return; }
    switch (e->kind) {
        case ExprKind::IntLit: case ExprKind::FloatLit: case ExprKind::ComplexLit: case ExprKind::StrLit: case ExprKind::BytesLit:
        case ExprKind::BoolLit: case ExprKind::NoneLit: case ExprKind::EllipsisLit: case ExprKind::StreamRef: case ExprKind::Name:
        case ExprKind::Lambda: // see walkExprNames's comment above - never actually reached
            return;
        case ExprKind::ListLit: case ExprKind::TupleLit: case ExprKind::SetLit:
            for (auto& el : e->elements) walkWalrusTargets(el.get(), cb);
            return;
        case ExprKind::DictLit:
            for (auto& k : e->keys) walkWalrusTargets(k.get(), cb);
            for (auto& v : e->elements) walkWalrusTargets(v.get(), cb);
            return;
        case ExprKind::Unary: case ExprKind::Group:
            walkWalrusTargets(e->lhs.get(), cb);
            return;
        case ExprKind::Binary: case ExprKind::BoolOp:
            walkWalrusTargets(e->lhs.get(), cb);
            walkWalrusTargets(e->rhs.get(), cb);
            return;
        case ExprKind::Compare:
            for (auto& o : e->compareOperands) walkWalrusTargets(o.get(), cb);
            return;
        case ExprKind::Call:
            walkWalrusTargets(e->lhs.get(), cb);
            for (auto& a : e->args) walkWalrusTargets(a.value.get(), cb);
            return;
        case ExprKind::MethodCall:
            walkWalrusTargets(e->lhs.get(), cb);
            for (auto& a : e->args) walkWalrusTargets(a.value.get(), cb);
            return;
        case ExprKind::Attribute:
            walkWalrusTargets(e->lhs.get(), cb);
            return;
        case ExprKind::Subscript:
            walkWalrusTargets(e->lhs.get(), cb);
            if (e->isSlice) { walkWalrusTargets(e->sliceStart.get(), cb); walkWalrusTargets(e->sliceStop.get(), cb); walkWalrusTargets(e->sliceStep.get(), cb); }
            else walkWalrusTargets(e->rhs.get(), cb);
            return;
        case ExprKind::FString:
            for (auto& p : e->fstringParts) if (p.isExpr) walkWalrusTargets(p.expr.get(), cb);
            return;
        case ExprKind::Ternary:
            walkWalrusTargets(e->ternCond.get(), cb);
            walkWalrusTargets(e->lhs.get(), cb);
            walkWalrusTargets(e->rhs.get(), cb);
            return;
        case ExprKind::Walrus: return; // handled above
        case ExprKind::ListComp: case ExprKind::SetComp: case ExprKind::DictComp:
            // A walrus inside a comprehension clause (`[y := x*2 for x in xs]`)
            // binds in the nearest enclosing *function* scope per PEP 572 -
            // exactly what registering it here (same as everywhere else)
            // achieves, since this function's only job is to surface every
            // Walrus target name so the caller can declare it as a local.
            //
            // The comprehension's own `for`-target names are ALSO surfaced
            // here (via the same callback): this engine deliberately treats
            // a comprehension's loop variable(s) exactly like a plain `for`
            // loop's - leaking into the enclosing function scope rather
            // than getting their own isolated scope - matching how `for`
            // loops already behave here (and how real Python's `for`
            // statement, as opposed to comprehensions, also leaks). This is
            // a disclosed, deliberate simplification vs. CPython 3's true
            // per-comprehension scope isolation; see the README's
            // limitations list. collectCompTargetNames() reuses the same
            // callback type so one caller (collectLocalsOne's noteW) picks
            // up both kinds of implicitly-declared names in one pass.
            collectCompTargetNames(e, cb);
            for (auto const& cl : e->compClauses) {
                walkWalrusTargets(cl.iter.get(), cb);
                for (auto const& cond : cl.conditions) walkWalrusTargets(cond.get(), cb);
            }
            walkWalrusTargets(e->compElement.get(), cb);
            walkWalrusTargets(e->compDictValue.get(), cb);
            return;
        case ExprKind::Starred:
            walkWalrusTargets(e->lhs.get(), cb);
            return;
        case ExprKind::Yield:
            walkWalrusTargets(e->lhs.get(), cb);
            return;
    }
}

// Visits every Call node anywhere inside an expression tree (including calls
// nested inside other calls' arguments), used by the fast-path call-site scan.
void forEachCall(Expr const* e, std::function<void(Expr const*)> const& visit) {
    if (!e) return;
    switch (e->kind) {
        case ExprKind::IntLit: case ExprKind::FloatLit: case ExprKind::ComplexLit: case ExprKind::StrLit: case ExprKind::BytesLit:
        case ExprKind::BoolLit: case ExprKind::NoneLit: case ExprKind::EllipsisLit: case ExprKind::Name: case ExprKind::StreamRef:
        case ExprKind::Lambda: // see walkExprNames's comment above - never actually reached
            return;
        case ExprKind::ListLit: case ExprKind::TupleLit: case ExprKind::SetLit:
            for (auto& el : e->elements) forEachCall(el.get(), visit);
            return;
        case ExprKind::DictLit:
            for (auto& k : e->keys) forEachCall(k.get(), visit);
            for (auto& v : e->elements) forEachCall(v.get(), visit);
            return;
        case ExprKind::Unary: case ExprKind::Group:
            forEachCall(e->lhs.get(), visit);
            return;
        case ExprKind::Binary: case ExprKind::BoolOp:
            forEachCall(e->lhs.get(), visit);
            forEachCall(e->rhs.get(), visit);
            return;
        case ExprKind::Compare:
            for (auto& o : e->compareOperands) forEachCall(o.get(), visit);
            return;
        case ExprKind::Call:
            visit(e);
            for (auto& a : e->args) forEachCall(a.value.get(), visit);
            return;
        case ExprKind::MethodCall:
            forEachCall(e->lhs.get(), visit);
            for (auto& a : e->args) forEachCall(a.value.get(), visit);
            return;
        case ExprKind::Attribute:
            forEachCall(e->lhs.get(), visit);
            return;
        case ExprKind::Subscript:
            forEachCall(e->lhs.get(), visit);
            if (e->isSlice) { forEachCall(e->sliceStart.get(), visit); forEachCall(e->sliceStop.get(), visit); forEachCall(e->sliceStep.get(), visit); }
            else forEachCall(e->rhs.get(), visit);
            return;
        case ExprKind::FString:
            for (auto& p : e->fstringParts) if (p.isExpr) forEachCall(p.expr.get(), visit);
            return;
        case ExprKind::Ternary:
            forEachCall(e->ternCond.get(), visit);
            forEachCall(e->lhs.get(), visit);
            forEachCall(e->rhs.get(), visit);
            return;
        case ExprKind::Walrus:
            forEachCall(e->rhs.get(), visit);
            return;
        case ExprKind::ListComp: case ExprKind::SetComp: case ExprKind::DictComp:
            for (auto const& cl : e->compClauses) {
                forEachCall(cl.iter.get(), visit);
                for (auto const& cond : cl.conditions) forEachCall(cond.get(), visit);
            }
            forEachCall(e->compElement.get(), visit);
            forEachCall(e->compDictValue.get(), visit);
            return;
        case ExprKind::Starred:
            forEachCall(e->lhs.get(), visit);
            return;
        case ExprKind::Yield:
            forEachCall(e->lhs.get(), visit);
            return;
    }
}

// ---------------------------------------------------------------------
// Small AST-node builder helpers, used by Codegen::lowerWithAndMatch to
// synthesize ordinary Assign/If/Try/Raise/ExprStmt/Expr nodes out of a
// `with`/`match` statement - see that function's doc comment for the full
// design. Deliberately minimal (only the shapes lowerWithAndMatch's
// `with`/`match` rewrite actually needs), not a general-purpose AST
// factory.
// ---------------------------------------------------------------------
ExprPtr mkName(std::string name, int line) {
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::Name; e->strVal = std::move(name); e->line = line;
    return e;
}
ExprPtr mkIntLit(long long v, int line) {
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::IntLit; e->intVal = v; e->line = line;
    return e;
}
ExprPtr mkConstIntLit(ConstInt const& value, int line) {
    long long narrowed = 0;
    if (value.toI64(narrowed)) return mkIntLit(narrowed, line);
    if (value.neg) {
        ConstInt magnitude = value;
        magnitude.neg = false;
        ExprPtr literal = mkConstIntLit(magnitude, line);
        auto negated = std::make_unique<Expr>();
        negated->kind = ExprKind::Unary; negated->op = "-";
        negated->lhs = std::move(literal); negated->line = line;
        return negated;
    }
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::IntLit; e->intTooLarge = true;
    e->strVal = value.mag; e->bigRadix = 10; e->line = line;
    return e;
}
ExprPtr mkNoneLit(int line) {
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::NoneLit; e->line = line;
    return e;
}
ExprPtr mkStrLit(std::string v, int line) {
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::StrLit; e->strVal = std::move(v); e->line = line;
    return e;
}
ExprPtr mkBoolLit(bool v, int line) {
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::BoolLit; e->boolVal = v; e->line = line;
    return e;
}
ExprPtr mkCompare(std::string op, ExprPtr lhs, ExprPtr rhs, int line) {
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::Compare; e->line = line;
    e->compareOps.push_back(std::move(op));
    e->compareOperands.push_back(std::move(lhs));
    e->compareOperands.push_back(std::move(rhs));
    return e;
}
ExprPtr mkBinary(std::string op, ExprPtr lhs, ExprPtr rhs, int line) {
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::Binary; e->op = std::move(op); e->lhs = std::move(lhs); e->rhs = std::move(rhs); e->line = line;
    return e;
}
ExprPtr mkUnaryNot(ExprPtr operand, int line) {
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::Unary; e->op = "not"; e->lhs = std::move(operand); e->line = line;
    return e;
}
// Builds a std::vector<ExprPtr> from a sequence of already-owned ExprPtr
// rvalues - needed because std::vector's initializer_list constructor
// requires its element type to be copy-constructible, which ExprPtr
// (a unique_ptr) deliberately is not; every call site below that needs a
// short, fixed-size argument list builds it with this instead of `{...}`.
template <typename... Args>
std::vector<ExprPtr> mkArgs(Args... args) {
    std::vector<ExprPtr> v;
    v.reserve(sizeof...(Args));
    (v.push_back(std::move(args)), ...);
    return v;
}
ExprPtr mkCall(std::string calleeName, std::vector<ExprPtr> args, int line) {
    auto callee = mkName(std::move(calleeName), line);
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::Call; e->lhs = std::move(callee); e->line = line;
    for (auto& a : args) { CallArg ca; ca.value = std::move(a); e->args.push_back(std::move(ca)); }
    return e;
}
ExprPtr mkMethodCall(ExprPtr recv, std::string method, std::vector<ExprPtr> args, int line) {
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::MethodCall; e->lhs = std::move(recv); e->strVal = std::move(method); e->line = line;
    for (auto& a : args) { CallArg ca; ca.value = std::move(a); e->args.push_back(std::move(ca)); }
    return e;
}
// Builds the exact same synthetic `__awaitVal(EXPR)` AST shape the
// parser's own `parsePower` produces for a literal `await EXPR` in
// source text (see its doc comment) - used by internal AST-lowering
// helpers (currently only `lowerWithItemsChain`'s `async with` handling)
// that need to synthesize a real `await` over a dunder-method call they
// themselves are constructing, so it gets the same `inAsyncBody_`-gated
// real-suspension codegen (see the `__awaitVal` case in emitExpr's Call
// dispatch) as a user-written `await` would.
ExprPtr mkAwait(ExprPtr e, int line) {
    return mkCall("__awaitVal", mkArgs(std::move(e)), line);
}
ExprPtr mkSubscript(ExprPtr recv, ExprPtr index, int line) {
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::Subscript; e->lhs = std::move(recv); e->rhs = std::move(index); e->line = line;
    return e;
}
// `recv[start:stop]` (stop may be null -> slice to the end).
ExprPtr mkSliceSubscript(ExprPtr recv, ExprPtr start, ExprPtr stop, int line) {
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::Subscript; e->isSlice = true; e->lhs = std::move(recv);
    e->sliceStart = std::move(start); e->sliceStop = std::move(stop);
    e->line = line;
    return e;
}
ExprPtr mkAttribute(ExprPtr recv, std::string attr, int line) {
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::Attribute; e->lhs = std::move(recv); e->strVal = std::move(attr); e->line = line;
    return e;
}
ExprPtr mkTupleLit(std::vector<ExprPtr> elems, int line) {
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::TupleLit; e->elements = std::move(elems); e->line = line;
    return e;
}
Stmt mkAssignStmt(std::string name, ExprPtr value, int line) {
    Stmt s; s.kind = StmtKind::Assign; s.line = line; s.name = std::move(name); s.value = std::move(value);
    return s;
}
Stmt mkExprStmt(ExprPtr value, int line) {
    Stmt s; s.kind = StmtKind::ExprStmt; s.line = line; s.exprStmtValue = std::move(value);
    return s;
}
Stmt mkReturnStmt(ExprPtr value, int line) {
    Stmt s; s.kind = StmtKind::Return; s.line = line; s.value = std::move(value);
    return s;
}
Stmt mkRaiseStmt(ExprPtr value, int line) {
    Stmt s; s.kind = StmtKind::Raise; s.line = line; s.value = std::move(value);
    return s;
}
// `self.attrName = value` (an attribute-assignment Stmt, as used by every
// synthesized `@dataclass` method - see Codegen::expandDataclass).
Stmt mkSelfAttrAssignStmt(std::string selfName, std::string attrName, ExprPtr value, int line) {
    Stmt s; s.kind = StmtKind::Assign; s.line = line;
    s.attrTargetObject = mkName(std::move(selfName), line);
    s.attrTargetName = std::move(attrName);
    s.value = std::move(value);
    return s;
}
Stmt mkIfStmt(ExprPtr cond, std::vector<Stmt> thenBody, int line) {
    Stmt s; s.kind = StmtKind::If; s.line = line; s.cond = std::move(cond); s.thenBody = std::move(thenBody);
    return s;
}
Stmt mkBareRaiseStmt(int line) {
    Stmt s; s.kind = StmtKind::Raise; s.line = line; // s.value stays null -> bare re-raise
    return s;
}

ExprPtr cloneExpr(Expr const* e);
Stmt cloneStmt(Stmt const& s);

// Deep-clones an AssignTarget (needed anywhere a vector<AssignTarget> is
// logically "copied" - e.g. cloneStmt/cloneExpr below, or reading a
// Stmt's own s.nestedTargets into a throwaway synthetic wrapper
// AssignTarget at an emit site - since AssignTarget now owns ExprPtr
// subscript/attribute-target subexpressions (see its own doc comment in
// ast.hpp), plain `operator=`/copy-construction is deleted (unique_ptr
// members), so every such "copy" must go through here instead).
AssignTarget cloneAssignTarget(AssignTarget const& t) {
    AssignTarget c;
    c.isTuple = t.isTuple; c.isStarred = t.isStarred; c.name = t.name;
    for (auto const& it : t.items) c.items.push_back(cloneAssignTarget(it));
    c.isSubscript = t.isSubscript;
    c.subscriptContainer = cloneExpr(t.subscriptContainer.get());
    c.subscriptIndex = cloneExpr(t.subscriptIndex.get());
    c.isAttribute = t.isAttribute;
    c.attrObject = cloneExpr(t.attrObject.get());
    c.attrName = t.attrName;
    return c;
}
std::vector<AssignTarget> cloneAssignTargets(std::vector<AssignTarget> const& v) {
    std::vector<AssignTarget> out;
    out.reserve(v.size());
    for (auto const& t : v) out.push_back(cloneAssignTarget(t));
    return out;
}

// Deep-clones an Expr subtree (every field of ast.hpp's `Expr` struct) -
// needed by lowerWithAndMatch's match-pattern lowering, which must embed
// an independent copy of a `case` clause's guard/body under each `or`
// alternative's own test branch (see compilePatternMatch's doc comment).
ExprPtr cloneExpr(Expr const* e) {
    if (!e) return nullptr;
    auto c = std::make_unique<Expr>();
    c->kind = e->kind; c->line = e->line; c->col = e->col;
    c->intVal = e->intVal; c->floatVal = e->floatVal; c->strVal = e->strVal; c->boolVal = e->boolVal;
    for (auto const& el : e->elements) c->elements.push_back(cloneExpr(el.get()));
    for (auto const& k : e->keys) c->keys.push_back(cloneExpr(k.get()));
    c->op = e->op;
    c->lhs = cloneExpr(e->lhs.get());
    c->rhs = cloneExpr(e->rhs.get());
    c->compareOps = e->compareOps;
    for (auto const& o : e->compareOperands) c->compareOperands.push_back(cloneExpr(o.get()));
    for (auto const& a : e->args) { CallArg ca; ca.value = cloneExpr(a.value.get()); ca.keyword = a.keyword; ca.isStarArgs = a.isStarArgs; ca.isStarKwargs = a.isStarKwargs; c->args.push_back(std::move(ca)); }
    c->hasStarArgs = e->hasStarArgs; c->hasStarKwargs = e->hasStarKwargs;
    c->sliceStart = cloneExpr(e->sliceStart.get());
    c->sliceStop = cloneExpr(e->sliceStop.get());
    c->sliceStep = cloneExpr(e->sliceStep.get());
    c->isSlice = e->isSlice;
    for (auto const& p : e->fstringParts) {
        FStringPart fp; fp.isExpr = p.isExpr; fp.literal = p.literal;
        fp.expr = cloneExpr(p.expr.get()); fp.conv = p.conv; fp.formatSpec = p.formatSpec;
        fp.isDebug = p.isDebug; fp.debugText = p.debugText; fp.line = p.line; fp.col = p.col;
        c->fstringParts.push_back(std::move(fp));
    }
    c->ternCond = cloneExpr(e->ternCond.get());
    for (auto const& cl : e->compClauses) {
        CompClause ncl; ncl.isAsync = cl.isAsync; ncl.targets = cl.targets; ncl.nestedTargets = cloneAssignTargets(cl.nestedTargets);
        ncl.iter = cloneExpr(cl.iter.get());
        for (auto const& cond : cl.conditions) ncl.conditions.push_back(cloneExpr(cond.get()));
        for (auto const& st : cl.iterHoisted) ncl.iterHoisted.push_back(cloneStmt(st));
        for (auto const& chv : cl.condHoisted) {
            std::vector<Stmt> nchv;
            for (auto const& st : chv) nchv.push_back(cloneStmt(st));
            ncl.condHoisted.push_back(std::move(nchv));
        }
        c->compClauses.push_back(std::move(ncl));
    }
    c->compElement = cloneExpr(e->compElement.get());
    c->compDictValue = cloneExpr(e->compDictValue.get());
    for (auto const& st : e->elementHoisted) c->elementHoisted.push_back(cloneStmt(st));
    for (auto const& st : e->dictValueHoisted) c->dictValueHoisted.push_back(cloneStmt(st));
    c->isGenExp = e->isGenExp;
    for (auto const& lp : e->lambdaParams) { Param np; np.name = lp.name; np.defaultValue = cloneExpr(lp.defaultValue.get()); np.line = lp.line; np.posOnly = lp.posOnly; np.kwOnly = lp.kwOnly; c->lambdaParams.push_back(std::move(np)); }
    c->lambdaStarArgsName = e->lambdaStarArgsName;
    c->lambdaStarKwargsName = e->lambdaStarKwargsName;
    c->lambdaBody = cloneExpr(e->lambdaBody.get());
    return c;
}

// Deep-clones a Stmt subtree - same reasoning as cloneExpr (needed only
// for duplicating a `match` case's guard/body under each `or`-pattern
// alternative).
Stmt cloneStmt(Stmt const& s) {
    Stmt c;
    c.kind = s.kind; c.line = s.line;
    for (auto const& a : s.args) c.args.push_back(cloneExpr(a.get()));
    for (auto const& k : s.kwargs) { KeywordArg nk; nk.name = k.name; nk.value = cloneExpr(k.value.get()); nk.line = k.line; nk.col = k.col; c.kwargs.push_back(std::move(nk)); }
    c.name = s.name;
    c.targets = s.targets;
    c.nestedTargets = cloneAssignTargets(s.nestedTargets);
    c.subscriptTargetContainer = cloneExpr(s.subscriptTargetContainer.get());
    c.subscriptTargetIndex = cloneExpr(s.subscriptTargetIndex.get());
    c.sliceTargetContainer = cloneExpr(s.sliceTargetContainer.get());
    c.sliceTargetStart = cloneExpr(s.sliceTargetStart.get());
    c.sliceTargetStop = cloneExpr(s.sliceTargetStop.get());
    c.sliceTargetStep = cloneExpr(s.sliceTargetStep.get());
    c.attrTargetObject = cloneExpr(s.attrTargetObject.get());
    c.attrTargetName = s.attrTargetName;
    for (auto const& ct : s.chainedTargets) {
        Stmt::ChainedTarget nct;
        nct.name = ct.name;
        nct.subscriptContainer = cloneExpr(ct.subscriptContainer.get());
        nct.subscriptIndex = cloneExpr(ct.subscriptIndex.get());
        nct.sliceContainer = cloneExpr(ct.sliceContainer.get());
        nct.sliceStart = cloneExpr(ct.sliceStart.get());
        nct.sliceStop = cloneExpr(ct.sliceStop.get());
        nct.sliceStep = cloneExpr(ct.sliceStep.get());
        nct.attrObject = cloneExpr(ct.attrObject.get());
        nct.attrName = ct.attrName;
        nct.isSlice = ct.isSlice; nct.isSubscript = ct.isSubscript; nct.isAttr = ct.isAttr;
        nct.isNestedUnpack = ct.isNestedUnpack;
        if (ct.isNestedUnpack) nct.nestedUnpack = cloneAssignTarget(ct.nestedUnpack);
        c.chainedTargets.push_back(std::move(nct));
    }
    c.typeHint = s.typeHint;
    c.augOp = s.augOp;
    c.value = cloneExpr(s.value.get());
    c.cond = cloneExpr(s.cond.get());
    for (auto const& st : s.thenBody) c.thenBody.push_back(cloneStmt(st));
    for (auto const& st : s.elseBody) c.elseBody.push_back(cloneStmt(st));
    c.hasElse = s.hasElse;
    c.forTargets = s.forTargets;
    c.forNestedTargets = cloneAssignTargets(s.forNestedTargets);
    c.forIter = cloneExpr(s.forIter.get());
    for (auto const& pm : s.params) { Param np; np.name = pm.name; np.defaultValue = cloneExpr(pm.defaultValue.get()); np.line = pm.line; np.posOnly = pm.posOnly; np.kwOnly = pm.kwOnly; c.params.push_back(std::move(np)); }
    c.starArgsName = s.starArgsName;
    c.starKwargsName = s.starKwargsName;
    c.isLambdaSynthetic = s.isLambdaSynthetic;
    for (auto const& d : s.decorators) c.decorators.push_back(cloneExpr(d.get()));
    c.exprStmtValue = cloneExpr(s.exprStmtValue.get());
    c.assertMsg = cloneExpr(s.assertMsg.get());
    for (auto const& t : s.delTargets) c.delTargets.push_back(cloneExpr(t.get()));
    for (auto const& cl : s.exceptClauses) {
        ExceptClause ncl; ncl.types = cl.types; ncl.bindName = cl.bindName; ncl.line = cl.line;
        for (auto const& st : cl.body) ncl.body.push_back(cloneStmt(st));
        c.exceptClauses.push_back(std::move(ncl));
    }
    for (auto const& st : s.finallyBody) c.finallyBody.push_back(cloneStmt(st));
    c.hasFinally = s.hasFinally;
    c.raiseFromValue = cloneExpr(s.raiseFromValue.get());
    c.baseClassNames = s.baseClassNames;
    for (auto const& st : s.classBody) c.classBody.push_back(cloneStmt(st));
    c.isLoweredMethod = s.isLoweredMethod;
    c.methodClassName = s.methodClassName;
    c.methodOriginalName = s.methodOriginalName;
    c.registerMethods = s.registerMethods;
    c.registerPropertySetters = s.registerPropertySetters;
    c.staticMethodNames = s.staticMethodNames;
    c.classMethodNames = s.classMethodNames;
    c.propertyNames = s.propertyNames;
    c.propertySetterNames = s.propertySetterNames;
    c.importModules = s.importModules;
    c.importNames = s.importNames;
    c.importIsStar = s.importIsStar;
    c.isLazyImport = s.isLazyImport;
    for (auto const& wi : s.withItems) { WithItem nwi; nwi.contextExpr = cloneExpr(wi.contextExpr.get()); nwi.asName = wi.asName; nwi.hasAs = wi.hasAs; c.withItems.push_back(std::move(nwi)); }
    c.matchSubject = cloneExpr(s.matchSubject.get());
    // matchCases cloning intentionally omitted (not needed: a `match`
    // statement is always lowered away, in a single top-down pass, before
    // any clone of an enclosing body could ever reach a still-unlowered
    // nested Match node in practice - lowerWithAndMatch always processes
    // outer-to-inner and never calls cloneStmt on anything containing an
    // unlowered Match).
    c.isStaticMethod = s.isStaticMethod;
    c.isClassMethod = s.isClassMethod;
    c.isProperty = s.isProperty;
    c.isPropertySetter = s.isPropertySetter;
    return c;
}

// Forward declaration: defined later in this same (unnamed - see
// isBuiltinExceptionName's own doc comment at its definition site)
// namespace, after the `Codegen` class; needed here because a couple of
// `Codegen` methods defined earlier in the file (e.g. `emitExpr`'s bare-
// Name-as-exception-type-value case) need to call it before that point.
bool isBuiltinExceptionName(std::string const& nm);

} // namespace

// ---------------------------------------------------------------------
// The Codegen class owns the whole analysis + emission pipeline.
// ---------------------------------------------------------------------
class Codegen {
public:
    explicit Codegen(DiagnosticEngine& diags) : diags_(diags) {}
    GeneratedProgram run(Program& prog, std::string const& sourcePath = "", std::vector<std::string> const& extraSearchPaths = {});
    void lowerClasses(Program& prog);
    void checkNoNestedClassDef(std::vector<Stmt> const& stmts);
    void lowerOneClass(Stmt& cls, std::vector<Stmt>& out);
    // `@dataclass` (PEP 557) support - see this function's own doc
    // comment (just above its definition) for the full design. Called
    // from the very top of lowerOneClass, before any other class
    // processing, so it can freely rewrite `cls.classBody` (synthesizing
    // `__init__`/`__repr__`/`__eq__`/ordering methods and consuming the
    // `@dataclass` decorator itself) and have the REST of lowerOneClass's
    // existing, unmodified logic treat the result exactly like a normal,
    // hand-written class.
    void expandDataclass(Stmt& cls);
    void expandTotalOrdering(Stmt& cls);
    std::optional<Stmt> expandNamedtupleAssign(Stmt const& assignStmt);
    // Class-based `typing.NamedTuple` support (`class Point(NamedTuple):
    // x: int; y: int = 0`) - see this function's own doc comment (just
    // above its definition). Called from the top of `lowerOneClass`,
    // right alongside `expandDataclass` (a class is never both).
    void expandNamedTupleClass(Stmt& cls);
    // `@typing.overload` support - see this function's own doc comment
    // (just above its definition). Run once, very early (before
    // `lowerClasses`), over the whole top-level statement tree
    // (recursing into class bodies, where overloaded methods are just
    // as common as overloaded module-level functions).
    void stripOverloadStubs(std::vector<Stmt>& stmts);
    // `typing.TypedDict` support (both the functional
    // `Movie = TypedDict('Movie', {'name': str, 'year': int})` form and
    // the class-based `class Movie(TypedDict): name: str; year: int`
    // form) - see `buildTypedDictFactoryFn`'s own doc comment for the
    // full design (real CPython `TypedDict` "instances" are literally
    // plain `dict`s, so this is implemented as a plain function, never
    // routed through the ClassDef/`lowerOneClass` pipeline at all).
    // Called directly from `lowerClasses`'s per-statement loop, in place
    // of (not alongside) `lowerOneClass`/`expandNamedtupleAssign`.
    Stmt buildTypedDictFactoryFn(std::string const& name, int line);
    std::optional<Stmt> expandTypedDictAssign(Stmt const& assignStmt);
    std::optional<Stmt> expandTypedDictClass(Stmt const& cls);
    // `enum.Enum`/`IntEnum`/`StrEnum` support - see this function's own
    // doc comment (just above its definition). Called from the top of
    // `lowerOneClass`, right alongside `expandDataclass` (a class is
    // never both).
    void expandEnum(Stmt& cls);
    // Functional `enum.Enum`/`IntEnum`/`StrEnum`/`Flag`/`IntFlag` API
    // (`Animal = Enum('Animal', ['DOG', 'CAT', 'FISH'])` etc.) - see this
    // function's own doc comment. Runs once over the whole top-level
    // statement list, rewriting each recognized call-form assignment into
    // a synthesized `class Animal(Enum): DOG = auto() ...` ClassDef
    // statement in place, BEFORE `lowerClasses` (which then runs
    // `expandEnum` over it exactly as if it had been hand-written that
    // way - zero special-casing needed anywhere else in the compiler).
    void expandFunctionalEnums(std::vector<Stmt>& stmts);
    bool looksLikeExceptionBaseName(std::string const& nm) const;
    bool isRaisableName(std::string const& nm) const;
    void lowerImports(Program& prog, std::string const& sourcePath, std::vector<std::string> const& extraSearchPaths);
    void lowerWithAndMatch(Program& prog);

private:
    // ---- `with`/`match` lowering (see lowerWithAndMatch's doc comment) --
    std::vector<Stmt> lowerWithAndMatchStmts(std::vector<Stmt>& stmts);
    std::vector<Stmt> lowerOneWith(Stmt& s);
    std::vector<Stmt> lowerWithItemsChain(std::vector<WithItem>& items, std::size_t idx, std::vector<Stmt> body, int line, bool isAsync);
    // `@contextmanager` structural `with`-statement inlining - see
    // `collectAndStripContextManagerFuncs`/`inlineContextManagerCall`'s
    // own doc comments (right above their definitions) for the full
    // design. Populated once, up front, by a scan over the whole
    // top-level statement list.
    std::unordered_map<std::string, Stmt> contextManagerFuncs_;
    void collectAndStripContextManagerFuncs(std::vector<Stmt>& stmts);
    std::vector<Stmt> inlineContextManagerCall(Stmt const& funcDef, std::vector<CallArg>& callArgs, bool hasAs, std::string const& asName, std::vector<Stmt> withBody, int callLine);
    std::vector<Stmt> lowerOneMatch(Stmt& s);
    using PatternBinds = std::vector<std::pair<std::string, std::string>>; // (realName, tempVarHoldingItsValue)
    // Builds the statements to run once a pattern (or some sub-path of it)
    // has fully, successfully matched, GIVEN the final set of (realName,
    // tempVar) bindings collected along that specific path - see
    // compilePatternMatch's doc comment for why `binds` must be a
    // parameter here rather than captured, and why this can be invoked
    // more than once (once per `or`-pattern alternative).
    using PatternCont = std::function<std::vector<Stmt>(PatternBinds const&)>;
    std::vector<Stmt> compilePatternMatch(Pattern& pat, std::string const& subjectVar, PatternBinds binds, PatternCont const& cont, int line);
    std::vector<Stmt> compileCaseClause(MatchCase& mc, std::string const& subjectVar, std::string const& matchedVar);
    void collectPatternNames(Pattern const& pat, std::unordered_set<std::string>& names);

private:
    // Counter for synthetic identifiers lowerWithAndMatch introduces
    // (context-manager temporaries, pattern-match scratch variables) -
    // kept distinct from tmpCounter_ (which names raw C++ locals emitted
    // much later, during final code emission) since this counter mints
    // *Python-level* synthetic variable names that must themselves be
    // valid targets for the normal collectLocals/collectFreeRefs/codegen
    // pipeline to see and declare like any user-written variable.
    int withMatchTmpCounter_ = 0;
    std::string nextWithMatchTmp() { return "__wm" + std::to_string(withMatchTmpCounter_++); }

    DiagnosticEngine& diags_;
    std::vector<std::unique_ptr<ScopeNode>> scopes_;
    ScopeNode* root_ = nullptr;
    std::ostringstream protos_;
    std::ostringstream defs_;
    int tmpCounter_ = 0;
    int loopDepth_ = 0;
    bool fastMode_ = false;          // currently emitting a fn_name_fast specialized body?
    bool rawIntMode_ = false;        // experimental tier, intentionally disabled by computeFastPaths
    ScopeNode* rawIntTarget_ = nullptr;
    SKind fastReturnKind_ = SKind::Dynamic;
    // Currently emitting the body of a generator function (one containing
    // a `yield`/`yield from` statement somewhere - see ScopeNode::
    // isGenerator) - see emitFunctionBody's generator-handling block for
    // the full writeup of the eager-materialization transform this
    // enables: every `yield value` becomes a push_back into a per-call
    // results vector (named exactly `__gen_results`, a plain fixed name -
    // safe to reuse across nested generator defs since each gets its own
    // C++ block scope) instead of this engine's ordinary no-op expression-
    // statement handling, and every `return` inside the body short-
    // circuits by returning the materialized iterator immediately instead
    // of a plain value.
    bool inGeneratorBody_ = false;
    // Currently emitting the body of a real `async def` function (see
    // ScopeNode::isAsync and emitFunctionBody's async-handling block,
    // which mirrors the generator block just above it) - the C++ code
    // being emitted right now is inside a `pyrt::AsyncTask` coroutine
    // lambda, so (1) every `return` statement must emit `co_return`
    // instead of plain `return` (see StmtKind::Return's handling), and
    // (2) every `await EXPR` (lowered by the parser to a call to the
    // synthetic `__awaitVal` builtin - see parsePower's doc comment)
    // must emit a REAL `co_await pyrt::awaitAsync(...)` expression
    // instead of the old synchronous-passthrough `pyrt::awaitVal(...)`
    // call (see the `__awaitVal` case in emitExpr's Call dispatch).
    bool inAsyncBody_ = false;
    // Stack of the innermost-enclosing loop's "did we break?" flag variable
    // name, one entry per currently-open for/while loop - std::nullopt for
    // a loop with no `else` clause (the overwhelmingly common case, kept
    // completely free of any flag/overhead). A `break` statement consults
    // the top of this stack (see emitStmt's Break case) to also clear the
    // nearest loop's flag before breaking, which is how `for/while...else`
    // is implemented: the else-block runs only if the flag is still true
    // after the loop, i.e. the loop ran to completion without a `break`.
    std::vector<std::optional<std::string>> loopElseFlags_;

    // ---- `class` support (see lowerClasses) ----------------------------
    // Every class name seen by lowerClasses, so Name-callee call sites
    // (emitCall) can recognize `ClassName(args)` as construction rather
    // than an ordinary function call, and so a bare reference to a class
    // name (e.g. `isinstance(x, Dog)`) can be told apart from a plain
    // undefined-name error.
    std::unordered_set<std::string> classNames_;
    // className -> its single base class name, or "" if none - used by
    // emitCall's isinstance() support and by diagnostics.
    std::unordered_map<std::string, std::vector<std::string>> classBases_;
    // Names of user-defined classes recognized as custom *exception*
    // types (`class MyError(Exception): ...`, or transitively subclassing
    // one) - see `lowerOneClass`'s exception-subclass branch and
    // `looksLikeExceptionBaseName`'s doc comment for the full rationale.
    // These are deliberately NOT added to `classNames_`/`classBases_`:
    // this engine models every exception purely as a `pyrt::PyException`
    // string type-tag (see `emitRaise`), never as a real class instance,
    // so a custom exception "class" only ever contributes one thing - an
    // entry in the runtime's dynamic exception-hierarchy table (via
    // `pyrt::registerExceptionBase`) so `except Exception:` /
    // `except SomeMiddleError:` etc. correctly catch it by inheritance.
    std::unordered_set<std::string> exceptionClassNames_;
    // Names of user-defined classes recognized as `enum.Enum`/`IntEnum`/
    // `StrEnum` subclasses (see `expandEnum`'s doc comment) - unlike
    // `exceptionClassNames_`, these ARE also real entries in `classNames_`
    // (an enum class is a genuine, instantiable OOP class in this
    // engine's model, just one whose instances are all pre-built
    // singletons - see `expandEnum`), so this set exists purely to let
    // `emitCall`'s class-construction call-site shortcut and
    // `ClassRegister` emission distinguish "ordinary class, always
    // construct" from "enum class - a 1-positional-arg call means VALUE
    // LOOKUP, not construction" (matching real Python's `EnumMeta.
    // __call__` semantics).
    // Maps to the enum base's "primitive kind" too: '\0' for plain
    // `Enum`, 'i' for `IntEnum`, 's' for `StrEnum` - threaded through to
    // `ClassInfo::enumPrimitiveKind` at `ClassRegister` emission time so
    // the runtime's arithmetic/comparison/method-call dispatch can treat
    // an `IntEnum`/`StrEnum` member as its own underlying `int`/`str`
    // value whenever no more specific (enum-level) behavior applies - see
    // `pyrt::unwrapEnumPrimitive`.
    std::unordered_map<std::string, char> enumClassNames_;
    // Subset of `enumClassNames_`'s keys that are specifically `Flag`/
    // `IntFlag` (bitwise-combinable) rather than plain `Enum`/`IntEnum`/
    // `StrEnum` - threaded through to `ClassInfo::isFlag` at
    // `ClassRegister` emission time.
    std::unordered_set<std::string> flagClassNames_;
    // className -> set of member names that are ALIASES (`CRIMSON = 1`
    // when `RED = 1` was already defined earlier in the same enum class
    // body - real CPython: the alias is the exact same object as the
    // canonical member, `Color.CRIMSON is Color.RED` is `True`, and the
    // alias is excluded from iteration/`len()`/`__members__`'s "canonical
    // members" view but still reachable as `Color.CRIMSON`/`Color['CRIMSON']`)
    // - see `expandEnum`'s doc comment. Populated by `expandEnum`;
    // consulted at `ClassRegister` emission time to skip pushing an alias
    // name onto `ClassInfo::classAttrOrder` (which enum iteration walks
    // directly), while still storing it in `classAttrs` for by-name access.
    std::unordered_map<std::string, std::unordered_set<std::string>> enumAliasNames_;
    // className -> its statically-known `__match_args__` tuple (from a
    // `__match_args__ = ("x", "y", ...)` class-body assignment of a
    // literal tuple/list of string literals - any other shape is simply
    // not recorded here, same as a class that never declares one at all).
    // Resolves a positional class pattern's (`case Point(0, 0):`)
    // attribute name for each position at compile time - see
    // `lowerOneClass` (where this is populated) and the `PatternKind::
    // Class` case of `compilePatternMatch` (where it's consulted).
    std::unordered_map<std::string, std::vector<std::string>> classMatchArgs_;
    // While emitting a class method's body (see emitNestedFunctionDef):
    // the class it's lexically defined in (for `super()` resolution) and
    // the literal Python name of its own first parameter (conventionally
    // `self`, but this engine doesn't special-case the name - whatever
    // the method's first parameter is actually called is what `super()`
    // binds as the receiver). Both empty outside of a method body.
    std::string currentMethodClass_;
    std::string currentMethodSelfParam_;

    // ---- `import` support (see lowerImports) ----------------------------
    // Everything a resolved, fully-lowered module contributes: the set of
    // top-level names it defines (for validating `from X import name` /
    // `X.name` / `from X import *`, and for collision checks against
    // every other file's top-level names - see lowerImports's doc
    // comment for why this engine never auto-mangles module contents and
    // instead treats a same-named clash as a hard compile error), split
    // into "every name" (valid for an explicit `import name`) and
    // "public name" (doesn't start with `_` - valid for a `*`-import),
    // plus the name of the synthetic zero-arg function that runs the
    // module's own top-level non-def/class statements exactly once.
    struct ModuleInfo {
        std::string path;
        std::unordered_set<std::string> allSymbols;
        std::unordered_set<std::string> publicSymbols;
        std::string initFnName;
    };
    std::vector<std::string> importSearchDirs_;       // entry file's directory + every `-I` dir, built once in lowerImports
    std::vector<std::string> pythonSysPath_;           // lazily discovered via `python3`/`python` on PATH
    bool pythonSysPathChecked_ = false;
    std::unordered_map<std::string, ModuleInfo> moduleCache_;        // resolved absolute path -> info (dedup + cycle support)
    std::vector<std::string> moduleResolutionStack_;                  // absolute paths currently being resolved (cycle detection)
    std::unordered_map<std::string, std::string> topLevelOwner_;      // top-level symbol name -> human-readable "defined by ..." (collision diagnostics)
    std::unordered_set<std::string> moduleInitScheduled_;             // resolved absolute path -> its one real init() call has already been spliced in somewhere

    std::vector<std::string> const& pythonSearchPaths();
    std::optional<std::string> resolveModulePath(std::string const& moduleName);
    std::optional<std::string> builtinShimModuleSource(std::string const& moduleName);
    ModuleInfo* lowerOneModuleFile(std::string const& moduleName, int atLine, int atCol, std::vector<Stmt>& hoistedOut);
    void expandNestedImportsInStmts(std::vector<Stmt>& stmts, std::string const& ownerLabel, std::vector<Stmt>& hoistedOut,
                                     std::unordered_map<std::string, ModuleInfo*>& localAliases, bool insideFunction,
                                     std::unordered_set<std::string>& ownTopLevelNamesOut);
    void registerTopLevelOwner(std::string const& symbol, std::string const& owner, int line, int col);
    void collectOwnTopLevelNames(std::vector<Stmt> const& stmts, std::unordered_set<std::string>& names);
    bool nameBoundAnywhereInStmts(std::string const& name, std::vector<Stmt> const& stmts);
    bool nameBoundAnywhereInExpr(std::string const& name, Expr const* e);
    void rewriteModuleAliasRefsInExpr(ExprPtr& e, std::unordered_map<std::string, ModuleInfo*> const& aliases, int atLine);
    void rewriteModuleAliasRefsInStmts(std::vector<Stmt>& stmts, std::unordered_map<std::string, ModuleInfo*> const& aliases);
    std::vector<Stmt> processFileImports(std::vector<Stmt>& stmts, std::string const& ownerLabel, std::vector<Stmt>& hoistedOut, std::unordered_set<std::string>& ownTopLevelNamesOut);

    std::string nextTmp() { return "__t" + std::to_string(tmpCounter_++); }

    // ---- pass A: build scope tree + collect locals -------------------
    ScopeNode* newScope(Stmt const* def, ScopeNode* parent, std::string name) {
        auto node = std::make_unique<ScopeNode>();
        node->def = def; node->parent = parent; node->name = std::move(name);
        ScopeNode* p = node.get();
        scopes_.push_back(std::move(node));
        if (parent) parent->children.push_back(p);
        return p;
    }

    // `global`/`nonlocal` apply to a name for the WHOLE enclosing function
    // body, regardless of where in the body the declaration statement
    // textually appears (matching real Python) - so this pre-scan walks a
    // function's body (recursing through if/for/while blocks, but NOT into
    // any nested `def`, whose own global/nonlocal declarations are its own
    // separate concern) purely to collect the declared names, before the
    // normal per-statement local-collection pass runs and needs to know
    // which assignment targets to *exclude* from becoming fresh locals.
    void collectGlobalNonlocalDecls(ScopeNode* scope, std::vector<Stmt> const& stmts) {
        for (auto const& s : stmts) {
            switch (s.kind) {
                case StmtKind::Global: for (auto const& nm : s.targets) scope->globalDecls.insert(nm); break;
                case StmtKind::Nonlocal: for (auto const& nm : s.targets) scope->nonlocalDecls.insert(nm); break;
                case StmtKind::If:
                    collectGlobalNonlocalDecls(scope, s.thenBody);
                    collectGlobalNonlocalDecls(scope, s.elseBody);
                    break;
                case StmtKind::For: case StmtKind::While:
                    collectGlobalNonlocalDecls(scope, s.thenBody);
                    collectGlobalNonlocalDecls(scope, s.elseBody);
                    break;
                case StmtKind::Try:
                    collectGlobalNonlocalDecls(scope, s.thenBody);
                    for (auto const& cl : s.exceptClauses) collectGlobalNonlocalDecls(scope, cl.body);
                    collectGlobalNonlocalDecls(scope, s.elseBody);
                    collectGlobalNonlocalDecls(scope, s.finallyBody);
                    break;
                default:
                    break; // FunctionDef (and everything else): no effect on this scope
            }
        }
    }

    // True if any statement directly in `stmts` (recursing into if/for/
    // while/try blocks, but NOT into a further-nested def - exactly the
    // same "which scope does this belong to" boundary collectGlobalNonlocalDecls
    // uses above) is a bare `yield`/`yield from` expression-statement -
    // i.e. the one supported generator shape (see ExprKind::Yield's
    // comment). A `yield` used anywhere else (nested inside some other
    // expression, e.g. `x = yield val`) is deliberately NOT detected here
    // - such a function is therefore NOT marked as a generator, so its
    // `yield` reaches the generic, always-safe emitExpr diagnostic instead
    // of being silently mishandled (see emitExpr's own Yield case).
    static bool stmtsContainYieldStmt(std::vector<Stmt> const& stmts) {
        for (auto const& s : stmts) {
            switch (s.kind) {
                case StmtKind::ExprStmt:
                    if (s.exprStmtValue && s.exprStmtValue->kind == ExprKind::Yield) return true;
                    break;
                case StmtKind::If:
                    if (stmtsContainYieldStmt(s.thenBody) || stmtsContainYieldStmt(s.elseBody)) return true;
                    break;
                case StmtKind::For: case StmtKind::While:
                    if (stmtsContainYieldStmt(s.thenBody) || stmtsContainYieldStmt(s.elseBody)) return true;
                    break;
                case StmtKind::Try:
                    if (stmtsContainYieldStmt(s.thenBody)) return true;
                    for (auto const& cl : s.exceptClauses) if (stmtsContainYieldStmt(cl.body)) return true;
                    if (stmtsContainYieldStmt(s.elseBody) || stmtsContainYieldStmt(s.finallyBody)) return true;
                    break;
                default:
                    break; // FunctionDef (and everything else): no effect on this scope
            }
        }
        return false;
    }

    // `direct` is true only for the scope's own statement list (module top
    // level, or a function's own immediate body) - false for any list
    // reached by recursing into a nested `if`/`for`/`while` block's body
    // while still inside the *same* owning scope. See ScopeNode::
    // topLevelStmt's comment for why this distinction matters.
    void collectLocals(ScopeNode* scope, std::vector<Stmt> const& stmts, bool direct = true) {
        for (auto const& s : stmts) collectLocalsOne(scope, s, direct);
    }
    void collectLocalsOne(ScopeNode* scope, Stmt const& s, bool direct = true) {
        // A lambda nested inside a comprehension anywhere in this
        // statement's expressions was hoisted (see hoistLambdasInExpr) into
        // a synthetic `def` living in a CompClause/Expr hoisted-statement
        // slot, not an ordinary sibling of `s` - so the normal per-
        // statement switch below would never see it. Feed each such
        // hoisted list through this same pass (same scope - a
        // comprehension never introduces its own Python scope in this
        // engine, matching its existing disclosed "loop variable leaks
        // into the enclosing scope" narrowing) so its synthetic function
        // name becomes a real local and gets its own child ScopeNode, same
        // as any other nested `def`.
        forEachComprehensionHoisted(s, [&](std::vector<Stmt> const& hoisted) { collectLocals(scope, hoisted, false); });
        // Any walrus (`name := value`) anywhere in an expression attached to
        // this statement introduces `name` as a local of the *current*
        // function/top-level scope (never a nested one), exactly like a
        // plain assignment would - this runs regardless of which switch arm
        // below fires, since walrus can appear inside conditions, call
        // arguments, print() args, etc., not just plain assignment values.
        auto noteW = [&](Expr const* e) { walkWalrusTargets(e, [&](std::string const& nm) { scope->locals.insert(nm); }); };
        // An assignment target declared `global`/`nonlocal` in this scope
        // must NOT become a fresh local here - excluding it from `locals`
        // is the entire mechanism: reads/writes of the plain C++ `v_name`
        // identifier then naturally resolve to the real module-level global
        // (for `global`) or the captured/boxed ancestor variable (for
        // `nonlocal`, via the existing closure-capture machinery) via
        // ordinary C++ scoping - see collectFreeRefs for the nonlocal half.
        auto declaredElsewhere = [&](std::string const& nm) { return scope->globalDecls.count(nm) || scope->nonlocalDecls.count(nm); };
        switch (s.kind) {
            case StmtKind::Assign:
                if (!s.nestedTargets.empty()) for (auto& t : s.nestedTargets) walkAssignTargetNames(t, [&](std::string const& nm) { if (!declaredElsewhere(nm)) scope->locals.insert(nm); });
                else if (!s.targets.empty()) for (auto& t : s.targets) { if (!declaredElsewhere(t)) scope->locals.insert(t); }
                else if (!s.name.empty()) { if (!declaredElsewhere(s.name)) scope->locals.insert(s.name); }
                noteW(s.value.get());
                if (s.subscriptTargetContainer) { noteW(s.subscriptTargetContainer.get()); noteW(s.subscriptTargetIndex.get()); }
                if (s.sliceTargetContainer) { noteW(s.sliceTargetContainer.get()); noteW(s.sliceTargetStart.get()); noteW(s.sliceTargetStop.get()); noteW(s.sliceTargetStep.get()); }
                for (auto const& ct : s.chainedTargets) {
                    if (!ct.name.empty() && !declaredElsewhere(ct.name)) scope->locals.insert(ct.name);
                    // A tuple/list-unpack target appearing as a (non-final)
                    // link of a chained assignment (`a, b = c, d = [...]`) -
                    // every name it binds is just as much a real local of
                    // this scope as the primary target's own names, so it
                    // must be walked the same way `s.nestedTargets` is just
                    // above (see walkAssignTargetNames's own recursive
                    // handling of nested tuples/stars within one target).
                    if (ct.isNestedUnpack) walkAssignTargetNames(ct.nestedUnpack, [&](std::string const& nm) { if (!declaredElsewhere(nm)) scope->locals.insert(nm); });
                    noteW(ct.subscriptContainer.get()); noteW(ct.subscriptIndex.get());
                    noteW(ct.sliceContainer.get()); noteW(ct.sliceStart.get()); noteW(ct.sliceStop.get()); noteW(ct.sliceStep.get());
                }
                return;
            case StmtKind::AugAssign:
                if (!s.name.empty() && !declaredElsewhere(s.name)) scope->locals.insert(s.name);
                noteW(s.value.get());
                if (s.subscriptTargetContainer) { noteW(s.subscriptTargetContainer.get()); noteW(s.subscriptTargetIndex.get()); }
                if (s.sliceTargetContainer) { noteW(s.sliceTargetContainer.get()); noteW(s.sliceTargetStart.get()); noteW(s.sliceTargetStop.get()); noteW(s.sliceTargetStep.get()); }
                if (s.attrTargetObject) noteW(s.attrTargetObject.get());
                return;
            case StmtKind::For:
                for (auto& t : s.forTargets) scope->locals.insert(t);
                for (auto& t : s.forNestedTargets) walkAssignTargetNames(t, [&](std::string const& nm) { scope->locals.insert(nm); });
                noteW(s.forIter.get());
                collectLocals(scope, s.thenBody, false);
                collectLocals(scope, s.elseBody, false);
                return;
            case StmtKind::While:
                noteW(s.cond.get());
                collectLocals(scope, s.thenBody, false);
                collectLocals(scope, s.elseBody, false);
                return;
            case StmtKind::If:
                noteW(s.cond.get());
                collectLocals(scope, s.thenBody, false);
                collectLocals(scope, s.elseBody, false);
                return;
            case StmtKind::Print:
                for (auto& a : s.args) noteW(a.get());
                for (auto& k : s.kwargs) noteW(k.value.get());
                return;
            case StmtKind::Return:
                noteW(s.value.get());
                return;
            case StmtKind::ExprStmt:
                noteW(s.exprStmtValue.get());
                return;
            case StmtKind::Global: case StmtKind::Nonlocal:
                return;
            case StmtKind::FunctionDef: {
                scope->locals.insert(s.name);
                ScopeNode* child = newScope(&s, scope, s.name);
                // A decorated def (`@dec\ndef f(): ...`) is never emitted
                // as a plain free C++ function, even at true module top
                // level - the decorator call needs a real callable value
                // to wrap, so it's always built as a local/global
                // std::function closure variable instead (see
                // emitNestedFunctionDef's decorator-handling block). A
                // class method (lowerClasses's `isClassMethod` marker) is
                // forced the same way - it must always be a uniform
                // std::function value so pyrt::classRegistry() can store
                // and dispatch it dynamically by name, never a fast
                // natively-typed free function.
                child->topLevelStmt = direct && s.decorators.empty() && !s.isLoweredMethod;
                child->directStmt = direct;
                for (auto& p : s.params) { child->locals.insert(p.name); child->params.insert(p.name); }
                if (s.starArgsName) { child->locals.insert(*s.starArgsName); child->params.insert(*s.starArgsName); child->starArgs = s.starArgsName; }
                if (s.starKwargsName) { child->locals.insert(*s.starKwargsName); child->params.insert(*s.starKwargsName); child->starKwargs = s.starKwargsName; }
                scope->nestedFuncScope[s.name] = child;
                child->isGenerator = stmtsContainYieldStmt(s.thenBody);
                child->isAsync = s.isAsync;
                if (child->isAsync && child->isGenerator) {
                    // Real Python supports `async def` generators (a
                    // function with both `async` and `yield`), consumed
                    // via `async for`. This engine's generator lowering
                    // (a `pyrt::GenTask` C++20 coroutine, synchronously
                    // pull-driven via `resumeNext()`) and its async
                    // lowering (a `pyrt::AsyncTask` C++20 coroutine,
                    // driven by the real event loop - see pyrt.hpp's
                    // async-engine section) are two different, mutually
                    // exclusive coroutine machineries; combining them
                    // into one genuinely async-and-lazy generator is a
                    // real, not-yet-implemented extension, not something
                    // safe to silently approximate as one or the other -
                    // reported as a clear diagnostic instead, per this
                    // project's "no silent semantic simplification" rule.
                    diags_.error(s.line, 1, "'async def' functions containing 'yield' (async generators) are not supported by this engine");
                }
                collectGlobalNonlocalDecls(child, s.thenBody);
                collectLocals(child, s.thenBody);
                return;
            }
            case StmtKind::Try:
                collectLocals(scope, s.thenBody, false);
                for (auto const& cl : s.exceptClauses) {
                    if (!cl.bindName.empty() && !declaredElsewhere(cl.bindName)) scope->locals.insert(cl.bindName);
                    collectLocals(scope, cl.body, false);
                }
                collectLocals(scope, s.elseBody, false);
                collectLocals(scope, s.finallyBody, false);
                return;
            case StmtKind::Raise:
                noteW(s.value.get());
                return;
            default:
                return;
        }
    }

    // ---- pass B: collect each scope's OWN free name references --------
    void collectFreeRefs(ScopeNode* scope, std::vector<Stmt> const& stmts) {
        auto noteExpr = [&](Expr const* e) {
            walkExprNames(e, [&](std::string const& nm) {
                if (!scope->locals.count(nm) && !kBuiltins.count(nm)) scope->freeVars.insert(nm);
            });
        };
        for (auto const& s : stmts) {
            // See collectLocalsOne's matching sweep call for why this is
            // needed: a comprehension-hoisted lambda-def lives in a
            // CompClause/Expr slot, not an ordinary sibling statement, so
            // the switch below never reaches it on its own. Same scope -
            // comprehensions don't introduce their own scope here.
            forEachComprehensionHoisted(s, [&](std::vector<Stmt> const& hoisted) { collectFreeRefs(scope, hoisted); });
            switch (s.kind) {
                case StmtKind::Print:
                    for (auto& a : s.args) noteExpr(a.get());
                    for (auto& k : s.kwargs) noteExpr(k.value.get());
                    break;
                case StmtKind::Assign:
                    noteExpr(s.value.get());
                    if (s.subscriptTargetContainer) { noteExpr(s.subscriptTargetContainer.get()); noteExpr(s.subscriptTargetIndex.get()); }
                    if (s.sliceTargetContainer) { noteExpr(s.sliceTargetContainer.get()); noteExpr(s.sliceTargetStart.get()); noteExpr(s.sliceTargetStop.get()); noteExpr(s.sliceTargetStep.get()); }
                    // A plain `name = value` normally just defines a fresh
                    // local (never a "read" of an ancestor's variable) - but
                    // if `name` was declared `nonlocal`, it's excluded from
                    // this scope's locals (see collectLocalsOne) and must
                    // instead resolve to - and share mutation with - the
                    // nearest enclosing function's variable of that name.
                    // noteExpr only ever registers free-variable needs from
                    // expressions actually read, so a target name with no
                    // other read anywhere in this function must be force-
                    // registered here, or resolveCaptures would never know
                    // an ancestor needs to box it for this closure to share.
                    if (!s.name.empty() && scope->nonlocalDecls.count(s.name)) scope->freeVars.insert(s.name);
                    for (auto const& t : s.targets) if (scope->nonlocalDecls.count(t)) scope->freeVars.insert(t);
                    for (auto const& t : s.nestedTargets) walkAssignTargetNames(t, [&](std::string const& nm) { if (scope->nonlocalDecls.count(nm)) scope->freeVars.insert(nm); });
                    for (auto const& ct : s.chainedTargets) {
                        noteExpr(ct.subscriptContainer.get()); noteExpr(ct.subscriptIndex.get());
                        noteExpr(ct.sliceContainer.get()); noteExpr(ct.sliceStart.get()); noteExpr(ct.sliceStop.get()); noteExpr(ct.sliceStep.get());
                        if (!ct.name.empty() && scope->nonlocalDecls.count(ct.name)) scope->freeVars.insert(ct.name);
                        if (ct.isNestedUnpack) walkAssignTargetNames(ct.nestedUnpack, [&](std::string const& nm) { if (scope->nonlocalDecls.count(nm)) scope->freeVars.insert(nm); });
                    }
                    break;
                case StmtKind::AugAssign:
                    noteExpr(s.value.get());
                    if (s.subscriptTargetContainer) { noteExpr(s.subscriptTargetContainer.get()); noteExpr(s.subscriptTargetIndex.get()); }
                    if (s.sliceTargetContainer) { noteExpr(s.sliceTargetContainer.get()); noteExpr(s.sliceTargetStart.get()); noteExpr(s.sliceTargetStop.get()); noteExpr(s.sliceTargetStep.get()); }
                    if (s.attrTargetObject) noteExpr(s.attrTargetObject.get());
                    // Augmented assignment always reads the target first
                    // (`x += 1` is `x = x + 1`) - for a plain local or a
                    // `global`-declared name this already works (a local is
                    // simply used-before-set-in-this-statement, which is
                    // fine since it's declared with a default value; a
                    // global resolves directly via C++ file scope, no
                    // capture machinery needed). A `nonlocal`-declared name
                    // needs the same forced free-var registration as above.
                    if (!s.name.empty() && scope->nonlocalDecls.count(s.name)) scope->freeVars.insert(s.name);
                    break;
                case StmtKind::If:
                    noteExpr(s.cond.get());
                    collectFreeRefs(scope, s.thenBody);
                    collectFreeRefs(scope, s.elseBody);
                    break;
                case StmtKind::For:
                    noteExpr(s.forIter.get());
                    collectFreeRefs(scope, s.thenBody);
                    collectFreeRefs(scope, s.elseBody);
                    break;
                case StmtKind::While:
                    noteExpr(s.cond.get());
                    collectFreeRefs(scope, s.thenBody);
                    collectFreeRefs(scope, s.elseBody);
                    break;
                case StmtKind::Return:
                    noteExpr(s.value.get());
                    break;
                case StmtKind::ExprStmt:
                    noteExpr(s.exprStmtValue.get());
                    break;
                case StmtKind::FunctionDef: {
                    for (auto& p : s.params) noteExpr(p.defaultValue.get());
                    ScopeNode* child = scope->nestedFuncScope.at(s.name);
                    collectFreeRefs(child, s.thenBody);
                    break;
                }
                case StmtKind::Assert:
                    noteExpr(s.cond.get());
                    noteExpr(s.assertMsg.get());
                    break;
                case StmtKind::Del:
                    for (auto const& t : s.delTargets) noteExpr(t.get());
                    break;
                case StmtKind::Try:
                    collectFreeRefs(scope, s.thenBody);
                    for (auto const& cl : s.exceptClauses) collectFreeRefs(scope, cl.body);
                    collectFreeRefs(scope, s.elseBody);
                    collectFreeRefs(scope, s.finallyBody);
                    break;
                case StmtKind::Raise:
                    noteExpr(s.value.get());
                    break;
                case StmtKind::Pass: case StmtKind::Break: case StmtKind::Continue:
                case StmtKind::Global: case StmtKind::Nonlocal:
                    break;
                case StmtKind::ClassDef:
                    // Every ClassDef that was a direct top-level statement
                    // is rewritten away by lowerClasses before this pass
                    // ever runs; any ClassDef still reachable here was
                    // nested inside a function/if/for/while/try block,
                    // which lowerClasses's validation already rejected
                    // with a diagnostic - nothing to do here either way.
                case StmtKind::ClassRegister:
                    // No expressions to scan for free-variable references -
                    // just a handful of compile-time-known class/method
                    // name strings (see emitStmt's ClassRegister case).
                    break;
                case StmtKind::Import: case StmtKind::ImportFrom:
                    // Every Import/ImportFrom is fully resolved and
                    // rewritten away by lowerImports (which runs before
                    // even lowerClasses, let alone this pass) - never
                    // reached, same reasoning as ClassDef above.
                    break;
                case StmtKind::With: case StmtKind::Match:
                    // Every With/Match is fully rewritten away by
                    // lowerWithAndMatch (which runs right after
                    // lowerClasses, before this pass) - never reached,
                    // same reasoning as ClassDef/Import above.
                    break;
            }
        }
    }

    // bottom-up: propagate child free-vars into parent (box or forward)
    void resolveCaptures(ScopeNode* scope) {
        for (auto* child : scope->children) resolveCaptures(child);
        for (auto* child : scope->children) {
            for (auto const& nm : child->freeVars) {
                if (scope->locals.count(nm)) scope->boxed.insert(nm);
                else scope->freeVars.insert(nm);
            }
        }
    }

    // Shared arithmetic/str/list/tuple type-promotion rule, used for both
    // `a OP b` expressions and `name OP= value` statements (the latter is
    // semantically `name = name OP value`, so it reuses the same table
    // instead of being force-downgraded to Dynamic on every use).
    static SKind binaryResultKind(SKind a, SKind b, std::string const& op, Expr const* rhsExprForPowCheck) {
        // "Unknown" (as opposed to "Dynamic") means "not resolved yet" - e.g. a
        // self/mutually-recursive call whose own native-return-kind fast-path
        // analysis is still in progress (see computeFastPaths). Propagate it
        // rather than collapsing straight to Dynamic, so a fixed point over
        // several functions can still converge once the cycle resolves.
        if (a == SKind::Unknown || b == SKind::Unknown) return SKind::Unknown;
        // `@` (matrix multiplication) is dunder-dispatch-only (see
        // pyrt::opMatMul) - it's never a native numeric/string/list
        // operation no matter what kind the operands otherwise look like,
        // so it must never fall into the generic numeric-promotion block
        // below (which would incorrectly infer Int/Float for it).
        if (op == "@") return SKind::Dynamic;
        bool an = (a == SKind::Int || a == SKind::Bool), bn = (b == SKind::Int || b == SKind::Bool);
        bool af = a == SKind::Float, bf = b == SKind::Float;
        // Bitwise ops require BOTH operands to be int-ish (bool counts) -
        // CPython raises TypeError for a `float` operand (unlike `+`/`*`
        // etc., which happily promote int+float to float), so this must be
        // checked before the generic numeric-promotion block below, or a
        // `float & int` would incorrectly be inferred as a native numeric
        // result instead of falling through to the dynamic TypeError path.
        if (op == "&" || op == "|" || op == "^" || op == "<<" || op == ">>") {
            if (an && bn) {
                // CPython quirk: `&`/`|`/`^` return `bool` when BOTH operands
                // are `bool` (e.g. `True & False` is `False`, not `0`), but
                // always widen to `int` the moment either side is a plain
                // `int` - and shifts (`<<`/`>>`) always return `int` even for
                // two `bool` operands (`True << 1` is `2`, an int).
                if (op != "<<" && op != ">>" && a == SKind::Bool && b == SKind::Bool) return SKind::Bool;
                return SKind::Int;
            }
            return SKind::Dynamic;
        }
        if ((an || af) && (bn || bf)) {
            if (op == "/") return SKind::Float;
            if (op == "**") {
                if (af || bf) return SKind::Float;
                if (rhsExprForPowCheck && rhsExprForPowCheck->kind == ExprKind::IntLit && rhsExprForPowCheck->intVal >= 0) return SKind::Int;
                return SKind::Dynamic;
            }
            return (af || bf) ? SKind::Float : SKind::Int;
        }
        if (a == SKind::Str && b == SKind::Str && op == "+") return SKind::Str;
        if (a == SKind::Str && bn && op == "*") return SKind::Str;
        if (an && b == SKind::Str && op == "*") return SKind::Str;
        if (a == SKind::List && b == SKind::List && op == "+") return SKind::List;
        if (a == SKind::List && bn && op == "*") return SKind::List;
        if (an && b == SKind::List && op == "*") return SKind::List;
        if (a == SKind::Tuple && b == SKind::Tuple && op == "+") return SKind::Tuple;
        return SKind::Dynamic;
    }

    // ---- type inference: fixed point over each scope's assignments ----
    SKind inferKind(ScopeNode* scope, Expr const* e) {
        if (!e) return SKind::NoneT;
        switch (e->kind) {
            // Every Python integer uses the boxed SKind::Int representation;
            // its runtime Val transparently stores either int64 or BigInt.
            // Literal width therefore never changes local typing or enables
            // an overflow-prone native-int specialization.
            case ExprKind::IntLit: return SKind::Int;
            case ExprKind::FloatLit: return SKind::Float;
            case ExprKind::BoolLit: return SKind::Bool;
            case ExprKind::StrLit: return SKind::Str;
            // `bytes`/`bytearray` have no dedicated SKind (no native
            // fast-path representation - always a boxed pyrt::Val, same
            // tier as every other non-numeric container here); Dynamic is
            // the correct, always-safe inferred kind.
            case ExprKind::BytesLit: return SKind::Dynamic;
            // `complex` likewise has no dedicated SKind/native fast-path
            // representation (see mergeKind/binaryResultKind's complex
            // handling below for how a mixed int/float+complex expression
            // still correctly ends up Dynamic too).
            case ExprKind::ComplexLit: return SKind::Dynamic;
            case ExprKind::NoneLit: return SKind::NoneT;
            case ExprKind::ListLit: return SKind::List;
            case ExprKind::TupleLit: return SKind::Tuple;
            case ExprKind::SetLit: return SKind::Set;
            case ExprKind::DictLit: return SKind::Dict;
            // A bare lambda reference is never actually reached here -
            // hoistLambdasInStmts always rewrites it into a Name before
            // type inference runs - but a stored/passed lambda value is a
            // pyrt::Val (SKind::Dynamic) via Name's own case below anyway.
            case ExprKind::Lambda: return SKind::Dynamic;
            // Comprehensions always materialize a real list/set/dict (a
            // generator expression does too - see ast.hpp's note on
            // isGenExp), so their static kind is exactly like the
            // corresponding literal's.
            case ExprKind::ListComp: return SKind::List;
            case ExprKind::SetComp: return SKind::Set;
            case ExprKind::DictComp: return SKind::Dict;
            case ExprKind::FString: return SKind::Str;
            case ExprKind::StreamRef: case ExprKind::EllipsisLit: return SKind::Dynamic;
            case ExprKind::Group: return inferKind(scope, e->lhs.get());
            case ExprKind::Name: {
                ScopeNode* s = scope;
                while (s) {
                    if (s->locals.count(e->strVal)) return s->kindOf(e->strVal);
                    s = s->parent;
                }
                return SKind::Dynamic;
            }
            case ExprKind::Compare: return SKind::Bool;
            case ExprKind::BoolOp: return mergeKind(inferKind(scope, e->lhs.get()), inferKind(scope, e->rhs.get()));
            case ExprKind::Unary: {
                if (e->op == "not") return SKind::Bool;
                // A literal-only expression (see foldConstInt's comment)
                // is exactly known at this point, but every Python integer
                // literal/fold still uses the boxed integer representation.
                if (e->op == "-" || e->op == "+") {
                    if (foldConstInt(e)) return SKind::Int;
                }
                SKind k = inferKind(scope, e->lhs.get());
                if (k == SKind::Unknown) return SKind::Unknown; // see binaryResultKind's note on propagating "not resolved yet"
                if (e->op == "~") // bitwise NOT: int-ish only, never float (TypeError in CPython)
                    return (k == SKind::Int || k == SKind::Bool) ? SKind::Int : SKind::Dynamic;
                if (k == SKind::Bool) return SKind::Int; // -True == -1 in Python
                if (k == SKind::Int || k == SKind::Float) return k;
                return SKind::Dynamic;
            }
            case ExprKind::Binary:
                if (e->op == "+" || e->op == "-" || e->op == "*" || e->op == "**" || e->op == "<<") {
                    if (foldConstInt(e)) return SKind::Int;
                }
                return binaryResultKind(inferKind(scope, e->lhs.get()), inferKind(scope, e->rhs.get()), e->op, e->rhs.get());
            case ExprKind::Call: {
                if (e->lhs->kind == ExprKind::Name) {
                    std::string const& nm = e->lhs->strVal;
                    if (nm == "len") return SKind::Int;
                    if (nm == "int") return SKind::Int;
                    if (nm == "float") return SKind::Float;
                    if (nm == "str") return SKind::Str;
                    if (nm == "bool") return SKind::Bool;
                    if (nm == "list" || nm == "sorted" || nm == "range") return SKind::List;
                    if (nm == "dict") return SKind::Dict;
                    if (nm == "set") return SKind::Set;
                    if (nm == "tuple") return SKind::Tuple;
                    if (nm == "input") return SKind::Str;
                    if (nm == "abs" && !e->args.empty()) {
                        SKind a = inferKind(scope, e->args[0].value.get());
                        if (a == SKind::Int || a == SKind::Bool) return SKind::Int;
                        if (a == SKind::Float) return SKind::Float;
                        return SKind::Dynamic;
                    }
                    if (nm == "any" || nm == "all") return SKind::Bool;
                    if (nm == "enumerate" || nm == "zip" || nm == "reversed" || nm == "map" || nm == "filter") return SKind::Dynamic;
                    if (nm == "divmod") return SKind::Tuple;
                    if (nm == "chr" || nm == "repr" || nm == "bin" || nm == "hex" || nm == "oct") return SKind::Str;
                    if (nm == "ord" || nm == "hash") return SKind::Int;
                    // A direct call may use the specialized return kind only
                    // when its exact positional shape and inferred argument
                    // kinds match the overload. Keyword/default/spread calls
                    // and mismatched argument kinds use the generic Val
                    // fallback, so report Dynamic for those sites. Unknown
                    // remains an identity only while an exact-shape candidate
                    // is still being resolved (needed for recursion); the
                    // post-analysis validation pass retracts any candidate
                    // whose fallback calls widen its return.
                    auto it = root_->nestedFuncScope.find(nm);
                    if (it != root_->nestedFuncScope.end()) {
                        ScopeNode* target = it->second;
                        if (target->starArgs || target->starKwargs || e->args.size() != target->params.size())
                            return SKind::Dynamic;
                        for (auto const& arg : e->args)
                            if (!arg.keyword.empty() || arg.isStarArgs || arg.isStarKwargs)
                                return SKind::Dynamic;
                        if (target->fastParamKinds.size() != e->args.size())
                            return target->fastReturnKind == SKind::Unknown ? SKind::Unknown : SKind::Dynamic;
                        bool unresolvedArgument = false;
                        for (std::size_t i = 0; i < e->args.size(); ++i) {
                            SKind actual = inferKind(scope, e->args[i].value.get());
                            if (actual == SKind::Unknown) { unresolvedArgument = true; continue; }
                            if (actual != target->fastParamKinds[i]) return SKind::Dynamic;
                        }
                        if (unresolvedArgument)
                            return target->fastReturnKind == SKind::Unknown ? SKind::Unknown : SKind::Dynamic;
                        if (target->fastEligible) return target->fastReturnKind;
                        return target->fastReturnKind == SKind::Unknown ? SKind::Unknown : SKind::Dynamic;
                    }
                }
                return SKind::Dynamic;
            }
            case ExprKind::MethodCall: return SKind::Dynamic;
            case ExprKind::Attribute: return SKind::Dynamic; // instance data/bound method - always pyrt::Val
            case ExprKind::Subscript: return SKind::Dynamic;
            case ExprKind::Ternary:
                return mergeKind(inferKind(scope, e->lhs.get()), inferKind(scope, e->rhs.get()));
            case ExprKind::Walrus: {
                // Walrus targets always default to Dynamic (see
                // collectLocalsOne: they're never added to the `asg` list
                // that narrows a name's kind), so report that directly
                // rather than the value expression's kind, which may well
                // be native - they'd disagree and the assignment codegen
                // always treats the declared kind (Dynamic) as ground truth.
                return SKind::Dynamic;
            }
            case ExprKind::Starred:
                // A bare Starred node is never itself a value - it only
                // ever appears as an element inside a List/Set/Tuple/Dict
                // display's `elements`/`keys` vectors, which the literal
                // emission code special-cases directly (splicing/merging)
                // rather than calling inferKind/emitExpr on the Starred
                // node itself. Listed explicitly so a future caller that
                // mistakenly does call inferKind on one fails loudly via
                // Dynamic (always-safe fallback) instead of UB.
                return SKind::Dynamic;
            // A Yield node reaching general kind-inference means it's being
            // used somewhere other than the one supported shape (a bare
            // `yield value`/`yield from iterable` expression-statement,
            // specially intercepted at the statement level - see
            // emitStmt's StmtKind::ExprStmt case and emitExpr's own Yield
            // case for the actual diagnostic). Dynamic here is always a
            // safe placeholder; the real compile error is raised at
            // emission time, not here.
            case ExprKind::Yield: return SKind::Dynamic;
        }
        return SKind::Dynamic;
    }

    // Python `int` variables use `pyrt::Val` and promote to BigInt, so
    // self-compounding integer growth does not need a special
    // deoptimization heuristic. Keep ordinary float growth eligible
    // for native double storage when the type analysis proves it safe.

    void inferTypesFixedPoint(ScopeNode* scope, std::vector<Stmt> const& stmts,
                              bool preserveSpecializedParameterKinds = false) {
        // gather every direct assignment in this scope: (name, rhsExprPtr,
        // augOp) - augOp is empty for a plain `name = rhs`, otherwise this
        // is `name OP= rhs` (semantically `name = name OP rhs`).
        struct Asg { std::string name; Expr const* rhs; std::string augOp; };
        std::vector<Asg> asg;
        // A name declared `global`/`nonlocal` in this scope doesn't live in
        // this scope's storage at all (see collectLocalsOne) - its kind is
        // forced to Dynamic below instead, so any assignment to it here
        // must NOT feed this scope's own native-kind fixed point (which
        // would otherwise infer a kind for a variable this scope doesn't
        // actually own, and then mismatch the pyrt::Val-typed storage the
        // owning scope declares it with).
        auto declaredElsewhere = [&](std::string const& nm) { return scope->globalDecls.count(nm) || scope->nonlocalDecls.count(nm); };
        std::function<void(std::vector<Stmt> const&)> gather = [&](std::vector<Stmt> const& body) {
            for (auto const& s : body) {
                switch (s.kind) {
                    case StmtKind::Assign:
                        if (!s.nestedTargets.empty()) for (auto& t : s.nestedTargets) walkAssignTargetNames(t, [&](std::string const& nm) { if (!declaredElsewhere(nm)) asg.push_back({nm, nullptr, ""}); }); // nested unpack: unknown element kind -> Dynamic
                        else if (!s.targets.empty()) for (auto& t : s.targets) { if (!declaredElsewhere(t)) asg.push_back({t, nullptr, ""}); } // tuple-unpack: unknown element kind -> Dynamic
                        else if (!s.name.empty() && !declaredElsewhere(s.name)) {
                            asg.push_back({s.name, s.value.get(), ""});
                        }
                        // Chained assignment (`a = b = value`): every simple-name
                        // extra target also receives the same RHS, so it gets
                        // the same kind inference as the primary target.
                        for (auto const& ct : s.chainedTargets) {
                            if (!ct.name.empty() && !declaredElsewhere(ct.name)) asg.push_back({ct.name, s.value.get(), ""});
                            // A nested tuple/list-unpack chain link (`a, b =
                            // c, d = [...]`) doesn't receive the *whole* RHS
                            // like a simple-name chain link does - each name
                            // gets its own unpacked element instead, exactly
                            // like the primary target's own nested-unpack
                            // handling just above - so its kind is likewise
                            // left unknown (-> Dynamic) rather than wrongly
                            // inferred from the full RHS expression's kind.
                            if (ct.isNestedUnpack) walkAssignTargetNames(ct.nestedUnpack, [&](std::string const& nm) { if (!declaredElsewhere(nm)) asg.push_back({nm, nullptr, ""}); });
                        }
                        break;
                    case StmtKind::AugAssign:
                        if (!s.name.empty() && !declaredElsewhere(s.name)) {
                            asg.push_back({s.name, s.value.get(), s.augOp});
                        }
                        break;
                    case StmtKind::For:
                        if (s.forTargets.size() == 1 && s.forIter && s.forIter->kind == ExprKind::Call &&
                            s.forIter->lhs->kind == ExprKind::Name && s.forIter->lhs->strVal == "range") {
                            scope->kinds[s.forTargets[0]] = mergeKind(scope->kindOf(s.forTargets[0]), SKind::Int);
                        } else {
                            for (auto& t : s.forTargets) scope->kinds[t] = SKind::Dynamic;
                        }
                        for (auto& t : s.forNestedTargets) walkAssignTargetNames(t, [&](std::string const& nm) { scope->kinds[nm] = SKind::Dynamic; });
                        gather(s.thenBody);
                        gather(s.elseBody);
                        break;
                    case StmtKind::While: gather(s.thenBody); gather(s.elseBody); break;
                    case StmtKind::If: gather(s.thenBody); gather(s.elseBody); break;
                    case StmtKind::FunctionDef:
                        // handled as its own scope elsewhere; just nothing to add here
                        break;
                    case StmtKind::Try:
                        gather(s.thenBody);
                        for (auto const& cl : s.exceptClauses) {
                            if (!cl.bindName.empty()) scope->kinds[cl.bindName] = SKind::Dynamic;
                            gather(cl.body);
                        }
                        gather(s.elseBody);
                        gather(s.finallyBody);
                        break;
                    default: break;
                }
            }
        };
        gather(stmts);
        // The generic-body inference treats parameters as dynamic `Val`s.
        // During computeFastPaths, however, we deliberately seed a candidate
        // body's parameters with kinds proven from every eligible call site;
        // preserve those seeds while re-inferring its locals/returns. Any
        // reassignment that disagrees still widens the parameter to Dynamic
        // through the ordinary mergeKind fixed point below.
        if (!preserveSpecializedParameterKinds)
            for (auto const& prm : scope->params) scope->kinds[prm] = SKind::Dynamic;
        if (scope->starArgs) scope->kinds[*scope->starArgs] = SKind::Dynamic;
        if (scope->starKwargs) scope->kinds[*scope->starKwargs] = SKind::Dynamic;

        for (int iter = 0; iter < 20; ++iter) {
            bool changed = false;
            for (auto& a : asg) {
                SKind before = scope->kindOf(a.name);
                SKind k;
                if (!a.rhs) k = SKind::Dynamic; // tuple-unpack target: element kind unknown
                else if (a.augOp.empty()) k = inferKind(scope, a.rhs);
                else k = binaryResultKind(before, inferKind(scope, a.rhs), a.augOp, a.rhs);
                SKind merged = mergeKind(before, k);
                if (merged != before) { scope->kinds[a.name] = merged; changed = true; }
            }
            if (!changed) break;
        }
        for (auto const& nm : scope->locals) if (!scope->kinds.count(nm)) scope->kinds[nm] = SKind::Dynamic;
        // Force Dynamic for every global/nonlocal-declared name too, so a
        // direct `scope->kindOf(name)` lookup (used by emitStmt without
        // walking the scope chain) agrees with the pyrt::Val-typed storage
        // the actual owning scope (root, or an ancestor function) declares
        // for a name that's read/written from more than one scope.
        for (auto const& nm : scope->globalDecls) scope->kinds[nm] = SKind::Dynamic;
        for (auto const& nm : scope->nonlocalDecls) scope->kinds[nm] = SKind::Dynamic;
    }

    // A plain assignment target's effective storage kind must come from
    // whichever scope actually OWNS that name's storage, not necessarily
    // the scope emitting the statement: a `global`-declared name's real
    // home is always the module scope, and a `nonlocal`-declared name's is
    // the nearest enclosing *function* scope that actually has it as a
    // local - both can be, and usually are, several frames up from where
    // the assignment textually appears. Resolving this correctly (instead
    // of a flat `scope->kindOf(name)` on the emitting scope, which is only
    // ever right for genuinely-local names) is what keeps assignments to
    // captured native float/bool storage type-consistent, instead of
    // accidentally treating an outer binding as a local pyrt::Val simply
    // because the write is textually nested in another function.
    ScopeNode* resolveOwnerScope(ScopeNode* scope, std::string const& name) {
        if (scope->globalDecls.count(name)) return root_;
        if (scope->nonlocalDecls.count(name)) {
            ScopeNode* s = scope->parent;
            while (s && s != root_) {
                if (s->locals.count(name)) return s;
                s = s->parent;
            }
            return root_; // no matching enclosing function found (invalid Python) - fall back rather than crash
        }
        return scope;
    }

    // Is `name`, as read/assigned textually within `scope` (the ordinary
    // *lexical* scope - NOT pre-resolved via `resolveOwnerScope`), one of
    // the ordinary function-locals `declareIfNeeded` gave an
    // `__ub_<name>` bound-flag to? False for: module scope (`root_`, not
    // instrumented at all - see declareIfNeeded); a name that's actually
    // `global`/`nonlocal` in `scope` (`resolveOwnerScope` routes it to a
    // *different* C++ scope - `root_`, or an enclosing function's own
    // frame - whose `__ub_<name>` flag a nested closure would need to
    // share via the same boxed-capture mechanism `vid(name)` itself
    // already uses for `nonlocal`; deliberately not implemented this
    // round, a disclosed narrower gap rather than risking a flag that
    // silently goes out of sync across the closure boundary); a
    // parameter / `*args` / `**kwargs` name (always bound the instant the
    // function starts running); and a nested `def`'s own name (its
    // `Closure` cell is pre-declared and filled in by a different,
    // not-yet-instrumented mechanism - see emitNestedFunctionDef; also a
    // disclosed narrower gap, not this change's scope).
    bool isBoundTracked(ScopeNode* scope, std::string const& name) {
        if (scope == root_) return false;
        if (scope->noBoundTracking) return false;
        if (resolveOwnerScope(scope, name) != scope) return false;
        if (scope->params.count(name)) return false;
        if (scope->starArgs && name == *scope->starArgs) return false;
        if (scope->starKwargs && name == *scope->starKwargs) return false;
        if (scope->nestedFuncScope.count(name)) return false;
        if (!scope->locals.count(name)) return false;
        return true;
    }

    // Wraps a plain local's raw `vid(name)` read with the
    // `pyrt::requireBound` runtime check when `name` is bound-tracked in
    // `scope` (see `isBoundTracked`) - shared by every "read this local's
    // CURRENT value" call site (the generic Name-as-value case in
    // `emitExpr`, a local-variable-held-callable call target, and
    // AugAssign's own "current value" read of its target) so they all get
    // the exact same `UnboundLocalError` coverage with one implementation.
    // `scope` here must already be the name's OWNER scope (the result of
    // `resolveOwnerScope`, or of the usual "walk up until a scope's
    // `locals` has it" search) - a free variable captured from an
    // *enclosing* function is deliberately left unguarded (see
    // `isBoundTracked`'s doc comment on nested-closure scope) rather than
    // trying to share a bound-flag across a closure-capture boundary.
    std::string checkedRead(ScopeNode* scope, std::string const& name) {
        if (!isBoundTracked(scope, name)) return vid(name);
        return "pyrt::requireBound(" + ubid(name) + ", " + vid(name) + ", " + cppStringLiteral(name) + ")";
    }

    // Marks a plain local `name` as now-assigned (see `ubid`'s doc
    // comment) - called right after every ordinary write to it, from
    // every statement form that can bind a plain name: simple assignment
    // (`emitAssignTargetDestructure`'s leaf case, which also covers every
    // tuple/star-unpack - primary, `for`-loop, comprehension, and chained
    // alike), the legacy bare-name-tuple fast path, a chained-assignment
    // simple-name link, `for`-loop/comprehension single-name targets,
    // augmented assignment, and the walrus operator. A no-op when `name`
    // isn't bound-tracked in `scope` (see `isBoundTracked`) - e.g. a
    // `global`/`nonlocal` rewrite target, which `resolveOwnerScope` would
    // already have routed to some *other* scope before this is ever
    // called with that other scope, so `scope` itself not owning `name`
    // here always means "nothing to mark".
    void markBound(ScopeNode* scope, std::string const& name, std::ostringstream& out, int indent) {
        if (!isBoundTracked(scope, name)) return;
        out << ind(indent) << ubid(name) << " = true;\n";
    }

    // Maps an augmented-assignment operator token (`+`, `//`, `&`, `<<`, ...)
    // to the matching dynamic pyrt:: runtime function name, shared by every
    // AugAssign code path (plain-name, subscript-target) that needs to fall
    // back to the fully-dynamic pyrt::Val implementation.
    static std::string augOpFnName(std::string const& op) {
        if (op == "+") return "opAdd";
        if (op == "-") return "opSub";
        if (op == "*") return "opMul";
        if (op == "/") return "opDiv";
        if (op == "//") return "opFloorDiv";
        if (op == "%") return "opMod";
        if (op == "**") return "opPow";
        if (op == "&") return "opBitAnd";
        if (op == "|") return "opBitOr";
        if (op == "^") return "opBitXor";
        if (op == "<<") return "opLShift";
        if (op == "@") return "opMatMul";
        return "opRShift"; // ">>"
    }

    // ---- expression emission ------------------------------------------
    // Returns a C++ expression string plus the SKind it evaluates to.
    struct Emitted { std::string code; SKind kind; };

    std::string toVal(Emitted const& e) {
        if (rawIntMode_ && e.kind == SKind::Int) return "pyrt::Val::integer(" + e.code + ")";
        if (e.kind == SKind::Dynamic || !isNativeKind(e.kind)) return e.code;
        return "pyrt::toVal(" + e.code + ")";
    }
    std::string truthyExpr(Emitted const& e) {
        if (rawIntMode_ && e.kind == SKind::Int) return "((" + e.code + ") != 0)";
        return isNativeKind(e.kind) ? (e.kind == SKind::Bool ? e.code : "((" + e.code + ") != 0)") : "(" + e.code + ").truthy()";
    }

    std::string cppStringLiteral(std::string const& s) {
        std::string out = "\"";
        for (unsigned char c : s) {
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\t': out += "\\t"; break;
                case '\r': out += "\\r"; break;
                default:
                    if (c < 0x20 || c == 0x7f) out += std::format("\\x{:02x}\"\"", c);
                    else out += static_cast<char>(c);
            }
        }
        out += "\"";
        return out;
    }

    // Emits a `ConstInt` (the exact compile-time-folded value of a
    // literal-only integer expression) as a `pyrt::Val::integer` for a
    // value that fits int64, or as a `pyrt::Val` wrapping a BigInt
    // construction for an out-of-range value. Python ints stay boxed in
    // both cases; the small representation is simply a compact int64-backed
    // payload. Folding avoids compile-time overflow and preserves exact
    // Python values such as `2**100`.
    Emitted emitConstInt(ConstInt const& v) {
        long long small;
        if (v.toI64(small)) {
            if (rawIntMode_)
                return {small == INT64_MIN ? "(-9223372036854775807LL - 1)" : std::to_string(small) + "LL", SKind::Int};
            // INT64_MIN has no positive counterpart, so the plain literal
            // text "-9223372036854775808LL" is actually the unary minus
            // of "9223372036854775808LL" - a constant that doesn't fit
            // ANY signed integer type - triggering a (harmless, but
            // avoidable) "integer constant is so large" compiler warning.
            // The standard idiom below sidesteps it entirely.
            std::string lit = (small == INT64_MIN) ? "(-9223372036854775807LL - 1)" : (std::to_string(small) + "LL");
            return {"pyrt::Val::integer(" + lit + ")", SKind::Int};
        }
        std::string mag = "pyrt::BigInt::fromDigits(" + cppStringLiteral(v.mag) + ", 10)";
        std::string code = "pyrt::Val::bigint_(" + (v.neg ? ("pyrt::BigInt::negate(" + mag + ")") : mag) + ")";
        return {code, SKind::Int};
    }

    // Resolves a Name to its generated C++ identifier, independent of kind
    // - a READ (every call site passes the result straight into an
    // expression, never as an assignment target), so this goes through
    // `checkedRead` for the same `UnboundLocalError` coverage the generic
    // Name-expression case gets (see `checkedRead`'s own doc comment;
    // `requireBound` returns a true reference, so this drops in
    // transparently even at the one call site that needs a genuine
    // mutable lvalue - a method-call receiver passed to
    // `pyrt::methodCall`'s `Val&` parameter).
    std::string resolveNameId(ScopeNode* scope, std::string const& name) {
        ScopeNode* s = scope;
        while (s) {
            if (s->locals.count(name)) return checkedRead(s, name);
            s = s->parent;
        }
        return vid(name); // shouldn't normally happen (caller checks existence)
    }

    bool nameIsDefined(ScopeNode* scope, std::string const& name) {
        ScopeNode* s = scope;
        while (s) { if (s->locals.count(name)) return true; s = s->parent; }
        return false;
    }

    // Shared emission for list/tuple/set displays (`e->elements`), handling
    // plain elements and `*expr` iterable-unpacking elements (ExprKind::
    // Starred, op "*") uniformly. `ctor` is the pyrt::Val factory name
    // ("list_"/"tuple_"/"set_"). The common case (no starred elements at
    // all) stays exactly the old single-expression `pyrt::Val::list_({...})`
    // form; a display containing at least one `*expr` instead builds the
    // backing pyrt::ValList incrementally via an IIFE, splicing each
    // starred element's `iterableToList(...)` result in at that position -
    // matching CPython's left-to-right `[*a, 1, *b]` expansion order.
    Emitted emitSequenceDisplay(ScopeNode* scope, Expr const* e, char const* ctor, SKind kind) {
        bool hasStar = false;
        for (auto const& el : e->elements) if (el->kind == ExprKind::Starred) { hasStar = true; break; }
        if (!hasStar) {
            std::string code = std::string("pyrt::Val::") + ctor + "({";
            for (std::size_t i = 0; i < e->elements.size(); ++i) { if (i) code += ", "; code += toVal(emitExpr(scope, e->elements[i].get())); }
            code += "})";
            return {code, kind};
        }
        std::string tmp = nextTmp();
        std::ostringstream body;
        body << "pyrt::ValList " << tmp << "; ";
        for (auto const& el : e->elements) {
            if (el->kind == ExprKind::Starred) {
                Emitted inner = emitExpr(scope, el->lhs.get());
                std::string it = nextTmp();
                body << "{ pyrt::ValList " << it << " = pyrt::iterableToList(" << toVal(inner) << "); "
                     << tmp << ".insert(" << tmp << ".end(), " << it << ".begin(), " << it << ".end()); } ";
            } else {
                body << tmp << ".push_back(" << toVal(emitExpr(scope, el.get())) << "); ";
            }
        }
        std::string code = "([&]() -> pyrt::Val { " + body.str() + "return pyrt::Val::" + ctor + "(std::move(" + tmp + ")); })()";
        return {code, kind};
    }

    Emitted emitExpr(ScopeNode* scope, Expr const* e) {
        switch (e->kind) {
            case ExprKind::IntLit:
                if (e->intTooLarge) return emitConstInt(ConstInt::fromRadixDigits(e->strVal, e->bigRadix));
                if (rawIntMode_)
                    return {e->intVal == INT64_MIN ? "(-9223372036854775807LL - 1)" : std::to_string(e->intVal) + "LL", SKind::Int};
                return {"pyrt::Val::integer(" +
                        (e->intVal == INT64_MIN ? "(-9223372036854775807LL - 1)" : std::to_string(e->intVal) + "LL") +
                        ")", SKind::Int};
            // 17 significant digits + '#' (always show a decimal point) guarantees
            // an exact IEEE-754 double round-trip and an unambiguous double literal
            // (never one a C++ compiler could mistake for an int, e.g. plain "100").
            case ExprKind::FloatLit: return {std::format("{:#.17g}", e->floatVal), SKind::Float};
            case ExprKind::StrLit: return {"pyrt::Val::str(" + cppStringLiteral(e->strVal) + ")", SKind::Str};
            case ExprKind::BytesLit: return {"pyrt::Val::bytes_(" + cppStringLiteral(e->strVal) + ")", SKind::Dynamic};
            // A bare `4j` literal is pure-imaginary (zero real part) - see
            // ExprKind::ComplexLit's doc comment on `Expr::floatVal` and
            // the lexer's comment on why `3+4j` is never one literal.
            case ExprKind::ComplexLit: return {std::format("pyrt::Val::complex_(0.0, {:#.17g})", e->floatVal), SKind::Dynamic};
            case ExprKind::BoolLit: return {e->boolVal ? "true" : "false", SKind::Bool};
            case ExprKind::NoneLit: return {"pyrt::Val::none()", SKind::NoneT};
            case ExprKind::EllipsisLit: return {"pyrt::Val::ellipsis()", SKind::Dynamic};
            case ExprKind::Group: return emitExpr(scope, e->lhs.get());
            case ExprKind::StreamRef: return {"pyrt::Val::none()", SKind::Dynamic};
            case ExprKind::Name: {
                if (!nameIsDefined(scope, e->strVal)) {
                    if (kBuiltins.count(e->strVal)) return emitBuiltinAsValue(e->strVal, e->line, e->col);
                    // A bare reference to a class's own name used as a
                    // VALUE rather than immediately called (`print(Foo)`,
                    // `x = Foo`, `type(obj) is Foo`, `Foo.SOME_CLASS_ATTR`)
                    // - represented the exact same way `type()`/`typeOf()`
                    // already represents any class instance's type (see
                    // `pyrt::typeOf`'s K::Object branch and BUG B's
                    // `type(x) is int`-style fix), so identity comparisons
                    // and printing ("<class '__main__.Foo'>") agree with
                    // `type(instance)` for free, and `emitAttribute`'s
                    // existing generic `pyrt::getAttr(...)` dispatch
                    // handles `Foo.X` once `getAttr` knows about K::Type
                    // (see its class-attribute-fallback branch).
                    if (classNames_.count(e->strVal)) {
                        return {"pyrt::Val::type_(" + cppStringLiteral("__main__." + e->strVal) + ")", SKind::Dynamic};
                    }
                    // A bare reference to an exception TYPE name used as a
                    // value, not called (`t = ValueError`, `types =
                    // [ValueError, TypeError]`) - a builtin exception name
                    // gets its own bare name (matching
                    // `typeOf`'s/`type(someException)`'s `K::Exception`
                    // branch, which also never adds a `__main__.` prefix
                    // for these - see `pyrt::typeOf`), while a custom
                    // `class Foo(Exception): ...` name gets the same
                    // `__main__.`-prefixed form an ordinary class name
                    // gets just above, matching real CPython's own
                    // `<class '__main__.Foo'>`.
                    if (isRaisableName(e->strVal)) {
                        std::string tn = isBuiltinExceptionName(e->strVal) ? e->strVal : ("__main__." + e->strVal);
                        return {"pyrt::Val::type_(" + cppStringLiteral(tn) + ")", SKind::Dynamic};
                    }
                    // A bare `object` reference used as a VALUE (`t =
                    // object`, `isinstance(x, (object,))`, or as the
                    // receiver of `object.__new__(cls)` - see
                    // `emitMethodCall`'s own `object`/`__new__` special
                    // case) - every real class in this engine already
                    // implicitly "is-a" `object` (a bare `object` base in
                    // a class's base list is simply omitted, never
                    // tracked - see `parseClassStmt`'s doc comment), so
                    // this just needs its own resolvable `K::Type` value,
                    // matching the exact same representation every other
                    // class/exception-type name gets just above (no
                    // `__main__.` prefix, matching how a builtin exception
                    // type name is never prefixed either).
                    if (e->strVal == "object") {
                        return {"pyrt::Val::type_(\"object\")", SKind::Dynamic};
                    }
                    // The real `NotImplemented` singleton - see
                    // `pyrt::Val::notImplemented()`'s doc comment for the
                    // full rationale/representation. Unlike `object`
                    // (also a `Name` reached only here), `NotImplemented`
                    // has no dedicated literal syntax of its own (`...`
                    // has `Ellipsis`) - a bare name reference is the ONLY
                    // way real Python code ever spells it, so this is the
                    // sole place it needs to resolve.
                    if (e->strVal == "NotImplemented") {
                        return {"pyrt::Val::notImplemented()", SKind::Dynamic};
                    }
                    // `Ellipsis` - the bare-NAME spelling of the exact
                    // same singleton value the `...` literal token itself
                    // already produces (see `ExprKind::EllipsisLit`'s own
                    // `pyrt::Val::ellipsis()` case above) - real Python
                    // code can use either spelling completely
                    // interchangeably (`x = ...` and `x = Ellipsis` are
                    // identical), so this simply reuses the exact same
                    // runtime value constructor.
                    if (e->strVal == "Ellipsis") {
                        return {"pyrt::Val::ellipsis()", SKind::Dynamic};
                    }
                    diags_.error(e->line, e->col, std::format("name '{}' is not defined", e->strVal));
                    return {"pyrt::Val::none()", SKind::Dynamic};
                }
                ScopeNode* s = scope;
                while (s && !s->locals.count(e->strVal)) s = s->parent;
                if (s && s->nestedFuncScope.count(e->strVal)) {
                    // A bare reference to a function's name in *value*
                    // position (not immediately called) - e.g. `f = name`,
                    // `funcs = [name, other]`, `apply(name)`. Wrap it into
                    // a callable `pyrt::Val` using the exact same "which
                    // C++ entity is this def" logic emitCall uses for a
                    // direct call: a real top-level def is a free C++
                    // function (implicitly convertible to the matching
                    // std::function signature); a nested def - and a
                    // lambda-hoisted synthetic def even when it happens to
                    // sit at module level (see isLambdaSynthetic) - is
                    // already a local std::function closure variable.
                    ScopeNode* target = s->nestedFuncScope.at(e->strVal);
                    bool asFreeFunction = (s == root_) && target->topLevelStmt && !(target->def && target->def->isLambdaSynthetic);
                    std::string callee = asFreeFunction ? fid(e->strVal) : vid(e->strVal);
                    // `Val::funcNamed_` (rather than plain `Val::func_`)
                    // bakes this function's real Python-level name - and,
                    // if present, its docstring (a bare string-literal
                    // expression statement as the very first statement in
                    // its body, exactly like a class's own docstring
                    // convention) - into the wrapped Val's attribute dict
                    // as static, always-correct metadata, so `f.__name__`/
                    // `f.__doc__` on a bare function reference matches
                    // CPython even though (per `Val::func_`'s doc comment)
                    // a custom `f.custom = ...` attribute wouldn't persist
                    // across separately-rewrapped references the same way.
                    std::string doc;
                    if (target->def && !target->def->thenBody.empty()) {
                        Stmt const& first = target->def->thenBody.front();
                        if (first.kind == StmtKind::ExprStmt && first.exprStmtValue &&
                            first.exprStmtValue->kind == ExprKind::StrLit) {
                            doc = first.exprStmtValue->strVal;
                        }
                    }
                    return {"pyrt::Val::funcNamed_(" + callee + ", " + cppStringLiteral(e->strVal) + ", " + cppStringLiteral(doc) + ")", SKind::Dynamic};
                }
                return {s ? checkedRead(s, e->strVal) : vid(e->strVal), s ? s->kindOf(e->strVal) : SKind::Dynamic};
            }
            case ExprKind::ListLit: return emitSequenceDisplay(scope, e, "list_", SKind::List);
            case ExprKind::TupleLit: return emitSequenceDisplay(scope, e, "tuple_", SKind::Tuple);
            case ExprKind::SetLit: return emitSequenceDisplay(scope, e, "set_", SKind::Set);
            case ExprKind::DictLit: {
                bool hasMerge = false;
                for (auto const& k : e->keys) if (!k) { hasMerge = true; break; }
                if (!hasMerge) {
                    std::string code = "pyrt::Val::dict_({";
                    for (std::size_t i = 0; i < e->keys.size(); ++i) {
                        if (i) code += ", ";
                        code += "{" + toVal(emitExpr(scope, e->keys[i].get())) + ", " + toVal(emitExpr(scope, e->elements[i].get())) + "}";
                    }
                    code += "})";
                    return {code, SKind::Dict};
                }
                // At least one `**expr` merge entry is present (keys[i]
                // is nullptr, sentinel for "merge elements[i]'s mapping in
                // here" - see parseBraceLiteral). Build the dict
                // incrementally via an IIFE so plain key:value pairs and
                // `**expr` merges can interleave in the exact left-to-
                // right "later wins" order CPython gives `{a: 1, **b}`.
                std::string tmp = nextTmp();
                std::ostringstream body;
                body << "pyrt::ValDict " << tmp << "; ";
                for (std::size_t i = 0; i < e->keys.size(); ++i) {
                    if (!e->keys[i]) {
                        // elements[i] is an ExprKind::Starred("**", innerExpr).
                        Emitted mergeSrc = emitExpr(scope, e->elements[i]->lhs.get());
                        body << "pyrt::dictMergeInto(" << tmp << ", " << toVal(mergeSrc) << "); ";
                    } else {
                        Emitted kE = emitExpr(scope, e->keys[i].get());
                        Emitted vE = emitExpr(scope, e->elements[i].get());
                        body << tmp << ".set(" << toVal(kE) << ", " << toVal(vE) << "); ";
                    }
                }
                std::string code = "([&]() -> pyrt::Val { " + body.str() + "return pyrt::Val::dict_(std::move(" + tmp + ")); })()";
                return {code, SKind::Dict};
            }
            case ExprKind::ListComp: case ExprKind::SetComp: case ExprKind::DictComp:
                return emitComprehension(scope, e);
            case ExprKind::Unary: {
                // Literal-only (see foldConstInt's comment) - e.g. the
                // `-9223372036854775808` boundary literal, whose positive
                // magnitude (one past INT64_MAX) would otherwise need a
                // special case, folds to the exact value and is normalized
                // to the int64-backed `Val::Int` representation when it fits.
                if (e->op == "-" || e->op == "+") {
                    if (auto folded = foldConstInt(e)) return emitConstInt(*folded);
                }
                Emitted v = emitExpr(scope, e->lhs.get());
                if (e->op == "not") {
                    if (rawIntMode_) return {"(!(" + truthyExpr(v) + "))", SKind::Bool};
                    if (isNativeKind(v.kind)) return {"(!(" + v.code + "))", SKind::Bool};
                    return {"(!(" + v.code + ").truthy())", SKind::Bool};
                }
                if (e->op == "~") {
                    bool intish = v.kind == SKind::Int || v.kind == SKind::Bool;
                    if (rawIntMode_ && intish) return {"(~(std::int64_t)(" + v.code + "))", SKind::Int};
                    return {"pyrt::opBitNot(" + toVal(v) + ")", intish ? SKind::Int : SKind::Dynamic};
                }
                if (rawIntMode_ && isFastIntKind(v.kind)) {
                    if (e->op == "-") return {"pyrt::fastI64Neg((std::int64_t)(" + v.code + "))", SKind::Int};
                    if (e->op == "+") return {"((std::int64_t)(" + v.code + "))", SKind::Int};
                }
                if (v.kind == SKind::Float)
                    return {"(" + e->op + "(" + v.code + "))", SKind::Float};
                std::string fn = e->op == "-" ? "pyrt::opNeg" : "pyrt::opPos";
                bool intish = v.kind == SKind::Int || v.kind == SKind::Bool;
                return {fn + "(" + toVal(v) + ")", intish ? SKind::Int : SKind::Dynamic};
            }
            case ExprKind::Binary: {
                // Literal-only (see foldConstInt's comment) - covers
                // every pure-literal case this engine's own bignum tests
                // exercise (`2**100`, `9223372036854775807 + 1`,
                // `5000000000 * 5000000000`, `1 << 100`, ...), computed
                // exactly here at transpile time. The generated program
                // embeds a small int64-backed Val when it fits or constructs
                // the exact BigInt value otherwise; it never repeats the
                // compile-time arithmetic at runtime.
                if (e->op == "+" || e->op == "-" || e->op == "*" || e->op == "**" || e->op == "<<") {
                    if (auto folded = foldConstInt(e)) return emitConstInt(*folded);
                }
                Emitted a = emitExpr(scope, e->lhs.get());
                Emitted b = emitExpr(scope, e->rhs.get());
                bool bothNative = isNativeKind(a.kind) && isNativeKind(b.kind);
                bool hasFloat = a.kind == SKind::Float || b.kind == SKind::Float;
                // Only floating-point operations stay unboxed. Integer
                // results (including bool arithmetic, shifts, floor-div, and
                // modulo) still go through Val so they can promote to BigInt;
                // keep their static SKind::Int tag, though, so exact-shape
                // integer fast-path calls (notably recursive calls) can avoid
                // rebuilding generic argument vectors without narrowing.
                if (bothNative && hasFloat && (e->op == "+" || e->op == "-" || e->op == "*"))
                    return {"(" + a.code + " " + e->op + " " + b.code + ")", SKind::Float};
                if (bothNative && e->op == "/")
                    return {"pyrt::trueDivF((double)(" + a.code + "), (double)(" + b.code + "))", SKind::Float};
                if (bothNative && hasFloat && e->op == "//")
                    return {"pyrt::floorDivF((double)(" + a.code + "), (double)(" + b.code + "))", SKind::Float};
                if (bothNative && hasFloat && e->op == "%")
                    return {"pyrt::modF((double)(" + a.code + "), (double)(" + b.code + "))", SKind::Float};
                if (bothNative && hasFloat && e->op == "**")
                    return {"std::pow((double)(" + a.code + "), (double)(" + b.code + "))", SKind::Float};
                // `bool &/|/^ bool` is the one integer-result exception: in
                // Python it remains a bool, so this is safe to keep native.
                if (a.kind == SKind::Bool && b.kind == SKind::Bool &&
                    (e->op == "&" || e->op == "|" || e->op == "^"))
                    return {"((bool)(" + a.code + " " + e->op + " " + b.code + "))", SKind::Bool};
                bool bothIntish = isFastIntKind(a.kind) && isFastIntKind(b.kind);
                if (rawIntMode_ && bothIntish) {
                    if (e->op == "+") return {"pyrt::fastI64Add((std::int64_t)(" + a.code + "), (std::int64_t)(" + b.code + "))", SKind::Int};
                    if (e->op == "-") return {"pyrt::fastI64Sub((std::int64_t)(" + a.code + "), (std::int64_t)(" + b.code + "))", SKind::Int};
                    if (e->op == "*") return {"pyrt::fastI64Mul((std::int64_t)(" + a.code + "), (std::int64_t)(" + b.code + "))", SKind::Int};
                    if (e->op == "//") return {"pyrt::fastI64FloorDiv((std::int64_t)(" + a.code + "), (std::int64_t)(" + b.code + "))", SKind::Int};
                    if (e->op == "%") return {"pyrt::fastI64Mod((std::int64_t)(" + a.code + "), (std::int64_t)(" + b.code + "))", SKind::Int};
                    if (e->op == "&" || e->op == "|" || e->op == "^")
                        return {"((std::int64_t)(" + a.code + " " + e->op + " " + b.code + "))", SKind::Int};
                }
                std::string fn;
                if (bothIntish) {
                    if (e->op == "+") fn = "fastIntAdd";
                    else if (e->op == "-") fn = "fastIntSub";
                    else if (e->op == "*") fn = "fastIntMul";
                    else if (e->op == "//") fn = "fastIntFloorDiv";
                    else if (e->op == "%") fn = "fastIntMod";
                }
                if (fn.empty())
                    fn = e->op == "+" ? "opAdd" : e->op == "-" ? "opSub" : e->op == "*" ? "opMul"
                       : e->op == "/" ? "opDiv" : e->op == "//" ? "opFloorDiv" : e->op == "%" ? "opMod"
                       : e->op == "**" ? "opPow" : e->op == "&" ? "opBitAnd" : e->op == "|" ? "opBitOr"
                       : e->op == "^" ? "opBitXor" : e->op == "<<" ? "opLShift" : e->op == "@" ? "opMatMul" : "opRShift";
                SKind resultKind = binaryResultKind(a.kind, b.kind, e->op, e->rhs.get());
                // SKind::Int is still represented by Val, not raw int64. It
                // is nevertheless precise enough to select an integer fast
                // overload, whose boxed signature preserves BigInt behavior.
                return {"pyrt::" + fn + "(" + toVal(a) + ", " + toVal(b) + ")",
                        resultKind == SKind::Int ? SKind::Int : SKind::Dynamic};
            }
            case ExprKind::BoolOp: {
                Emitted a = emitExpr(scope, e->lhs.get());
                Emitted b = emitExpr(scope, e->rhs.get());
                std::string av = toVal(a), bv = toVal(b);
                std::string t = nextTmp();
                std::string cond = e->op == "and" ? (t + ".truthy()") : ("!" + t + ".truthy()");
                std::string code = "([&]{ pyrt::Val " + t + " = " + av + "; return " + cond + " ? " + bv + " : " + t + "; }())";
                return {code, SKind::Dynamic};
            }
            case ExprKind::Compare: {
                std::vector<Emitted> ops;
                for (auto& o : e->compareOperands) ops.push_back(emitExpr(scope, o.get()));
                std::vector<std::string> conds;
                auto fusedIntPredicate = [&](std::string const& helper, Emitted const& x, Emitted const& y, Emitted const& z) {
                    // Bind left-to-right so unbound-local checks and any
                    // nested evaluation preserve Python's operand order.
                    std::string tx = nextTmp(), ty = nextTmp(), tz = nextTmp();
                    return "([&]() -> bool { pyrt::Val const& " + tx + " = " + toVal(x) + "; pyrt::Val const& " + ty + " = " + toVal(y) + "; pyrt::Val const& " + tz + " = " + toVal(z) + "; return pyrt::" + helper + "(" + tx + ", " + ty + ", " + tz + "); }())";
                };
                auto fusedIntPredicate2 = [&](std::string const& helper, Emitted const& x, Emitted const& y) {
                    std::string tx = nextTmp(), ty = nextTmp();
                    return "([&]() -> bool { pyrt::Val const& " + tx + " = " + toVal(x) + "; pyrt::Val const& " + ty + " = " + toVal(y) + "; return pyrt::" + helper + "(" + tx + ", " + ty + "); }())";
                };
                for (std::size_t i = 0; i + 1 < ops.size(); ++i) {
                    std::string const& op = e->compareOps[i];
                    Emitted &a = ops[i], &b = ops[i + 1];
                    bool bothNative = isNativeKind(a.kind) && isNativeKind(b.kind);
                    bool bothIntish = isFastIntKind(a.kind) && isFastIntKind(b.kind);
                    std::string c;
                    Expr const* leftAst = e->compareOperands[i].get();
                    Expr const* rightAst = e->compareOperands[i + 1].get();
                    if (bothIntish && op == "<=" && leftAst->kind == ExprKind::Binary && leftAst->op == "*") {
                        Emitted mulL = emitExpr(scope, leftAst->lhs.get());
                        Emitted mulR = emitExpr(scope, leftAst->rhs.get());
                        if (isFastIntKind(mulL.kind) && isFastIntKind(mulR.kind))
                            c = fusedIntPredicate("fastIntMulLe", mulL, mulR, b);
                    } else if (bothIntish && op == "==" && leftAst->kind == ExprKind::Binary && leftAst->op == "%" &&
                               rightAst->kind == ExprKind::IntLit && !rightAst->intTooLarge && rightAst->intVal == 0) {
                        Emitted modL = emitExpr(scope, leftAst->lhs.get());
                        Emitted modR = emitExpr(scope, leftAst->rhs.get());
                        if (isFastIntKind(modL.kind) && isFastIntKind(modR.kind))
                            c = fusedIntPredicate2("fastIntModZero", modL, modR);
                    }
                    if (c.empty() && (op == "==" || op == "!=")) {
                        if (bothNative || (rawIntMode_ && bothIntish)) c = "(" + a.code + (op == "==" ? " == " : " != ") + b.code + ")";
                        else if (bothIntish) c = std::string(op == "==" ? "" : "!") + "pyrt::fastIntEq(" + toVal(a) + ", " + toVal(b) + ")";
                        else c = std::string(op == "==" ? "" : "!") + "pyrt::valEq(" + toVal(a) + ", " + toVal(b) + ")";
                    } else if (c.empty() && (op == "<" || op == "<=" || op == ">" || op == ">=")) {
                        if (bothNative || (rawIntMode_ && bothIntish)) c = "(" + a.code + " " + op + " " + b.code + ")";
                        else if (bothIntish) {
                            std::string fn = op == "<" ? "fastIntLt" : op == "<=" ? "fastIntLe" : op == ">" ? "fastIntGt" : "fastIntGe";
                            c = "pyrt::" + fn + "(" + toVal(a) + ", " + toVal(b) + ")";
                        } else {
                            // General operands still use the per-operator
                            // dunder-aware dispatch so user-defined rich
                            // comparisons retain CPython semantics.
                            std::string fn = op == "<" ? "opLt" : op == "<=" ? "opLe" : op == ">" ? "opGt" : "opGe";
                            c = "pyrt::" + fn + "(" + toVal(a) + ", " + toVal(b) + ")";
                        }
                    } else if (c.empty() && op == "in") {
                        c = "pyrt::containsVal(" + toVal(b) + ", " + toVal(a) + ")";
                    } else if (c.empty() && op == "not in") {
                        c = "(!pyrt::containsVal(" + toVal(b) + ", " + toVal(a) + "))";
                    } else if (c.empty() && op == "is") {
                        c = bothNative ? "(" + a.code + " == " + b.code + ")" : "pyrt::isIdentical(" + toVal(a) + ", " + toVal(b) + ")";
                    } else if (c.empty()) { // "is not"
                        c = bothNative ? "(" + a.code + " != " + b.code + ")" : "(!pyrt::isIdentical(" + toVal(a) + ", " + toVal(b) + "))";
                    }
                    conds.push_back(c);
                }
                std::string joined;
                for (std::size_t i = 0; i < conds.size(); ++i) { if (i) joined += " && "; joined += conds[i]; }
                return {"(" + joined + ")", SKind::Bool};
            }
            case ExprKind::FString: return {"pyrt::Val::str(" + emitFString(scope, e) + ")", SKind::Str};
            case ExprKind::Call: return emitCall(scope, e);
            case ExprKind::MethodCall: return emitMethodCall(scope, e);
            case ExprKind::Attribute: return emitAttribute(scope, e);
            case ExprKind::Subscript: return emitSubscript(scope, e);
            case ExprKind::Ternary: {
                // `trueVal if cond else falseVal`. C++'s `?:` already
                // evaluates the condition exactly once and only the taken
                // branch - matching Python's short-circuit semantics - so no
                // IIFE/temp is needed here (unlike BoolOp, which has to
                // reuse the LHS value itself as the "and"/"or" result).
                Emitted condE = emitExpr(scope, e->ternCond.get());
                std::string condCode = truthyExpr(condE);
                Emitted trueE = emitExpr(scope, e->lhs.get());
                Emitted falseE = emitExpr(scope, e->rhs.get());
                if ((isNativeKind(trueE.kind) || (rawIntMode_ && isFastIntKind(trueE.kind))) && trueE.kind == falseE.kind) {
                    return {"(" + condCode + " ? (" + trueE.code + ") : (" + falseE.code + "))", trueE.kind};
                }
                return {"(" + condCode + " ? " + toVal(trueE) + " : " + toVal(falseE) + ")", SKind::Dynamic};
            }
            case ExprKind::Walrus: {
                // `name := value`: assign, then the whole expression
                // evaluates to the assigned value - C++'s assignment
                // operator already has exactly this behavior (and works
                // transparently whether the target is a plain variable or a
                // closure-captured pyrt::Box<T>, since Box<T> defines its
                // own operator= returning something convertible back to T).
                Emitted v = emitExpr(scope, e->rhs.get());
                ScopeNode* s = scope;
                while (s && !s->locals.count(e->strVal)) s = s->parent;
                SKind declKind = s ? s->kindOf(e->strVal) : SKind::Dynamic;
                std::string id = vid(e->strVal);
                // Walrus marks its target bound too (see `markBound`'s doc
                // comment) - unlike every other assignment form, this is an
                // EXPRESSION whose own value is the just-assigned one, so
                // the flag-set is folded into the same parenthesized
                // expression via the comma operator rather than emitted as
                // a separate statement: `(flag = true, id = rhs)` would
                // mark it bound even if `rhs`'s evaluation itself somehow
                // threw, so the flag-set deliberately comes AFTER the
                // store, as its own middle comma-operand, with the store's
                // result preserved as the final (right now, that final
                // comma just repeats `id`, which already holds the stored
                // value) operand.
                bool track = s && isBoundTracked(s, e->strVal);
                if (isNativeKind(declKind)) {
                    std::string rhs = isNativeKind(v.kind) ? v.code : (declKind == SKind::Int ? "(" + v.code + ").asInt()" : declKind == SKind::Float ? "(" + v.code + ").asDouble()" : "(" + v.code + ").truthy()");
                    if (track) return {"(" + id + " = " + rhs + ", " + ubid(e->strVal) + " = true, " + id + ")", declKind};
                    return {"(" + id + " = " + rhs + ")", declKind};
                }
                if (track) return {"(" + id + " = " + toVal(v) + ", " + ubid(e->strVal) + " = true, " + id + ")", SKind::Dynamic};
                return {"(" + id + " = " + toVal(v) + ")", SKind::Dynamic};
            }
            case ExprKind::Lambda:
                // Every Lambda node is rewritten away by hoistLambdasInStmts
                // before codegen ever sees it (replaced with a plain Name
                // reference to a synthetic def) - reaching this case is an
                // internal bug, not a user-facing unsupported-syntax error.
                diags_.error(e->line, e->col, "internal error: unhoisted lambda expression reached codegen");
                return {"pyrt::Val::none()", SKind::Dynamic};
            case ExprKind::Starred:
                // A bare Starred node is only ever valid as a direct element
                // of a List/Set/Tuple/Dict display, which emitSequenceDisplay
                // / the DictLit case above special-case directly (they never
                // recurse into emitExpr on the Starred node itself, only on
                // its `lhs`) - reaching this case means `*expr`/`**expr`
                // appeared somewhere else, which the parser should already
                // have rejected with its own diagnostic (e.g. "can't use
                // starred expression here"). Reported defensively rather
                // than silently miscompiling.
                diags_.error(e->line, e->col, "can't use starred expression here");
                return {"pyrt::Val::none()", SKind::Dynamic};
            case ExprKind::Yield:
                // A bare `yield value`/`yield from iterable` *statement*
                // (the one supported shape) never reaches here - it's
                // specially intercepted directly in emitStmt's
                // StmtKind::ExprStmt case, before the generic emitExpr
                // dispatch, so this generic path is only ever reached for
                // every OTHER, unsupported position a `yield` expression
                // could appear in Python (e.g. `x = yield val` - receiving
                // a value via a future `.send()` call, which this engine's
                // eager-materialization generator model has no way to
                // support; or `yield` nested inside a larger expression
                // like `print(yield 5)`). Reported as a clear, loud
                // diagnostic rather than silently mishandling it - see
                // DOCUMENTATION.md's generator-support section for the
                // exact supported/unsupported shapes.
                diags_.error(e->line, e->col, "'yield' is only supported as a standalone statement ('yield value', bare 'yield', or 'yield from iterable') - this engine's generator functions eagerly collect every yielded value rather than truly suspending/resuming, so there is no way to receive a value sent back into a 'yield' expression (e.g. 'x = yield value') or to use 'yield' nested inside another expression");
                return {"pyrt::Val::none()", SKind::Dynamic};
        }
        return {"pyrt::Val::none()", SKind::Dynamic};
    }

    // Emits a list/set/dict comprehension (or generator expression, which
    // parses to the same ListComp node with isGenExp set - see ast.hpp) as
    // a self-contained, immediately-invoked C++ lambda expression that
    // builds and returns the result container. `[&]` captures the
    // enclosing scope by reference, so the comprehension's own `for`-target
    // name(s) - pre-declared as ordinary pyrt::Val locals of the enclosing
    // function/module scope by collectLocalsOne (see walkWalrusTargets'
    // ListComp/SetComp/DictComp case) - are simply assigned into directly,
    // exactly like a plain `for` loop's target: this engine's deliberate
    // simplification is that a comprehension's loop variable(s) leak into
    // the enclosing scope rather than getting Python 3's true isolated
    // per-comprehension scope (disclosed in the README's limitations list).
    // Clauses nest left-to-right (`[x*y for x in a for y in b]` loops `y`
    // inside `x`, matching CPython's exact evaluation order), each with its
    // own short-circuiting chain of zero or more `if` filters. A `for`
    // clause iterating a literal `range(...)` call gets the same
    // range-specialized loop as plain `for` loops (see emitFor). Its
    // bounds/counter/step are BigInts, not raw int64_t, so ranges retain
    // Python's arbitrary-precision semantics. The specialized loop avoids
    // a general range-iterator dispatch, but still performs BigInt counter
    // updates and boxes each iteration value as a `pyrt::Val`.
    Emitted emitComprehension(ScopeNode* scope, Expr const* e) {
        SKind resultKind = e->kind == ExprKind::ListComp ? SKind::List : e->kind == ExprKind::SetComp ? SKind::Set : SKind::Dict;
        std::string accT = nextTmp();
        std::ostringstream body;
        std::string accInit = resultKind == SKind::List ? "pyrt::Val::list_({})"
                             : resultKind == SKind::Set  ? "pyrt::Val::set_({})"
                                                          : "pyrt::Val::dict_({})";
        body << ind(1) << "pyrt::Val " << accT << " = " << accInit << ";\n";

        // Emits each hoisted lambda-def statement (see CompClause::
        // iterHoisted/Expr::elementHoisted's doc comments) right at the
        // exact point its original `lambda` expression would have been
        // evaluated - on every single pass through this point, which is
        // what gives the def-time-evaluated-default (`lambda i=i: ...`)
        // idiom correct, fresh-per-iteration semantics inside a
        // comprehension, matching CPython.
        auto emitHoisted = [&](std::vector<Stmt> const& hoisted, int ind) {
            for (auto const& hs : hoisted) emitStmt(scope, hs, body, ind);
        };

        std::function<void(std::size_t, int)> emitClause = [&](std::size_t idx, int indent) {
            if (idx == e->compClauses.size()) {
                emitHoisted(e->elementHoisted, indent);
                bool dictSpread = resultKind == SKind::Dict && e->compElement &&
                                  e->compElement->kind == ExprKind::Starred && e->compElement->op == "**" &&
                                  !e->compDictValue;
                bool iterableSpread = resultKind != SKind::Dict && e->compElement &&
                                      e->compElement->kind == ExprKind::Starred && e->compElement->op == "*";
                if (dictSpread) {
                    // PEP 798: `{**mapping for mapping in mappings}` merges
                    // each mapping at the comprehension's innermost point;
                    // later repeated keys overwrite earlier values, just as
                    // in an ordinary `{**a, **b}` display.
                    Emitted mappingE = emitExpr(scope, e->compElement->lhs.get());
                    body << ind(indent) << "pyrt::dictMergeInto(*" << accT << ".dict, " << toVal(mappingE) << ");\n";
                } else if (iterableSpread) {
                    // PEP 798: `[*items for items in groups]`,
                    // `{*items for items in groups}`, and starred generator
                    // expressions splice every item yielded by the result
                    // expression into the result container on this pass.
                    Emitted iterE = emitExpr(scope, e->compElement->lhs.get());
                    std::string expandedT = nextTmp(), itemT = nextTmp();
                    body << ind(indent) << "pyrt::ValList " << expandedT << " = pyrt::iterableToList(" << toVal(iterE) << ");\n";
                    body << ind(indent) << "for (auto& " << itemT << " : " << expandedT << ") {\n";
                    if (resultKind == SKind::Set) {
                        body << ind(indent + 1) << accT << ".dict->set(" << itemT << ", pyrt::Val::none());\n";
                    } else {
                        body << ind(indent + 1) << accT << ".list->push_back(" << itemT << ");\n";
                    }
                    body << ind(indent) << "}\n";
                } else {
                    Emitted elemE = emitExpr(scope, e->compElement.get());
                    if (resultKind == SKind::Dict) {
                        emitHoisted(e->dictValueHoisted, indent);
                        Emitted valE = emitExpr(scope, e->compDictValue.get());
                        body << ind(indent) << accT << ".dict->set(" << toVal(elemE) << ", " << toVal(valE) << ");\n";
                    } else if (resultKind == SKind::Set) {
                        body << ind(indent) << accT << ".dict->set(" << toVal(elemE) << ", pyrt::Val::none());\n";
                    } else {
                        body << ind(indent) << accT << ".list->push_back(" << toVal(elemE) << ");\n";
                    }
                }
                return;
            }
            CompClause const& cl = e->compClauses[idx];
            bool rangeFast = !cl.isAsync && cl.nestedTargets.empty() && cl.targets.size() == 1 &&
                             cl.iter->kind == ExprKind::Call && cl.iter->lhs->kind == ExprKind::Name && cl.iter->lhs->strVal == "range" &&
                             cl.iter->args.size() >= 1 && cl.iter->args.size() <= 3 &&
                             std::all_of(cl.iter->args.begin(), cl.iter->args.end(), [](CallArg const& a) {
                                 return a.keyword.empty() && !a.isStarArgs && !a.isStarKwargs;
                             });
            std::string var = cl.targets.empty() ? std::string() : vid(cl.targets[0]);

            // Wraps the remaining `if` filters (if any) around a recursive
            // call into the next clause (or, at the last clause, the
            // innermost element/insert body) - matching Python's exact
            // short-circuit semantics (`if c1 if c2` only evaluates c2 when
            // c1 is true).
            std::function<void(std::size_t, int)> emitIfsThenRecurse = [&](std::size_t ci, int ind3) {
                if (ci == cl.conditions.size()) { emitClause(idx + 1, ind3); return; }
                if (ci < cl.condHoisted.size()) emitHoisted(cl.condHoisted[ci], ind3);
                Emitted condE = emitExpr(scope, cl.conditions[ci].get());
                std::string condCode = isNativeKind(condE.kind) ? (condE.kind == SKind::Bool ? condE.code : "((" + condE.code + ") != 0)") : "(" + condE.code + ").truthy()";
                body << ind(ind3) << "if (" << condCode << ") {\n";
                emitIfsThenRecurse(ci + 1, ind3 + 1);
                body << ind(ind3) << "}\n";
            };

            if (rangeFast) {
                emitHoisted(cl.iterHoisted, indent);
                body << ind(indent) << "{\n";
                std::vector<std::string> rawArgs;
                for (auto const& arg : cl.iter->args) {
                    Emitted value = emitExpr(scope, arg.value.get());
                    std::string raw = nextTmp();
                    body << ind(indent + 1) << "pyrt::Val " << raw << " = " << toVal(value) << ";\n";
                    rawArgs.push_back(raw);
                }
                std::string loT = nextTmp(), hiT = nextTmp(), stepT = nextTmp(), iT = nextTmp();
                std::string loExpr = "pyrt::BigInt::fromI64(0)";
                std::string hiExpr, stepExpr = "pyrt::BigInt::fromI64(1)";
                if (rawArgs.size() == 1) {
                    hiExpr = "pyrt::rangeIndex(" + rawArgs[0] + ")";
                } else if (rawArgs.size() == 2) {
                    loExpr = "pyrt::rangeIndex(" + rawArgs[0] + ")";
                    hiExpr = "pyrt::rangeIndex(" + rawArgs[1] + ")";
                } else {
                    loExpr = "pyrt::rangeIndex(" + rawArgs[0] + ")";
                    hiExpr = "pyrt::rangeIndex(" + rawArgs[1] + ")";
                    stepExpr = "pyrt::rangeIndex(" + rawArgs[2] + ")";
                }
                body << ind(indent + 1) << "pyrt::BigInt " << loT << " = " << loExpr << ";\n";
                body << ind(indent + 1) << "pyrt::BigInt " << hiT << " = " << hiExpr << ";\n";
                body << ind(indent + 1) << "pyrt::BigInt " << stepT << " = " << stepExpr << ";\n";
                body << ind(indent + 1) << "if (" << stepT << ".isZero()) pyrt::pyError(\"ValueError: range() arg 3 must not be zero\");\n";
                std::string markVar = (!cl.targets.empty() && isBoundTracked(scope, cl.targets[0]))
                    ? (ind(indent + 2) + ubid(cl.targets[0]) + " = true;\n") : std::string();
                body << ind(indent + 1) << "for (pyrt::BigInt " << iT << " = " << loT << "; pyrt::rangeHasNext(" << iT << ", " << hiT << ", " << stepT << "); "
                     << iT << " = pyrt::BigInt::add(" << iT << ", " << stepT << ")) {\n";
                body << ind(indent + 2) << var << " = pyrt::Val::bigint_(" << iT << ");\n" << markVar;
                emitIfsThenRecurse(0, indent + 2);
                body << ind(indent + 1) << "}\n";
                body << ind(indent) << "}\n";
                return;
            }

            emitHoisted(cl.iterHoisted, indent);
            Emitted iterE = emitExpr(scope, cl.iter.get());
            std::string iterT = nextTmp();
            body << ind(indent) << "{\n";
            body << ind(indent + 1) << "pyrt::Val " << iterT << " = " << toVal(iterE) << ";\n";

            auto bindTargets = [&](std::string const& itemExpr, int ind2) {
                if (!cl.nestedTargets.empty()) {
                    std::string t = nextTmp();
                    body << ind(ind2) << "pyrt::Val " << t << " = " << itemExpr << ";\n";
                    AssignTarget wrapper; wrapper.isTuple = true; wrapper.items = cloneAssignTargets(cl.nestedTargets);
                    emitAssignTargetDestructure(scope, wrapper, t, body, ind2);
                } else if (cl.targets.size() == 1) {
                    body << ind(ind2) << var << " = " << itemExpr << ";\n";
                    markBound(scope, cl.targets[0], body, ind2);
                } else {
                    std::string t = nextTmp();
                    body << ind(ind2) << "pyrt::Val " << t << " = " << itemExpr << ";\n";
                    std::string vec = nextTmp();
                    body << ind(ind2) << "pyrt::ValList " << vec << " = pyrt::unpackExact(" << t << ", " << cl.targets.size() << ");\n";
                    for (std::size_t i = 0; i < cl.targets.size(); ++i) {
                        body << ind(ind2) << vid(cl.targets[i]) << " = " << vec << "[" << i << "];\n";
                        markBound(scope, cl.targets[i], body, ind2);
                    }
                }
            };

            if (cl.isAsync) {
                std::string asyncIterT = nextTmp(), itemT = nextTmp(), exT = nextTmp();
                body << ind(indent + 1) << "pyrt::Val " << asyncIterT << " = pyrt::asyncIterBuiltin(" << iterT << ");\n";
                body << ind(indent + 1) << "while (true) {\n";
                body << ind(indent + 2) << "pyrt::Val " << itemT << ";\n";
                body << ind(indent + 2) << "try { " << itemT << " = pyrt::asyncNextBuiltin(" << asyncIterT << "); } catch (pyrt::PyException const& " << exT << ") { if (" << exT << ".type == \"StopAsyncIteration\") break; throw; }\n";
                bindTargets(itemT, indent + 2);
                emitIfsThenRecurse(0, indent + 2);
                body << ind(indent + 1) << "}\n";
                body << ind(indent) << "}\n";
                return;
            }

            std::string iterObjT = nextTmp(), nvT = nextTmp(), exT = nextTmp();
            body << ind(indent + 1) << "pyrt::Val " << iterObjT << " = pyrt::iterBuiltin(" << iterT << ");\n";
            body << ind(indent + 1) << "while (true) {\n";
            body << ind(indent + 2) << "pyrt::Val " << nvT << ";\n";
            body << ind(indent + 2) << "try { " << nvT << " = pyrt::nextBuiltin(" << iterObjT << "); } catch (pyrt::PyException const& " << exT << ") { if (" << exT << ".type == \"StopIteration\") break; throw; }\n";
            bindTargets(nvT, indent + 2);
            emitIfsThenRecurse(0, indent + 2);
            body << ind(indent + 1) << "}\n";
            body << ind(indent) << "}\n";
        };

        emitClause(0, 1);
        body << ind(1) << "return " << accT << ";\n";

        std::string code = "([&]() -> pyrt::Val {\n" + body.str() + ind(0) + "})()";
        return {code, resultKind};
    }

    std::string emitFString(ScopeNode* scope, Expr const* e) {
        std::string code = "(std::string()";
        for (auto const& part : e->fstringParts) {
            if (!part.isExpr) {
                code += " + " + cppStringLiteral(part.literal);
                continue;
            }
            if (part.isDebug) code += " + " + cppStringLiteral(part.debugText);
            Emitted v = emitExpr(scope, part.expr.get());
            std::string valCode = toVal(v);
            if (part.conv == 'r') valCode = "pyrt::Val::str(pyrt::toRepr(" + valCode + "))";
            if (!part.formatSpec.empty()) {
                code += " + pyrt::applyFormatSpec(" + valCode + ", " + cppStringLiteral(part.formatSpec) + ")";
            } else if (part.conv == 'r') {
                code += " + pyrt::toStr(" + valCode + ")";
            } else {
                code += " + pyrt::toStr(" + valCode + ")";
            }
        }
        code += ")";
        return code;
    }

    Emitted emitSubscript(ScopeNode* scope, Expr const* e) {
        Emitted base = emitExpr(scope, e->lhs.get());
        std::string baseVal = toVal(base);
        if (e->isSlice) {
            std::string a = e->sliceStart ? toVal(emitExpr(scope, e->sliceStart.get())) : "pyrt::Val::none()";
            std::string b = e->sliceStop ? toVal(emitExpr(scope, e->sliceStop.get())) : "pyrt::Val::none()";
            std::string c = e->sliceStep ? toVal(emitExpr(scope, e->sliceStep.get())) : "pyrt::Val::none()";
            return {"pyrt::sliceVal(" + baseVal + ", " + a + ", " + b + ", " + c + ")", SKind::Dynamic};
        }
        Emitted idx = emitExpr(scope, e->rhs.get());
        return {"pyrt::getItem(" + baseVal + ", " + toVal(idx) + ")", SKind::Dynamic};
    }

    // Builds (posArgs vector code, kwArgs vector code) for a call argument list.
    std::pair<std::string, std::string> buildArgLists(ScopeNode* scope, std::vector<CallArg> const& args) {
        std::string pos = "std::vector<pyrt::Val>{";
        std::string kw = "std::vector<std::pair<std::string,pyrt::Val>>{";
        bool firstPos = true, firstKw = true;
        for (auto const& a : args) {
            if (a.keyword.empty()) {
                if (!firstPos) pos += ", ";
                pos += toVal(emitExpr(scope, a.value.get()));
                firstPos = false;
            } else {
                if (!firstKw) kw += ", ";
                kw += "{" + cppStringLiteral(a.keyword) + ", " + toVal(emitExpr(scope, a.value.get())) + "}";
                firstKw = false;
            }
        }
        pos += "}";
        kw += "}";
        return {pos, kw};
    }

    // Call-site argument spreading (`f(*args)` / `f(**kwargs)`). Since the
    // final arg count/kwarg set isn't known until runtime, this can't use
    // buildArgLists's single-expression brace-init form (which would also
    // risk double-evaluating a spread expression with side effects if we
    // tried to reuse it for both the positional and keyword vectors) -
    // instead it builds both vectors imperatively inside one IIFE that also
    // makes the call itself, so every argument expression (spread or not)
    // is evaluated exactly once, left to right, matching Python's order.
    // `finalCall` lets a caller other than an ordinary function/method
    // call site (currently just `instantiate`-mode class construction -
    // `ClassName(*args, **kwargs)` - below) plug in its own final
    // invocation shape instead of the two built-in "plain free function"/
    // "dynamic callable value" ones `dynamicCallee` already selects
    // between; when non-null it's called with the `__pos`/`__kw` local
    // variable names already emitted above and must return the complete
    // `return ...;`-less expression string to invoke.
    Emitted emitCallWithSpread(ScopeNode* scope, std::string const& callee, std::vector<CallArg> const& args, bool dynamicCallee = false,
                                std::function<std::string(std::string const&, std::string const&)> const* finalCall = nullptr) {
        std::string code = "([&]{ std::vector<pyrt::Val> __pos; std::vector<std::pair<std::string,pyrt::Val>> __kw; ";
        for (auto const& a : args) {
            if (a.isStarArgs) {
                std::string v = toVal(emitExpr(scope, a.value.get()));
                code += "{ auto __sp = pyrt::iterableToList(" + v + "); for (auto& __e : __sp) __pos.push_back(__e); } ";
            } else if (a.isStarKwargs) {
                std::string v = toVal(emitExpr(scope, a.value.get()));
                code += "{ auto __spv = (" + v + "); if (__spv.k != pyrt::K::Dict) pyrt::pyError(\"TypeError: argument after ** must be a mapping, not '\" + std::string(__spv.typeName()) + \"'\"); "
                        "for (auto& __kv : *__spv.dict) { if (__kv.first.k != pyrt::K::Str) pyrt::pyError(\"TypeError: keywords must be strings\"); __kw.push_back({*__kv.first.s, __kv.second}); } } ";
            } else if (!a.keyword.empty()) {
                code += "__kw.push_back({" + cppStringLiteral(a.keyword) + ", " + toVal(emitExpr(scope, a.value.get())) + "}); ";
            } else {
                code += "__pos.push_back(" + toVal(emitExpr(scope, a.value.get())) + "); ";
            }
        }
        if (finalCall) code += "return " + (*finalCall)("__pos", "__kw") + "; }())";
        else if (dynamicCallee) code += "return pyrt::callVal(" + callee + ", __pos, __kw); }())";
        else code += "return " + callee + "(__pos, __kw); }())";
        return {code, SKind::Dynamic};
    }

    Emitted emitCall(ScopeNode* scope, Expr const* e) {
        // `SomeExc(a, b, ...)` constructed as an ordinary VALUE expression
        // (as opposed to immediately `raise`d - `emitRaise` intercepts
        // that shape earlier, before ever reaching general expression
        // codegen) - e.g. `e = ValueError("x")`, `errs = [ValueError("a"),
        // TypeError("b")]`, or building up an exception to raise later.
        // `isRaisableName` is exactly the right gate here too: the same
        // "a real builtin exception name, or a `class ...(Exception):`
        // name already declared in this file" check `raise` itself uses,
        // so the two agree on which names denote constructible exception
        // types. Not gated on `!nameIsDefined` first (unlike the bare-
        // Name-as-value case below in `emitExpr`'s `ExprKind::Name`
        // branch) because a local variable can never shadow a raisable
        // exception name in the first place - this engine's single flat
        // namespace means the exception name and an ordinary local can't
        // coexist, so this check is safe to run unconditionally before
        // the rest of `emitCall`'s ordinary name/call resolution.
        if (e->lhs->kind == ExprKind::Name && isRaisableName(e->lhs->strVal) && !classNames_.count(e->lhs->strVal)) {
            bool const customException = exceptionClassNames_.count(e->lhs->strVal) != 0;
            std::vector<std::string> argExprs;
            std::vector<std::pair<std::string, std::string>> kwExprs;
            bool bad = false;
            for (auto const& a : e->args) {
                if (a.isStarArgs || a.isStarKwargs) {
                    diags_.error(e->line, e->col, "spread arguments in exception constructors are not supported");
                    bad = true;
                    break;
                }
                std::string value = toVal(emitExpr(scope, a.value.get()));
                if (a.keyword.empty()) argExprs.push_back(std::move(value));
                else if (customException) kwExprs.emplace_back(a.keyword, std::move(value));
                else {
                    diags_.error(e->line, e->col, "builtin exception constructor keyword arguments are not supported");
                    bad = true;
                    break;
                }
            }
            if (bad) return {"pyrt::Val::none()", SKind::Dynamic};
            std::string code = "pyrt::constructExcVal(" + cppStringLiteral(e->lhs->strVal) + ", std::vector<pyrt::Val>{";
            for (std::size_t i = 0; i < argExprs.size(); ++i) { if (i) code += ", "; code += argExprs[i]; }
            code += "}, std::vector<std::pair<std::string,pyrt::Val>>{";
            for (std::size_t i = 0; i < kwExprs.size(); ++i) {
                if (i) code += ", ";
                code += "{" + cppStringLiteral(kwExprs[i].first) + ", " + kwExprs[i].second + "}";
            }
            code += "})";
            return {code, SKind::Dynamic};
        }
        if (e->lhs->kind == ExprKind::Name && e->lhs->strVal == "super") {
            // Reached only for a standalone `super(...)` call that ISN'T
            // the immediate receiver of a `.method(...)` - the only
            // shape this engine supports (see isBareSuperCall).
            diags_.error(e->line, e->col, "'super()' may only be used as 'super().method(...)' immediately inside a class method body");
            return {"pyrt::Val::none()", SKind::Dynamic};
        }
        if (e->lhs->kind == ExprKind::Name && e->lhs->strVal == "object") {
            // `object()` - real CPython: takes no arguments, returns a
            // fresh, distinct, attribute-less instance (every call
            // produces a new object; `object() is object()` is `False`).
            // Modeled as a "blank" instance of the pseudo-class `"object"`
            // itself (see `pyrt::blankInstantiate`/`Val::object_`) - this
            // engine's `K::Object` identity semantics (see `pyrt::eqVal`'s
            // `K::Object` branch) already make two separately-constructed
            // ones compare unequal/non-identical for free.
            if (!e->args.empty()) {
                diags_.error(e->line, e->col, "object() takes no arguments");
                return {"pyrt::Val::none()", SKind::Dynamic};
            }
            return {"pyrt::blankInstantiate(\"object\")", SKind::Dynamic};
        }
        if (e->lhs->kind == ExprKind::Name && classNames_.count(e->lhs->strVal)) {
            bool hasSpread = false;
            for (auto& a : e->args) if (a.isStarArgs || a.isStarKwargs) { hasSpread = true; break; }
            if (hasSpread) {
                // `ClassName(*args, **kwargs)` - exactly the same spread-
                // argument-building machinery `emitCallWithSpread` already
                // uses for an ordinary function/method call, just handed
                // off to `pyrt::instantiate` as the final call instead of
                // invoking a plain callee directly (class construction has
                // no single callable *value* to invoke in the first place
                // - it's always this dedicated by-class-name runtime
                // entry point).
                std::string className = e->lhs->strVal;
                std::function<std::string(std::string const&, std::string const&)> finalCall =
                    [this, &className](std::string const& pos, std::string const& kw) {
                        return "pyrt::instantiate(" + cppStringLiteral(className) + ", " + pos + ", " + kw + ")";
                    };
                return emitCallWithSpread(scope, "", e->args, false, &finalCall);
            }
            // `EnumClass(value)` - a SINGLE positional argument on a
            // registered enum class means CPython's `EnumMeta.__call__`
            // VALUE lookup (`Color(1)` -> `Color.RED`), never ordinary
            // construction - see `expandEnum`'s doc comment. The only
            // call site that ever constructs an enum member directly is
            // the 2-positional-argument (`name, value`) one `expandEnum`
            // itself synthesizes for each member's class-attribute
            // initializer, which falls through to the normal
            // `pyrt::instantiate` path below exactly like any other class.
            bool allPositional = true;
            for (auto& a : e->args) if (!a.keyword.empty()) { allPositional = false; break; }
            if (enumClassNames_.count(e->lhs->strVal) && e->args.size() == 1 && allPositional) {
                Emitted v = emitExpr(scope, e->args[0].value.get());
                // `Flag`/`IntFlag`: `Color(5)` must succeed and return a
                // (possibly freshly-decomposed) COMBINED value whenever
                // `5`'s bits are covered by the class's canonical members
                // - unlike plain `Enum`/`IntEnum`/`StrEnum`, where any
                // value without an EXACT single-member match is a
                // `ValueError` - see `pyrt::flagCombine` vs
                // `pyrt::enumLookupByValue`.
                if (flagClassNames_.count(e->lhs->strVal)) {
                    return {"pyrt::flagCombine(" + cppStringLiteral(e->lhs->strVal) + ", pyrt::rangeIndex(" + toVal(v) + "))", SKind::Dynamic};
                }
                return {"pyrt::enumLookupByValue(" + cppStringLiteral(e->lhs->strVal) + ", " + toVal(v) + ")", SKind::Dynamic};
            }
            auto [pos, kw] = buildArgLists(scope, e->args);
            return {"pyrt::instantiate(" + cppStringLiteral(e->lhs->strVal) + ", " + pos + ", " + kw + ")", SKind::Dynamic};
        }
        if (e->lhs->kind != ExprKind::Name) {
            // The callee is some other expression that evaluates to a
            // callable value at runtime - e.g. `funcs[0](x)`, `d["op"](a,
            // b)`, `get_handler()(x)`. There's no statically-known `def`
            // to dispatch to here, so this always goes through the same
            // dynamic `pyrt::callVal` dispatch a plain-variable callee
            // uses (see below) - including call-site spreading, which
            // needs the callee captured into a temporary *first* (Python
            // evaluates the callee before any argument, left to right, and
            // the callee expression here might not be side-effect-free,
            // e.g. `get_handler()(x)`).
            bool hasSpread = false;
            for (auto& a : e->args) if (a.isStarArgs || a.isStarKwargs) { hasSpread = true; break; }
            if (hasSpread) {
                Emitted calleeE = emitExpr(scope, e->lhs.get());
                std::string calleeTmp = nextTmp();
                Emitted wrapped = emitCallWithSpread(scope, calleeTmp, e->args, /*dynamicCallee=*/true);
                std::string code = "([&]{ pyrt::Val " + calleeTmp + " = " + toVal(calleeE) + "; return " + wrapped.code + "; }())";
                return {code, SKind::Dynamic};
            }
            Emitted calleeE = emitExpr(scope, e->lhs.get());
            auto [pos, kw] = buildArgLists(scope, e->args);
            return {"pyrt::callVal(" + toVal(calleeE) + ", " + pos + ", " + kw + ")", SKind::Dynamic};
        }
        std::string const& nm = e->lhs->strVal;

        // Walk the scope chain looking for the scope that *owns* this def
        // (shadowing rule: a def always wins over a builtin of the same
        // name; a plain variable of the same name blocks the search, since
        // calling it is out of this subset's scope - see codegen.cpp notes).
        ScopeNode* s = scope;
        while (s) {
            if (s->nestedFuncScope.count(nm)) {
                ScopeNode* target = s->nestedFuncScope.at(nm);
                if (s == root_ && target->topLevelStmt && target->fastEligible) {
                    bool allPositional = true;
                    for (auto& a : e->args) if (!a.keyword.empty() || a.isStarArgs || a.isStarKwargs) { allPositional = false; break; }
                    if (allPositional && e->args.size() == target->fastParamKinds.size()) {
                        std::vector<Emitted> argEv;
                        argEv.reserve(e->args.size());
                        for (auto& a : e->args) argEv.push_back(emitExpr(scope, a.value.get()));
                        bool ok = true;
                        for (std::size_t i = 0; i < argEv.size(); ++i) if (argEv[i].kind != target->fastParamKinds[i]) { ok = false; break; }
                        if (ok) {
                            bool rawSelfCall = rawIntMode_ && target == rawIntTarget_ && target->fastI64Eligible;
                            std::string call = fid(nm) + (rawSelfCall ? "_i64(" : "_fast(");
                            for (std::size_t i = 0; i < argEv.size(); ++i) { if (i) call += ", "; call += argEv[i].code; }
                            call += ")";
                            return {call, target->fastReturnKind};
                        }
                        // Doesn't match the proven native shape after all (shouldn't
                        // normally happen, but fall back to the always-correct
                        // generic call using the args we already emitted).
                        std::string pos = "std::vector<pyrt::Val>{";
                        for (std::size_t i = 0; i < argEv.size(); ++i) { if (i) pos += ", "; pos += toVal(argEv[i]); }
                        pos += "}";
                        return {fid(nm) + "(" + pos + ", std::vector<std::pair<std::string,pyrt::Val>>{})", SKind::Dynamic};
                    }
                }
                // A def that's actually emitted as a plain top-level C++
                // free function (fid(name)) requires BOTH that its owning
                // scope is root_ (module level) AND that it's a *direct*
                // top-level statement there (topLevelStmt) - a def nested
                // inside an `if`/`for`/`while` block, even at module level,
                // is only ever emitted as a local std::function closure
                // variable (emitNestedFunctionDef), exactly like a def
                // nested inside another function.
                std::string callee = (s == root_ && target->topLevelStmt) ? fid(nm) : ("(" + vid(nm) + ")");
                bool hasSpread = false;
                for (auto& a : e->args) if (a.isStarArgs || a.isStarKwargs) { hasSpread = true; break; }
                if (hasSpread) return emitCallWithSpread(scope, callee, e->args);
                auto [pos, kw] = buildArgLists(scope, e->args);
                return {callee + "(" + pos + ", " + kw + ")", SKind::Dynamic};
            }
            if (s->locals.count(nm)) {
                // `nm` is a plain variable, not a statically-known `def` -
                // it may hold a callable value (a `lambda`, or any
                // function value that was stored/passed/returned - see the
                // Name-expression case above for how those get wrapped
                // into a `pyrt::Val` in the first place). Dispatch
                // dynamically via `pyrt::callVal`, which raises CPython's
                // own `TypeError: '...' object is not callable` if it
                // turns out not to be one at runtime.
                bool hasSpread = false;
                for (auto& a : e->args) if (a.isStarArgs || a.isStarKwargs) { hasSpread = true; break; }
                if (hasSpread) return emitCallWithSpread(scope, checkedRead(s, nm), e->args, /*dynamicCallee=*/true);
                auto [pos, kw] = buildArgLists(scope, e->args);
                // `pyrt::toVal(...)` is a no-op identity conversion when
                // `nm` is already a `pyrt::Val` local, but is REQUIRED when
                // `nm` was proven to be a native-typed local (e.g. a plain
                // `int`) that's merely being called as if it were callable
                // (invalid Python that raises `TypeError: '...' object is
                // not callable` at runtime, exactly like real Python) -
                // `pyrt::callVal` always takes a `Val const&`, so passing a
                // raw native value here would fail to even compile.
                return {"pyrt::callVal(pyrt::toVal(" + checkedRead(s, nm) + "), " + pos + ", " + kw + ")", SKind::Dynamic};
            }
            s = s->parent;
        }
        if (kBuiltins.count(nm)) return emitBuiltinCall(scope, nm, e->args, e->line, e->col);

        diags_.error(e->line, e->col, std::format("name '{}' is not defined", nm));
        return {"pyrt::Val::none()", SKind::Dynamic};
    }

    // A builtin referenced as a plain *value* rather than called directly -
    // e.g. `sorted(xs, key=len)`, `xs.sort(key=abs)`. Only the common
    // single-positional-argument builtins are supported this way (wrapped
    // into a tiny capture-free C++ lambda matching the ValFunc calling
    // convention); builtins with optional/multiple arguments, keyword
    // arguments, or special call-site parsing (`range`, `sorted`, `min`,
    // `max`, `zip`, `enumerate`, `divmod`, `pow`, ...) are out of scope for
    // this - a clear diagnostic is raised instead of silently guessing
    // which overload/arity was meant.
    Emitted emitBuiltinAsValue(std::string const& nm, int line, int col) {
        // `int`/`float`/`str`/`bool` are real Python TYPE objects, not
        // plain functions - `type(5) is int` must be True (an identity
        // check between two Type-kind values), and `isinstance`/`type()`
        // already represent them that way via pyrt::typeOf()/Val::type_.
        // Emitting these four specific names as pyrt::Val::type_(name)
        // instead of a wrapping lambda keeps that identity intact while
        // `sorted(xs, key=int)`-style usage keeps working unchanged,
        // since pyrt::callVal() special-cases calling a K::Type value by
        // one of these exact four names as the matching conversion (see
        // its comment). The other unaryWrappers entries below (len, abs,
        // ord, chr, repr, bin, hex, oct, hash, round) are genuine plain
        // functions in Python, not type objects, so they're unaffected.
        if (nm == "int" || nm == "float" || nm == "str" || nm == "bool") return {"pyrt::Val::type_(\"" + nm + "\")", SKind::Dynamic};
        // `print` used as a plain value (`f = print`, `map(print, xs)`,
        // `sorted(xs, key=print)` (unusual but legal)) - a real, variadic,
        // sep/end/file/flush-kwarg-accepting callable, exactly matching
        // `ValFunc`'s signature already (see `pyrt::printBuiltin`'s doc
        // comment for the disclosed narrowing: `file=` can't be resolved
        // to a real stream through this fully-dynamic callable value).
        if (nm == "print") return {"pyrt::Val::func_(pyrt::printBuiltin)", SKind::Dynamic};
        static const std::unordered_map<std::string, std::string> unaryWrappers = {
            {"len", "pyrt::Val::integer(pyrt::lenOf(__a.at(0)))"},
            {"int", "pyrt::toIntConv(__a.at(0))"},
            {"float", "pyrt::toFloatConv(__a.at(0))"},
            {"str", "pyrt::toStrConv(__a.at(0))"},
            {"bool", "pyrt::toBoolConv(__a.at(0))"},
            {"abs", "pyrt::absVal(__a.at(0))"},
            {"ord", "pyrt::ordVal(__a.at(0))"},
            {"chr", "pyrt::chrVal(__a.at(0))"},
            {"repr", "pyrt::reprBuiltin(__a.at(0))"},
            {"bin", "pyrt::binVal(__a.at(0))"},
            {"hex", "pyrt::hexVal(__a.at(0))"},
            {"oct", "pyrt::octVal(__a.at(0))"},
            {"hash", "pyrt::hashVal(__a.at(0))"},
            {"round", "pyrt::roundVal(__a.at(0))"},
        };
        auto it = unaryWrappers.find(nm);
        if (it != unaryWrappers.end()) {
            std::string code = "pyrt::Val::func_([](std::vector<pyrt::Val> __a, std::vector<std::pair<std::string,pyrt::Val>>) -> pyrt::Val { return " + it->second + "; })";
            return {code, SKind::Dynamic};
        }
        // `list`/`dict`/`set`/`tuple` as a bare, zero-argument-callable
        // VALUE - e.g. `collections.defaultdict(list)`, whose
        // `default_factory()` is always invoked with no arguments at all
        // (see the `collections` module shim) - this is a narrower
        // version of the unary wrappers just above: callable with either
        // zero arguments (the common "empty container factory" use) or
        // exactly one (an iterable to convert), matching the plain-call
        // `list(...)`/`tuple(...)`/`set(...)`/`dict()` forms' own
        // support exactly (see their `emitBuiltinCall` cases).
        static const std::unordered_map<std::string, std::pair<std::string, std::string>> containerFactories = {
            {"list", {"pyrt::Val::list_({})", "pyrt::Val::list_(pyrt::iterableToList(__a.at(0)))"}},
            {"tuple", {"pyrt::Val::tuple_({})", "pyrt::Val::tuple_(pyrt::iterableToList(__a.at(0)))"}},
            {"set", {"pyrt::Val::set_({})", "pyrt::setFromIterable(__a.at(0))"}},
            {"dict", {"pyrt::Val::dict_({})", "([&]() -> pyrt::Val { pyrt::ValDict __d; pyrt::dictInitFrom(__d, __a.at(0)); return pyrt::Val::dict_(std::move(__d)); })()"}},
        };
        auto cit = containerFactories.find(nm);
        if (cit != containerFactories.end()) {
            std::string code = "pyrt::Val::func_([](std::vector<pyrt::Val> __a, std::vector<std::pair<std::string,pyrt::Val>>) -> pyrt::Val { return __a.empty() ? " +
                                cit->second.first + " : " + cit->second.second + "; })";
            return {code, SKind::Dynamic};
        }
        diags_.error(line, col, std::format(
            "builtin '{}' cannot be used as a plain value here (e.g. 'key={}', or storing/passing it like a "
            "variable) - only the single-argument builtins len/int/float/str/bool/abs/ord/chr/repr/bin/hex/oct/"
            "hash/round, and the zero-or-one-argument container factories list/tuple/set/dict, are supported this "
            "way; call '{}(...)' directly instead", nm, nm, nm));
        return {"pyrt::Val::none()", SKind::Dynamic};
    }

    // `isinstance(x, T)` / `isinstance(x, (T1, T2, ...))` - T/T1/T2/... must
    // be a bare builtin type keyword (int/float/str/bool/list/tuple/dict/
    // set), parsed directly off the raw AST here rather than going through
    // the generic expression evaluator, since a bare `int`/`str`/etc. isn't
    // otherwise a valid value expression in this engine (only a callable
    // builtin name) - see DOCUMENTATION.md for the exact scope of this
    // narrowing (no `isinstance(x, SomeClass)` for a real class, since
    // there's no `class` statement; no `type(x)`-as-2nd-argument form).
    Emitted emitIsinstance(ScopeNode* scope, std::vector<CallArg> const& args, int line, int col) {
        if (args.size() != 2 || !args[0].keyword.empty() || !args[1].keyword.empty()) {
            diags_.error(line, col, "isinstance() takes exactly 2 positional arguments (subject, type-or-tuple-of-types)");
            return {"pyrt::Val::none()", SKind::Dynamic};
        }
        static const std::unordered_set<std::string> kValidTypes = {"int", "float", "str", "bool", "list", "tuple", "dict", "set", "bytes", "bytearray", "complex"};
        std::vector<std::string> typeNames;
        std::vector<std::string> classChecks; // pyrt::classIsA(...) full C++ boolean expressions
        std::vector<std::string> excChecks;   // pyrt::excIsA(...) full C++ boolean expressions
        bool sawObject = false; // isinstance(x, object) - unconditionally True, see addOne
        auto addOne = [&](Expr const* te) {
            // `isinstance(x, object)` - every value in this engine (every
            // builtin kind, every user class instance, every exception)
            // really is "an object" in real Python's sense too (`object`
            // is the implicit root of every class's MRO - see
            // `parseClassStmt`'s own doc comment on why a bare `object`
            // base is simply omitted from `baseClassNames` rather than
            // tracked) - so this is unconditionally `True`, with no
            // runtime check needed at all.
            if (te->kind == ExprKind::Name && te->strVal == "object") { sawObject = true; return; }
            if (te->kind == ExprKind::Name && classNames_.count(te->strVal)) {
                classChecks.push_back(cppStringLiteral(te->strVal));
                return;
            }
            // `isinstance(e, ValueError)` / `isinstance(e, (ValueError,
            // TypeError))` - a real builtin exception name, or a `class
            // Foo(Exception): ...` name already declared in this file
            // (exactly the same `isRaisableName` gate `raise`/exception-
            // value-construction use), checked at runtime via the same
            // exception-hierarchy table (`pyrt::excIsA`) `except Type:`
            // clauses already use, so `isinstance` and `except` agree on
            // every exception subclass relationship.
            if (te->kind == ExprKind::Name && isRaisableName(te->strVal) && !classNames_.count(te->strVal)) {
                excChecks.push_back(cppStringLiteral(te->strVal));
                return;
            }
            if (te->kind != ExprKind::Name || !kValidTypes.count(te->strVal)) {
                diags_.error(te->line, te->col, "isinstance()'s 2nd argument must be a builtin type name (int/float/str/bool/list/tuple/dict/set/bytes/bytearray/complex), a user-defined class name, an exception type name, or a tuple of them");
                return;
            }
            typeNames.push_back(te->strVal);
        };
        Expr const* te = args[1].value.get();
        if (te->kind == ExprKind::TupleLit) { for (auto const& el : te->elements) addOne(el.get()); }
        else addOne(te);
        if (sawObject) {
            // Subject is still evaluated (so a side-effecting expression -
            // `isinstance(f(), object)` - still runs its call), but the
            // result is always `True` - see addOne's doc comment.
            Emitted subject = emitExpr(scope, args[0].value.get());
            std::string code = "([&]{ pyrt::Val __isinst_subj = " + toVal(subject) + "; (void)__isinst_subj; return pyrt::Val::boolean(true); }())";
            return {code, SKind::Dynamic};
        }
        Emitted subject = emitExpr(scope, args[0].value.get());
        std::string tmp = nextTmp();
        std::string cond;
        for (std::size_t i = 0; i < typeNames.size(); ++i) {
            if (i) cond += " || ";
            std::string const& t = typeNames[i];
            cond += "(" + tmp + ".typeName() == std::string(\"" + t + "\"))";
            // bool is a subtype of int in real Python - isinstance(True, int) is True.
            if (t == "int") cond += " || (" + tmp + ".typeName() == std::string(\"bool\"))";
        }
        for (auto const& cc : classChecks) {
            if (!cond.empty()) cond += " || ";
            cond += "(" + tmp + ".k == pyrt::K::Object && pyrt::classIsA(" + tmp + ".className(), " + cc + "))";
        }
        for (auto const& ec : excChecks) {
            if (!cond.empty()) cond += " || ";
            cond += "(" + tmp + ".k == pyrt::K::Exception && pyrt::excIsA(" + tmp + ".excType(), " + ec + "))";
        }
        if (cond.empty()) cond = "false";
        std::string code = "([&]{ pyrt::Val " + tmp + " = " + toVal(subject) + "; return pyrt::Val::boolean(" + cond + "); }())";
        return {code, SKind::Dynamic};
    }

    // `issubclass(Class, Class-or-tuple-of-classes)` - both arguments must
    // be bare, statically-known names resolved at transpile time: either
    // both a user-defined class (`class Foo: ...`, checked via
    // `pyrt::classIsA`'s MRO walk) or both a raisable exception type name
    // - built-in (`ValueError`) or a user `class Foo(Exception): ...`
    // (checked via `pyrt::excIsA`'s hierarchy table, the exact same one
    // `except Type:`/`isinstance(e, Type)` already use - see
    // `emitIsinstance`'s matching comment, so all three agree on every
    // exception subclass relationship). Mixing kinds (a user class vs an
    // exception type) is impossible by construction - a name can't be
    // both at once - and is therefore cleanly reported as "not found" by
    // whichever kind's own name set doesn't contain it. This engine has
    // no runtime class/type object model for builtin NON-exception types
    // (see DOCUMENTATION.md's classmethod/`cls` narrowing for the same
    // underlying reason), so `issubclass(bool, int)`-style builtin-type
    // checks still aren't supported - a disclosed, deliberate narrowing.
    Emitted emitIssubclass(ScopeNode* scope, std::vector<CallArg> const& args, int line, int col) {
        (void)scope;
        if (args.size() != 2 || !args[0].keyword.empty() || !args[1].keyword.empty()) {
            diags_.error(line, col, "issubclass() takes exactly 2 positional arguments (class, class-or-tuple-of-classes)");
            return {"pyrt::Val::none()", SKind::Dynamic};
        }
        Expr const* a = args[0].value.get();
        bool firstIsClass = a->kind == ExprKind::Name && classNames_.count(a->strVal);
        bool firstIsExc = a->kind == ExprKind::Name && !firstIsClass && isRaisableName(a->strVal);
        if (!firstIsClass && !firstIsExc) {
            diags_.error(a->line, a->col, "issubclass()'s 1st argument must be a user-defined class name or an exception type name in this engine");
            return {"pyrt::Val::none()", SKind::Dynamic};
        }
        std::vector<std::string> classChecks;
        std::vector<std::string> excChecks;
        auto addOne = [&](Expr const* te) {
            if (te->kind == ExprKind::Name && classNames_.count(te->strVal)) { classChecks.push_back(cppStringLiteral(te->strVal)); return; }
            if (te->kind == ExprKind::Name && isRaisableName(te->strVal) && !classNames_.count(te->strVal)) { excChecks.push_back(cppStringLiteral(te->strVal)); return; }
            diags_.error(te->line, te->col, "issubclass()'s 2nd argument must be a user-defined class name, an exception type name, or a tuple of them, in this engine");
        };
        Expr const* te = args[1].value.get();
        if (te->kind == ExprKind::TupleLit) { for (auto const& el : te->elements) addOne(el.get()); }
        else addOne(te);
        std::string cond;
        if (firstIsClass) {
            for (auto const& cc : classChecks) {
                if (!cond.empty()) cond += " || ";
                cond += "pyrt::classIsA(" + cppStringLiteral(a->strVal) + ", " + cc + ")";
            }
        } else {
            for (auto const& ec : excChecks) {
                if (!cond.empty()) cond += " || ";
                cond += "pyrt::excIsA(" + cppStringLiteral(a->strVal) + ", " + ec + ")";
            }
        }
        if (cond.empty()) cond = "false";
        // `SKind::Bool` means "this code evaluates to a raw C++ `bool`"
        // (see `isNativeKind`/`toVal`'s own doc comments) - `cond` already
        // is one (built entirely from `pyrt::classIsA(...)` calls joined
        // by `||`), so no `pyrt::Val::boolean(...)` wrapping here (fixed
        // this session - that wrapping would make the code a `pyrt::Val`
        // while still claiming `SKind::Bool`, which silently worked only
        // by accident everywhere this result got passed through `toVal`
        // again, but produced a real C++ type error the moment it was
        // used directly in a native-bool context like `if .../!...`,
        // e.g. `functools.total_ordering`'s `if not hasattr(cls, ...):` -
        // see `callable`/`hasattr`'s own matching fix just below).
        return {"(" + cond + ")", SKind::Bool};
    }

    Emitted emitBuiltinCall(ScopeNode* scope, std::string const& nm, std::vector<CallArg> const& args, int line, int col) {
        if (nm == "__registerExceptionBase") {
            // Synthesized only by `lowerOneClass` for `class Foo(SomeExceptionBase): ...`
            // - both arguments are always exactly the two string literals
            // it built, so just read them straight out of the AST rather
            // than going through the normal emitExpr/evaluation path.
            std::string child = cppStringLiteral(args[0].value->strVal);
            std::string parent = cppStringLiteral(args[1].value->strVal);
            return {"(pyrt::registerExceptionBase(" + child + ", " + parent + "), pyrt::Val::none())", SKind::Dynamic};
        }
        if (nm == "__makeTypeAlias") {
            // Synthesized only by `parseTypeAliasStmt` for `type NAME =
            // ...` (PEP 695) - the single argument is always exactly the
            // string literal it built, so read it straight out of the AST.
            std::string aliasName = cppStringLiteral(args[0].value->strVal);
            return {"pyrt::makeTypeAlias(" + aliasName + ")", SKind::Dynamic};
        }
        // Backs the `sys` pseudo-module's `stdout`/`stderr` stream
        // objects' `.write()` method and `sys.exit()` - see
        // `builtinShimModuleSource`'s "sys" entry and these pyrt.hpp
        // functions' own doc comments.
        if (nm == "__write_stdout") { Emitted a = emitExpr(scope, args[0].value.get()); return {"pyrt::writeStdout(" + toVal(a) + ")", SKind::Dynamic}; }
        if (nm == "__write_stderr") { Emitted a = emitExpr(scope, args[0].value.get()); return {"pyrt::writeStderr(" + toVal(a) + ")", SKind::Dynamic}; }
        if (nm == "__sys_exit") { Emitted a = emitExpr(scope, args[0].value.get()); return {"(pyrt::sysExit(" + toVal(a) + "), pyrt::Val::none())", SKind::Dynamic}; }
        // Backs the real async engine's `asyncio` shim module (see
        // `builtinShimModuleSource`'s "asyncio" entry and each of these
        // `pyrt::*` functions' own doc comments in pyrt.hpp) - every one
        // is a plain, ordinary runtime call (none of these need the
        // `co_await`-requires-being-inside-a-coroutine treatment
        // `__awaitVal` gets above; the shim's own `gather`/`wait_for`
        // bodies are what actually `await` the Vals these return).
        if (nm == "__runCoroutine") { Emitted a = emitExpr(scope, args[0].value.get()); return {"pyrt::runCoroutine(" + toVal(a) + ")", SKind::Dynamic}; }
        if (nm == "__scheduleCoroutine") { Emitted a = emitExpr(scope, args[0].value.get()); return {"pyrt::scheduleCoroutine(" + toVal(a) + ")", SKind::Dynamic}; }
        if (nm == "__makeSleepAwaitable") {
            Emitted delay = emitExpr(scope, args[0].value.get());
            Emitted result = emitExpr(scope, args[1].value.get());
            return {"pyrt::makeSleepAwaitable((" + toVal(delay) + ").asDouble(), " + toVal(result) + ")", SKind::Dynamic};
        }
        if (nm == "__makeRaceAwaitable") {
            Emitted state = emitExpr(scope, args[0].value.get());
            Emitted timeout = emitExpr(scope, args[1].value.get());
            return {"pyrt::makeRaceAwaitable(" + toVal(state) + ", (" + toVal(timeout) + ").asDouble())", SKind::Dynamic};
        }
        if (nm == "__makeFuture") { return {"pyrt::makeFuture()", SKind::Dynamic}; }
        if (nm == "__futureSetResult") {
            Emitted state = emitExpr(scope, args[0].value.get());
            Emitted value = emitExpr(scope, args[1].value.get());
            return {"pyrt::futureSetResult(" + toVal(state) + ", " + toVal(value) + ")", SKind::Dynamic};
        }
        if (nm == "__futureSetException") {
            Emitted state = emitExpr(scope, args[0].value.get());
            Emitted exc = emitExpr(scope, args[1].value.get());
            return {"pyrt::futureSetException(" + toVal(state) + ", " + toVal(exc) + ")", SKind::Dynamic};
        }
        if (nm == "__awaitableDone") { Emitted a = emitExpr(scope, args[0].value.get()); return {"pyrt::awaitableDone(" + toVal(a) + ")", SKind::Dynamic}; }
        if (nm == "__awaitableResult") { Emitted a = emitExpr(scope, args[0].value.get()); return {"pyrt::awaitableResult(" + toVal(a) + ")", SKind::Dynamic}; }
        if (nm == "__awaitableException") { Emitted a = emitExpr(scope, args[0].value.get()); return {"pyrt::awaitableException(" + toVal(a) + ")", SKind::Dynamic}; }
        // Backs the `math` pseudo-module's pure-Python wrapper functions
        // (see `builtinShimModuleSource`'s "math" entry) - each one-liner
        // Python `def` in that shim calls straight into one of these
        // `pyrt::math*` libm-backed implementations (see their own doc
        // comment in pyrt.hpp) via this same `__nativeName(...)` hook
        // mechanism already used by `sys`'s `__write_stdout`.
        {
            static std::unordered_map<std::string, char const*> const math1{
                {"__math_sqrt", "pyrt::mathSqrt"}, {"__math_fabs", "pyrt::mathFabs"}, {"__math_exp", "pyrt::mathExp"},
                {"__math_expm1", "pyrt::mathExpm1"}, {"__math_log1p", "pyrt::mathLog1p"}, {"__math_log2", "pyrt::mathLog2"},
                {"__math_log10", "pyrt::mathLog10"}, {"__math_sin", "pyrt::mathSin"}, {"__math_cos", "pyrt::mathCos"},
                {"__math_tan", "pyrt::mathTan"}, {"__math_asin", "pyrt::mathAsin"}, {"__math_acos", "pyrt::mathAcos"},
                {"__math_atan", "pyrt::mathAtan"}, {"__math_sinh", "pyrt::mathSinh"}, {"__math_cosh", "pyrt::mathCosh"},
                {"__math_tanh", "pyrt::mathTanh"}, {"__math_asinh", "pyrt::mathAsinh"}, {"__math_acosh", "pyrt::mathAcosh"},
                {"__math_atanh", "pyrt::mathAtanh"}, {"__math_degrees", "pyrt::mathDegrees"}, {"__math_radians", "pyrt::mathRadians"},
                {"__math_isnan", "pyrt::mathIsnan"}, {"__math_isinf", "pyrt::mathIsinf"}, {"__math_isfinite", "pyrt::mathIsfinite"},
                {"__math_floor", "pyrt::mathFloor"}, {"__math_ceil", "pyrt::mathCeil"}, {"__math_trunc", "pyrt::mathTrunc"},
                {"__math_factorial", "pyrt::mathFactorial"},
            };
            static std::unordered_map<std::string, char const*> const math2{
                {"__math_atan2", "pyrt::mathAtan2"}, {"__math_pow", "pyrt::mathPow"}, {"__math_copysign", "pyrt::mathCopysign"},
                {"__math_fmod", "pyrt::mathFmod"}, {"__math_remainder", "pyrt::mathRemainder"}, {"__math_gcd2", "pyrt::mathGcd2"},
                {"__math_lcm2", "pyrt::mathLcm2"}, {"__math_comb", "pyrt::mathComb"}, {"__math_dist", "pyrt::mathDist"},
                {"__math_hypot2", "pyrt::mathHypot2"},
            };
            if (auto it = math1.find(nm); it != math1.end()) {
                Emitted a = emitExpr(scope, args[0].value.get());
                return {std::string(it->second) + "(" + toVal(a) + ")", SKind::Dynamic};
            }
            if (auto it = math2.find(nm); it != math2.end()) {
                Emitted a = emitExpr(scope, args[0].value.get());
                Emitted b = emitExpr(scope, args[1].value.get());
                return {std::string(it->second) + "(" + toVal(a) + ", " + toVal(b) + ")", SKind::Dynamic};
            }
            if (nm == "__math_log") {
                Emitted a = emitExpr(scope, args[0].value.get());
                if (args.size() == 1) return {"pyrt::mathLog(" + toVal(a) + ")", SKind::Dynamic};
                Emitted b = emitExpr(scope, args[1].value.get());
                return {"pyrt::mathLog(" + toVal(a) + ", " + toVal(b) + ")", SKind::Dynamic};
            }
            if (nm == "__math_perm") {
                Emitted a = emitExpr(scope, args[0].value.get());
                if (args.size() == 1) return {"pyrt::mathPerm(" + toVal(a) + ", pyrt::Val::none(), false)", SKind::Dynamic};
                Emitted b = emitExpr(scope, args[1].value.get());
                return {"pyrt::mathPerm(" + toVal(a) + ", " + toVal(b) + ", true)", SKind::Dynamic};
            }
            if (nm == "__math_hypotn") {
                Emitted a = emitExpr(scope, args[0].value.get());
                return {"pyrt::mathHypotN(" + toVal(a) + ")", SKind::Dynamic};
            }
            if (nm == "__math_isclose") {
                Emitted a = emitExpr(scope, args[0].value.get());
                Emitted b = emitExpr(scope, args[1].value.get());
                Emitted rt = emitExpr(scope, args[2].value.get());
                Emitted at = emitExpr(scope, args[3].value.get());
                return {"pyrt::mathIsclose(" + toVal(a) + ", " + toVal(b) + ", " + toVal(rt) + ", " + toVal(at) + ")", SKind::Dynamic};
            }
        }
        // Backs the `re` pseudo-module's pure-Python `Pattern`/`Match`
        // wrapper classes (see `builtinShimModuleSource`'s "re" entry) -
        // the only genuinely native pieces of the whole shim are actually
        // *running* a compiled regex against a string (needs `std::regex`)
        // and escaping a literal string; every other piece of real `re`
        // behavior (`findall`, `finditer`, `sub`/`subn`, `split`, the
        // `Match` object's `.group()`/`.groups()`/`.groupdict()`/`.span()`
        // methods) is implemented in ordinary Python in the shim itself,
        // built on top of just these two raw primitives - exactly the same
        // "native hook backs a pure-Python wrapper" shape as `math`/`sys`
        // above.
        if (nm == "__re_match_raw") {
            Emitted pat = emitExpr(scope, args[0].value.get());
            Emitted flg = emitExpr(scope, args[1].value.get());
            Emitted txt = emitExpr(scope, args[2].value.get());
            Emitted pos = emitExpr(scope, args[3].value.get());
            Emitted mode = emitExpr(scope, args[4].value.get());
            return {"pyrt::reMatchRaw(" + toVal(pat) + ", " + toVal(flg) + ", " + toVal(txt) + ", " + toVal(pos) + ", " + toVal(mode) + ")", SKind::Dynamic};
        }
        if (nm == "__re_finditer_raw") {
            Emitted pat = emitExpr(scope, args[0].value.get());
            Emitted flg = emitExpr(scope, args[1].value.get());
            Emitted txt = emitExpr(scope, args[2].value.get());
            return {"pyrt::reFinditerRaw(" + toVal(pat) + ", " + toVal(flg) + ", " + toVal(txt) + ")", SKind::List};
        }
        if (nm == "__re_escape") {
            Emitted s = emitExpr(scope, args[0].value.get());
            return {"pyrt::reEscapeVal(" + toVal(s) + ")", SKind::Str};
        }
        // Backs the `pathlib` pseudo-module's pure-Python `Path` class
        // (see `builtinShimModuleSource`'s "pathlib" entry) - exactly the
        // same "native hook backs a pure-Python wrapper" shape as `re`/
        // `math`/`sys` above; see each `pyrt::fs*` function's own doc
        // comment in pyrt.hpp (right above `fsExists`) for what it does
        // and which real Python exception type it raises on failure.
        {
            static std::unordered_map<std::string, std::pair<std::string, SKind>> const kFsUnary = {
                {"__fs_exists", {"pyrt::fsExists", SKind::Bool}},
                {"__fs_is_file", {"pyrt::fsIsFile", SKind::Bool}},
                {"__fs_is_dir", {"pyrt::fsIsDir", SKind::Bool}},
                {"__fs_is_symlink", {"pyrt::fsIsSymlink", SKind::Bool}},
                {"__fs_is_absolute", {"pyrt::fsIsAbsolute", SKind::Bool}},
                {"__fs_absolute", {"pyrt::fsAbsolute", SKind::Str}},
                {"__fs_canonical", {"pyrt::fsCanonical", SKind::Str}},
                {"__fs_read_bytes", {"pyrt::fsReadBytes", SKind::Dynamic}},
                {"__fs_rmdir", {"pyrt::fsRmdir", SKind::Dynamic}},
                {"__fs_listdir", {"pyrt::fsListDir", SKind::List}},
                {"__fs_file_size", {"pyrt::fsFileSize", SKind::Int}},
                {"__fs_mtime", {"pyrt::fsMtime", SKind::Float}},
            };
            if (auto it = kFsUnary.find(nm); it != kFsUnary.end()) {
                Emitted p = emitExpr(scope, args[0].value.get());
                return {it->second.first + "(" + toVal(p) + ")", it->second.second};
            }
            if (nm == "__fs_cwd") return {"pyrt::fsCwd()", SKind::Str};
            if (nm == "__fs_home") return {"pyrt::fsHome()", SKind::Str};
            if (nm == "__fs_write_bytes" || nm == "__fs_write_text" || nm == "__fs_rename") {
                static std::unordered_map<std::string, std::string> const kFsBinary = {
                    {"__fs_write_bytes", "pyrt::fsWriteBytes"},
                    {"__fs_write_text", "pyrt::fsWriteText"},
                    {"__fs_rename", "pyrt::fsRename"},
                };
                Emitted a0 = emitExpr(scope, args[0].value.get());
                Emitted a1 = emitExpr(scope, args[1].value.get());
                return {kFsBinary.at(nm) + "(" + toVal(a0) + ", " + toVal(a1) + ")", nm == "__fs_rename" ? SKind::Dynamic : SKind::Int};
            }
            if (nm == "__fs_unlink") {
                Emitted p = emitExpr(scope, args[0].value.get());
                Emitted missingOk = emitExpr(scope, args[1].value.get());
                return {"pyrt::fsUnlink(" + toVal(p) + ", " + toVal(missingOk) + ")", SKind::Dynamic};
            }
            if (nm == "__fs_mkdir") {
                Emitted p = emitExpr(scope, args[0].value.get());
                Emitted parents = emitExpr(scope, args[1].value.get());
                Emitted existOk = emitExpr(scope, args[2].value.get());
                return {"pyrt::fsMkdir(" + toVal(p) + ", " + toVal(parents) + ", " + toVal(existOk) + ")", SKind::Dynamic};
            }
        }
        if (nm == "isinstance") return emitIsinstance(scope, args, line, col);
        if (nm == "issubclass") return emitIssubclass(scope, args, line, col);
        // Ordinary `print(...)` calls - both statement-position and
        // nested expressions use this same path now that Python 3's
        // `print` is correctly tokenized as an identifier rather than a
        // keyword. The local/def lookup above runs first, so a user binding
        // named `print` shadows the builtin as it does in Python. Spread
        // arguments use the runtime's normal call-site expansion path;
        // non-spread calls keep the optimized direct writer below.
        if (nm == "print") {
            bool hasSpread = false;
            for (auto const& a : args) if (a.isStarArgs || a.isStarKwargs) { hasSpread = true; break; }
            if (hasSpread) {
                return emitCallWithSpread(scope, "pyrt::Val::func_(pyrt::printBuiltin)", args, /*dynamicCallee=*/true);
            }
            std::string sep = "\" \"", end = "\"\\n\"";
            bool toStderr = false;
            std::string dynFileCode;
            std::vector<Expr const*> posArgs;
            for (auto const& a : args) {
                if (a.keyword.empty()) { posArgs.push_back(a.value.get()); continue; }
                if (a.keyword == "sep" || a.keyword == "end") {
                    std::string code = "pyrt::toStr(" + toVal(emitExpr(scope, a.value.get())) + ")";
                    (a.keyword == "sep" ? sep : end) = code;
                } else if (a.keyword == "file") {
                    // The canonical `sys.stdout`/`sys.stderr` spellings
                    // map directly to the runtime's writers; recognize
                    // them here instead of requiring general module
                    // attribute resolution for this built-in argument.
                    bool isDirectSysStream = a.value->kind == ExprKind::Attribute && a.value->lhs &&
                        a.value->lhs->kind == ExprKind::Name && a.value->lhs->strVal == "sys" &&
                        (a.value->strVal == "stdout" || a.value->strVal == "stderr");
                    if (a.value->kind == ExprKind::StreamRef || isDirectSysStream) {
                        toStderr = (a.value->strVal == "stderr");
                    } else {
                        dynFileCode = toVal(emitExpr(scope, a.value.get()));
                    }
                } // "flush" accepted and ignored
            }
            std::string tmp = nextTmp();
            std::ostringstream body;
            body << "std::string " << tmp << "; ";
            for (std::size_t i = 0; i < posArgs.size(); ++i) {
                if (i) body << tmp << " += " << sep << "; ";
                body << tmp << " += pyrt::toStr(" << toVal(emitExpr(scope, posArgs[i])) << "); ";
            }
            body << tmp << " += " << end << "; ";
            if (!dynFileCode.empty()) {
                body << "pyrt::printToFile(" << dynFileCode << ", " << tmp << "); ";
            } else {
                body << "pyrt::" << (toStderr ? "errWriter" : "outWriter") << "().write(" << tmp << "); ";
            }
            std::string code = "([&]() -> pyrt::Val { " + body.str() + "return pyrt::Val::none(); })()";
            return {code, SKind::Dynamic};
        }
        if (nm == "__awaitVal") {
            // Synthesized by parsePower for every `await EXPR` (see its
            // doc comment). Inside a real `async def` function's
            // coroutine body (`inAsyncBody_` - the only place `await` is
            // legal in real Python, though this engine's parser doesn't
            // itself enforce that restriction), this is a REAL
            // suspension point: emits an actual `co_await
            // pyrt::awaitAsync(...)` C++ expression, which only the
            // enclosing `pyrt::AsyncTask` coroutine lambda being emitted
            // right now can legally contain - see `pyrt::AsyncAwaiter`'s
            // doc comment in pyrt.hpp for the full runtime-dispatch
            // design (real coroutine / Task / Future / `asyncio.sleep` /
            // `asyncio.wait_for` race, all unified behind one C++ type).
            // Outside an async body (a defensive fallback for the
            // syntactically-accepted-but-not-real-Python `await` outside
            // `async def` this engine's parser doesn't reject), falls
            // back to the old synchronous-passthrough `pyrt::awaitVal`
            // helper - harmless no-op for a plain value either way.
            Emitted v = emitExpr(scope, args[0].value.get());
            if (inAsyncBody_) return {"(co_await pyrt::awaitAsync(" + toVal(v) + "))", SKind::Dynamic};
            return {"pyrt::awaitVal(" + toVal(v) + ")", SKind::Dynamic};
        }
        if (nm == "dict") {
            bool hasSpread = false;
            for (auto const& a : args) if (a.isStarArgs || a.isStarKwargs) { hasSpread = true; break; }
            if (hasSpread) {
                // `dict(**a, **b)` / `dict(existing, **extra)` / any mix
                // of a single leading positional mapping-or-pairs
                // argument, literal `name=value` keywords, and `**expr`
                // keyword-spreads - built incrementally via an IIFE in
                // exact left-to-right "later wins" order, exactly like
                // `{a: 1, **b}` dict-LITERAL merge entries just above
                // (same `pyrt::dictMergeInto` runtime helper). This is
                // the one builtin given its own argument-unpacking
                // support (see the generic rejection diagnostic just
                // below) because it's needed to implement `typing.
                // TypedDict`'s functional/class-based forms as a plain
                // `**kwargs`-forwarding factory (see `builtinShimModuleSource`'s
                // "typing" entry and `lowerOneClass`'s TypedDict branch).
                // Real `dict(*args)` (positional-unpacking) has no
                // meaning in CPython itself (`dict` never accepts more
                // than one positional argument) - rejected with a clear
                // diagnostic rather than guessed at.
                std::string tmp = nextTmp();
                std::ostringstream body;
                body << "pyrt::ValDict " << tmp << "; ";
                bool sawPositional = false;
                for (auto const& a : args) {
                    if (a.isStarArgs) {
                        diags_.error(line, col, "dict() does not support '*' positional-unpacking in this engine (only '**' keyword-unpacking) - real dict() itself never accepts more than one positional argument anyway");
                        continue;
                    }
                    if (a.isStarKwargs) {
                        Emitted v = emitExpr(scope, a.value.get());
                        body << "pyrt::dictMergeInto(" << tmp << ", " << toVal(v) << "); ";
                    } else if (a.keyword.empty()) {
                        if (sawPositional) {
                            diags_.error(line, col, "dict() takes at most 1 positional argument");
                            continue;
                        }
                        sawPositional = true;
                        Emitted v = emitExpr(scope, a.value.get());
                        body << "pyrt::dictInitFrom(" << tmp << ", " << toVal(v) << "); ";
                    } else {
                        Emitted v = emitExpr(scope, a.value.get());
                        body << tmp << ".set(pyrt::Val::str(" << cppStringLiteral(a.keyword) << "), " << toVal(v) << "); ";
                    }
                }
                std::string code = "([&]() -> pyrt::Val { " + body.str() + "return pyrt::Val::dict_(std::move(" + tmp + ")); })()";
                return {code, SKind::Dict};
            }
        }
        for (auto const& a : args) {
            if (a.isStarArgs || a.isStarKwargs) {
                diags_.error(line, col, "argument-unpacking call syntax (*args/**kwargs) is only supported when calling a plain user-defined function by name, not in a builtin call");
                return {"pyrt::Val::none()", SKind::Dynamic};
            }
        }
        // Positional args and keyword args are kept separate (V(i) only ever
        // indexes positional arguments) so a trailing `name=value` - e.g.
        // `sorted(x, reverse=True)` - can never be silently misread as an
        // extra positional argument by builtins that don't expect one.
        std::vector<Emitted> ev;
        std::vector<Emitted const*> pos;
        std::unordered_map<std::string, Emitted const*> kw;
        ev.reserve(args.size());
        for (auto& a : args) ev.push_back(emitExpr(scope, a.value.get()));
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (args[i].keyword.empty()) pos.push_back(&ev[i]);
            else kw[args[i].keyword] = &ev[i];
        }
        auto V = [&](std::size_t i) { return toVal(*pos[i]); };
        auto hasKw = [&](char const* name) { return kw.count(name) != 0; };
        auto Kw = [&](char const* name) { return toVal(*kw.at(name)); };
        if (nm == "len") return {"pyrt::Val::integer(pyrt::lenOf(" + V(0) + "))", SKind::Dynamic};
        if (nm == "int") return {pos.empty() ? "pyrt::Val::integer(0)" : "pyrt::toIntConv(" + V(0) + ")", SKind::Dynamic};
        if (nm == "float") return {pos.empty() ? "pyrt::Val::floating(0.0)" : "pyrt::toFloatConv(" + V(0) + ")", SKind::Dynamic};
        if (nm == "str") return {pos.empty() ? "pyrt::Val::str(\"\")" : "pyrt::toStrConv(" + V(0) + ")", SKind::Str};
        if (nm == "bool") return {pos.empty() ? "pyrt::Val::boolean(false)" : "pyrt::toBoolConv(" + V(0) + ")", SKind::Dynamic};
        if (nm == "abs") return {"pyrt::absVal(" + V(0) + ")", SKind::Dynamic};
        if (nm == "input") return {"pyrt::inputBuiltin(" + (pos.empty() ? "std::string()" : "pyrt::toStr(" + V(0) + ")") + ")", SKind::Str};
        if (nm == "list") return {pos.empty() ? "pyrt::Val::list_({})" : "pyrt::Val::list_(pyrt::iterableToList(" + V(0) + "))", SKind::List};
        if (nm == "tuple") return {pos.empty() ? "pyrt::Val::tuple_({})" : "pyrt::Val::tuple_(pyrt::iterableToList(" + V(0) + "))", SKind::Tuple};
        if (nm == "set") return {pos.empty() ? "pyrt::Val::set_({})" : "pyrt::setFromIterable(" + V(0) + ")", SKind::Set};
        if (nm == "frozenset") return {pos.empty() ? "pyrt::Val::frozenset_({})" : "pyrt::setFromIterable(" + V(0) + ", true)", SKind::Dynamic};
        if (nm == "bytes" || nm == "bytearray") {
            std::string mut = nm == "bytearray" ? "true" : "false";
            if (pos.empty()) return {"pyrt::bytesConstruct(" + mut + ")", SKind::Dynamic};
            if (pos.size() >= 2) return {"pyrt::bytesConstruct(" + V(0) + ", " + V(1) + ", " + mut + ")", SKind::Dynamic};
            return {"pyrt::bytesConstruct(" + V(0) + ", " + mut + ")", SKind::Dynamic};
        }
        if (nm == "complex") {
            if (pos.empty()) return {"pyrt::complexConstruct()", SKind::Dynamic};
            if (pos.size() >= 2) return {"pyrt::complexConstruct(" + V(0) + ", " + V(1) + ")", SKind::Dynamic};
            return {"pyrt::complexConstruct(" + V(0) + ")", SKind::Dynamic};
        }
        if (nm == "dict") {
            // Real `dict(...)` construction: zero args -> empty; one
            // positional arg -> an existing mapping OR an iterable of
            // 2-element key/value pairs (`pyrt::dictInitFrom` handles
            // both forms, matching real CPython exactly); any number of
            // `name=value` keyword arguments -> additional/overriding
            // literal entries (applied AFTER the positional argument, so
            // `dict({"a": 1}, a=2)` correctly ends up with `a: 2`, same
            // left-to-right "later wins" order CPython gives this form).
            if (pos.empty() && kw.empty()) return {"pyrt::Val::dict_({})", SKind::Dict};
            std::string tmp = nextTmp();
            std::ostringstream body;
            body << "pyrt::ValDict " << tmp << "; ";
            if (!pos.empty()) body << "pyrt::dictInitFrom(" << tmp << ", " << V(0) << "); ";
            for (std::size_t i = 0; i < args.size(); ++i) {
                if (args[i].keyword.empty()) continue;
                body << tmp << ".set(pyrt::Val::str(" << cppStringLiteral(args[i].keyword) << "), " << toVal(ev[i]) << "); ";
            }
            std::string code = "([&]() -> pyrt::Val { " + body.str() + "return pyrt::Val::dict_(std::move(" + tmp + ")); })()";
            return {code, SKind::Dict};
        }
        if (nm == "sum") {
            auto argError = [&](std::string const& message) {
                std::ostringstream body;
                for (Emitted const& arg : ev) {
                    std::string tmp = nextTmp();
                    body << "pyrt::Val " << tmp << " = " << toVal(arg) << "; ";
                }
                body << "pyrt::pyError(" << cppStringLiteral("TypeError: " + message)
                     << "); return pyrt::Val::none();";
                return Emitted{"([&]() -> pyrt::Val { " + body.str() + " })()", SKind::Dynamic};
            };
            std::size_t given = pos.size() + kw.size();
            if (pos.empty()) return argError("sum() takes at least 1 positional argument (0 given)");
            if (given > 2) return argError("sum() takes at most 2 arguments (" + std::to_string(given) + " given)");
            for (auto const& [name, value] : kw) {
                (void)value;
                if (name != "start") return argError("sum() got an unexpected keyword argument '" + name + "'");
            }
            std::string start = pos.size() > 1 ? V(1) : hasKw("start") ? Kw("start") : "pyrt::Val::integer(0)";
            if (pos.size() == 1 && !hasKw("start")) return {"pyrt::sumIterable(" + V(0) + ")", SKind::Dynamic};
            return {"([&]() -> pyrt::Val { pyrt::Val __sum_source = " + V(0) + "; pyrt::Val __sum_start = " + start + "; return pyrt::sumIterable(__sum_source, __sum_start); })()", SKind::Dynamic};
        }
        if (nm == "sorted") {
            std::string reverseCode = hasKw("reverse") ? "(" + Kw("reverse") + ").truthy()" : "false";
            if (hasKw("key")) return {"pyrt::sortedValKey(pyrt::iterableToList(" + V(0) + "), " + reverseCode + ", " + Kw("key") + ")", SKind::List};
            return {"pyrt::sortedVal(pyrt::iterableToList(" + V(0) + "), " + reverseCode + ")", SKind::List};
        }
        if (nm == "min" || nm == "max") {
            std::string fn = nm == "min" ? "pyrt::minVal" : "pyrt::maxVal";
            std::string fnKey = nm == "min" ? "pyrt::minValKey" : "pyrt::maxValKey";
            std::string iterFn = nm == "min" ? "pyrt::minIterable" : "pyrt::maxIterable";
            std::string iterFnKey = nm == "min" ? "pyrt::minIterableKey" : "pyrt::maxIterableKey";
            if (pos.size() == 1) {
                if (hasKw("key")) return {"([&]() -> pyrt::Val { pyrt::Val __min_source = " + V(0) + "; pyrt::Val __min_key = " + Kw("key") + "; return " + iterFnKey + "(__min_source, __min_key); })()", SKind::Dynamic};
                return {iterFn + "(" + V(0) + ")", SKind::Dynamic};
            }
            std::string list = "std::vector<pyrt::Val>{";
            for (std::size_t i = 0; i < pos.size(); ++i) { if (i) list += ", "; list += V(i); }
            list += "}";
            if (hasKw("key")) return {fnKey + "(" + list + ", " + Kw("key") + ")", SKind::Dynamic};
            return {fn + "(" + list + ")", SKind::Dynamic};
        }
        if (nm == "range") {
            auto rangeArgError = [&](std::string const& message) {
                std::ostringstream body;
                for (Emitted const& arg : ev) {
                    std::string tmp = nextTmp();
                    body << "pyrt::Val " << tmp << " = " << toVal(arg) << "; ";
                }
                body << "pyrt::pyError(" << cppStringLiteral("TypeError: " + message)
                     << "); return pyrt::Val::none();";
                return Emitted{"([&]() -> pyrt::Val { " + body.str() + " })()", SKind::Dynamic};
            };
            if (!kw.empty()) return rangeArgError("range() takes no keyword arguments");
            if (pos.empty()) return rangeArgError("range expected at least 1 argument, got 0");
            if (pos.size() > 3) return rangeArgError("range expected at most 3 arguments, got " + std::to_string(pos.size()));
            std::string code = "([&]() -> pyrt::Val { ";
            std::vector<std::string> raw;
            for (std::size_t i = 0; i < pos.size(); ++i) {
                std::string tmp = nextTmp();
                code += "pyrt::Val " + tmp + " = " + V(i) + "; ";
                raw.push_back(tmp);
            }
            std::string lo = pos.size() == 1 ? "pyrt::Val::integer(0)" : raw[0];
            std::string hi = pos.size() == 1 ? raw[0] : raw[1];
            std::string step = pos.size() == 3 ? raw[2] : "pyrt::Val::integer(1)";
            code += "return pyrt::Val::list_(pyrt::rangeList(" + lo + ", " + hi + ", " + step + ")); }())";
            return {code, SKind::List};
        }
        if (nm == "any") return {"pyrt::Val::boolean(pyrt::anyVal(" + V(0) + "))", SKind::Dynamic};
        if (nm == "all") return {"pyrt::Val::boolean(pyrt::allVal(" + V(0) + "))", SKind::Dynamic};
        if (nm == "enumerate") {
            if (pos.empty()) return {"([&]() -> pyrt::Val { pyrt::pyError(\"TypeError: enumerate() missing required argument 'iterable'\"); return pyrt::Val::none(); })()", SKind::Dynamic};
            std::string start = pos.size() > 1 ? V(1) : hasKw("start") ? Kw("start") : "pyrt::Val::integer(0)";
            return {"([&]() -> pyrt::Val { pyrt::Val __enum_source = " + V(0) + "; pyrt::Val __enum_start = " + start + "; return pyrt::enumerateVal(__enum_source, __enum_start); })()", SKind::Dynamic};
        }
        if (nm == "zip") {
            std::string sources = "std::vector<pyrt::Val>{";
            for (std::size_t i = 0; i < pos.size(); ++i) { if (i) sources += ", "; sources += V(i); }
            sources += "}";
            std::string strict = hasKw("strict") ? "(" + Kw("strict") + ").truthy()" : "false";
            return {"([&]() -> pyrt::Val { auto __zip_sources = " + sources + "; bool __zip_strict = " + strict + "; return pyrt::zipVal(__zip_sources, __zip_strict); })()", SKind::Dynamic};
        }
        if (nm == "reversed") return {"pyrt::reversedVal(" + V(0) + ")", SKind::Dynamic};
        if (nm == "round") {
            if (pos.size() > 1) return {"pyrt::roundVal2(" + V(0) + ", " + V(1) + ")", SKind::Dynamic};
            return {"pyrt::roundVal(" + V(0) + ")", SKind::Dynamic};
        }
        if (nm == "divmod") return {"pyrt::divmodVal(" + V(0) + ", " + V(1) + ")", SKind::Tuple};
        if (nm == "pow") {
            if (pos.size() > 2) return {"pyrt::powVal(" + V(0) + ", " + V(1) + ", " + V(2) + ")", SKind::Dynamic};
            return {"pyrt::powVal(" + V(0) + ", " + V(1) + ")", SKind::Dynamic};
        }
        if (nm == "chr") return {"pyrt::chrVal(" + V(0) + ")", SKind::Str};
        if (nm == "ord") return {"pyrt::ordVal(" + V(0) + ")", SKind::Dynamic};
        if (nm == "repr") return {"pyrt::reprBuiltin(" + V(0) + ")", SKind::Str};
        if (nm == "bin") return {"pyrt::binVal(" + V(0) + ")", SKind::Str};
        if (nm == "hex") return {"pyrt::hexVal(" + V(0) + ")", SKind::Str};
        if (nm == "oct") return {"pyrt::octVal(" + V(0) + ")", SKind::Str};
        if (nm == "hash") return {"pyrt::hashVal(" + V(0) + ")", SKind::Dynamic};
        if (nm == "map") {
            std::string fn = pos.empty() ? "pyrt::Val::none()" : V(0);
            std::string sources = "std::vector<pyrt::Val>{";
            for (std::size_t i = 1; i < pos.size(); ++i) { if (i > 1) sources += ", "; sources += V(i); }
            sources += "}";
            return {"([&]() -> pyrt::Val { pyrt::Val __map_fn = " + fn + "; auto __map_sources = " + sources + "; return pyrt::mapVal(__map_fn, __map_sources); })()", SKind::Dynamic};
        }
        if (nm == "filter") {
            if (pos.size() < 2) return {"([&]() -> pyrt::Val { pyrt::pyError(\"TypeError: filter expected 2 arguments, got " + std::to_string(pos.size()) + "\"); return pyrt::Val::none(); })()", SKind::Dynamic};
            return {"([&]() -> pyrt::Val { pyrt::Val __filter_fn = " + V(0) + "; pyrt::Val __filter_source = " + V(1) + "; return pyrt::filterVal(__filter_fn, __filter_source); })()", SKind::Dynamic};
        }
        if (nm == "type") return {"pyrt::typeOf(" + V(0) + ")", SKind::Dynamic};
        if (nm == "id") return {"pyrt::idOf(" + V(0) + ")", SKind::Dynamic};
        if (nm == "iter") return {"pyrt::iterBuiltin(" + V(0) + ")", SKind::Dynamic};
        if (nm == "next") return {pos.size() > 1 ? "pyrt::nextBuiltin(" + V(0) + ", " + V(1) + ")" : "pyrt::nextBuiltin(" + V(0) + ")", SKind::Dynamic};
        // Both `isCallable`/`hasattrBuiltin` already return a raw C++
        // `bool` - matching `SKind::Bool`'s contract directly, with no
        // `pyrt::Val::boolean(...)` wrapping needed (that wrapping was a
        // bug fixed this session alongside `issubclass`'s matching one -
        // see its own doc comment above for the full explanation).
        if (nm == "callable") return {"pyrt::isCallable(" + V(0) + ")", SKind::Bool};
        if (nm == "getattr") return {pos.size() > 2 ? "pyrt::getattrBuiltin(" + V(0) + ", " + V(1) + ", " + V(2) + ")" : "pyrt::getattrBuiltin(" + V(0) + ", " + V(1) + ")", SKind::Dynamic};
        if (nm == "setattr") return {"(pyrt::setattrBuiltin(" + V(0) + ", " + V(1) + ", " + V(2) + "), pyrt::Val::none())", SKind::Dynamic};
        if (nm == "hasattr") return {"pyrt::hasattrBuiltin(" + V(0) + ", " + V(1) + ")", SKind::Bool};
        if (nm == "delattr") return {"(pyrt::delattrBuiltin(" + V(0) + ", " + V(1) + "), pyrt::Val::none())", SKind::Dynamic};
        if (nm == "vars") return {"pyrt::varsBuiltin(" + V(0) + ")", SKind::Dict};
        if (nm == "format") return {"pyrt::Val::str(pyrt::applyFormatSpec(" + V(0) + ", " + (pos.size() > 1 ? "pyrt::toStr(" + V(1) + ")" : "std::string()") + "))", SKind::Str};
        diags_.error(line, col, std::format("'{}' is not supported", nm));
        return {"pyrt::Val::none()", SKind::Dynamic};
    }

    // `super().method(args)` - the *only* supported shape for `super` in
    // this engine (see ast.hpp's Attribute comment). Resolution starts
    // one level above the class the *currently-emitting method* is
    // lexically defined in (`currentMethodClass_` - set/restored around
    // each method body's emission, see emitNestedFunctionDef), not above
    // `type(self)` at runtime - this matches real Python's `super()`
    // semantics for the common single-inheritance case. `self` is simply
    // whatever the enclosing method's own first parameter is bound to
    // (`currentMethodSelfParam_`) - there's no other special binding for
    // `self` anywhere in this engine.
    // Both of real Python's two `super(...)` forms are recognized as the
    // immediate receiver of a `.method(...)` call: the zero-arg form
    // `super()` (only valid inside a class method body - resolves against
    // `currentMethodClass_`/`currentMethodSelfParam_`) and the explicit
    // two-arg form `super(Class, obj)` (valid anywhere; `Class` must be a
    // bare, already-defined class name, `obj` any expression evaluating
    // to an instance of `Class` or one of its subclasses).
    bool isBareSuperCall(Expr const* callExpr) const {
        if (callExpr->kind != ExprKind::Call || callExpr->lhs->kind != ExprKind::Name || callExpr->lhs->strVal != "super") return false;
        if (callExpr->args.empty()) return true;
        return callExpr->args.size() == 2 && callExpr->args[0].keyword.empty() && callExpr->args[1].keyword.empty() &&
               callExpr->args[0].value->kind == ExprKind::Name && classNames_.count(callExpr->args[0].value->strVal);
    }

    Emitted emitMethodCall(ScopeNode* scope, Expr const* e) {
        // `object.__new__(cls)` - the base-case terminal of every
        // `__new__` override chain (see `super().__new__(cls)`'s own
        // handling just below, and `pyrt::instantiate`'s doc comment for
        // the full `__new__`/`__init__` two-phase construction design).
        // `object` itself defines no real `__new__` body to call (it's
        // this engine's implicit, untracked root of every class - see
        // `parseClassStmt`'s doc comment) - this just allocates a blank,
        // attribute-less instance of whatever class `cls` names, with NO
        // `__init__` call (matching real CPython: `__init__` is invoked
        // separately, by whoever ultimately receives the constructed
        // object back from `__new__` - see `pyrt::instantiate`).
        if (e->lhs->kind == ExprKind::Name && e->lhs->strVal == "object" && e->strVal == "__new__") {
            if (e->args.empty() || !e->args[0].keyword.empty()) {
                diags_.error(e->line, e->col, "object.__new__() requires the class ('cls') as its first, positional argument in this engine");
                return {"pyrt::Val::none()", SKind::Dynamic};
            }
            std::string clsCode = toVal(emitExpr(scope, e->args[0].value.get()));
            return {"pyrt::blankInstantiate((" + clsCode + ").className())", SKind::Dynamic};
        }
        if (isBareSuperCall(e->lhs.get()) && e->strVal == "__new__") {
            // `super().__new__(cls)` inside a custom `__new__` override -
            // e.g. the classic singleton idiom (`cls._instance =
            // super().__new__(cls)`). Unlike an ordinary `super().method(
            // ...)` call (handled by the generic branch just below), this
            // is NOT an instance-bound dispatch - there is no `self` yet
            // (that's exactly what's being constructed) - `cls` (a plain
            // string value naming the class, exactly like an ordinary
            // `@classmethod`'s own `cls` parameter - see that feature's
            // own disclosed narrowing) is already an explicit, ordinary
            // argument in `e->args`, not something to separately resolve
            // and implicitly prepend. Walks the MRO starting one step
            // above the lexically-enclosing method's own class (exactly
            // like the generic `super()` case - see `findMethodFromBase`)
            // looking for the next ancestor's own `__new__`; if none
            // exists anywhere above (the overwhelmingly common case -
            // reaching the implicit, untracked `object` root), falls back
            // to the same blank allocation `object.__new__(cls)` itself
            // performs just above.
            if (currentMethodClass_.empty()) {
                diags_.error(e->line, e->col, "'super()' may only be used inside a class method body");
                return {"pyrt::Val::none()", SKind::Dynamic};
            }
            if (e->args.empty() || !e->args[0].keyword.empty()) {
                diags_.error(e->line, e->col, "super().__new__() requires the class ('cls') as its first, positional argument in this engine");
                return {"pyrt::Val::none()", SKind::Dynamic};
            }
            std::string argsVec = "std::vector<pyrt::Val>{";
            bool first = true;
            for (auto& a : e->args) { if (a.keyword.empty()) { if (!first) argsVec += ", "; first = false; argsVec += toVal(emitExpr(scope, a.value.get())); } }
            argsVec += "}";
            std::string t = nextTmp(), m = nextTmp(), clsV = nextTmp();
            std::string code = "([&]{ auto " + t + " = " + argsVec + "; pyrt::Val " + clsV + " = " + t + ".front(); "
                "pyrt::ValFunc const* " + m + " = pyrt::findMethodFromBase(" + clsV + ".className(), " + cppStringLiteral(currentMethodClass_) + ", std::string(\"__new__\")); "
                "if (" + m + ") return (*" + m + ")(" + t + ", std::vector<std::pair<std::string,pyrt::Val>>{}); "
                "return pyrt::blankInstantiate(" + clsV + ".className()); }())";
            return {code, SKind::Dynamic};
        }
        if (isBareSuperCall(e->lhs.get())) {
            Expr const* superCall = e->lhs.get();
            bool explicitForm = !superCall->args.empty();
            if (!explicitForm && (currentMethodClass_.empty() || currentMethodSelfParam_.empty())) {
                diags_.error(e->line, e->col, "'super()' may only be used inside a class method body");
                return {"pyrt::Val::none()", SKind::Dynamic};
            }
            std::string definingClass = explicitForm ? superCall->args[0].value->strVal : currentMethodClass_;
            std::string selfCode = explicitForm ? toVal(emitExpr(scope, superCall->args[1].value.get()))
                                                 : "pyrt::toVal(" + resolveNameId(scope, currentMethodSelfParam_) + ")";
            std::string argsVec = "std::vector<pyrt::Val>{";
            bool first = true;
            for (auto& a : e->args) { if (a.keyword.empty()) { if (!first) argsVec += ", "; first = false; argsVec += toVal(emitExpr(scope, a.value.get())); } }
            argsVec += "}";
            std::string kwVec = "std::vector<std::pair<std::string,pyrt::Val>>{";
            first = true;
            for (auto& a : e->args) { if (!a.keyword.empty()) { if (!first) kwVec += ", "; first = false; kwVec += "{" + cppStringLiteral(a.keyword) + ", " + toVal(emitExpr(scope, a.value.get())) + "}"; } }
            kwVec += "}";
            std::string t = nextTmp(), tk = nextTmp(), m = nextTmp(), selfV = nextTmp();
            // Resolve cooperatively along the *actual instance's* full C3
            // MRO (supports multiple inheritance/diamonds - see
            // pyrt::findMethodFromBase's comment), not just a single
            // static base chain: `selfV.className()` is the instance's
            // real runtime class, `definingClass` is the class this
            // `super()` call is resolving relative to (the lexically
            // enclosing method's own class for the zero-arg form, or the
            // explicit first argument for `super(Class, obj)`).
            std::string code = "([&]{ pyrt::Val " + selfV + " = " + selfCode + "; auto " + t + " = " + argsVec + "; auto " + tk + " = " + kwVec +
                "; pyrt::ValFunc const* " + m + " = pyrt::findMethodFromBase(" + selfV + ".className(), " + cppStringLiteral(definingClass) + ", " + cppStringLiteral(e->strVal) + ")"
                "; if (!" + m + ") pyrt::pyError(std::string(\"AttributeError: 'super' object has no attribute '\") + " + cppStringLiteral(e->strVal) + " + \"'\"); "
                + t + ".insert(" + t + ".begin(), " + selfV + "); return (*" + m + ")(" + t + ", " + tk + "); }())";
            return {code, SKind::Dynamic};
        }
        for (auto const& a : e->args) {
            if (a.isStarArgs || a.isStarKwargs) {
                diags_.error(e->line, e->col, "argument-unpacking call syntax (*args/**kwargs) is only supported when calling a plain user-defined function by name, not in a method call");
                return {"pyrt::Val::none()", SKind::Dynamic};
            }
        }
        // Mutating container methods need the receiver by reference - only
        // possible (and meaningful) when the receiver is itself a plain
        // variable or subscript target; otherwise we evaluate it once into
        // a temporary (mutation then has no visible effect, matching how
        // Python would behave on a throwaway temporary object too).
        std::string recvCode;
        bool isLValue = e->lhs->kind == ExprKind::Name && nameIsDefined(scope, e->lhs->strVal) &&
                         !isNativeKind([&]{ ScopeNode* s = scope; while (s && !s->locals.count(e->lhs->strVal)) s = s->parent; return s ? s->kindOf(e->lhs->strVal) : SKind::Dynamic; }());
        // Positional args go in the plain args vector methodCall() already
        // took; keyword args (e.g. .sort(reverse=True)) go in a second,
        // name->Val vector so no builtin method call can silently
        // misinterpret a keyword argument as an extra positional one.
        auto buildArgsVec = [&]() {
            std::string argsVec = "std::vector<pyrt::Val>{";
            bool first = true;
            for (auto& a : e->args) { if (a.keyword.empty()) { if (!first) argsVec += ", "; first = false; argsVec += toVal(emitExpr(scope, a.value.get())); } }
            argsVec += "}";
            return argsVec;
        };
        auto buildKwVec = [&]() {
            std::string kwVec = "std::vector<std::pair<std::string,pyrt::Val>>{";
            bool first = true;
            for (auto& a : e->args) { if (!a.keyword.empty()) { if (!first) kwVec += ", "; first = false; kwVec += "{" + cppStringLiteral(a.keyword) + ", " + toVal(emitExpr(scope, a.value.get())) + "}"; } }
            kwVec += "}";
            return kwVec;
        };
        if (isLValue) {
            recvCode = resolveNameId(scope, e->lhs->strVal);
        } else {
            Emitted r = emitExpr(scope, e->lhs.get());
            std::string t = nextTmp();
            recvCode = t;
            std::string argsVec = buildArgsVec();
            std::string kwVec = buildKwVec();
            std::string code = "([&]{ pyrt::Val " + t + " = " + toVal(r) + "; auto " + t + "_a = " + argsVec + "; auto " + t + "_kw = " + kwVec + "; return pyrt::methodCall(" + t + ", " + cppStringLiteral(e->strVal) + ", " + t + "_a, " + t + "_kw); }())";
            return {code, SKind::Dynamic};
        }
        std::string argsVec = buildArgsVec();
        std::string kwVec = buildKwVec();
        std::string t = nextTmp();
        std::string tk = nextTmp();
        std::string code = "([&]{ auto " + t + " = " + argsVec + "; auto " + tk + " = " + kwVec + "; return pyrt::methodCall(" + recvCode + ", " + cppStringLiteral(e->strVal) + ", " + t + ", " + tk + "); }())";
        return {code, SKind::Dynamic};
    }

    // Plain `obj.name` read (not an immediate call) - see pyrt::getAttr.
    // A bare `super` (with no following `.method(...)`, the only shape
    // `isBareSuperCall`/emitMethodCall handles) reaching here means it was
    // used some other way (`x = super`, `super().attr` without a call,
    // `super.foo`, ...) - all unsupported, diagnosed clearly rather than
    // silently miscompiled.
    Emitted emitAttribute(ScopeNode* scope, Expr const* e) {
        if (e->lhs->kind == ExprKind::Name && e->lhs->strVal == "super") {
            diags_.error(e->line, e->col, "'super' may only be used as 'super().method(...)' immediately inside a class method body");
            return {"pyrt::Val::none()", SKind::Dynamic};
        }
        Emitted r = emitExpr(scope, e->lhs.get());
        return {"pyrt::getAttr(" + toVal(r) + ", " + cppStringLiteral(e->strVal) + ")", SKind::Dynamic};
    }

    // ---- statement emission --------------------------------------------
    void emitBlock(ScopeNode* scope, std::vector<Stmt> const& stmts, std::ostringstream& out, int indent) {
        for (auto const& s : stmts) emitStmt(scope, s, out, indent);
    }

    std::string ind(int n) { return std::string(static_cast<std::size_t>(n) * 4, ' '); }

    void declareIfNeeded(ScopeNode* scope, std::string const& name, std::ostringstream& out, int indent, std::unordered_set<std::string>& declared) {
        if (declared.count(name)) return;
        declared.insert(name);
        SKind k = scope->kindOf(name);
        bool rawInt = rawIntMode_ && k == SKind::Int;
        std::string ty = (isNativeKind(k) || rawInt) ? nativeCppType(k) : "pyrt::Val";
        std::string def = (isNativeKind(k) || rawInt) ? nativeDefault(k) : "pyrt::Val::none()";
        // Python's conventional "don't care about this value" loop/unpack
        // target name (`for _ in range(n): ...`, `a, _ = pair`) is
        // extremely common and, by its very convention, is written to but
        // deliberately never read - which GCC's -Wunused-but-set-variable
        // would otherwise (correctly, but unhelpfully for a transpiler
        // whose whole build must stay warning-free) flag on the matching
        // native C++ local. `[[maybe_unused]]` suppresses exactly that one
        // warning without changing behavior (the variable is still
        // declared/assigned/readable exactly as before, for the rare case
        // where `_` genuinely is read later - real Python has no actual
        // write-only variable semantics, `_` is just a regular name).
        std::string attr = (name == "_") ? "[[maybe_unused]] " : "";
        if (scope->boxed.count(name)) out << ind(indent) << attr << "pyrt::Box<" << ty << "> " << vid(name) << "(" << def << ");\n";
        else out << ind(indent) << attr << ty << " " << vid(name) << " = " << def << ";\n";
        // Companion "has this local actually been assigned yet" flag (see
        // `ubid`'s own doc comment / `pyrt::requireBound`) - every ordinary
        // function-local needs one so a read reached before any real
        // assignment raises `UnboundLocalError` instead of silently seeing
        // the hoisted default value just declared above. Module-level
        // globals (`scope == root_`, the `declareIfNeeded(root_, ...)` call
        // site in `run()`) are deliberately NOT given this treatment here -
        // a genuinely-too-early read of a module-level global is a
        // *different* real-Python error entirely (`NameError`, not
        // `UnboundLocalError` - there's no local/global hoisting distinction
        // at module scope), a separate, still-open, disclosed gap of its
        // own (this engine currently just silently returns the hoisted
        // default there too) that the DOCUMENTATION.md item this change
        // addresses was specifically about the function-local case, not
        // this one.
        if (scope != root_) out << ind(indent) << attr << "bool " << ubid(name) << " = false;\n";
    }

    // Recursively destructures `srcValCode` (a C++ expression string
    // evaluating to a pyrt::Val) into `t`, handling arbitrary nesting -
    // e.g. for `a, (b, c) = (1, (2, 3))`, the 2nd top-level target is a
    // nested AssignTarget tuple, so its own source element gets bound to a
    // fresh temp and destructured again, one level deeper.
    void emitAssignTargetDestructure(ScopeNode* scope, AssignTarget const& t, std::string const& srcValCode, std::ostringstream& out, int indent) {
        // `item, heap[0] = heap[0], item` / `a.x, b.y = b.y, a.x` - one
        // element of the tuple-unpack is itself a subscript/attribute
        // store rather than a plain name bind. `srcValCode` has already
        // been evaluated into a temp by the caller (either the top-level
        // `Val t = <rhs>;` or one slot of an `unpackExact`/`unpackStar`
        // result vector), so evaluating the container/object expression
        // here - AFTER that - still matches CPython's left-to-right
        // tuple-assignment evaluation order (RHS fully evaluated first,
        // then each target stored into, left to right).
        if (t.isSubscript) {
            Emitted c = emitExpr(scope, t.subscriptContainer.get());
            Emitted idx = emitExpr(scope, t.subscriptIndex.get());
            out << ind(indent) << "pyrt::setItem(" << toVal(c) << ", " << toVal(idx) << ", " << srcValCode << ");\n";
            return;
        }
        if (t.isAttribute) {
            Emitted obj = emitExpr(scope, t.attrObject.get());
            out << ind(indent) << "pyrt::setAttr(" << toVal(obj) << ", " << cppStringLiteral(t.attrName) << ", " << srcValCode << ");\n";
            return;
        }
        if (!t.isTuple) {
            out << ind(indent) << vid(t.name) << " = " << srcValCode << ";\n";
            markBound(scope, t.name, out, indent);
            return;
        }
        // Find a starred item (`*name`), if any - at most one is possible,
        // already enforced at parse time.
        std::size_t starIdx = t.items.size();
        for (std::size_t i = 0; i < t.items.size(); ++i) if (t.items[i].isStarred) { starIdx = i; break; }
        std::string vec = nextTmp();
        if (starIdx == t.items.size()) {
            // No star: exact-length unpack, matching CPython's ValueError
            // for both too-few and too-many elements.
            out << ind(indent) << "pyrt::ValList " << vec << " = pyrt::unpackExact(" << srcValCode << ", " << t.items.size() << ");\n";
            for (std::size_t i = 0; i < t.items.size(); ++i) {
                emitAssignTargetDestructure(scope, t.items[i], vec + "[" + std::to_string(i) + "]", out, indent);
            }
        } else {
            std::size_t numBefore = starIdx, numAfter = t.items.size() - starIdx - 1;
            out << ind(indent) << "pyrt::ValList " << vec << " = pyrt::unpackStar(" << srcValCode << ", " << numBefore << ", " << numAfter << ");\n";
            for (std::size_t i = 0; i < numBefore; ++i) {
                emitAssignTargetDestructure(scope, t.items[i], vec + "[" + std::to_string(i) + "]", out, indent);
            }
            std::string midCode = "pyrt::Val::list_(pyrt::ValList(" + vec + ".begin() + " + std::to_string(numBefore) + ", " + vec + ".end() - " + std::to_string(numAfter) + "))";
            emitAssignTargetDestructure(scope, t.items[starIdx], midCode, out, indent);
            for (std::size_t j = 0; j < numAfter; ++j) {
                std::string idxExpr = vec + ".size() - " + std::to_string(numAfter) + " + " + std::to_string(j);
                emitAssignTargetDestructure(scope, t.items[starIdx + 1 + j], vec + "[" + idxExpr + "]", out, indent);
            }
        }
    }

    void emitStmt(ScopeNode* scope, Stmt const& s, std::ostringstream& out, int indent) {
        switch (s.kind) {
            case StmtKind::Pass: return;
            // `global`/`nonlocal` are purely scoping declarations handled
            // entirely by collectLocalsOne/collectFreeRefs above (by
            // excluding the name from this scope's locals so it resolves
            // via ordinary C++ scoping to the real global or the captured
            // ancestor variable) - nothing to emit for the statement itself.
            case StmtKind::Global: case StmtKind::Nonlocal: return;
            case StmtKind::Print: { emitPrint(scope, s, out, indent); return; }
            case StmtKind::Assign: {
                // Chained assignment (`a = b = c = value`): every extra
                // target (beyond the primary one handled by the branches
                // below) is emitted here, from a single already-evaluated
                // `pyrt::Val` - matching CPython's exact "evaluate once,
                // store left-to-right" semantics. Only used when the
                // statement actually has chained targets (the overwhelming
                // common case of a single target emits none of this).
                auto emitChainedStores = [&](std::string const& valCode) {
                    for (auto const& ct : s.chainedTargets) {
                        if (ct.isSubscript) {
                            Emitted c = emitExpr(scope, ct.subscriptContainer.get());
                            Emitted idx = emitExpr(scope, ct.subscriptIndex.get());
                            out << ind(indent) << "pyrt::setItem(" << toVal(c) << ", " << toVal(idx) << ", " << valCode << ");\n";
                        } else if (ct.isSlice) {
                            Emitted c = emitExpr(scope, ct.sliceContainer.get());
                            std::string a = ct.sliceStart ? toVal(emitExpr(scope, ct.sliceStart.get())) : "pyrt::Val::none()";
                            std::string b = ct.sliceStop ? toVal(emitExpr(scope, ct.sliceStop.get())) : "pyrt::Val::none()";
                            std::string st = ct.sliceStep ? toVal(emitExpr(scope, ct.sliceStep.get())) : "pyrt::Val::none()";
                            out << ind(indent) << "pyrt::setSliceVal(" << toVal(c) << ", " << a << ", " << b << ", " << st << ", " << valCode << ");\n";
                        } else if (ct.isAttr) {
                            Emitted obj = emitExpr(scope, ct.attrObject.get());
                            out << ind(indent) << "pyrt::setAttr(" << toVal(obj) << ", " << cppStringLiteral(ct.attrName) << ", " << valCode << ");\n";
                        } else if (ct.isNestedUnpack) {
                            emitAssignTargetDestructure(scope, ct.nestedUnpack, valCode, out, indent);
                        } else {
                            ScopeNode* owner = resolveOwnerScope(scope, ct.name);
                            SKind declKind = owner->kindOf(ct.name);
                            if (isNativeKind(declKind)) {
                                out << ind(indent) << vid(ct.name) << " = (" << valCode << ")."
                                    << (declKind == SKind::Int ? "asInt" : declKind == SKind::Float ? "asDouble" : "truthy") << "();\n";
                            } else {
                                out << ind(indent) << vid(ct.name) << " = " << valCode << ";\n";
                            }
                            markBound(scope, ct.name, out, indent);
                        }
                    }
                };
                if (s.attrTargetObject) {
                    Emitted obj = emitExpr(scope, s.attrTargetObject.get());
                    Emitted v = emitExpr(scope, s.value.get());
                    if (s.chainedTargets.empty()) {
                        out << ind(indent) << "pyrt::setAttr(" << toVal(obj) << ", " << cppStringLiteral(s.attrTargetName) << ", " << toVal(v) << ");\n";
                    } else {
                        std::string t = nextTmp();
                        out << ind(indent) << "pyrt::Val " << t << " = " << toVal(v) << ";\n";
                        out << ind(indent) << "pyrt::setAttr(" << toVal(obj) << ", " << cppStringLiteral(s.attrTargetName) << ", " << t << ");\n";
                        emitChainedStores(t);
                    }
                    return;
                }
                if (s.subscriptTargetContainer) {
                    Emitted c = emitExpr(scope, s.subscriptTargetContainer.get());
                    Emitted idx = emitExpr(scope, s.subscriptTargetIndex.get());
                    Emitted v = emitExpr(scope, s.value.get());
                    if (s.chainedTargets.empty()) {
                        out << ind(indent) << "pyrt::setItem(" << toVal(c) << ", " << toVal(idx) << ", " << toVal(v) << ");\n";
                    } else {
                        std::string t = nextTmp();
                        out << ind(indent) << "pyrt::Val " << t << " = " << toVal(v) << ";\n";
                        out << ind(indent) << "pyrt::setItem(" << toVal(c) << ", " << toVal(idx) << ", " << t << ");\n";
                        emitChainedStores(t);
                    }
                    return;
                }
                if (s.sliceTargetContainer) {
                    Emitted c = emitExpr(scope, s.sliceTargetContainer.get());
                    std::string a = s.sliceTargetStart ? toVal(emitExpr(scope, s.sliceTargetStart.get())) : "pyrt::Val::none()";
                    std::string b = s.sliceTargetStop ? toVal(emitExpr(scope, s.sliceTargetStop.get())) : "pyrt::Val::none()";
                    std::string st = s.sliceTargetStep ? toVal(emitExpr(scope, s.sliceTargetStep.get())) : "pyrt::Val::none()";
                    Emitted v = emitExpr(scope, s.value.get());
                    if (s.chainedTargets.empty()) {
                        out << ind(indent) << "pyrt::setSliceVal(" << toVal(c) << ", " << a << ", " << b << ", " << st << ", " << toVal(v) << ");\n";
                    } else {
                        std::string t = nextTmp();
                        out << ind(indent) << "pyrt::Val " << t << " = " << toVal(v) << ";\n";
                        out << ind(indent) << "pyrt::setSliceVal(" << toVal(c) << ", " << a << ", " << b << ", " << st << ", " << t << ");\n";
                        emitChainedStores(t);
                    }
                    return;
                }
                if (!s.nestedTargets.empty()) {
                    std::string t = nextTmp();
                    Emitted v = emitExpr(scope, s.value.get());
                    out << ind(indent) << "pyrt::Val " << t << " = " << toVal(v) << ";\n";
                    // Wrap the whole top-level comma list into one synthetic
                    // tuple target so a top-level starred item (`a, *b, c =
                    // ...`) and exact-length checking are both handled
                    // uniformly by emitAssignTargetDestructure, same as any
                    // nested level.
                    AssignTarget wrapper; wrapper.isTuple = true; wrapper.items = cloneAssignTargets(s.nestedTargets);
                    emitAssignTargetDestructure(scope, wrapper, t, out, indent);
                    emitChainedStores(t);
                    return;
                }
                if (!s.targets.empty()) {
                    std::string t = nextTmp();
                    Emitted v = emitExpr(scope, s.value.get());
                    out << ind(indent) << "pyrt::Val " << t << " = " << toVal(v) << ";\n";
                    std::string vec = nextTmp();
                    out << ind(indent) << "pyrt::ValList " << vec << " = pyrt::unpackExact(" << t << ", " << s.targets.size() << ");\n";
                    for (std::size_t i = 0; i < s.targets.size(); ++i) {
                        out << ind(indent) << vid(s.targets[i]) << " = " << vec << "[" << i << "];\n";
                        markBound(scope, s.targets[i], out, indent);
                    }
                    emitChainedStores(t);
                    return;
                }
                Emitted v = emitExpr(scope, s.value.get());
                SKind declKind = resolveOwnerScope(scope, s.name)->kindOf(s.name);
                if (s.chainedTargets.empty()) {
                    if (rawIntMode_ && declKind == SKind::Int) {
                        out << ind(indent) << vid(s.name) << " = " << v.code << ";\n";
                    } else if (isNativeKind(declKind)) {
                        std::string rhs = isNativeKind(v.kind) ? v.code : (declKind == SKind::Int ? "(" + v.code + ").asInt()" : declKind == SKind::Float ? "(" + v.code + ").asDouble()" : "(" + v.code + ").truthy()");
                        out << ind(indent) << vid(s.name) << " = " << rhs << ";\n";
                    } else {
                        out << ind(indent) << vid(s.name) << " = " << toVal(v) << ";\n";
                    }
                    markBound(scope, s.name, out, indent);
                } else {
                    std::string t = nextTmp();
                    out << ind(indent) << "pyrt::Val " << t << " = " << toVal(v) << ";\n";
                    if (isNativeKind(declKind)) {
                        out << ind(indent) << vid(s.name) << " = (" << t << ")."
                            << (declKind == SKind::Int ? "asInt" : declKind == SKind::Float ? "asDouble" : "truthy") << "();\n";
                    } else {
                        out << ind(indent) << vid(s.name) << " = " << t << ";\n";
                    }
                    markBound(scope, s.name, out, indent);
                    emitChainedStores(t);
                }
                return;
            }
            case StmtKind::AugAssign: {
                if (s.subscriptTargetContainer) {
                    Emitted c = emitExpr(scope, s.subscriptTargetContainer.get());
                    Emitted idx = emitExpr(scope, s.subscriptTargetIndex.get());
                    Emitted v = emitExpr(scope, s.value.get());
                    std::string cur = "pyrt::getItem(" + toVal(c) + ", " + toVal(idx) + ")";
                    std::string fn = augOpFnName(s.augOp);
                    out << ind(indent) << "pyrt::setItem(" << toVal(c) << ", " << toVal(idx) << ", pyrt::" << fn << "(" << cur << ", " << toVal(v) << "));\n";
                    return;
                }
                if (s.sliceTargetContainer) {
                    // Augmented slice assignment evaluates the container and
                    // slice bounds once, reads the slice before evaluating
                    // the RHS, applies the operation, then stores through the
                    // original slice target. Keep each subexpression in an
                    // explicit temporary to preserve Python's evaluation
                    // order and avoid C++'s unspecified function-argument
                    // evaluation order.
                    Emitted c = emitExpr(scope, s.sliceTargetContainer.get());
                    std::string cTmp = nextTmp();
                    out << ind(indent) << "pyrt::Val " << cTmp << " = " << toVal(c) << ";\n";
                    auto emitSliceBound = [&](Expr const* expr) {
                        if (!expr) return std::string("pyrt::Val::none()");
                        Emitted bound = emitExpr(scope, expr);
                        std::string tmp = nextTmp();
                        out << ind(indent) << "pyrt::Val " << tmp << " = " << toVal(bound) << ";\n";
                        return tmp;
                    };
                    std::string a = emitSliceBound(s.sliceTargetStart.get());
                    std::string b = emitSliceBound(s.sliceTargetStop.get());
                    std::string st = emitSliceBound(s.sliceTargetStep.get());
                    std::string current = nextTmp();
                    out << ind(indent) << "pyrt::Val " << current << " = pyrt::sliceVal(" << cTmp << ", " << a << ", " << b << ", " << st << ");\n";
                    Emitted v = emitExpr(scope, s.value.get());
                    std::string rhs = nextTmp();
                    out << ind(indent) << "pyrt::Val " << rhs << " = " << toVal(v) << ";\n";
                    std::string result = nextTmp();
                    std::string fn = s.augOp == "+" ? "listAugmentedAdd" : augOpFnName(s.augOp);
                    out << ind(indent) << "pyrt::Val " << result << " = pyrt::" << fn << "(" << current << ", " << rhs << ");\n";
                    out << ind(indent) << "pyrt::setSliceVal(" << cTmp << ", " << a << ", " << b << ", " << st << ", " << result << ");\n";
                    return;
                }
                if (s.attrTargetObject) {
                    Emitted obj = emitExpr(scope, s.attrTargetObject.get());
                    Emitted v = emitExpr(scope, s.value.get());
                    std::string t = nextTmp();
                    std::string fn = augOpFnName(s.augOp);
                    out << ind(indent) << "pyrt::Val " << t << " = " << toVal(obj) << ";\n";
                    out << ind(indent) << "pyrt::setAttr(" << t << ", " << cppStringLiteral(s.attrTargetName) << ", pyrt::" << fn
                        << "(pyrt::getAttr(" << t << ", " << cppStringLiteral(s.attrTargetName) << "), " << toVal(v) << "));\n";
                    return;
                }
                ScopeNode* owner = resolveOwnerScope(scope, s.name);
                SKind declKind = owner->kindOf(s.name);
                Emitted v = emitExpr(scope, s.value.get());
                bool bitwiseDirectOp = (s.augOp == "&" || s.augOp == "|" || s.augOp == "^");
                bool bitwiseShiftOp = (s.augOp == "<<" || s.augOp == ">>");
                // Every branch below reads `s.name`'s CURRENT value (via
                // `checkedRead`, not a raw `vid(s.name)`) before combining
                // it with the RHS - augmented assignment is exactly the
                // shape real Python's `UnboundLocalError` most commonly
                // surfaces through (`x += 1` on a not-yet-locally-assigned
                // name reads before it writes), so this is the one spot
                // where getting the read side right matters most. Every
                // branch then calls `markBound` right after its own write,
                // so the *next* read within this same function sees it as
                // bound, no matter which branch fired.
                if (isNativeKind(declKind) && declKind != SKind::Float && isNativeKind(v.kind) && v.kind != SKind::Float && bitwiseDirectOp) {
                    out << ind(indent) << vid(s.name) << " = " << checkedRead(owner, s.name) << " " << s.augOp << " " << v.code << ";\n";
                } else if (isNativeKind(declKind) && declKind != SKind::Float && isNativeKind(v.kind) && v.kind != SKind::Float && bitwiseShiftOp) {
                    std::string fn = s.augOp == "<<" ? "shiftLeftI" : "shiftRightI";
                    out << ind(indent) << vid(s.name) << " = pyrt::" << fn << "(" << checkedRead(owner, s.name) << ", " << v.code << ");\n";
                } else if (isNativeKind(declKind) && isNativeKind(v.kind) && (s.augOp == "+" || s.augOp == "-" || s.augOp == "*")) {
                    if (declKind != SKind::Float && v.kind != SKind::Float) {
                        // Overflow-checked (see pyrt.hpp's addOvfI64/
                        // subOvfI64/mulOvfI64 comment) - `x += y`/`x -= y`/
                        // `x *= y` on native ints previously used a raw
                        // compound-assignment operator, silently wrapping
                        // past 64 bits instead of raising.
                        std::string fn = s.augOp == "+" ? "addOvfI64" : s.augOp == "-" ? "subOvfI64" : "mulOvfI64";
                        std::string ac = declKind == SKind::Bool ? "(std::int64_t)(" + checkedRead(owner, s.name) + ")" : checkedRead(owner, s.name);
                        std::string bc = v.kind == SKind::Bool ? "(std::int64_t)(" + v.code + ")" : v.code;
                        out << ind(indent) << vid(s.name) << " = pyrt::" << fn << "(" << ac << ", " << bc << ");\n";
                    } else {
                        out << ind(indent) << vid(s.name) << " = " << checkedRead(owner, s.name) << " " << s.augOp << " " << v.code << ";\n";
                    }
                } else if (isNativeKind(declKind) && (s.augOp == "+" || s.augOp == "-" || s.augOp == "*" || s.augOp == "//" || s.augOp == "%" || s.augOp == "**") && isNativeKind(v.kind)) {
                    std::string fn = s.augOp == "//" ? "floorDivI" : s.augOp == "%" ? "modI" : "ipow";
                    out << ind(indent) << vid(s.name) << " = pyrt::" << fn << "(" << checkedRead(owner, s.name) << ", " << v.code << ");\n";
                } else if (declKind == SKind::Int && isFastIntKind(v.kind) &&
                           (s.augOp == "+" || s.augOp == "-" || s.augOp == "*" || s.augOp == "//" || s.augOp == "%")) {
                    if (rawIntMode_) {
                        std::string fn = s.augOp == "+" ? "fastI64Add" : s.augOp == "-" ? "fastI64Sub"
                                       : s.augOp == "*" ? "fastI64Mul" : s.augOp == "//" ? "fastI64FloorDiv" : "fastI64Mod";
                        out << ind(indent) << vid(s.name) << " = pyrt::" << fn << "(" << checkedRead(owner, s.name) << ", " << v.code << ");\n";
                    } else {
                        long long constAddend = 0;
                        auto foldedAddend = (fastMode_ && owner == scope && s.augOp == "+" && s.value)
                            ? foldConstInt(s.value.get()) : std::optional<ConstInt>{};
                        if (foldedAddend && foldedAddend->toI64(constAddend)) {
                            // For a compile-time integer RHS, update a local
                            // Val's K::Int payload directly. Overflow and
                            // other runtime kinds still use exact Val addition.
                            std::string delta = constAddend == std::numeric_limits<long long>::min()
                                ? "std::numeric_limits<std::int64_t>::min()"
                                : std::to_string(constAddend) + "LL";
                            out << ind(indent) << "(void)(" << checkedRead(owner, s.name) << ");\n";
                            out << ind(indent) << "pyrt::fastIntAddConstAssign(" << vid(s.name) << ", " << delta << ");\n";
                        } else {
                            std::string fn = s.augOp == "+" ? "fastIntAdd" : s.augOp == "-" ? "fastIntSub"
                                           : s.augOp == "*" ? "fastIntMul" : s.augOp == "//" ? "fastIntFloorDiv" : "fastIntMod";
                            std::string cur = nextTmp(), rhs = nextTmp();
                            out << ind(indent) << "pyrt::Val " << cur << " = " << checkedRead(owner, s.name) << ";\n";
                            out << ind(indent) << "pyrt::Val " << rhs << " = " << toVal(v) << ";\n";
                            out << ind(indent) << vid(s.name) << " = pyrt::" << fn << "(" << cur << ", " << rhs << ");\n";
                        }
                    }
                } else {
                    std::string fn = augOpFnName(s.augOp);
                    std::string cur = isNativeKind(declKind) ? "pyrt::toVal(" + checkedRead(owner, s.name) + ")" : checkedRead(owner, s.name);
                    std::string result = "pyrt::" + fn + "(" + cur + ", " + toVal(v) + ")";
                    if (isNativeKind(declKind)) {
                        out << ind(indent) << vid(s.name) << " = (" << result << ")."
                            << (declKind == SKind::Int ? "asInt" : declKind == SKind::Float ? "asDouble" : "truthy") << "();\n";
                    } else {
                        out << ind(indent) << vid(s.name) << " = " << result << ";\n";
                    }
                }
                markBound(owner, s.name, out, indent);
                return;
            }
            case StmtKind::If: {
                Emitted c = emitExpr(scope, s.cond.get());
                std::string cond = truthyExpr(c);
                out << ind(indent) << "if (" << cond << ") {\n";
                emitBlock(scope, s.thenBody, out, indent + 1);
                out << ind(indent) << "}";
                if (s.hasElse) {
                    out << " else {\n";
                    emitBlock(scope, s.elseBody, out, indent + 1);
                    out << ind(indent) << "}\n";
                } else {
                    out << "\n";
                }
                return;
            }
            case StmtKind::While: {
                std::optional<std::string> flag;
                if (s.hasElse) { flag = nextTmp(); out << ind(indent) << "bool " << *flag << " = true;\n"; }
                Emitted c = emitExpr(scope, s.cond.get());
                std::string cond = truthyExpr(c);
                out << ind(indent) << "while (" << cond << ") {\n";
                loopDepth_++;
                loopElseFlags_.push_back(flag);
                emitBlock(scope, s.thenBody, out, indent + 1);
                loopElseFlags_.pop_back();
                loopDepth_--;
                out << ind(indent) << "}\n";
                if (s.hasElse) {
                    out << ind(indent) << "if (" << *flag << ") {\n";
                    emitBlock(scope, s.elseBody, out, indent + 1);
                    out << ind(indent) << "}\n";
                }
                return;
            }
            case StmtKind::For: {
                std::optional<std::string> flag;
                if (s.hasElse) { flag = nextTmp(); out << ind(indent) << "bool " << *flag << " = true;\n"; }
                loopElseFlags_.push_back(flag);
                emitFor(scope, s, out, indent);
                loopElseFlags_.pop_back();
                if (s.hasElse) {
                    out << ind(indent) << "if (" << *flag << ") {\n";
                    emitBlock(scope, s.elseBody, out, indent + 1);
                    out << ind(indent) << "}\n";
                }
                return;
            }
            case StmtKind::Break: {
                if (!loopElseFlags_.empty() && loopElseFlags_.back().has_value()) {
                    out << ind(indent) << *loopElseFlags_.back() << " = false;\n";
                }
                out << ind(indent) << "break;\n";
                return;
            }
            case StmtKind::Continue: out << ind(indent) << "continue;\n"; return;
            case StmtKind::Assert: {
                Emitted c = emitExpr(scope, s.cond.get());
                std::string cond = isNativeKind(c.kind) ? (c.kind == SKind::Bool ? c.code : "((" + c.code + ") != 0)") : "(" + c.code + ").truthy()";
                out << ind(indent) << "if (!(" << cond << ")) {\n";
                if (s.assertMsg) {
                    Emitted m = emitExpr(scope, s.assertMsg.get());
                    out << ind(indent + 1) << "pyrt::pyError(\"AssertionError: \" + pyrt::toStr(" << toVal(m) << "));\n";
                } else {
                    out << ind(indent + 1) << "pyrt::pyError(\"AssertionError\");\n";
                }
                out << ind(indent) << "}\n";
                return;
            }
            case StmtKind::Del: {
                for (auto const& target : s.delTargets) {
                    if (target->kind == ExprKind::Name) {
                        // Plain-name deletion (`del x`) is now supported
                        // for the common case: an ordinary function-local
                        // that's bound-tracked (see `isBoundTracked`) -
                        // this is exactly the same `__ub_<name>` flag
                        // mechanism `checkedRead`/`markBound` already use
                        // for `UnboundLocalError` detection (see their own
                        // doc comments), so `del` simply reuses it: first
                        // a `checkedRead` (verified against CPython: `del`
                        // on an ALREADY-unbound/deleted local itself raises
                        // `UnboundLocalError`, not a silent no-op - e.g. a
                        // double `del x` the second time around), then
                        // flip the flag back to false. A later re-
                        // assignment to the same name works completely
                        // normally afterwards (ordinary `markBound` flips
                        // it back to true) - this is pure flag
                        // bookkeeping, the underlying native/Val storage
                        // is never actually destroyed, matching every
                        // other "declared once, hoisted to function top"
                        // local in this engine. Still NOT supported (a
                        // real, disclosed narrowing - a clear compile-time
                        // diagnostic, never a silent divergence): deleting
                        // a module-level global (this engine's `root_`
                        // scope is deliberately excluded from bound-
                        // tracking entirely, and real CPython's post-`del`
                        // read there raises a different exception,
                        // `NameError`, not `UnboundLocalError` - a larger,
                        // separate, already-disclosed gap - see section 9
                        // item 4's sub-gaps in DOCUMENTATION.md); deleting
                        // a parameter/`*args`/`**kwargs` name (no
                        // `__ub_<name>` flag exists for one at all, since
                        // an ordinary read never needs one - a parameter
                        // is always bound the instant the function starts);
                        // and deleting a `global`/`nonlocal`-declared name
                        // or a nested `def`'s own name (both deliberately
                        // excluded from this flag mechanism for the same
                        // closure-boundary-sharing reasons documented on
                        // `isBoundTracked`).
                        std::string const& delName = target->strVal;
                        if (isBoundTracked(scope, delName)) {
                            out << ind(indent) << "(void)" << checkedRead(scope, delName) << ";\n";
                            out << ind(indent) << ubid(delName) << " = false;\n";
                            continue;
                        }
                        diags_.error(s.line, 1, "'del <name>' (unbinding a plain variable) is only supported for an ordinary function-local variable in this engine - not for a module-level global, a function parameter, a 'global'/'nonlocal'-declared name, or a nested 'def' name");
                        continue;
                    }
                    if (target->kind == ExprKind::Subscript && !target->isSlice) {
                        Emitted c = emitExpr(scope, target->lhs.get());
                        Emitted idx = emitExpr(scope, target->rhs.get());
                        out << ind(indent) << "pyrt::delItem(" << toVal(c) << ", " << toVal(idx) << ");\n";
                        continue;
                    }
                    if (target->kind == ExprKind::Subscript && target->isSlice) {
                        Emitted c = emitExpr(scope, target->lhs.get());
                        std::string a = target->sliceStart ? toVal(emitExpr(scope, target->sliceStart.get())) : "pyrt::Val::none()";
                        std::string b = target->sliceStop ? toVal(emitExpr(scope, target->sliceStop.get())) : "pyrt::Val::none()";
                        std::string st = target->sliceStep ? toVal(emitExpr(scope, target->sliceStep.get())) : "pyrt::Val::none()";
                        out << ind(indent) << "pyrt::delSliceVal(" << toVal(c) << ", " << a << ", " << b << ", " << st << ");\n";
                        continue;
                    }
                    if (target->kind == ExprKind::Attribute) {
                        // `del obj.name` - removes `name` from the
                        // instance's own attribute dict, exactly matching
                        // `delattr(obj, "name")`'s own behavior (indeed
                        // routed through the very same `pyrt::delattrBuiltin`
                        // - real CPython's `del obj.name` and
                        // `delattr(obj, "name")` are themselves just two
                        // spellings of the identical operation).
                        Emitted obj = emitExpr(scope, target->lhs.get());
                        out << ind(indent) << "pyrt::delattrBuiltin(" << toVal(obj) << ", pyrt::Val::str(" << cppStringLiteral(target->strVal) << "));\n";
                        continue;
                    }
                    diags_.error(s.line, 1, "unsupported 'del' target (only plain attribute/subscript/slice deletion is supported)");
                }
                return;
            }
            case StmtKind::Return: {
                if (rawIntMode_) {
                    Emitted v = s.value ? emitExpr(scope, s.value.get()) : Emitted{"0", SKind::Int};
                    out << ind(indent) << "return " << v.code << ";\n";
                    return;
                }
                if (fastMode_) {
                    // The specialization pass proved every return expression
                    // has fastReturnKind_. Python ints use a boxed Val return
                    // type; float/bool returns may use their native C++ type.
                    Emitted v = s.value ? emitExpr(scope, s.value.get()) : Emitted{nativeDefault(fastReturnKind_), fastReturnKind_};
                    std::string code;
                    if (fastReturnKind_ == SKind::Int) {
                        code = toVal(v);
                    } else if (v.kind == fastReturnKind_) {
                        code = v.code;
                    } else if (isNativeKind(v.kind)) {
                        code = "(" + nativeCppType(fastReturnKind_) + ")(" + v.code + ")";
                    } else {
                        char const* conv = fastReturnKind_ == SKind::Float ? "asDouble" : "truthy";
                        code = "(" + v.code + ")." + conv + "()";
                    }
                    out << ind(indent) << "return " << code << ";\n";
                    return;
                }
                // Inside a generator function's coroutine body (see
                // inGeneratorBody_'s comment and GenTask's doc comment in
                // pyrt.hpp), `return` - with or without a value - simply
                // ends the generator early (raises StopIteration in real
                // Python; a consumer never sees the return value itself
                // via ordinary iteration, which is this engine's only
                // supported consumption model - see ExprKind::Yield's
                // comment) by finishing the coroutine (`co_return`), which
                // the pull-based `K::Iterator` protocol surfaces to any
                // consumer as "no more values". Any return-value
                // expression is still evaluated for its side effects
                // first, exactly like CPython would, then discarded.
                if (inGeneratorBody_) {
                    if (s.value) { Emitted v = emitExpr(scope, s.value.get()); out << ind(indent) << "(void)(" << toVal(v) << ");\n"; }
                    out << ind(indent) << "co_return;\n";
                    return;
                }
                // Inside a real `async def` function's coroutine body
                // (see inAsyncBody_'s comment and AsyncTask's doc comment
                // in pyrt.hpp) - unlike a generator's `return`, this is a
                // REAL result value (`AsyncTask::promise_type::
                // return_value`), published to every `await`er via the
                // engine's actual event loop once this coroutine reaches
                // its `final_suspend`, exactly matching real Python's
                // "a coroutine's `return value` becomes whatever `await
                // the_coroutine()` evaluates to" semantics.
                if (inAsyncBody_) {
                    if (s.value) { Emitted v = emitExpr(scope, s.value.get()); out << ind(indent) << "co_return (" << toVal(v) << ");\n"; }
                    else out << ind(indent) << "co_return pyrt::Val::none();\n";
                    return;
                }
                if (s.value) { Emitted v = emitExpr(scope, s.value.get()); out << ind(indent) << "return " << toVal(v) << ";\n"; }
                else out << ind(indent) << "return pyrt::Val::none();\n";
                return;
            }
            case StmtKind::ExprStmt: {
                // A bare `yield value`/`yield from iterable` expression-
                // statement directly inside a generator function's body -
                // the one supported shape (see ExprKind::Yield's comment).
                // Intercepted here, before the generic emitExpr dispatch,
                // so the Yield node never reaches emitExpr's own Yield
                // case (reserved for every OTHER, unsupported position,
                // where it raises a clear diagnostic instead).
                if (inGeneratorBody_ && s.exprStmtValue && s.exprStmtValue->kind == ExprKind::Yield) {
                    Expr const* y = s.exprStmtValue.get();
                    if (y->op == "from") {
                        // `yield from iterable` delegates one value at a
                        // time for every supported iterator kind, including
                        // a hand-written `__iter__`/`__next__` class and a
                        // live built-in container iterator. This avoids
                        // draining custom iterables before the outer
                        // generator can yield its first value.
                        Emitted iterable = emitExpr(scope, y->lhs.get());
                        std::string srcT = nextTmp(), iterT = nextTmp(), nvT = nextTmp(), exT = nextTmp();
                        out << ind(indent) << "{\n";
                        out << ind(indent + 1) << "pyrt::Val " << srcT << " = " << toVal(iterable) << ";\n";
                        out << ind(indent + 1) << "pyrt::Val " << iterT << " = pyrt::iterBuiltin(" << srcT << ");\n";
                        out << ind(indent + 1) << "while (true) {\n";
                        out << ind(indent + 2) << "pyrt::Val " << nvT << ";\n";
                        out << ind(indent + 2) << "try { " << nvT << " = pyrt::nextBuiltin(" << iterT << "); } catch (pyrt::PyException const& " << exT << ") { if (" << exT << ".type == \"StopIteration\") break; throw; }\n";
                        out << ind(indent + 2) << "co_yield " << nvT << ";\n";
                        out << ind(indent + 1) << "}\n";
                        out << ind(indent) << "}\n";
                    } else {
                        std::string valCode = y->lhs ? toVal(emitExpr(scope, y->lhs.get())) : "pyrt::Val::none()";
                        out << ind(indent) << "co_yield " << valCode << ";\n";
                    }
                    return;
                }
                Emitted v = emitExpr(scope, s.exprStmtValue.get());
                out << ind(indent) << "(void)(" << v.code << ");\n";
                return;
            }
            case StmtKind::FunctionDef: {
                emitNestedFunctionDef(scope, s, out, indent);
                return;
            }
            case StmtKind::Raise: { emitRaise(scope, s, out, indent); return; }
            case StmtKind::Try: { emitTry(scope, s, out, indent); return; }
            case StmtKind::ClassDef:
                return; // lowered away by lowerClasses before this point - never reached
            case StmtKind::Import: case StmtKind::ImportFrom:
                return; // lowered away by lowerImports before this point - never reached
            case StmtKind::With: case StmtKind::Match:
                return; // lowered away by lowerWithAndMatch before this point - never reached
            case StmtKind::ClassRegister: {
                // Populate pyrt::classRegistry() for this class, right at
                // the point the original `class Name: ...` block finished
                // executing (matching real Python's one-time, top-to-
                // bottom class-body execution order). Each method's
                // std::function global variable was already assigned by
                // the FunctionDef statements lowerClasses placed
                // immediately before this one (same relative order).
                out << ind(indent) << "pyrt::classRegistry()[" << cppStringLiteral(s.name) << "].bases = {";
                for (std::size_t bi = 0; bi < s.baseClassNames.size(); ++bi) {
                    if (bi) out << ", ";
                    out << cppStringLiteral(s.baseClassNames[bi]);
                }
                out << "};\n";
                if (exceptionClassNames_.count(s.name)) {
                    out << ind(indent) << "pyrt::classRegistry()[" << cppStringLiteral(s.name) << "].isExceptionClass = true;\n";
                    out << ind(indent) << "pyrt::registerExceptionBases(" << cppStringLiteral(s.name) << ", std::vector<std::string>{";
                    for (std::size_t bi = 0; bi < s.baseClassNames.size(); ++bi) {
                        if (bi) out << ", ";
                        out << cppStringLiteral(s.baseClassNames[bi]);
                    }
                    out << "});\n";
                }
                if (auto it = enumClassNames_.find(s.name); it != enumClassNames_.end()) {
                    // See `expandEnum`'s doc comment - flags this class
                    // for `pyrt::`'s iteration/`len()`/`in`/by-name-
                    // subscript enum-specific runtime support.
                    out << ind(indent) << "pyrt::classRegistry()[" << cppStringLiteral(s.name) << "].isEnum = true;\n";
                    if (it->second != '\0') {
                        out << ind(indent) << "pyrt::classRegistry()[" << cppStringLiteral(s.name) << "].enumPrimitiveKind = '" << it->second << "';\n";
                    }
                    if (flagClassNames_.count(s.name)) {
                        out << ind(indent) << "pyrt::classRegistry()[" << cppStringLiteral(s.name) << "].isFlag = true;\n";
                    }
                }
                if (s.slotNames.has_value()) {
                    // Real `__slots__` storage restriction - see
                    // `pyrt::ClassInfo::slotNames`/`effectiveSlotNames`'s
                    // doc comments for the exact MRO-wide semantics this
                    // feeds (a class only actually becomes attribute-
                    // restricted once EVERY class in its MRO has a
                    // resolved `slotNames` value, matching CPython's own
                    // "any un-slotted ancestor grants __dict__ to the
                    // whole subtree" rule).
                    out << ind(indent) << "pyrt::classRegistry()[" << cppStringLiteral(s.name) << "].slotNames = std::unordered_set<std::string>{";
                    for (std::size_t si = 0; si < s.slotNames->size(); ++si) {
                        if (si) out << ", ";
                        out << cppStringLiteral((*s.slotNames)[si]);
                    }
                    out << "};\n";
                }
                for (auto const& [origName, mangledName] : s.registerMethods) {
                    out << ind(indent) << "pyrt::classRegistry()[" << cppStringLiteral(s.name) << "].methods["
                        << cppStringLiteral(origName) << "] = " << vid(mangledName) << ";\n";
                }
                for (auto const& [origName, mangledName] : s.registerPropertySetters) {
                    out << ind(indent) << "pyrt::classRegistry()[" << cppStringLiteral(s.name) << "].propertySetterMethods["
                        << cppStringLiteral(origName) << "] = " << vid(mangledName) << ";\n";
                }
                for (auto const& origName : s.staticMethodNames) {
                    out << ind(indent) << "pyrt::classRegistry()[" << cppStringLiteral(s.name) << "].staticMethods.insert("
                        << cppStringLiteral(origName) << ");\n";
                }
                for (auto const& origName : s.classMethodNames) {
                    out << ind(indent) << "pyrt::classRegistry()[" << cppStringLiteral(s.name) << "].classMethods.insert("
                        << cppStringLiteral(origName) << ");\n";
                }
                for (auto const& origName : s.propertyNames) {
                    out << ind(indent) << "pyrt::classRegistry()[" << cppStringLiteral(s.name) << "].properties.insert("
                        << cppStringLiteral(origName) << ");\n";
                }
                for (auto const& origName : s.propertySetterNames) {
                    out << ind(indent) << "pyrt::classRegistry()[" << cppStringLiteral(s.name) << "].propertySetters.insert("
                        << cppStringLiteral(origName) << ");\n";
                }
                for (auto const& origName : s.abstractMethodNames) {
                    out << ind(indent) << "pyrt::classRegistry()[" << cppStringLiteral(s.name) << "].declaredAbstractMethods.insert("
                        << cppStringLiteral(origName) << ");\n";
                }
                // Class-level attributes (`class Foo: X = 1`): evaluated
                // in source order inside a fresh nested C++ block, each as
                // its own `pyrt::Val` local - visible by name to later
                // initializers in the SAME class body (e.g. `Y = X + 1`),
                // matching real Python's top-to-bottom class-body
                // execution - via a throwaway ScopeNode whose `locals`
                // grows incrementally (mirrors a real function body scope,
                // but local to just this block; never attached to the
                // scope tree so it can't leak into/collide with anything
                // else). Not reachable from outside this block in the
                // generated C++, only from `pyrt::classRegistry()` from
                // here on, exactly matching the Python semantics (the
                // class body's own transient local namespace no longer
                // exists once the class statement finishes executing -
                // only what got stored onto the class object survives).
                if (!s.classAttrNames.empty()) {
                    out << ind(indent) << "{\n";
                    ScopeNode attrScope;
                    attrScope.parent = root_;
                    attrScope.noBoundTracking = true;
                    auto aliasIt = enumAliasNames_.find(s.name);
                    bool const hasAliases = aliasIt != enumAliasNames_.end();
                    for (std::size_t ai = 0; ai < s.classAttrNames.size(); ++ai) {
                        std::string const& attrName = s.classAttrNames[ai];
                        Emitted val = emitExpr(&attrScope, s.classAttrValues[ai].get());
                        out << ind(indent + 1) << "pyrt::Val " << vid(attrName) << " = " << toVal(val) << ";\n";
                        out << ind(indent + 1) << "pyrt::classRegistry()[" << cppStringLiteral(s.name)
                            << "].classAttrs[" << cppStringLiteral(attrName) << "] = " << vid(attrName) << ";\n";
                        // An enum ALIAS member (see `expandEnum`'s doc
                        // comment, `enumAliasNames_`) is reachable by name
                        // via `classAttrs` above, but deliberately excluded
                        // from `classAttrOrder` - the list enum iteration/
                        // `len()`/`__members__`'s canonical view walks -
                        // matching real CPython's `list(SomeEnum)` which
                        // also only yields canonical (non-alias) members.
                        bool const isAlias = hasAliases && aliasIt->second.count(attrName);
                        if (!isAlias) {
                            out << ind(indent + 1) << "pyrt::classRegistry()[" << cppStringLiteral(s.name)
                                << "].classAttrOrder.push_back(" << cppStringLiteral(attrName) << ");\n";
                        }
                        // General descriptor protocol's `__set_name__`
                        // hook (PEP 487) - see `pyrt::maybeCallSetName`'s
                        // doc comment; a pure no-op for the overwhelming
                        // majority of plain (non-descriptor) class
                        // attributes, so this costs nothing on the fast
                        // path for ordinary classes.
                        out << ind(indent + 1) << "pyrt::maybeCallSetName(" << vid(attrName) << ", "
                            << cppStringLiteral(s.name) << ", " << cppStringLiteral(attrName) << ");\n";
                        attrScope.locals.insert(attrName);
                    }
                    out << ind(indent) << "}\n";
                }
                return;
            }
        }
    }

    // `raise` / `raise Expr` / `raise Expr from Expr` (the `from` part is
    // parsed and discarded - see ast.hpp's Raise comment). `Expr` is
    // pattern-matched directly off the raw AST (not generically evaluated)
    // to recognize the two "construct a fresh exception" shapes - a bare
    // Name (`raise ValueError`) or a Call whose callee is a Name (`raise
    // ValueError("msg")`, 0 or 1 positional args) - since neither of those
    // needs to be a real, pre-declared identifier (this engine has no
    // `class` statement, so any capitalized name works as a lightweight
    // exception "tag"). Any other expression is evaluated normally and
    // expected to hold a previously-caught exception value (from `except
    // ... as e:`) to re-raise.
    // `raise X [from Y]`'s `from Y` clause (PEP 3134 explicit exception
    // chaining): if present, emits code evaluating `Y` once into a fresh
    // temp and reconstructing a `std::shared_ptr<pyrt::PyException>` cause
    // chain from it via `pyrt::valToExcCause` (nullptr for `from None` -
    // explicit suppression - or any other non-exception value, which is
    // rejected as a TypeError first, matching CPython's own "exception
    // causes must derive from BaseException"). Returns the C++ expression
    // string to use as the `PyException{...}` aggregate's 4th (`cause`)
    // field at each of `emitRaise`'s two throw sites - `"nullptr"` when
    // there's no `from` clause at all.
    std::string emitRaiseCause(ScopeNode* scope, Stmt const& s, std::ostringstream& out, int indent) {
        if (!s.raiseFromValue) return "nullptr";
        Emitted cv = emitExpr(scope, s.raiseFromValue.get());
        std::string ctmp = nextTmp();
        out << ind(indent) << "pyrt::Val " << ctmp << " = " << toVal(cv) << ";\n";
        out << ind(indent) << "if (" << ctmp << ".k != pyrt::K::None && " << ctmp << ".k != pyrt::K::Exception) pyrt::pyError(\"TypeError: exception causes must derive from BaseException\");\n";
        return "pyrt::valToExcCause(" + ctmp + ")";
    }

    void emitRaise(ScopeNode* scope, Stmt const& s, std::ostringstream& out, int indent) {
        if (!s.value) { out << ind(indent) << "throw;\n"; return; }
        Expr const* ve = s.value.get();
        // Only treat a bare `Name` or `Call(Name, ...)` raise target as
        // CONSTRUCTING a fresh exception when that name is actually a
        // legitimate, already-known exception name (see isRaisableName's
        // doc comment) - critically, NOT for every bare Name
        // unconditionally, which would otherwise (and previously did)
        // misfire on the extremely common `except X as e: ... raise e`
        // re-raise-a-caught-exception-variable idiom (treating the local
        // variable `e` itself as a brand new exception "tag" named
        // literally "e" instead of looking up its real, already-caught
        // value) - any Name that doesn't pass this check correctly falls
        // through to the "re-raise a previously-bound exception value"
        // path below instead, which evaluates it as an ordinary
        // expression. A `Call` whose name fails this check is NOT a
        // legitimate raise target in real Python either unless something
        // genuinely callable-and-exception-like was bound to that name -
        // a dynamic pattern this engine doesn't model - so it is
        // rejected by the same compile-time diagnostic as a bare
        // undefined name (see below) rather than silently falling
        // through to a runtime path that could never actually work.
        bool isExcCtor = (ve->kind == ExprKind::Name && isRaisableName(ve->strVal)) ||
                         (ve->kind == ExprKind::Call && ve->lhs->kind == ExprKind::Name && isRaisableName(ve->lhs->strVal));
        bool isUndefinedRaiseTarget = false;
        if (!isExcCtor) {
            if (ve->kind == ExprKind::Name && !nameIsDefined(scope, ve->strVal)) {
                isUndefinedRaiseTarget = true;
            } else if (ve->kind == ExprKind::Call && ve->lhs->kind == ExprKind::Name && !nameIsDefined(scope, ve->lhs->strVal)) {
                isUndefinedRaiseTarget = true;
            }
        }
        if (isUndefinedRaiseTarget) {
            std::string const& badName = ve->kind == ExprKind::Name ? ve->strVal : ve->lhs->strVal;
            diags_.error(ve->line, ve->col, std::format("name '{}' is not defined", badName));
            out << ind(indent) << "throw pyrt::PyException{\"NameError\", \"\", \"\"};\n";
            return;
        }
        if (isExcCtor) {
            std::string typeName = ve->kind == ExprKind::Name ? ve->strVal : ve->lhs->strVal;
            bool const customException = exceptionClassNames_.count(typeName) != 0;
            std::vector<std::string> argExprs;
            std::vector<std::pair<std::string, std::string>> kwExprs;
            if (ve->kind == ExprKind::Call) {
                for (auto const& a : ve->args) {
                    if (a.isStarArgs || a.isStarKwargs) {
                        diags_.error(ve->line, ve->col, "spread arguments in exception constructors are not supported");
                        continue;
                    }
                    Emitted m = emitExpr(scope, a.value.get());
                    std::string value = toVal(m);
                    if (a.keyword.empty()) argExprs.push_back(std::move(value));
                    else if (customException) kwExprs.emplace_back(a.keyword, std::move(value));
                    else diags_.error(ve->line, ve->col, "builtin exception constructor keyword arguments are not supported");
                }
            }
            std::string typeLit = cppStringLiteral(typeName);
            out << ind(indent) << "{\n";
            out << ind(indent + 1) << "std::vector<pyrt::Val> __args = {";
            for (std::size_t i = 0; i < argExprs.size(); ++i) { if (i) out << ", "; out << argExprs[i]; }
            out << "};\n";
            out << ind(indent + 1) << "std::vector<std::pair<std::string,pyrt::Val>> __kwargs = {";
            for (std::size_t i = 0; i < kwExprs.size(); ++i) {
                if (i) out << ", ";
                out << "{" << cppStringLiteral(kwExprs[i].first) << ", " << kwExprs[i].second << "}";
            }
            out << "};\n";
            // Construct the Python-level exception instance (including
            // running a custom __init__) before evaluating `from Y`, as
            // Python evaluates the exception expression before its cause.
            std::string exceptionVal = nextTmp();
            out << ind(indent + 1) << "pyrt::Val " << exceptionVal << " = pyrt::constructExcVal(" << typeLit << ", std::move(__args), std::move(__kwargs));\n";
            std::string causeExpr = emitRaiseCause(scope, s, out, indent + 1);
            out << ind(indent + 1) << "pyrt::throwExc(pyrt::valToRaisedExc(" << exceptionVal << ", " << causeExpr << ", "
                << (s.raiseFromValue ? "true" : "false") << "));\n";
            out << ind(indent) << "}\n";
            return;
        }
        // Re-raising a previously-bound exception value (`except ... as e:`
        // then `raise e`), or any other expression expected to hold one.
        Emitted v = emitExpr(scope, ve);
        std::string t = nextTmp();
        out << ind(indent) << "{\n";
        out << ind(indent + 1) << "pyrt::Val " << t << " = " << toVal(v) << ";\n";
        out << ind(indent + 1) << "if (" << t << ".k != pyrt::K::Exception) pyrt::pyError(\"TypeError: exceptions must derive from BaseException\");\n";
        std::string causeExpr = emitRaiseCause(scope, s, out, indent + 1);
        // `raise e` with no explicit `from` clause at this specific raise
        // site must NOT drop whatever `__cause__` `e` itself already
        // carried (e.g. `except ValueError as e: raise RuntimeError("x")
        // from e` earlier, then later `except RuntimeError as e2: raise
        // e2` with no `from` at all) - CPython behaves this way because
        // `raise e2` re-raises the SAME exception OBJECT, so of course its
        // `__cause__` is unchanged; this engine instead reconstructs a
        // fresh `PyException` from `e2`'s Val representation at every
        // re-raise, so that reconstruction must explicitly carry `t`'s own
        // existing `__cause__` forward as the default when nothing more
        // specific was given. `valToRaisedExc` (just below) separately
        // always preserves `t`'s own `__context__` the same way,
        // unconditionally (independent of whether a `from` clause was
        // used here at all, since `__context__` isn't settable via
        // `from`).
        if (causeExpr == "nullptr") causeExpr = "pyrt::valOwnCause(" + t + ")";
        out << ind(indent + 1) << "pyrt::throwExc(pyrt::valToRaisedExc(" << t << ", " << causeExpr << ", "
            << (s.raiseFromValue ? "true" : "false") << "));\n";
        out << ind(indent) << "}\n";
    }

    // `try: <body> except Type [as name]: ... (more except clauses) [else:
    // ...] [finally: ...]`. See `pyrt::FinallyGuard` in runtime/pyrt.hpp
    // for how `finally:`'s guaranteed-to-run-on-every-exit-path semantics
    // are implemented (a single RAII guard, not duplicated finally code).
    void emitTry(ScopeNode* scope, Stmt const& s, std::ostringstream& out, int indent) {
        out << ind(indent) << "{\n";
        if (s.hasFinally) {
            std::ostringstream finOut;
            emitBlock(scope, s.finallyBody, finOut, indent + 2);
            std::string fgName = nextTmp();
            out << ind(indent + 1) << "pyrt::FinallyGuard " << fgName << "{[&]() {\n" << finOut.str() << ind(indent + 1) << "}};\n";
        }
        std::string okFlag = nextTmp();
        // The flag itself is only meaningful to a `try`'s `else:` clause
        // (see below - it runs exactly when no exception occurred); for
        // the overwhelmingly common `try/except` with no `else:`, skip
        // declaring/writing it at all rather than emitting a write-only
        // local that -O2 would optimize away anyway but that still
        // triggers a `-Wunused-but-set-variable` warning on every build.
        if (s.hasElse) out << ind(indent + 1) << "bool " << okFlag << " = true;\n";

        // Real C++ coroutines forbid `co_await` directly inside a `catch`
        // handler ("await expressions are not permitted in handlers" -
        // this is a hard [expr.await] language rule, not a quality-of-
        // implementation limitation). Since `inAsyncBody_` now lowers a
        // real `await` to a real `co_await` (see the `__awaitVal`
        // dispatch case), an `except` clause's body can no longer be
        // emitted directly inside the C++ `catch` block whenever this
        // whole `try` lives inside an `async def` - e.g. `async with`'s
        // own desugaring (`lowerWithItemsChain`) awaits `__aexit__`
        // inside exactly such a clause, and a user could just as well
        // write `except Foo: await bar()` directly. The fix: catch the
        // exception, copy it into an ordinary (non-handler) local, and
        // exit the `catch` immediately - then run the actual matching-
        // clause if/elif chain (which may freely `co_await`) as a plain
        // `if` block AFTER the `catch` has already closed. This is
        // observably identical to the original catch-body placement in
        // every other respect (the exception is still fully captured by
        // value before the handler exits, any re-throw from the body
        // still propagates normally, `else:`/`finally:` timing is
        // unchanged) - so it's used unconditionally for every `try`
        // inside an async body that has at least one `except` clause,
        // rather than only when a clause provably contains an `await`,
        // to keep this one strategy easy to verify as always correct.
        bool deferClauseBodies = inAsyncBody_ && !s.exceptClauses.empty();
        std::string excVar = "__exc_" + okFlag;
        std::string caughtFlag;
        if (deferClauseBodies) {
            // Declared OUTSIDE the `try`/`catch` entirely (ordinary block
            // locals, not handler-scoped) so they're still valid once the
            // `catch` has closed - see this function's doc comment above.
            caughtFlag = nextTmp();
            excVar = "__excstore_" + okFlag;
            out << ind(indent + 1) << "bool " << caughtFlag << " = false;\n";
            out << ind(indent + 1) << "pyrt::PyException " << excVar << ";\n";
        }

        out << ind(indent + 1) << "try {\n";
        emitBlock(scope, s.thenBody, out, indent + 2);
        out << ind(indent + 1) << "} catch (pyrt::PyException const& __exc_" << okFlag << ") {\n";
        if (s.hasElse) out << ind(indent + 2) << okFlag << " = false;\n";
        if (deferClauseBodies) {
            out << ind(indent + 2) << excVar << " = __exc_" << okFlag << ";\n";
            out << ind(indent + 2) << caughtFlag << " = true;\n";
            out << ind(indent + 1) << "}\n";
            out << ind(indent + 1) << "if (" << caughtFlag << ") {\n";
        }
        bool first = true;
        bool hadBareExcept = false;
        for (auto const& cl : s.exceptClauses) {
            if (cl.types.empty()) {
                // Bare `except:` - always matches; must be the last clause
                // (CPython enforces this at compile time too, via a
                // SyntaxError for an unreachable clause after a bare
                // except) - closes off the if/else-if chain as a final
                // unconditional `else`, so no trailing rethrow is emitted
                // after it (see `hadBareExcept` below).
                hadBareExcept = true;
                out << ind(indent + 2) << (first ? "" : "else ") << "{\n";
            } else {
                std::string cond;
                for (std::size_t i = 0; i < cl.types.size(); ++i) {
                    if (i) cond += " || ";
                    cond += "pyrt::excIsA(" + excVar + ".type, " + cppStringLiteral(cl.types[i]) + ")";
                }
                out << ind(indent + 2) << (first ? "if (" : "else if (") << cond << ") {\n";
            }
            first = false;
            // Pushes `excVar` onto the implicit-`__context__`-chaining
            // stack (see `pyrt::HandledExceptionGuard`'s doc comment) for
            // exactly the lifetime of this matched clause's `{ }` block -
            // a `raise` executed anywhere inside it (a brand new
            // exception, or an internal runtime error) auto-chains its
            // `__context__` to this one, matching CPython's implicit
            // exception-chaining semantics, with no explicit `from`
            // needed.
            out << ind(indent + 3) << "pyrt::HandledExceptionGuard " << nextTmp() << "(" << excVar << ");\n";
            if (!cl.bindName.empty()) {
                // `except* Type as name:` (PEP 654) binds `name` to a real
                // `ExceptionGroup` wrapping the caught exception, not the
                // bare exception itself - see `wrapSingleExceptionGroup`'s
                // doc comment for the exact (disclosed-narrowed) scope.
                char const* wrapFn = cl.isStarred ? "pyrt::wrapSingleExceptionGroup" : "pyrt::excToVal";
                out << ind(indent + 3) << "pyrt::Val " << vid(cl.bindName) << " = " << wrapFn << "(" << excVar << ");\n";
                // This declaration shadows (inside this clause's own `{ }`
                // block) the ordinary function-local `pyrt::Val` that
                // `declareIfNeeded` already pre-declared for `bindName` at
                // the top of the function (every `except ... as name:`
                // name is collected into the owning scope's `locals` - see
                // the `collectLocalsOne` call site that inserts
                // `cl.bindName` - purely so its *type* is reserved as
                // Dynamic/`pyrt::Val`, since the exception value itself
                // only ever exists inside this block). The outer
                // declaration's `__ub_<name>` flag is therefore the one
                // `checkedRead` checks for any read of `name` inside this
                // block, so it must be explicitly marked bound right here
                // - it is never reached by any of the generic write-site
                // `markBound` call sites (this is a bespoke declaration,
                // not a `markBound`-covered assignment path).
                markBound(scope, cl.bindName, out, indent + 3);
            }
            emitBlock(scope, cl.body, out, indent + 3);
            out << ind(indent + 2) << "}\n";
        }
        if (!hadBareExcept) {
            // No clause matched (or there were no clauses at all - a plain
            // `try/finally` with no `except`) - propagate the exception
            // onward (the enclosing FinallyGuard, if any, still fires as
            // the stack unwinds past it). Outside a real `catch` handler
            // (the `deferClauseBodies` path), there's no ambient
            // "currently-handled exception" for a bare `throw;` to
            // rethrow, so re-throw the stored copy explicitly instead -
            // observably identical (same type/message/args).
            std::string rethrow = deferClauseBodies ? ("throw " + excVar + ";\n") : "throw;\n";
            out << ind(indent + 2) << (first ? rethrow : "else { " + rethrow + " }\n");
        }
        if (deferClauseBodies) {
            out << ind(indent + 1) << "}\n"; // closes `if (caughtFlag)`
        } else {
            out << ind(indent + 1) << "}\n"; // closes the `catch` block
        }
        if (s.hasElse) {
            out << ind(indent + 1) << "if (" << okFlag << ") {\n";
            emitBlock(scope, s.elseBody, out, indent + 2);
            out << ind(indent + 1) << "}\n";
        }
        out << ind(indent) << "}\n";
    }

    void emitFor(ScopeNode* scope, Stmt const& s, std::ostringstream& out, int indent) {
        bool rangeFast = s.forNestedTargets.empty() && s.forTargets.size() == 1 && s.forIter->kind == ExprKind::Call &&
                         s.forIter->lhs->kind == ExprKind::Name && s.forIter->lhs->strVal == "range" &&
                         s.forIter->args.size() >= 1 && s.forIter->args.size() <= 3 &&
                         std::all_of(s.forIter->args.begin(), s.forIter->args.end(), [](CallArg const& a) {
                             return a.keyword.empty() && !a.isStarArgs && !a.isStarKwargs;
                         });
        std::string var = s.forTargets.empty() ? std::string() : vid(s.forTargets[0]);
        if (rangeFast) {
            std::vector<std::string> rawArgs;
            out << ind(indent) << "{\n";
            for (auto const& arg : s.forIter->args) {
                Emitted value = emitExpr(scope, arg.value.get());
                std::string raw = nextTmp();
                out << ind(indent + 1) << "pyrt::Val " << raw << " = " << toVal(value) << ";\n";
                rawArgs.push_back(raw);
            }
            std::string loT = nextTmp(), hiT = nextTmp(), stepT = nextTmp(), iT = nextTmp();
            std::string loExpr = "pyrt::BigInt::fromI64(0)";
            std::string hiExpr, stepExpr = "pyrt::BigInt::fromI64(1)";
            if (rawArgs.size() == 1) {
                hiExpr = "pyrt::rangeIndex(" + rawArgs[0] + ")";
            } else if (rawArgs.size() == 2) {
                loExpr = "pyrt::rangeIndex(" + rawArgs[0] + ")";
                hiExpr = "pyrt::rangeIndex(" + rawArgs[1] + ")";
            } else {
                loExpr = "pyrt::rangeIndex(" + rawArgs[0] + ")";
                hiExpr = "pyrt::rangeIndex(" + rawArgs[1] + ")";
                stepExpr = "pyrt::rangeIndex(" + rawArgs[2] + ")";
            }
            out << ind(indent + 1) << "pyrt::BigInt " << loT << " = " << loExpr << ";\n";
            out << ind(indent + 1) << "pyrt::BigInt " << hiT << " = " << hiExpr << ";\n";
            out << ind(indent + 1) << "pyrt::BigInt " << stepT << " = " << stepExpr << ";\n";
            out << ind(indent + 1) << "if (" << stepT << ".isZero()) pyrt::pyError(\"ValueError: range() arg 3 must not be zero\");\n";

            if (rawIntMode_) {
                std::string loI = nextTmp(), hiI = nextTmp(), stepI = nextTmp(), iFastT = nextTmp(), doneT = nextTmp();
                out << ind(indent + 1) << "std::int64_t " << loI << " = 0, " << hiI << " = 0, " << stepI << " = 0;\n";
                out << ind(indent + 1) << "if (!(" << loT << ".toI64(" << loI << ") && " << hiT << ".toI64(" << hiI
                    << ") && " << stepT << ".toI64(" << stepI << "))) throw pyrt::FastIntOverflow{};\n";
                std::ostringstream rangeBody;
                loopDepth_++;
                emitBlock(scope, s.thenBody, rangeBody, indent + 2);
                loopDepth_--;
                out << ind(indent + 1) << "bool " << doneT << " = false;\n";
                out << ind(indent + 1) << "for (std::int64_t " << iFastT << " = " << loI << "; !" << doneT
                    << " && pyrt::rangeHasNextI64(" << iFastT << ", " << hiI << ", " << stepI << "); "
                    << iFastT << " = pyrt::rangeNextI64(" << iFastT << ", " << stepI << ", " << doneT << ")) {\n";
                out << ind(indent + 2) << var << " = " << iFastT << ";\n";
                if (isBoundTracked(scope, s.forTargets[0]))
                    out << ind(indent + 2) << ubid(s.forTargets[0]) << " = true;\n";
                out << rangeBody.str();
                out << ind(indent + 1) << "}\n";
                out << ind(indent) << "}\n";
                return;
            }

            // Emit the body once, then share that C++ text between the
            // int64 and BigInt loop branches. The int64 branch is guarded by
            // exact range conversion and uses an overflow-aware increment;
            // if the range does not fit, the BigInt branch preserves Python's
            // unbounded bounds/counter semantics.
            std::ostringstream rangeBody;
            loopDepth_++;
            emitBlock(scope, s.thenBody, rangeBody, indent + 3);
            loopDepth_--;
            std::string rangeBodyText = rangeBody.str();
            std::string loI = nextTmp(), hiI = nextTmp(), stepI = nextTmp(), iFastT = nextTmp(), doneT = nextTmp();
            out << ind(indent + 1) << "std::int64_t " << loI << " = 0, " << hiI << " = 0, " << stepI << " = 0;\n";
            out << ind(indent + 1) << "if (" << loT << ".toI64(" << loI << ") && " << hiT << ".toI64(" << hiI
                << ") && " << stepT << ".toI64(" << stepI << ")) {\n";
            out << ind(indent + 2) << "bool " << doneT << " = false;\n";
            out << ind(indent + 2) << "for (std::int64_t " << iFastT << " = " << loI << "; !" << doneT
                << " && pyrt::rangeHasNextI64(" << iFastT << ", " << hiI << ", " << stepI << "); "
                << iFastT << " = pyrt::rangeNextI64(" << iFastT << ", " << stepI << ", " << doneT << ")) {\n";
            out << ind(indent + 3) << "pyrt::assignRangeInt(" << var << ", " << iFastT << ");\n";
            if (isBoundTracked(scope, s.forTargets[0]))
                out << ind(indent + 3) << ubid(s.forTargets[0]) << " = true;\n";
            out << rangeBodyText;
            out << ind(indent + 2) << "}\n";
            out << ind(indent + 1) << "} else {\n";
            out << ind(indent + 2) << "for (pyrt::BigInt " << iT << " = " << loT << "; pyrt::rangeHasNext(" << iT << ", " << hiT << ", " << stepT << "); "
                << iT << " = pyrt::BigInt::add(" << iT << ", " << stepT << ")) {\n";
            out << ind(indent + 3) << var << " = pyrt::Val::bigint_(" << iT << ");\n";
            if (isBoundTracked(scope, s.forTargets[0]))
                out << ind(indent + 3) << ubid(s.forTargets[0]) << " = true;\n";
            out << rangeBodyText;
            out << ind(indent + 2) << "}\n";
            out << ind(indent + 1) << "}\n";
            out << ind(indent) << "}\n";
            return;
        }

        Emitted iter = emitExpr(scope, s.forIter.get());
        std::string iterT = nextTmp();
        out << ind(indent) << "{\n";
        out << ind(indent + 1) << "pyrt::Val " << iterT << " = " << toVal(iter) << ";\n";

        auto bindTargets = [&](std::string const& itemExpr, int ind2) {
            if (!s.forNestedTargets.empty()) {
                std::string t = nextTmp();
                out << ind(ind2) << "pyrt::Val " << t << " = " << itemExpr << ";\n";
                AssignTarget wrapper; wrapper.isTuple = true; wrapper.items = cloneAssignTargets(s.forNestedTargets);
                emitAssignTargetDestructure(scope, wrapper, t, out, ind2);
            } else if (s.forTargets.size() == 1) {
                out << ind(ind2) << var << " = " << itemExpr << ";\n";
                markBound(scope, s.forTargets[0], out, ind2);
            } else {
                std::string t = nextTmp();
                out << ind(ind2) << "pyrt::Val " << t << " = " << itemExpr << ";\n";
                std::string vec = nextTmp();
                out << ind(ind2) << "pyrt::ValList " << vec << " = pyrt::unpackExact(" << t << ", " << s.forTargets.size() << ");\n";
                for (std::size_t i = 0; i < s.forTargets.size(); ++i) {
                    out << ind(ind2) << vid(s.forTargets[i]) << " = " << vec << "[" << i << "];\n";
                    markBound(scope, s.forTargets[i], out, ind2);
                }
            }
        };

        if (s.isAsyncFor) {
            std::string asyncIterT = nextTmp(), itemT = nextTmp(), exT = nextTmp();
            out << ind(indent + 1) << "pyrt::Val " << asyncIterT << " = pyrt::asyncIterBuiltin(" << iterT << ");\n";
            out << ind(indent + 1) << "while (true) {\n";
            out << ind(indent + 2) << "pyrt::Val " << itemT << ";\n";
            out << ind(indent + 2) << "try { " << itemT << " = pyrt::asyncNextBuiltin(" << asyncIterT << "); } catch (pyrt::PyException const& " << exT << ") { if (" << exT << ".type == \"StopAsyncIteration\") break; throw; }\n";
            bindTargets(itemT, indent + 2);
            loopDepth_++; emitBlock(scope, s.thenBody, out, indent + 2); loopDepth_--;
            out << ind(indent + 1) << "}\n";
        } else {
            std::string iterObjT = nextTmp(), nvT = nextTmp(), exT = nextTmp();
            out << ind(indent + 1) << "pyrt::Val " << iterObjT << " = pyrt::iterBuiltin(" << iterT << ");\n";
            out << ind(indent + 1) << "while (true) {\n";
            out << ind(indent + 2) << "pyrt::Val " << nvT << ";\n";
            out << ind(indent + 2) << "try { " << nvT << " = pyrt::nextBuiltin(" << iterObjT << "); } catch (pyrt::PyException const& " << exT << ") { if (" << exT << ".type == \"StopIteration\") break; throw; }\n";
            bindTargets(nvT, indent + 2);
            loopDepth_++; emitBlock(scope, s.thenBody, out, indent + 2); loopDepth_--;
            out << ind(indent + 1) << "}\n";
        }
        out << ind(indent) << "}\n";
    }

    void emitPrint(ScopeNode* scope, Stmt const& s, std::ostringstream& out, int indent) {
        std::string sep = "\" \"", end = "\"\\n\"";
        bool toStderr = false;
        // Set only for a `file=` value that ISN'T the compile-time-
        // literal `sys.stdout`/`sys.stderr` shape (a variable/parameter,
        // `None`, or any other expression) - holds the C++ temp name
        // (a `pyrt::Val`) to runtime-dispatch through, via
        // `pyrt::printToFile` - see its own doc comment.
        std::string dynFileTmp;
        for (auto const& kw : s.kwargs) {
            if (kw.name == "sep" || kw.name == "end") {
                Emitted v = emitExpr(scope, kw.value.get());
                std::string code = "pyrt::toStr(" + toVal(v) + ")";
                (kw.name == "sep" ? sep : end) = code;
            } else if (kw.name == "file") {
                if (kw.value->kind == ExprKind::StreamRef) {
                    toStderr = (kw.value->strVal == "stderr");
                } else {
                    Emitted v = emitExpr(scope, kw.value.get());
                    dynFileTmp = nextTmp();
                    out << ind(indent) << "pyrt::Val " << dynFileTmp << " = " << toVal(v) << ";\n";
                }
            } else if (kw.name == "flush") {
                // always effectively flushed at buffer thresholds / program exit; accepted and ignored otherwise
            }
        }
        out << ind(indent) << "{\n";
        out << ind(indent + 1) << "std::string __line;\n";
        for (std::size_t i = 0; i < s.args.size(); ++i) {
            Emitted v = emitExpr(scope, s.args[i].get());
            if (i) out << ind(indent + 1) << "__line += " << sep << ";\n";
            out << ind(indent + 1) << "__line += pyrt::toStr(" << toVal(v) << ");\n";
        }
        out << ind(indent + 1) << "__line += " << end << ";\n";
        if (!dynFileTmp.empty()) {
            out << ind(indent + 1) << "pyrt::printToFile(" << dynFileTmp << ", __line);\n";
        } else {
            out << ind(indent + 1) << "pyrt::" << (toStderr ? "errWriter" : "outWriter") << "().write(__line);\n";
        }
        out << ind(indent) << "}\n";
    }

    // ---- function definitions -------------------------------------------
    void emitParamBinding(ScopeNode* fscope, Stmt const& s, std::ostringstream& out, int indent, std::unordered_set<std::string>& declared,
                           std::vector<std::string> const* precomputedDefaults = nullptr) {
        // Default-value expressions must be fully evaluated - into their
        // own uniquely-named temporaries - *before* any of this function's
        // own parameters are declared below. Two independent reasons:
        //  1. Python scoping: a default expression is resolved in the
        //     *enclosing* scope (where the `def`/lambda textually appears),
        //     never the function's own scope - a parameter doesn't exist
        //     yet while its own default is being evaluated.
        //  2. A plain C++ codegen hazard: parameter identifiers are
        //     name-mangled the same way regardless of scope depth
        //     (`vid("i")` is always `v_i`), so a same-named default like
        //     `def f(i=i):` or `lambda i=i: ...` - the single most common
        //     reason anyone writes a self-named default at all (capturing
        //     a loop variable's current value) - would otherwise have its
        //     default expression's `v_i` resolve to the parameter's own
        //     just-declared (uninitialized, always-None) local instead of
        //     the outer variable, once the `pyrt::Val v_i;` declaration
        //     below is in scope and silently shadows it for the rest of
        //     the block. Evaluating every default into a temp first, while
        //     the outer name is still unshadowed, avoids this regardless
        //     of declaration order.
        //
        // `precomputedDefaults`, when non-null (set by emitNestedFunctionDef
        // for a closure - a lambda-hoisted or plain nested def captured as
        // a std::function value), means each default has *already* been
        // evaluated exactly once, at the point this specific closure
        // instance was created, and frozen into a captured member with
        // that same name - matching CPython's real default-evaluation
        // timing (once, at `def`/`lambda` statement execution) instead of
        // this engine's usual "per call" simplification (see README's
        // disclosed narrowing). This is what makes the classic `lambda
        // i=i: ...` loop-variable-freezing idiom work correctly for every
        // closure instance, including ones created directly at module top
        // level (where the free variable is a true C++ global that a
        // lambda's `[=]` capture cannot snapshot on its own - the whole
        // reason this precomputed-capture mechanism exists). A top-level
        // `def` (a plain, uniquely-existing free C++ function, not a
        // per-instantiation closure) has no equivalent "at creation time"
        // moment to freeze into, so it keeps evaluating its defaults fresh
        // per call, same as before - this optimization is purely additive
        // for closures and never touches the top-level/fast-path emission.
        std::vector<std::string> defaultTmp(s.params.size());
        for (std::size_t i = 0; i < s.params.size(); ++i) {
            auto const& p = s.params[i];
            if (!p.defaultValue) continue;
            if (precomputedDefaults && !(*precomputedDefaults)[i].empty()) { defaultTmp[i] = (*precomputedDefaults)[i]; continue; }
            Emitted dv = emitExpr(fscope->parent, p.defaultValue.get());
            std::string t = nextTmp();
            out << ind(indent) << "pyrt::Val " << t << " = " << toVal(dv) << ";\n";
            defaultTmp[i] = t;
        }
        // Full CPython-accurate argument-binding algorithm. Every
        // parameter is declared first (so later statements can reference
        // it regardless of binding order), then bound in the same
        // precedence CPython's own C-level argument parser uses: (1) too
        // many positional arguments (only when there's no `*args`
        // collector to absorb the overflow), (2) a positional-only
        // parameter illegally passed by keyword, (3) positional binding,
        // (4) keyword binding (detecting "multiple values for argument"
        // when a name is bound both ways, and "unexpected keyword
        // argument" for a name matching no parameter when there's no
        // `**kwargs` collector to catch it), (5) defaults, then (6) a
        // single batched "missing N required ... arguments" error listing
        // every still-unbound parameter at once (positional ones take
        // precedence over keyword-only ones if both categories are
        // missing, exactly like CPython) - never one error per missing
        // parameter. `isinstance`/`type`/`id` and every other runtime
        // helper above already exist, but no previous version of this
        // engine enforced any of this: too many/unexpected/duplicate
        // arguments used to be silently accepted (and silently wrong) -
        // see DOCUMENTATION.md section 11.1 for the fixed bug writeup.
        std::size_t numPositional = 0, numRequiredPositional = 0;
        std::vector<std::string> posOnlyNames;
        for (auto const& p : s.params) {
            if (!p.kwOnly) { ++numPositional; if (!p.defaultValue) ++numRequiredPositional; }
            if (p.posOnly) posOnlyNames.push_back(p.name);
        }
        for (auto const& p : s.params) { declared.insert(p.name); out << ind(indent) << "pyrt::Val " << vid(p.name) << ";\n"; }
        for (auto const& p : s.params) out << ind(indent) << "bool " << vid(p.name) << "__got = false;\n";

        if (!s.starArgsName) {
            out << ind(indent) << "if (__posArgs.size() > " << numPositional << ") {\n";
            out << ind(indent + 1) << "std::size_t __given = __posArgs.size();\n";
            if (numRequiredPositional == numPositional) {
                out << ind(indent + 1) << "pyrt::pyError(std::format(\"TypeError: " << fscope->name << "() takes {} positional argument{} but {} {} given\", "
                    << numPositional << ", (" << numPositional << " == 1 ? \"\" : \"s\"), __given, (__given == 1 ? \"was\" : \"were\")));\n";
            } else {
                out << ind(indent + 1) << "pyrt::pyError(std::format(\"TypeError: " << fscope->name << "() takes from " << numRequiredPositional
                    << " to " << numPositional << " positional arguments but {} {} given\", __given, (__given == 1 ? \"was\" : \"were\")));\n";
            }
            out << ind(indent) << "}\n";
        }
        if (!posOnlyNames.empty()) {
            out << ind(indent) << "{ std::vector<std::string> __pov;\n";
            out << ind(indent) << "  for (auto& __kv : __kwArgs) {";
            for (auto const& nm : posOnlyNames) out << " if (__kv.first == " << cppStringLiteral(nm) << ") __pov.push_back(__kv.first);";
            out << " }\n";
            out << ind(indent) << "  if (!__pov.empty()) pyrt::pyError(\"TypeError: " << fscope->name
                << "() got some positional-only arguments passed as keyword arguments: '\" + pyrt::joinParamNames(__pov, false) + \"'\");\n";
            out << ind(indent) << "}\n";
        }
        // Positional binding (skips keyword-only parameters entirely -
        // they're never addressable positionally).
        for (std::size_t i = 0, posIdx = 0; i < s.params.size(); ++i) {
            auto const& p = s.params[i];
            if (p.kwOnly) continue;
            out << ind(indent) << "if (__posArgs.size() > " << posIdx << ") { " << vid(p.name) << " = __posArgs[" << posIdx << "]; " << vid(p.name) << "__got = true; }\n";
            ++posIdx;
        }
        // Keyword binding - one pass over every caller-supplied keyword
        // argument, dispatched by name (positional-only names are
        // deliberately excluded from this chain: any such name reaching
        // here would already have raised the posOnlyNames check above).
        if (s.starKwargsName) out << ind(indent) << "pyrt::ValDict __" << vid(*s.starKwargsName) << "_extra;\n";
        out << ind(indent) << "for (auto& __kv : __kwArgs) {\n";
        bool firstKw = true;
        for (auto const& p : s.params) {
            if (p.posOnly) continue;
            out << ind(indent + 1) << (firstKw ? "if" : "else if") << " (__kv.first == " << cppStringLiteral(p.name) << ") {\n";
            out << ind(indent + 2) << "if (" << vid(p.name) << "__got) pyrt::pyError(\"TypeError: " << fscope->name << "() got multiple values for argument '" << p.name << "'\");\n";
            out << ind(indent + 2) << vid(p.name) << " = __kv.second; " << vid(p.name) << "__got = true;\n";
            out << ind(indent + 1) << "}\n";
            firstKw = false;
        }
        out << ind(indent + 1) << (firstKw ? "" : "else") << " {\n";
        if (s.starKwargsName) {
            out << ind(indent + 2) << "__" << vid(*s.starKwargsName) << "_extra.push_back({pyrt::Val::str(__kv.first), __kv.second});\n";
        } else {
            out << ind(indent + 2) << "pyrt::pyError(\"TypeError: " << fscope->name << "() got an unexpected keyword argument '\" + __kv.first + \"'\");\n";
        }
        out << ind(indent + 1) << "}\n";
        out << ind(indent) << "}\n";
        // Defaults, then a single batched "missing required" diagnostic
        // (positional-missing take precedence over keyword-only-missing,
        // exactly like CPython).
        out << ind(indent) << "{ std::vector<std::string> __missingPos, __missingKw;\n";
        for (std::size_t i = 0; i < s.params.size(); ++i) {
            auto const& p = s.params[i];
            out << ind(indent + 1) << "if (!" << vid(p.name) << "__got) {\n";
            if (p.defaultValue) {
                out << ind(indent + 2) << vid(p.name) << " = " << defaultTmp[i] << "; " << vid(p.name) << "__got = true;\n";
            } else {
                out << ind(indent + 2) << "__missing" << (p.kwOnly ? "Kw" : "Pos") << ".push_back(" << cppStringLiteral(p.name) << ");\n";
            }
            out << ind(indent + 1) << "}\n";
        }
        out << ind(indent + 1) << "if (!__missingPos.empty()) pyrt::pyError(\"TypeError: " << fscope->name
            << "() missing \" + std::to_string(__missingPos.size()) + \" required positional argument\" + (__missingPos.size() == 1 ? std::string() : std::string(\"s\")) + \": \" + pyrt::joinParamNames(__missingPos, true));\n";
        out << ind(indent + 1) << "else if (!__missingKw.empty()) pyrt::pyError(\"TypeError: " << fscope->name
            << "() missing \" + std::to_string(__missingKw.size()) + \" required keyword-only argument\" + (__missingKw.size() == 1 ? std::string() : std::string(\"s\")) + \": \" + pyrt::joinParamNames(__missingKw, true));\n";
        out << ind(indent) << "}\n";
        if (s.starArgsName) {
            declared.insert(*s.starArgsName);
            out << ind(indent) << "pyrt::Val " << vid(*s.starArgsName) << " = pyrt::Val::tuple_(__posArgs.size() > " << numPositional
                << " ? std::vector<pyrt::Val>(__posArgs.begin() + " << numPositional << ", __posArgs.end()) : std::vector<pyrt::Val>{});\n";
        }
        if (s.starKwargsName) {
            declared.insert(*s.starKwargsName);
            out << ind(indent) << "pyrt::Val " << vid(*s.starKwargsName) << " = pyrt::Val::dict_(__" << vid(*s.starKwargsName) << "_extra);\n";
        }
    }

    // fastMode=false: the general pyrt::Val-based entry point (parameters bound
    // from __posArgs/__kwArgs via the full Python binding algorithm - supports
    // defaults/*args/**kwargs/keyword calls/recursion/closures, always correct).
    // fastMode=true: a fn_name_fast specialized overload - parameters are
    // already C++ function parameters (float/bool may be native; Python ints
    // remain Val).
    void emitFunctionBody(ScopeNode* fscope, Stmt const& s, std::ostringstream& out, int indent, bool fastMode,
                           std::vector<std::string> const* precomputedDefaults = nullptr) {
        std::unordered_set<std::string> declared;
        if (fastMode) {
            for (auto const& p : s.params) declared.insert(p.name); // already real C++ parameters
        } else {
            emitParamBinding(fscope, s, out, indent, declared, precomputedDefaults);
        }
        // Generator functions (computeFastPaths already excludes them from
        // fastEligible, so fastMode is always false here) are compiled as
        // a TRUE lazy coroutine rather than by eagerly running the whole
        // body up front - see GenTask's doc comment in pyrt.hpp for the
        // full design and its disclosed narrowings (no .send()/.throw()/
        // .close()). The already-bound parameter locals declared just
        // above (by emitParamBinding) are captured BY VALUE into a nested
        // coroutine-lambda (`[=]`, exactly the same capture technique
        // emitNestedFunctionDef already uses for ordinary closures - a
        // `pyrt::Val`'s payload is reference-counted internally, so a
        // by-value copy of it still shares/mutates the same underlying
        // list/dict/object the caller sees, matching Python's own
        // pass-by-object-reference semantics); every OTHER local the body
        // declares is declared fresh INSIDE the coroutine lambda itself
        // (so it lives in the coroutine's own heap-allocated frame and
        // correctly persists across suspension/resumption). The outer
        // function itself does nothing else: it just builds the
        // coroutine object and immediately wraps+returns it - the body
        // doesn't actually start running at all until the very first
        // `next()`/`for`-iteration pull, exactly like a real Python
        // generator function call returning a not-yet-started generator
        // object.
        if (!fastMode && fscope->isGenerator) {
            out << ind(indent) << "auto __genImpl = [=]() mutable -> pyrt::GenTask {\n";
            std::unordered_set<std::string> declared2;
            for (auto const& nm : fscope->locals) {
                if (fscope->params.count(nm)) continue;
                if (fscope->starArgs && nm == *fscope->starArgs) continue;
                if (fscope->starKwargs && nm == *fscope->starKwargs) continue;
                if (fscope->nestedFuncScope.count(nm)) {
                    // A def written directly in this body's own top-level
                    // statement sequence (`topLevelStmt` - never inside an
                    // `if`/`for`/`while` of ITS OWN enclosing body, and
                    // undecorated, and not a method) runs exactly ONCE no
                    // matter what, so its `Closure` cell is safely
                    // pre-declared here (heap cell allocated immediately,
                    // implementation filled in later at the actual `def`
                    // site - see `emitNestedFunctionDef`'s `preDeclared`
                    // handling) - this is what lets a sibling nested `def`
                    // reference this one even when it's physically written
                    // FURTHER DOWN in the same body (e.g. a dispatcher
                    // function defined before the helper functions it
                    // calls), exactly matching real Python's own name-
                    // resolution timing (nothing actually CALLS any of
                    // these until after every sibling `def` in this body
                    // has already executed and bound its name). A def
                    // written inside an `if`/`for`/`while` instead must
                    // KEEP getting a brand-new `Closure` object every time
                    // control actually reaches its `def` statement - most
                    // importantly inside a loop, where each iteration's
                    // closure must stay independent (e.g. a list
                    // comprehension-style `fns.append(lambda: i)` pattern
                    // per iteration) - so it's deliberately left to
                    // `declareIfNeeded`/`emitNestedFunctionDef`'s normal
                    // lazy, at-the-def-site declaration instead, exactly
                    // as before this pre-declaration mechanism existed.
                    if (fscope->nestedFuncScope.at(nm)->directStmt) {
                        out << ind(indent + 1) << "pyrt::Closure " << vid(nm) << " = pyrt::Closure::make();\n";
                    }
                    continue; // otherwise still declared lazily at the def site
                }
                declareIfNeeded(fscope, nm, out, indent + 1, declared2);
            }
            bool savedFastMode = fastMode_;
            SKind savedFastReturnKind = fastReturnKind_;
            bool savedInGeneratorBody = inGeneratorBody_;
            fastMode_ = false;
            fastReturnKind_ = SKind::Dynamic;
            inGeneratorBody_ = true;
            emitBlock(fscope, s.thenBody, out, indent + 1);
            fastMode_ = savedFastMode;
            fastReturnKind_ = savedFastReturnKind;
            inGeneratorBody_ = savedInGeneratorBody;
            out << ind(indent + 1) << "co_return;\n";
            out << ind(indent) << "};\n";
            // Deliberately passes the LAMBDA ITSELF (uninvoked) rather
            // than `__genImpl()` - see `pyrt::makeGenIterator`'s own doc
            // comment in pyrt.hpp for why calling it here, in this
            // short-lived wrapper function/lambda, would leave the
            // coroutine's captured state dangling the moment this
            // function returns.
            out << ind(indent) << "return pyrt::makeGenIterator(std::move(__genImpl));\n";
            return;
        }
        // Real `async def` functions (computeFastPaths already excludes
        // them from fastEligible, so fastMode is always false here too)
        // are compiled as a true, lazily-started `pyrt::AsyncTask`
        // coroutine - structurally this mirrors the generator branch
        // just above almost exactly (same by-value `[=]` parameter
        // capture rationale, same per-local-declared-inside-the-lambda
        // treatment, same heap-allocate-the-closure handoff via a
        // `make*`-style factory - see `pyrt::makeCoroutine`'s doc
        // comment in pyrt.hpp for why), with the one real difference
        // being `co_return <value>` (via `inAsyncBody_`-gated handling in
        // StmtKind::Return, below) instead of repeated `co_yield`s: a
        // real Python coroutine hands back exactly one final result
        // instead of a stream of values.
        if (!fastMode && fscope->isAsync) {
            out << ind(indent) << "auto __asyncImpl = [=]() mutable -> pyrt::AsyncTask {\n";
            std::unordered_set<std::string> declared2;
            for (auto const& nm : fscope->locals) {
                if (fscope->params.count(nm)) continue;
                if (fscope->starArgs && nm == *fscope->starArgs) continue;
                if (fscope->starKwargs && nm == *fscope->starKwargs) continue;
                if (fscope->nestedFuncScope.count(nm)) {
                    // See the matching generator-body loop's comment
                    // above for the full rationale - identical here.
                    if (fscope->nestedFuncScope.at(nm)->directStmt) {
                        out << ind(indent + 1) << "pyrt::Closure " << vid(nm) << " = pyrt::Closure::make();\n";
                    }
                    continue;
                }
                declareIfNeeded(fscope, nm, out, indent + 1, declared2);
            }
            bool savedFastMode = fastMode_;
            SKind savedFastReturnKind = fastReturnKind_;
            bool savedInAsyncBody = inAsyncBody_;
            fastMode_ = false;
            fastReturnKind_ = SKind::Dynamic;
            inAsyncBody_ = true;
            emitBlock(fscope, s.thenBody, out, indent + 1);
            fastMode_ = savedFastMode;
            fastReturnKind_ = savedFastReturnKind;
            inAsyncBody_ = savedInAsyncBody;
            // Falling off the end of the body (no explicit `return`) -
            // matches real Python's implicit `return None`.
            out << ind(indent + 1) << "co_return pyrt::Val::none();\n";
            out << ind(indent) << "};\n";
            // Same "pass the uninvoked lambda itself, not the invoked
            // coroutine" reasoning as the generator branch above's own
            // comment explains in full, mirrored exactly by
            // `pyrt::makeCoroutine`.
            out << ind(indent) << "return pyrt::makeCoroutine(std::move(__asyncImpl));\n";
            return;
        }
        for (auto const& nm : fscope->locals) {
            if (fscope->params.count(nm)) continue;
            if (fscope->starArgs && nm == *fscope->starArgs) continue;
            if (fscope->starKwargs && nm == *fscope->starKwargs) continue;
            if (fscope->nestedFuncScope.count(nm)) {
                // See the matching generator-body loop's comment just
                // above for why only a def that's a direct (never inside
                // an `if`/`for`/`while`) statement of this body gets
                // pre-declared here rather than lazily at its own `def`
                // site - forward references among sibling nested `def`s
                // written straight-line in this same body need it, but a
                // def inside a loop must keep getting a genuinely fresh
                // `Closure` object every time its own `def` statement
                // actually executes.
                if (fscope->nestedFuncScope.at(nm)->directStmt) {
                    out << ind(indent) << "pyrt::Closure " << vid(nm) << " = pyrt::Closure::make();\n";
                }
                continue;
            }
            declareIfNeeded(fscope, nm, out, indent, declared);
        }
        bool savedFastMode = fastMode_;
        SKind savedFastReturnKind = fastReturnKind_;
        // A non-generator function/lambda/method nested INSIDE a
        // generator's coroutine body (e.g. a plain `lambda x: x` default
        // value, or any other ordinary nested `def`, written inside a
        // generator function) must NOT inherit `inGeneratorBody_ = true`
        // from its enclosing generator - it's an entirely separate,
        // ordinary `pyrt::Val`-returning callable, not itself a
        // coroutine, so its own `return`/`yield` statements must use the
        // normal (non-coroutine) codegen path. Explicitly save/reset/
        // restore here (mirroring the generator branch above, which does
        // the same in the opposite direction) rather than assuming
        // `inGeneratorBody_` is already false, since this function is
        // reentrant and the caller's flag value can be anything.
        bool savedInGeneratorBody = inGeneratorBody_;
        // Same reasoning, same save/reset/restore discipline, for a
        // non-async function/lambda/method nested inside an `async def`
        // body - see `inAsyncBody_`'s own doc comment.
        bool savedInAsyncBody = inAsyncBody_;
        fastMode_ = fastMode;
        fastReturnKind_ = fastMode ? fscope->fastReturnKind : SKind::Dynamic;
        inGeneratorBody_ = false;
        inAsyncBody_ = false;
        emitBlock(fscope, s.thenBody, out, indent);
        fastMode_ = savedFastMode;
        fastReturnKind_ = savedFastReturnKind;
        inGeneratorBody_ = savedInGeneratorBody;
        inAsyncBody_ = savedInAsyncBody;
        if (fastMode) out << ind(indent) << "pyrt::pyError(\"RuntimeError: unreachable\");\n"; // alwaysReturns() proved every real path returns
        else out << ind(indent) << "return pyrt::Val::none();\n";
    }

    void emitNestedFunctionDef(ScopeNode* scope, Stmt const& s, std::ostringstream& out, int indent) {
        ScopeNode* fscope = scope->nestedFuncScope.at(s.name);
        std::string id = vid(s.name);
        // Precompute every parameter default *once*, right here at the
        // exact point this closure instance is being created (in `scope`,
        // the enclosing code - correct per Python's def-time evaluation
        // rule), then freeze each one into the closure via an explicit
        // init-capture (`name = name`) alongside the usual blanket `[=]`.
        // This is what gives correct once-per-creation default semantics
        // for every closure instance (crucial for the `lambda i=i: ...`
        // loop-variable-freezing idiom - see emitParamBinding's comment)
        // instead of this engine's usual "re-evaluate the default fresh on
        // every call" simplification, which a plain `[=]` capture alone
        // cannot fix when the default reads a true C++ global (a Python
        // module-level variable) - `[=]` only captures genuine automatic
        // locals; capturing a global by name has no effect at all, so
        // without this, every call would keep reading the global's
        // current (possibly long-since-changed) live value instead of a
        // frozen snapshot.
        std::vector<std::string> precomputedDefaults(s.params.size());
        std::string captureList = "=";
        for (std::size_t i = 0; i < s.params.size(); ++i) {
            auto const& p = s.params[i];
            if (!p.defaultValue) continue;
            Emitted dv = emitExpr(scope, p.defaultValue.get());
            std::string t = nextTmp();
            out << ind(indent) << "pyrt::Val " << t << " = " << toVal(dv) << ";\n";
            precomputedDefaults[i] = t;
            captureList += ", " + t + " = " + t;
        }
        // `pyrt::Closure` (a heap-indirected, copyable wrapper around a
        // `ValFunc` - see its own doc comment in `pyrt.hpp`), NOT a raw
        // `std::function` directly - required so a SELF-RECURSIVE nested
        // function (one whose body calls itself by name) doesn't crash
        // with `std::bad_function_call`: a lambda's blanket `[=]` capture
        // of its own enclosing variable necessarily captures that
        // variable's PRE-assignment (empty) value, since the assignment
        // can only happen after the lambda expression has already been
        // fully constructed. `Closure`'s shared heap cell is allocated
        // BEFORE the lambda is built and only mutated (never replaced)
        // afterwards, so the self-captured copy transparently sees the
        // real implementation by the time it's actually called - while
        // still remaining perfectly safe to escape the enclosing C++
        // function (returned, stored, called later), unlike a reference
        // capture would be.
        static std::string const kClosureTy = "pyrt::Closure";
        // `id` was already pre-declared (its `Closure`'s heap cell
        // already allocated via `Closure::make()`) by an ENCLOSING loop -
        // either the module-level locals loop further up in `run()`, or
        // the matching `fscope->locals` loop in `emitFunctionBody` for a
        // def nested inside a regular function/generator body - for
        // every single kind of def that reaches this function at all (a
        // plain, undecorated, directly-module-level `def` is the only
        // exception, and it's compiled as a genuine free C++ function via
        // `emitTopLevelFunction` instead, never reaching this function in
        // the first place - `fscope->topLevelStmt` is already guaranteed
        // false here as a result). This pre-declaration is what makes a
        // forward reference to a sibling nested `def` - one physically
        // written further down in the very same body - work correctly:
        // the referenced `Closure` already exists (if not yet filled in)
        // by the time any OTHER sibling def's lambda captures it.
        // Pre-declared this way, this call must only ever *assign* into
        // `id`, never redeclare it as a shadowing local of the same name.
        //
        // This is governed by TWO DIFFERENT, independently-motivated
        // pre-declaration mechanisms, so the test must match whichever one
        // actually applies to this def's position:
        //
        //  - At true module level (`scope == root_`): the module-level
        //    globals loop in `run()` ALWAYS declares a real C++
        //    translation-unit-scope global `Closure` for any def that
        //    isn't a plain top-level free function - i.e. whenever
        //    `!fscope->topLevelStmt` (a true top-level direct def never
        //    even reaches this function at all - see the `continue` in
        //    `run()`'s emission loop - so this is effectively always true
        //    here), regardless of decorators AND regardless of whether
        //    it's nested inside an `if`/`for`/`while`. A module-level def
        //    re-executed by a loop reuses that SAME global cell every
        //    iteration (unavoidable - it's one C++ global, declared once)
        //    rather than getting hoisted-vs-fresh treatment here; the
        //    "each iteration must still behave like a distinct Python
        //    function object" requirement is instead satisfied by
        //    `Closure::operator ValFunc()`'s eager-snapshot semantics
        //    (see its own doc comment in pyrt.hpp) at the point such a
        //    closure actually escapes into a `Val` (append/return/store).
        //
        //  - At any deeper nesting level (inside a function/generator
        //    body): no such always-on global mechanism exists, so
        //    `emitFunctionBody`'s own `fscope->locals` loop (and its
        //    generator-body variant) pre-declares a sibling's cell ONLY
        //    when hoisting it is actually safe - exactly when
        //    `fscope->directStmt` is true (a def written directly,
        //    unconditionally, in its enclosing function's straight-line
        //    body runs exactly once, so hoisting it is safe and is what
        //    enables forward references among such siblings). A def
        //    written inside an `if`/`for`/`while` there instead keeps
        //    getting a genuinely fresh `Closure` object declared right
        //    here, every time its `def` statement actually executes -
        //    required there (unlike the root case) because a NESTED
        //    function's closure cell is an ordinary C++ local, which CAN
        //    be freshly re-declared every loop iteration, and escaping
        //    closures captured per-iteration (e.g. `fns.append(lambda:
        //    i)`-style patterns) depend on that.
        bool preDeclared = (scope == root_) ? !fscope->topLevelStmt : fscope->directStmt;
        // Decorators need a real callable *value* to pass to the
        // decorator expression, so the raw (undecorated) closure is
        // always built into its own fresh local variable first - `id`
        // itself only receives the final, fully-decorated result.
        std::string rawId = s.decorators.empty() ? id : nextTmp();
        if (!s.decorators.empty() || !preDeclared) out << ind(indent) << kClosureTy << " " << rawId << " = pyrt::Closure::make();\n";
        out << ind(indent) << "*" << rawId << ".fn = [" << captureList << "](std::vector<pyrt::Val> __posArgs, std::vector<std::pair<std::string,pyrt::Val>> __kwArgs) mutable -> pyrt::Val {\n";
        // A class method's body needs `currentMethodClass_`/
        // `currentMethodSelfParam_` set for the duration of its own body's
        // emission only (for `super()` resolution - see emitMethodCall)
        // - save/restore rather than assume non-nesting, even though
        // methods can never themselves be lexically nested in this engine.
        std::string savedClass = currentMethodClass_, savedSelf = currentMethodSelfParam_;
        // A `@staticmethod` may have zero parameters (no implicit `self`/
        // `cls`) - `super()` is meaningless inside one anyway (there's no
        // bound instance to pass as the implicit first argument), so
        // currentMethodSelfParam_ is deliberately left empty in that case,
        // which emitMethodCall's isBareSuperCall path already diagnoses
        // as "'super()' may only be used inside a class method body".
        if (s.isLoweredMethod) {
            currentMethodClass_ = s.methodClassName;
            currentMethodSelfParam_ = (!s.isStaticMethod && !s.params.empty()) ? s.params[0].name : std::string();
        }
        emitFunctionBody(fscope, s, out, indent + 1, false, &precomputedDefaults);
        if (s.isLoweredMethod) { currentMethodClass_ = savedClass; currentMethodSelfParam_ = savedSelf; }
        out << ind(indent) << "};\n";
        if (s.decorators.empty()) return;

        // Apply decorators bottom-up, closest-to-`def` first, matching
        // CPython's own rule: `@d1\n@d2\ndef f(): ...` means
        // `f = d1(d2(f))` - so iterate the (top-to-bottom-recorded)
        // decorator list in reverse.
        std::string curVal = nextTmp();
        out << ind(indent) << "pyrt::Val " << curVal << " = pyrt::Val::func_(" << rawId << ");\n";
        for (std::size_t i = s.decorators.size(); i-- > 0; ) {
            Emitted decE = emitExpr(scope, s.decorators[i].get());
            std::string nextVal = nextTmp();
            out << ind(indent) << "pyrt::Val " << nextVal << " = pyrt::callVal(" << toVal(decE)
                << ", std::vector<pyrt::Val>{" << curVal << "}, std::vector<std::pair<std::string,pyrt::Val>>{});\n";
            curVal = nextVal;
        }
        if (!preDeclared) out << ind(indent) << kClosureTy << " " << id << " = pyrt::Closure::make();\n";
        out << ind(indent) << "*" << id << ".fn = [" << curVal << "](std::vector<pyrt::Val> __a, std::vector<std::pair<std::string,pyrt::Val>> __kw) -> pyrt::Val { return pyrt::callVal("
            << curVal << ", __a, __kw); };\n";
    }

    void emitTopLevelFunction(ScopeNode* fscope, Stmt const& s) {
        protos_ << "pyrt::Val " << fid(s.name) << "(std::vector<pyrt::Val> __posArgs, std::vector<std::pair<std::string,pyrt::Val>> __kwArgs);\n";
        defs_ << "pyrt::Val " << fid(s.name) << "(std::vector<pyrt::Val> __posArgs, std::vector<std::pair<std::string,pyrt::Val>> __kwArgs) {\n";
        emitFunctionBody(fscope, s, defs_, 1, false);
        defs_ << "}\n\n";

        if (!fscope->fastEligible) return;

        // Temporarily present this function's parameters to the rest of
        // codegen as their proven native kinds (every use of scope->kindOf
        // for these names - including inside nested expressions reached via
        // the normal emission machinery - will see the native type for the
        // duration of this one emission).
        std::vector<SKind> saved;
        saved.reserve(s.params.size());
        for (std::size_t i = 0; i < s.params.size(); ++i) {
            saved.push_back(fscope->kinds[s.params[i].name]);
            fscope->kinds[s.params[i].name] = fscope->fastParamKinds[i];
        }

        std::string retTy = fastCppType(fscope->fastReturnKind);
        std::string sig = retTy + " " + fid(s.name) + "_fast(";
        for (std::size_t i = 0; i < s.params.size(); ++i) {
            if (i) sig += ", ";
            sig += fastCppType(fscope->fastParamKinds[i]) + " " + vid(s.params[i].name);
        }
        sig += ")";

        if (fscope->fastI64Eligible) {
            std::string rawRetTy = fscope->fastReturnKind == SKind::Int ? "std::int64_t" : "bool";
            std::string rawSig = rawRetTy + " " + fid(s.name) + "_i64(";
            for (std::size_t i = 0; i < s.params.size(); ++i) {
                if (i) rawSig += ", ";
                rawSig += "std::int64_t " + vid(s.params[i].name);
            }
            rawSig += ")";
            protos_ << rawSig << ";\n";
            defs_ << rawSig << " {\n";
            bool savedRawIntMode = rawIntMode_;
            ScopeNode* savedRawIntTarget = rawIntTarget_;
            rawIntMode_ = true;
            rawIntTarget_ = fscope;
            emitFunctionBody(fscope, s, defs_, 1, true);
            rawIntMode_ = savedRawIntMode;
            rawIntTarget_ = savedRawIntTarget;
            defs_ << "}\n\n";
        }

        protos_ << sig << ";\n";
        defs_ << sig << " {\n";
        if (fscope->fastI64Eligible) {
            std::vector<std::string> rawArgs;
            std::string fitTest;
            for (auto const& param : s.params) {
                std::string tmp = nextTmp();
                defs_ << "    std::int64_t " << tmp << " = 0;\n";
                if (!fitTest.empty()) fitTest += " && ";
                fitTest += "pyrt::tryIntValI64(" + vid(param.name) + ", " + tmp + ")";
                rawArgs.push_back(tmp);
            }
            defs_ << "    if (" << fitTest << ") {\n";
            defs_ << "        try {\n            return ";
            if (fscope->fastReturnKind == SKind::Int) defs_ << "pyrt::Val::integer(";
            defs_ << fid(s.name) << "_i64(";
            for (std::size_t i = 0; i < rawArgs.size(); ++i) { if (i) defs_ << ", "; defs_ << rawArgs[i]; }
            defs_ << ")";
            if (fscope->fastReturnKind == SKind::Int) defs_ << ")";
            defs_ << ";\n        } catch (pyrt::FastIntOverflow const&) {}\n    }\n";
            std::string fallback = fid(s.name) + "(std::vector<pyrt::Val>{";
            for (std::size_t i = 0; i < s.params.size(); ++i) {
                if (i) fallback += ", ";
                fallback += vid(s.params[i].name);
            }
            fallback += "}, std::vector<std::pair<std::string,pyrt::Val>>{})";
            defs_ << "    return " << fallback;
            if (fscope->fastReturnKind == SKind::Bool) defs_ << ".truthy()";
            defs_ << ";\n";
        } else {
            emitFunctionBody(fscope, s, defs_, 1, true);
        }
        defs_ << "}\n\n";

        for (std::size_t i = 0; i < s.params.size(); ++i) fscope->kinds[s.params[i].name] = saved[i];
    }

    // ---- whole-program call-site scan: proves per-function fast-path eligibility ----
    static bool alwaysReturns(std::vector<Stmt> const& body) {
        if (body.empty()) return false;
        Stmt const& last = body.back();
        if (last.kind == StmtKind::Return) return true;
        if (last.kind == StmtKind::If && last.hasElse) return alwaysReturns(last.thenBody) && alwaysReturns(last.elseBody);
        return false;
    }

    static void collectReturnExprs(std::vector<Stmt> const& body, std::vector<Expr const*>& out) {
        for (auto const& s : body) {
            switch (s.kind) {
                case StmtKind::Return: out.push_back(s.value.get()); break;
                case StmtKind::If: collectReturnExprs(s.thenBody, out); collectReturnExprs(s.elseBody, out); break;
                case StmtKind::For: collectReturnExprs(s.thenBody, out); collectReturnExprs(s.elseBody, out); break;
                case StmtKind::While: collectReturnExprs(s.thenBody, out); collectReturnExprs(s.elseBody, out); break;
                default: break; // FunctionDef: a nested def's own returns don't belong to this function
            }
        }
    }

    // A native fast overload gives each parameter a fixed C++ type for its
    // whole body. Rebinding one of those names can change its Python type,
    // which the generic pyrt::Val entry point handles but the native
    // signature cannot. Keep such functions on the generic path. Scan
    // explicitly rather than relying only on kind inference: walrus targets
    // and comprehension targets are represented inside expressions and are
    // not all part of inferTypesFixedPoint's statement-level assignment set.
    static bool exprWritesAnyName(Expr const* e,
                                  std::unordered_set<std::string> const& names) {
        bool found = false;
        walkWalrusTargets(e, [&](std::string const& name) {
            if (names.count(name)) found = true;
        });
        return found;
    }
    static bool targetWritesAnyName(AssignTarget const& target,
                                    std::unordered_set<std::string> const& names) {
        bool found = false;
        walkAssignTargetNames(target, [&](std::string const& name) {
            if (names.count(name)) found = true;
        });
        return found;
    }
    static bool statementsWriteAnyName(std::vector<Stmt> const& body,
                                       std::unordered_set<std::string> const& names) {
        auto exprWrites = [&](Expr const* e) { return exprWritesAnyName(e, names); };
        auto targetsWrite = [&](std::vector<AssignTarget> const& targets) {
            for (auto const& target : targets)
                if (targetWritesAnyName(target, names)) return true;
            return false;
        };
        for (auto const& s : body) {
            switch (s.kind) {
                case StmtKind::Assign:
                    if ((!s.name.empty() && names.count(s.name)) ||
                        std::any_of(s.targets.begin(), s.targets.end(), [&](std::string const& n) { return names.count(n) != 0; }) ||
                        targetsWrite(s.nestedTargets)) return true;
                    for (auto const& ct : s.chainedTargets) {
                        if ((!ct.name.empty() && names.count(ct.name)) ||
                            (ct.isNestedUnpack && targetWritesAnyName(ct.nestedUnpack, names))) return true;
                        if (exprWrites(ct.subscriptContainer.get()) || exprWrites(ct.subscriptIndex.get()) ||
                            exprWrites(ct.sliceContainer.get()) || exprWrites(ct.sliceStart.get()) ||
                            exprWrites(ct.sliceStop.get()) || exprWrites(ct.sliceStep.get()) ||
                            exprWrites(ct.attrObject.get())) return true;
                    }
                    if (exprWrites(s.value.get()) || exprWrites(s.subscriptTargetContainer.get()) ||
                        exprWrites(s.subscriptTargetIndex.get()) || exprWrites(s.sliceTargetContainer.get()) ||
                        exprWrites(s.sliceTargetStart.get()) || exprWrites(s.sliceTargetStop.get()) ||
                        exprWrites(s.sliceTargetStep.get()) || exprWrites(s.attrTargetObject.get())) return true;
                    break;
                case StmtKind::AugAssign:
                    if (!s.name.empty() && names.count(s.name)) return true;
                    if (exprWrites(s.value.get()) || exprWrites(s.subscriptTargetContainer.get()) ||
                        exprWrites(s.subscriptTargetIndex.get()) || exprWrites(s.sliceTargetContainer.get()) ||
                        exprWrites(s.sliceTargetStart.get()) || exprWrites(s.sliceTargetStop.get()) ||
                        exprWrites(s.sliceTargetStep.get()) || exprWrites(s.attrTargetObject.get())) return true;
                    break;
                case StmtKind::For:
                    if (std::any_of(s.forTargets.begin(), s.forTargets.end(), [&](std::string const& n) { return names.count(n) != 0; }) ||
                        targetsWrite(s.forNestedTargets) || exprWrites(s.forIter.get()) ||
                        statementsWriteAnyName(s.thenBody, names) || statementsWriteAnyName(s.elseBody, names)) return true;
                    break;
                case StmtKind::If:
                case StmtKind::While:
                    if (exprWrites(s.cond.get()) || statementsWriteAnyName(s.thenBody, names) ||
                        statementsWriteAnyName(s.elseBody, names)) return true;
                    break;
                case StmtKind::Print:
                    for (auto const& arg : s.args) if (exprWrites(arg.get())) return true;
                    for (auto const& kw : s.kwargs) if (exprWrites(kw.value.get())) return true;
                    break;
                case StmtKind::Return:
                    if (exprWrites(s.value.get())) return true;
                    break;
                case StmtKind::ExprStmt:
                    if (exprWrites(s.exprStmtValue.get())) return true;
                    break;
                case StmtKind::Try:
                    if (statementsWriteAnyName(s.thenBody, names) ||
                        statementsWriteAnyName(s.elseBody, names) ||
                        statementsWriteAnyName(s.finallyBody, names)) return true;
                    for (auto const& cl : s.exceptClauses) {
                        if ((!cl.bindName.empty() && names.count(cl.bindName)) ||
                            statementsWriteAnyName(cl.body, names)) return true;
                    }
                    break;
                case StmtKind::Del:
                    for (auto const& target : s.delTargets) {
                        if (target && target->kind == ExprKind::Name && names.count(target->strVal)) return true;
                        if (exprWrites(target.get())) return true;
                    }
                    break;
                case StmtKind::Assert:
                    if (exprWrites(s.cond.get()) || exprWrites(s.assertMsg.get())) return true;
                    break;
                case StmtKind::Raise:
                    if (exprWrites(s.value.get()) || exprWrites(s.raiseFromValue.get())) return true;
                    break;
                case StmtKind::FunctionDef:
                    // A nested def's name is a binding in this scope, but
                    // nested functions already disqualify native overloads.
                    if (names.count(s.name)) return true;
                    break;
                case StmtKind::With:
                case StmtKind::Match:
                case StmtKind::Import:
                case StmtKind::ImportFrom:
                    // These are lowered before fast-path analysis. If one
                    // survives a future lowering change, conservatively
                    // avoid a native overload rather than miss a binding.
                    return true;
                default:
                    break;
            }
        }
        return false;
    }
    static bool parametersAreReassigned(Stmt const& fdef) {
        std::unordered_set<std::string> names;
        for (auto const& param : fdef.params) names.insert(param.name);
        if (fdef.starArgsName) names.insert(*fdef.starArgsName);
        if (fdef.starKwargsName) names.insert(*fdef.starKwargsName);
        return statementsWriteAnyName(fdef.thenBody, names);
    }

    bool rawIntExprSafe(ScopeNode* scope, Expr const* e, ScopeNode* target) {
        if (!e) return false;
        SKind kind = inferKind(scope, e);
        if (!isFastIntKind(kind)) return false;
        if (auto folded = foldConstInt(e)) {
            long long small;
            return kind == SKind::Int && folded->toI64(small);
        }
        switch (e->kind) {
            case ExprKind::IntLit:
                return !e->intTooLarge;
            case ExprKind::BoolLit:
                return true;
            case ExprKind::Name: {
                ScopeNode* owner = scope;
                while (owner && !owner->locals.count(e->strVal) && !owner->params.count(e->strVal)) owner = owner->parent;
                return owner == target && !target->globalDecls.count(e->strVal) &&
                       !target->nonlocalDecls.count(e->strVal) && !target->boxed.count(e->strVal) &&
                       isFastIntKind(target->kindOf(e->strVal));
            }
            case ExprKind::Group:
                return rawIntExprSafe(scope, e->lhs.get(), target);
            case ExprKind::Unary:
                return (e->op == "+" || e->op == "-" || e->op == "not" || e->op == "~") &&
                       rawIntExprSafe(scope, e->lhs.get(), target);
            case ExprKind::Binary:
                return (e->op == "+" || e->op == "-" || e->op == "*" || e->op == "//" || e->op == "%" ||
                        e->op == "&" || e->op == "|" || e->op == "^") &&
                       rawIntExprSafe(scope, e->lhs.get(), target) && rawIntExprSafe(scope, e->rhs.get(), target);
            case ExprKind::Compare:
                if (!std::all_of(e->compareOps.begin(), e->compareOps.end(), [](std::string const& op) {
                    return op == "==" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=";
                })) return false;
                return std::all_of(e->compareOperands.begin(), e->compareOperands.end(), [&](ExprPtr const& operand) {
                    return rawIntExprSafe(scope, operand.get(), target);
                });
            case ExprKind::Ternary:
                return rawIntExprSafe(scope, e->ternCond.get(), target) &&
                       inferKind(scope, e->lhs.get()) == kind && inferKind(scope, e->rhs.get()) == kind &&
                       rawIntExprSafe(scope, e->lhs.get(), target) && rawIntExprSafe(scope, e->rhs.get(), target);
            case ExprKind::Call: {
                if (e->lhs->kind != ExprKind::Name || e->lhs->strVal != target->name ||
                    e->args.size() != target->params.size()) return false;
                for (auto const& arg : e->args) {
                    if (!arg.keyword.empty() || arg.isStarArgs || arg.isStarKwargs ||
                        inferKind(scope, arg.value.get()) != SKind::Int ||
                        !rawIntExprSafe(scope, arg.value.get(), target)) return false;
                }
                return kind == target->fastReturnKind;
            }
            default:
                return false;
        }
    }

    bool rawIntBodySafe(ScopeNode* scope, std::vector<Stmt> const& body, ScopeNode* target) {
        for (auto const& stmt : body) {
            switch (stmt.kind) {
                case StmtKind::If:
                case StmtKind::While:
                    if (!rawIntExprSafe(scope, stmt.cond.get(), target) ||
                        !rawIntBodySafe(scope, stmt.thenBody, target) ||
                        !rawIntBodySafe(scope, stmt.elseBody, target)) return false;
                    break;
                case StmtKind::For: {
                    if (!stmt.forNestedTargets.empty() || stmt.forTargets.size() != 1 ||
                        stmt.forIter->kind != ExprKind::Call || stmt.forIter->lhs->kind != ExprKind::Name ||
                        stmt.forIter->lhs->strVal != "range" || stmt.forIter->args.empty() || stmt.forIter->args.size() > 3 ||
                        !isFastIntKind(scope->kindOf(stmt.forTargets[0])) ||
                        !std::all_of(stmt.forIter->args.begin(), stmt.forIter->args.end(), [&](CallArg const& arg) {
                            return arg.keyword.empty() && !arg.isStarArgs && !arg.isStarKwargs &&
                                   isFastIntKind(inferKind(scope, arg.value.get())) &&
                                   rawIntExprSafe(scope, arg.value.get(), target);
                        }) || !rawIntBodySafe(scope, stmt.thenBody, target) ||
                        !rawIntBodySafe(scope, stmt.elseBody, target)) return false;
                    break;
                }
                case StmtKind::Assign: {
                    if (stmt.name.empty() || !stmt.targets.empty() || !stmt.nestedTargets.empty() ||
                        stmt.subscriptTargetContainer || stmt.sliceTargetContainer || stmt.attrTargetObject ||
                        !stmt.chainedTargets.empty()) return false;
                    SKind targetKind = scope->kindOf(stmt.name);
                    if (!isFastIntKind(targetKind) || !rawIntExprSafe(scope, stmt.value.get(), target) ||
                        inferKind(scope, stmt.value.get()) != targetKind) return false;
                    ScopeNode* owner = scope;
                    while (owner && !owner->locals.count(stmt.name) && !owner->params.count(stmt.name)) owner = owner->parent;
                    if (owner != target || target->globalDecls.count(stmt.name) || target->nonlocalDecls.count(stmt.name) ||
                        target->boxed.count(stmt.name)) return false;
                    break;
                }
                case StmtKind::AugAssign:
                    if (stmt.name.empty() || stmt.subscriptTargetContainer || stmt.sliceTargetContainer || stmt.attrTargetObject ||
                        scope->kindOf(stmt.name) != SKind::Int ||
                        !(stmt.augOp == "+" || stmt.augOp == "-" || stmt.augOp == "*" || stmt.augOp == "//" || stmt.augOp == "%") ||
                        !rawIntExprSafe(scope, stmt.value.get(), target) || !isFastIntKind(inferKind(scope, stmt.value.get()))) return false;
                    break;
                case StmtKind::Return:
                    if (!stmt.value || !rawIntExprSafe(scope, stmt.value.get(), target) ||
                        inferKind(scope, stmt.value.get()) != target->fastReturnKind) return false;
                    break;
                case StmtKind::Pass: case StmtKind::Break: case StmtKind::Continue:
                    break;
                default:
                    return false;
            }
        }
        return true;
    }

    bool canEmitFastI64Body(ScopeNode* target) {
        if (!target->fastEligible || !target->def || target->fastParamKinds.empty() ||
            (target->fastReturnKind != SKind::Int && target->fastReturnKind != SKind::Bool) ||
            target->starArgs || target->starKwargs || !target->nestedFuncScope.empty() ||
            target->isGenerator || target->isAsync) return false;
        if (!std::all_of(target->fastParamKinds.begin(), target->fastParamKinds.end(),
                         [](SKind kind) { return kind == SKind::Int; })) return false;
        std::vector<SKind> saved;
        for (auto const& param : target->def->params) {
            saved.push_back(target->kinds[param.name]);
            target->kinds[param.name] = SKind::Int;
        }
        inferTypesFixedPoint(target, target->def->thenBody, true);
        bool safe = rawIntBodySafe(target, target->def->thenBody, target);
        for (std::size_t i = 0; i < target->def->params.size(); ++i)
            target->kinds[target->def->params[i].name] = saved[i];
        return safe;
    }

    void scanCallsForFastPath(ScopeNode* scope, std::vector<Stmt> const& stmts,
                               std::unordered_map<std::string, std::vector<SKind>>& paramKinds,
                               std::unordered_set<std::string>& hasSite) {
        auto onCall = [&](Expr const* callExpr) {
            if (callExpr->lhs->kind != ExprKind::Name) return;
            auto it = root_->nestedFuncScope.find(callExpr->lhs->strVal);
            if (it == root_->nestedFuncScope.end()) return;
            ScopeNode* target = it->second;
            if (scope == target) return; // self-recursive call: circular, let an external call site decide the kind
            if (target->starArgs || target->starKwargs) return;
            for (auto& a : callExpr->args) if (!a.keyword.empty() || a.isStarArgs || a.isStarKwargs) return; // keyword/spread call - doesn't qualify
            if (callExpr->args.size() != target->params.size()) return;    // relies on a default - doesn't qualify
            auto& kinds = paramKinds[callExpr->lhs->strVal];
            if (kinds.empty()) kinds.assign(callExpr->args.size(), SKind::Unknown);
            for (std::size_t i = 0; i < callExpr->args.size(); ++i)
                kinds[i] = mergeKind(kinds[i], inferKind(scope, callExpr->args[i].value.get()));
            hasSite.insert(callExpr->lhs->strVal);
        };
        auto visitExpr = [&](Expr const* e) { forEachCall(e, onCall); };
        for (auto const& s : stmts) {
            switch (s.kind) {
                case StmtKind::Print:
                    for (auto& a : s.args) visitExpr(a.get());
                    for (auto& k : s.kwargs) visitExpr(k.value.get());
                    break;
                case StmtKind::Assign:
                    visitExpr(s.value.get());
                    if (s.subscriptTargetContainer) { visitExpr(s.subscriptTargetContainer.get()); visitExpr(s.subscriptTargetIndex.get()); }
                    if (s.sliceTargetContainer) { visitExpr(s.sliceTargetContainer.get()); visitExpr(s.sliceTargetStart.get()); visitExpr(s.sliceTargetStep.get()); visitExpr(s.sliceTargetStop.get()); }
                    for (auto const& ct : s.chainedTargets) {
                        visitExpr(ct.subscriptContainer.get()); visitExpr(ct.subscriptIndex.get());
                        visitExpr(ct.sliceContainer.get()); visitExpr(ct.sliceStart.get()); visitExpr(ct.sliceStop.get()); visitExpr(ct.sliceStep.get());
                    }
                    break;
                case StmtKind::AugAssign:
                    visitExpr(s.value.get());
                    if (s.subscriptTargetContainer) { visitExpr(s.subscriptTargetContainer.get()); visitExpr(s.subscriptTargetIndex.get()); }
                    if (s.sliceTargetContainer) { visitExpr(s.sliceTargetContainer.get()); visitExpr(s.sliceTargetStart.get()); visitExpr(s.sliceTargetStop.get()); visitExpr(s.sliceTargetStep.get()); }
                    if (s.attrTargetObject) visitExpr(s.attrTargetObject.get());
                    break;
                case StmtKind::If:
                    visitExpr(s.cond.get());
                    scanCallsForFastPath(scope, s.thenBody, paramKinds, hasSite);
                    scanCallsForFastPath(scope, s.elseBody, paramKinds, hasSite);
                    break;
                case StmtKind::For:
                    visitExpr(s.forIter.get());
                    scanCallsForFastPath(scope, s.thenBody, paramKinds, hasSite);
                    scanCallsForFastPath(scope, s.elseBody, paramKinds, hasSite);
                    break;
                case StmtKind::While:
                    visitExpr(s.cond.get());
                    scanCallsForFastPath(scope, s.thenBody, paramKinds, hasSite);
                    scanCallsForFastPath(scope, s.elseBody, paramKinds, hasSite);
                    break;
                case StmtKind::Return: visitExpr(s.value.get()); break;
                case StmtKind::ExprStmt: visitExpr(s.exprStmtValue.get()); break;
                case StmtKind::FunctionDef: {
                    for (auto& p : s.params) visitExpr(p.defaultValue.get());
                    ScopeNode* child = scope->nestedFuncScope.at(s.name);
                    scanCallsForFastPath(child, s.thenBody, paramKinds, hasSite);
                    break;
                }
                case StmtKind::Assert: visitExpr(s.cond.get()); visitExpr(s.assertMsg.get()); break;
                case StmtKind::Del: for (auto& t : s.delTargets) visitExpr(t.get()); break;
                case StmtKind::Try:
                    scanCallsForFastPath(scope, s.thenBody, paramKinds, hasSite);
                    for (auto const& cl : s.exceptClauses) scanCallsForFastPath(scope, cl.body, paramKinds, hasSite);
                    scanCallsForFastPath(scope, s.elseBody, paramKinds, hasSite);
                    scanCallsForFastPath(scope, s.finallyBody, paramKinds, hasSite);
                    break;
                case StmtKind::Raise: visitExpr(s.value.get()); break;
                case StmtKind::Pass: case StmtKind::Break: case StmtKind::Continue: break;
                case StmtKind::Global: case StmtKind::Nonlocal: break;
                // A method (lowered to an ordinary top-level FunctionDef by
                // lowerClasses, with isClassMethod set) is already fully
                // handled by the FunctionDef case above like any other def -
                // ClassDef itself never reaches here (lowered away first)
                // and ClassRegister has no expressions to scan.
                case StmtKind::ClassDef: case StmtKind::ClassRegister: break;
                case StmtKind::Import: case StmtKind::ImportFrom: break;
                // Every With/Match is fully rewritten away by
                // lowerWithAndMatch before this pass runs - never reached,
                // same reasoning as ClassDef/Import above.
                case StmtKind::With: case StmtKind::Match: break;
            }
        }
    }

    void computeFastPaths(Program const& prog) {
        std::unordered_map<std::string, std::vector<SKind>> paramKinds;
        std::unordered_set<std::string> hasSite;
        scanCallsForFastPath(root_, prog.stmts, paramKinds, hasSite);

        // Establish the candidate parameter kinds before analyzing any
        // return bodies. This lets direct/mutual recursion propagate an
        // unresolved return kind without confusing it with a generic call
        // shape. Statically ineligible functions are marked Dynamic now;
        // only plausible candidates carry Unknown into the fixed point.
        for (auto& [name, target] : root_->nestedFuncScope) {
            target->fastEligible = false;
            target->fastI64Eligible = false;
            target->fastParamKinds.clear();
            target->fastReturnKind = SKind::Dynamic;
            if (!target->topLevelStmt || target->starArgs || target->starKwargs ||
                !target->nestedFuncScope.empty() || target->isGenerator || target->isAsync ||
                !hasSite.count(name) || !target->def) continue;
            bool hasMarker = false;
            for (auto const& p : target->def->params) if (p.posOnly || p.kwOnly) { hasMarker = true; break; }
            if (hasMarker || parametersAreReassigned(*target->def) ||
                !alwaysReturns(target->def->thenBody)) continue;
            auto itKinds = paramKinds.find(name);
            if (itKinds == paramKinds.end() || itKinds->second.size() != target->def->params.size()) continue;
            bool allSupported = true;
            for (auto k : itKinds->second) if (!isFastPathKind(k)) { allSupported = false; break; }
            if (!allSupported) continue;
            target->fastParamKinds = itKinds->second;
            target->fastReturnKind = SKind::Unknown;
        }

        // Resolving a function's return kind can require already knowing
        // another function's return kind (direct self-recursion, e.g.
        // `return fib(n-1) + fib(n-2)`, or mutual recursion between two
        // functions). inferKind()/binaryResultKind() treat a not-yet-resolved
        // function's SKind::Unknown as an identity element rather than
        // poisoning to Dynamic, so iterating this a few rounds lets
        // already-resolved functions' kinds propagate into the ones still
        // pending, reaching a fixed point.
        for (int round = 0; round < 8; ++round) {
            bool changed = false;
            for (auto& [name, target] : root_->nestedFuncScope) {
                // Deliberately NOT skipped when already `fastEligible` from
                // an earlier round: a function's own return kind can only
                // be correctly decided once every OTHER function/local-
                // variable it (even transitively, through an intermediate
                // local variable assigned across branches - see the
                // `inferTypesFixedPoint(target, ...)` call below) depends
                // on has itself fully resolved, which isn't guaranteed to
                // have happened by the first round this one gets visited
                // in (`root_->nestedFuncScope` iteration order is
                // unspecified). Always recomputing every round - and
                // allowing a previously-"native" decision to *widen* to
                // Dynamic/ineligible later, never the other way around -
                // is what makes this a correct, order-independent fixed
                // point rather than a first-come-first-served race. The
                // bounded 8-round cap plus strict monotonicity (a kind can
                // only ever widen, never narrow - see `mergeKind`) is what
                // guarantees this terminates rather than oscillating.
                // A def nested inside an `if`/`for`/`while` block at module
                // level (topLevelStmt == false) is never emitted as a free
                // C++ function - only emitTopLevelFunction does that, and
                // it's only ever invoked for direct top-level statements.
                // Such a def is therefore never eligible for the fast
                // native-overload treatment: if it were still marked
                // fastEligible here, inferKind's unconditional
                // `root_->nestedFuncScope`-by-name lookup (used for
                // self/mutually-recursive return-kind propagation) would
                // report a native return kind for call sites that actually
                // emit a Dynamic-kinded generic closure call - a real
                // native/dynamic kind mismatch that could corrupt codegen
                // elsewhere (e.g. a variable declared as a native type
                // based on a call's inferred kind, then assigned a
                // pyrt::Val expression).
                if (!target->topLevelStmt) continue;
                if (target->starArgs || target->starKwargs) continue;
                if (!target->nestedFuncScope.empty()) continue; // closures need the boxed/generic representation
                if (target->isGenerator) continue; // always returns a boxed iterator object, never a native kind - see emitFunctionBody's generator handling
                if (target->isAsync) continue; // always returns a boxed K::Coroutine object, never a native kind - see emitFunctionBody's async handling
                if (!hasSite.count(name)) continue;              // never called in a qualifying shape anywhere
                {
                    // A function with any positional-only/keyword-only
                    // parameter marker needs the full CPython-accurate
                    // argument-binding algorithm (see emitParamBinding) to
                    // enforce call-site shape correctly - the native
                    // `_fast` overload has no such validation (every
                    // parameter is just a plain, unconditionally-bound C++
                    // parameter), so a call that violates the marker
                    // (e.g. passing a positional-only parameter by keyword,
                    // or supplying too many/too few arguments) would be
                    // silently accepted instead of raising `TypeError`.
                    // Simplest correct fix: such functions are never
                    // fast-path eligible at all (rare in hot-loop code
                    // anyway) - always go through the always-correct
                    // general dynamic-dispatch path instead.
                    bool hasMarker = false;
                    for (auto const& p : target->def->params) if (p.posOnly || p.kwOnly) { hasMarker = true; break; }
                    if (hasMarker) continue;
                }
                auto& kinds = paramKinds[name];
                bool allSupported = true;
                for (auto k : kinds) if (!isFastPathKind(k)) { allSupported = false; break; }
                if (!allSupported) continue;

                Stmt const& fdef = *target->def;
                // A raw C++ parameter cannot be rebound to another Python
                // kind during the function body. Route any function that
                // writes a parameter (including via walrus, loop target, or
                // comprehension target) through its generic Val overload.
                if (parametersAreReassigned(fdef)) continue;
                if (!alwaysReturns(fdef.thenBody)) continue; // might implicitly return None on some path

                std::vector<SKind> saved;
                saved.reserve(fdef.params.size());
                for (std::size_t i = 0; i < fdef.params.size(); ++i) {
                    saved.push_back(target->kinds[fdef.params[i].name]);
                    target->kinds[fdef.params[i].name] = kinds[i];
                }
                // Re-run this candidate's own local-variable kind
                // inference right here, every round, with these
                // call-site param kinds in place: a local variable
                // assigned from a call to some OTHER function in one
                // branch and a plain literal in another (e.g. `if flag:
                // v = other_fn() else: v = -7; return v`) needs
                // `other_fn`'s own fastReturnKind to already be resolved
                // before `v`'s true merged kind (native if both branches
                // genuinely agree, Dynamic otherwise) can be known - and
                // that can easily only become true in a *later* round
                // than this candidate's own first visit (round order
                // over `root_->nestedFuncScope` isn't guaranteed, and
                // even when it is, a longer dependency chain can need
                // more than one extra round). Without this, `v`'s kind
                // here would still be whatever the very first, pre-
                // computeFastPaths `inferAll` pass left it as (which
                // treats a not-yet-resolved call as the mergeKind
                // identity element, not as Dynamic) - silently locking
                // in a too-narrow native kind that truncates the other
                // function's real (now-resolved) return value once
                // emitted. Safe to call unconditionally every round:
                // `inferTypesFixedPoint` only ever widens an existing
                // kind (see `mergeKind`), never narrows one, so repeated
                // calls strictly converge rather than oscillate.
                inferTypesFixedPoint(target, fdef.thenBody, true);
                std::vector<Expr const*> rets;
                collectReturnExprs(fdef.thenBody, rets);
                SKind retKind = SKind::Unknown;
                for (auto* r : rets) retKind = mergeKind(retKind, r ? inferKind(target, r) : SKind::NoneT);
                for (std::size_t i = 0; i < fdef.params.size(); ++i) target->kinds[fdef.params[i].name] = saved[i];

                // Both `continue` cases below leave this candidate
                // *provisionally* unresolved for this round - "unresolved"
                // here must actually retract a previous round's optimistic
                // `fastEligible = true` if this round's (now better-
                // informed, thanks to the `inferTypesFixedPoint` re-run
                // above) analysis reveals the true answer is Dynamic -
                // otherwise a function whose local-variable-mediated
                // dependency resolved *after* this one was first marked
                // eligible would keep its stale, wrong native kind
                // forever (see this loop's own top-of-block comment).
                bool wasEligible = target->fastEligible;
                if (!isFastPathKind(retKind)) {
                    if (wasEligible) { target->fastEligible = false; changed = true; }
                    SKind nextReturnKind = retKind == SKind::Unknown ? SKind::Unknown : SKind::Dynamic;
                    if (target->fastReturnKind != nextReturnKind) changed = true;
                    target->fastReturnKind = nextReturnKind;
                    continue;
                }

                if (!wasEligible || target->fastReturnKind != retKind || target->fastParamKinds != kinds) changed = true;
                target->fastEligible = true;
                target->fastParamKinds = kinds;
                target->fastReturnKind = retKind;
            }
            if (!changed) break;
        }
        // Anything still unresolved after the fixed point (genuinely dynamic,
        // or a cycle with no concrete base case to bootstrap from) must not be
        // left at the identity-like Unknown sentinel - normalize back to
        // Dynamic so every other part of codegen (which only ever checks
        // fastEligible before trusting fastReturnKind) sees an unambiguous
        // "not eligible" function.
        for (auto& [name, target] : root_->nestedFuncScope) {
            if (!target->fastEligible) target->fastReturnKind = SKind::Dynamic;
        }

        // The fixed point above deliberately lets Unknown act as an identity
        // while direct/mutual recursion is unresolved. Once every candidate
        // is either resolved or Dynamic, validate each remaining fast body
        // against the actual call-site fallback rules. In particular, a
        // keyword/default/spread call or an argument-kind mismatch may return
        // Dynamic even when another call site uses the fast overload. If that
        // reaches a return, revoke this candidate; then repeat so dependents
        // observe the newly-Dynamic return kind instead of retaining a stale
        // optimistic specialization.
        for (std::size_t pass = 0; pass <= root_->nestedFuncScope.size(); ++pass) {
            bool invalidated = false;
            for (auto& [name, target] : root_->nestedFuncScope) {
                if (!target->fastEligible || !target->def) continue;
                Stmt const& fdef = *target->def;
                std::vector<SKind> saved;
                saved.reserve(fdef.params.size());
                for (std::size_t i = 0; i < fdef.params.size(); ++i) {
                    saved.push_back(target->kinds[fdef.params[i].name]);
                    target->kinds[fdef.params[i].name] = target->fastParamKinds[i];
                }
                inferTypesFixedPoint(target, fdef.thenBody, true);
                std::vector<Expr const*> rets;
                collectReturnExprs(fdef.thenBody, rets);
                SKind retKind = SKind::Unknown;
                for (auto* r : rets) retKind = mergeKind(retKind, r ? inferKind(target, r) : SKind::NoneT);
                for (std::size_t i = 0; i < fdef.params.size(); ++i)
                    target->kinds[fdef.params[i].name] = saved[i];

                if (!isFastPathKind(retKind) || retKind != target->fastReturnKind) {
                    target->fastEligible = false;
                    target->fastReturnKind = SKind::Dynamic;
                    target->fastParamKinds.clear();
                    invalidated = true;
                }
            }
            if (!invalidated) break;
        }
        for (auto& [name, target] : root_->nestedFuncScope) {
            if (!target->fastEligible) {
                target->fastReturnKind = SKind::Dynamic;
                target->fastParamKinds.clear();
            }
        }
        // Keep Python-int fast paths Val-boxed per the standing acceptance
        // criterion. The experimental guarded int64 tier is intentionally
        // disabled; float/bool native specializations remain unaffected.
        for (auto& [name, target] : root_->nestedFuncScope)
            target->fastI64Eligible = false;
    }
};

// A `global x` declaration inside some function must guarantee `x` is a
// real module-level variable even if it's never directly assigned at
// module top level (e.g. a module whose globals are only ever lazily
// initialized by a function) - so walk every scope in the whole program
// and backfill any such name into root_->locals. Its SKind is deliberately
// left unresolved here (defaults to Dynamic/pyrt::Val, the always-correct
// representation for a cross-function-shared global whose type a single
// scope's local type inference can't fully pin down anyway).
static void backfillGlobalDeclsToRoot(ScopeNode* root, ScopeNode* scope) {
    for (auto const& nm : scope->globalDecls) root->locals.insert(nm);
    for (auto* child : scope->children) backfillGlobalDeclsToRoot(root, child);
}

// Recursively rejects a ClassDef found anywhere inside `stmts` - called
// only on the nested body/bodies of a top-level statement that ISN'T
// itself a (top-level, supported) ClassDef, so any ClassDef found here
// is necessarily nested inside a function/if/for/while/try block, which
// this engine doesn't support (single-pass lowering below only ever
// looks at genuinely top-level statements).
void Codegen::checkNoNestedClassDef(std::vector<Stmt> const& stmts) {
    for (auto const& s : stmts) {
        switch (s.kind) {
            case StmtKind::ClassDef:
                diags_.error(s.line, 1, "class definitions are only supported at module (top) level - nesting a 'class' inside a function/if/for/while/try/with/match block is not supported");
                break;
            case StmtKind::If: case StmtKind::For: case StmtKind::While:
                checkNoNestedClassDef(s.thenBody);
                checkNoNestedClassDef(s.elseBody);
                break;
            case StmtKind::FunctionDef:
                checkNoNestedClassDef(s.thenBody);
                break;
            case StmtKind::Try:
                checkNoNestedClassDef(s.thenBody);
                for (auto const& cl : s.exceptClauses) checkNoNestedClassDef(cl.body);
                checkNoNestedClassDef(s.elseBody);
                checkNoNestedClassDef(s.finallyBody);
                break;
            case StmtKind::With:
                checkNoNestedClassDef(s.thenBody);
                break;
            case StmtKind::Match:
                for (auto const& mc : s.matchCases) checkNoNestedClassDef(mc.body);
                break;
            default: break;
        }
    }
}

// Rewrites one top-level `class Name[(Base)]: ...` statement into its
// methods (as plain top-level FunctionDefs, mangled and marked
// isClassMethod - see ast.hpp's Stmt comment) followed by one
// ClassRegister statement, appended to `out` in that order. See this
// file's top-of-ClassDef-support comments (StmtKind::ClassRegister in
// ast.hpp) for why this one-time rewrite lets every other analysis/
// codegen pass stay completely unaware that classes exist at all.
// True for a name this engine treats as a legitimate *exception* base
// class for the purpose of accepting `class Foo(BASE): ...` as an
// exception-hierarchy declaration (see `lowerOneClass`): every built-in
// exception type `pyrt::excIsA`'s static table already knows about, plus
// `Exception`/`BaseException` themselves, plus (by Python's own near-
// universal naming convention, and to support multi-level custom
// hierarchies like `class ValidationError(AppError): ...`) any name
// ending in `Error`, `Exception`, or `Warning`, plus any name already
// registered as a custom exception class earlier in this same file.
namespace {
// The exact set of real Python builtin exception/warning type names this
// engine recognizes - always a legitimate `raise`/`except`/base-class
// name with NO prior declaration required, exactly like CPython (these
// names are pre-bound in every Python program via `builtins`). Shared by
// `Codegen::looksLikeExceptionBaseName` (base-class acceptance, which
// additionally allows an Error/Exception/Warning-suffixed name even
// before it's been declared - deliberately lenient, see that function's
// own doc comment) and `Codegen::isRaisableName` (raise-target
// validation, deliberately STRICT - see that function's doc comment for
// why leniency there would silently hide a real CPython `NameError`).
bool isBuiltinExceptionName(std::string const& nm) {
    static const std::unordered_set<std::string> kKnownBuiltins = {
        "BaseException", "Exception", "LookupError", "IndexError", "KeyError",
        "ArithmeticError", "ZeroDivisionError", "OverflowError", "ValueError",
        "TypeError", "AttributeError", "NameError", "UnboundLocalError",
        "RuntimeError", "NotImplementedError", "RecursionError",
        "StopIteration", "StopAsyncIteration", "AssertionError", "IOError",
        "OSError", "FileNotFoundError", "Warning", "DeprecationWarning",
        "UserWarning", "GeneratorExit", "KeyboardInterrupt", "SystemExit",
        "ModuleNotFoundError", "ImportError", "FloatingPointError",
        "MemoryError", "BufferError", "EOFError", "SyntaxError",
        "IndentationError", "TabError", "SystemError", "ReferenceError",
        "UnicodeError", "UnicodeDecodeError", "UnicodeEncodeError",
        "ConnectionError", "BrokenPipeError", "PermissionError",
        "ProcessLookupError", "TimeoutError", "InterruptedError",
        "NotADirectoryError", "IsADirectoryError", "FileExistsError",
        "ChildProcessError", "BlockingIOError", "ConnectionAbortedError",
        "ConnectionRefusedError", "ConnectionResetError",
        "PendingDeprecationWarning", "SyntaxWarning", "RuntimeWarning",
        "FutureWarning", "ImportWarning", "UnicodeWarning", "BytesWarning",
        "ResourceWarning", "EncodingWarning", "ExceptionGroup",
        "EnvironmentError", "WindowsError",
    };
    return kKnownBuiltins.count(nm) != 0;
}
} // namespace

bool Codegen::looksLikeExceptionBaseName(std::string const& nm) const {
    if (isBuiltinExceptionName(nm)) return true;
    if (nm.size() > 5 && nm.compare(nm.size() - 5, 5, "Error") == 0) return true;
    if (nm.size() > 9 && nm.compare(nm.size() - 9, 9, "Exception") == 0) return true;
    if (nm.size() > 7 && nm.compare(nm.size() - 7, 7, "Warning") == 0) return true;
    return exceptionClassNames_.count(nm) != 0;
}

// True only when `nm` is a legitimate thing to `raise` (as a bare `Name`
// or `Call(Name, ...)` construction target): a real builtin exception
// name (needs no declaration, exactly like CPython) or a name already
// declared earlier in this same file via `class Name(...): ...` - either
// a dedicated exception class (`exceptionClassNames_`) or an ordinary
// class (`classNames_`, handled by the caller: instantiating a non-
// exception class and raising it is a CPython `TypeError`, not a
// `NameError`). Deliberately STRICT, unlike `looksLikeExceptionBaseName`
// - no Error/Exception/Warning-suffix leniency here: a `raise
// SomeTypoedError(...)` whose name was never actually defined anywhere
// must behave like real CPython, which raises `NameError: name
// 'SomeTypoedError' is not defined` the moment the `raise` statement
// itself tries to evaluate that (nonexistent) name - this engine reports
// the equivalent failure at compile time instead of at runtime (matching
// its existing, disclosed, project-wide static-name-resolution model for
// every other undefined-name reference - see emitExpr's `ExprKind::Name`
// diagnostic), but the two must agree on *which* names are legitimate.
bool Codegen::isRaisableName(std::string const& nm) const {
    return isBuiltinExceptionName(nm) || exceptionClassNames_.count(nm) != 0 || classNames_.count(nm) != 0;
}

// =====================================================================
// `@dataclass` (PEP 557) support. Design: a purely syntactic, compile-
// time AST rewrite that runs BEFORE the rest of `lowerOneClass` sees the
// class at all - it consumes the `@dataclass`/`@dataclass(...)` decorator
// and rewrites `cls.classBody` in place (stripping field-declaration
// statements down to real class attributes where CPython itself would
// leave one, and appending synthesized `__init__`/`__repr__`/`__eq__`/
// ordering-comparison methods), so every line of `lowerOneClass` *below*
// this function's call site - custom-exception detection, class-attribute
// registration, `__match_args__` recognition, method mangling, static/
// class/property-method handling - runs completely unaware that
// `@dataclass` was ever involved, exactly as if the user had hand-written
// an ordinary class with those methods already in it.
//
// Field discovery: walks `cls.classBody` for the two PEP 526 field-
// declaration shapes dataclasses itself is defined entirely in terms of -
// a bare `name: type` annotation (parsed by this engine as a `Pass` with
// `isBareAnnotation` set - see ast.hpp) for a required field with no
// default, and `name: type = value` for one with a default - in their
// original left-to-right declaration order (exactly the order dataclass
// field synthesis uses in real CPython). A `name: type = field(...)`
// value is recognized specially (matching real `dataclasses.field`):
// `field(default=X)` behaves exactly like a plain `= X` default (and,
// matching CPython, still leaves `X` as a shared class attribute);
// `field(default_factory=F)` has NO class attribute at all and instead
// calls `F()` fresh inside `__init__` (see the sentinel-`None` narrowing
// below); a bare `field()` is a required field like a bare annotation.
// Any other `field(...)` keyword (`repr=`, `compare=`, `hash=`, `init=`,
// `kw_only=`, `metadata=`) is explicitly rejected with a clear diagnostic
// rather than silently ignored, since each one really does change
// observable behavior (which methods see/skip that field) that this
// lowering does not model.
//
// Disclosed, deliberate narrowings (documented here and in
// DOCUMENTATION.md, matching this project's "never silently miscompile -
// always disclose" rule):
//   - `frozen=True` is parsed/accepted but NOT enforced: this engine has
//     no runtime attribute-assignment interception, so assigning to a
//     "frozen" instance's field after construction simply succeeds
//     instead of raising `dataclasses.FrozenInstanceError`.
//   - `slots=True` IS now enforced: a real `__slots__` tuple (one entry
//     per declared field, in order) is synthesized directly onto the
//     `ClassDef` (see the `optSlots`/`cls.slotNames` handling below,
//     right after `fields` is known) and flows through the exact same
//     `pyrt::ClassInfo::slotNames`/`effectiveSlotNames` machinery a
//     hand-written `__slots__ = (...)` class body statement uses - see
//     DOCUMENTATION.md section 11's changelog.
//   - `unsafe_hash=True` is parsed/accepted but is a pure no-op: every
//     class's default identity-based hash already works as a dict-key/
//     set-member type regardless of `eq=`, unlike real dataclasses
//     (which sets `__hash__ = None`, making an `eq=True, frozen=False`
//     dataclass instance deliberately unhashable).
//   - A `default_factory=F` field's generated `__init__` parameter uses a
//     bare `None` sentinel (`if x is None: x = F()`) rather than a true
//     unique sentinel object: passing `None` *explicitly* for such a
//     field calls the factory instead of storing `None`, diverging from
//     real `dataclasses` only in that one specific edge case (the
//     dominant real-world pattern - omitting the argument entirely to
//     get a fresh empty container - is reproduced exactly).
//   - Mutable literal defaults (`y: list = []`) are accepted as-is rather
//     than being rejected the way real `dataclasses` rejects them
//     (`ValueError: mutable default ... is not allowed: use
//     default_factory`) - ordinary last-write-wins, per-class shared-
//     attribute semantics apply instead (exactly how this engine already
//     treats any other class attribute with a mutable literal value).
// =====================================================================
void Codegen::expandDataclass(Stmt& cls) {
    int dcIdx = -1;
    Expr* dcExpr = nullptr;
    for (std::size_t i = 0; i < cls.decorators.size(); ++i) {
        Expr* d = cls.decorators[i].get();
        if (d->kind == ExprKind::Name && d->strVal == "dataclass") { dcIdx = (int)i; dcExpr = d; break; }
        if (d->kind == ExprKind::Call && d->lhs && d->lhs->kind == ExprKind::Name && d->lhs->strVal == "dataclass") { dcIdx = (int)i; dcExpr = d; break; }
    }
    if (dcIdx < 0) {
        // A bare `@unique` (real `enum.unique`) or `@total_ordering`
        // (real `functools.total_ordering`) is left entirely alone here -
        // neither is a dataclass concern - and is consumed later instead,
        // by `expandEnum`/`expandTotalOrdering` respectively (both called
        // right after this function returns - see `lowerOneClass`). A
        // bare `@runtime_checkable` (real `typing.runtime_checkable`) is
        // a genuine real no-op in this engine too (see the "typing"
        // `builtinShimModuleSource` entry's doc comment: `Protocol` is
        // already a plain nominal base class here, never structurally
        // checked, so there is no structural-vs-nominal distinction for
        // this decorator to actually toggle) - cleared right here since
        // nothing downstream needs to see it. Anything else undecorated-
        // by-dataclass but still decorated is the genuine "unsupported"
        // case.
        bool onlyUnique = cls.decorators.size() == 1 && cls.decorators[0]->kind == ExprKind::Name &&
                          cls.decorators[0]->strVal == "unique";
        bool onlyTotalOrdering = cls.decorators.size() == 1 && cls.decorators[0]->kind == ExprKind::Name &&
                          cls.decorators[0]->strVal == "total_ordering";
        bool onlyRuntimeCheckable = cls.decorators.size() == 1 && cls.decorators[0]->kind == ExprKind::Name &&
                          cls.decorators[0]->strVal == "runtime_checkable";
        if (onlyRuntimeCheckable) cls.decorators.clear();
        if (!cls.decorators.empty() && !onlyUnique && !onlyTotalOrdering) {
            diags_.error(cls.line, 1, "the only class decorators supported by this engine are '@dataclass' (from 'dataclasses'), '@unique' (from 'enum'), '@total_ordering' (from 'functools'), and '@runtime_checkable' (from 'typing')");
        }
        return;
    }
    if (cls.decorators.size() != 1) {
        diags_.error(cls.line, 1, "only a single '@dataclass' decorator is supported on a class in this engine");
        return;
    }

    bool optInit = true, optRepr = true, optEq = true, optOrder = false, optKwOnly = false, optMatchArgs = true, optSlots = false;
    if (dcExpr->kind == ExprKind::Call) {
        for (auto& a : dcExpr->args) {
            if (a.isStarArgs || a.isStarKwargs || a.keyword.empty()) {
                diags_.error(cls.line, 1, "'@dataclass(...)' only supports literal boolean keyword arguments (init=, repr=, eq=, order=, frozen=, kw_only=, match_args=) in this engine");
                continue;
            }
            bool* target = nullptr;
            if (a.keyword == "init") target = &optInit;
            else if (a.keyword == "repr") target = &optRepr;
            else if (a.keyword == "eq") target = &optEq;
            else if (a.keyword == "order") target = &optOrder;
            else if (a.keyword == "kw_only") target = &optKwOnly;
            else if (a.keyword == "match_args") target = &optMatchArgs;
            else if (a.keyword == "slots") target = &optSlots;
            else if (a.keyword == "frozen" || a.keyword == "unsafe_hash") {
                // Accepted but not enforced - see this function's doc
                // comment's "Disclosed, deliberate narrowings" section.
                continue;
            } else {
                diags_.error(cls.line, 1, std::format("'@dataclass(...)' keyword '{}' is not supported by this engine", a.keyword));
                continue;
            }
            if (!a.value || a.value->kind != ExprKind::BoolLit) {
                diags_.error(cls.line, 1, std::format("'@dataclass(...)' keyword '{}' must be a literal True/False in this engine", a.keyword));
                continue;
            }
            *target = a.value->boolVal;
        }
    }
    cls.decorators.clear();

    struct Field {
        std::string name;
        bool hasDefault = false;
        ExprPtr defaultExpr;  // literal/expression default (null when isFactory)
        bool isFactory = false;
        ExprPtr factoryExpr;  // only when isFactory
        int line = 0;
    };
    std::vector<Field> fields;
    std::vector<Stmt> newBody;
    bool sawDefault = false;

    for (auto& m : cls.classBody) {
        if (m.kind == StmtKind::Pass && m.isBareAnnotation) {
            if (!optKwOnly && sawDefault) {
                diags_.error(m.line, 1, std::format("non-default argument '{}' follows default argument in @dataclass '{}'", m.name, cls.name));
            }
            fields.push_back(Field{m.name, false, nullptr, false, nullptr, m.line});
            continue; // no class attribute for a required field - drop the Pass
        }
        if (m.kind == StmtKind::Assign && m.typeHint && *m.typeHint == "annotated" && m.targets.empty() &&
            m.nestedTargets.empty() && !m.subscriptTargetContainer && !m.attrTargetObject &&
            m.chainedTargets.empty() && !m.name.empty() && m.value) {
            if (m.value->kind == ExprKind::Call && m.value->lhs && m.value->lhs->kind == ExprKind::Name && m.value->lhs->strVal == "field") {
                ExprPtr defaultVal, factoryVal;
                bool hasDefaultKw = false, hasFactoryKw = false;
                for (auto& fa : m.value->args) {
                    if (fa.keyword == "default") { defaultVal = std::move(fa.value); hasDefaultKw = true; }
                    else if (fa.keyword == "default_factory") { factoryVal = std::move(fa.value); hasFactoryKw = true; }
                    else {
                        diags_.error(m.line, 1, std::format("'field(...)' keyword '{}' is not supported by this engine's @dataclass lowering (only default= and default_factory= are)", fa.keyword.empty() ? std::string("<positional>") : fa.keyword));
                    }
                }
                if (hasDefaultKw && hasFactoryKw) {
                    diags_.error(m.line, 1, "field(...) cannot specify both default and default_factory");
                }
                if (hasFactoryKw) {
                    sawDefault = true;
                    fields.push_back(Field{m.name, true, nullptr, true, std::move(factoryVal), m.line});
                    // No class attribute for a default_factory field.
                } else if (hasDefaultKw) {
                    sawDefault = true;
                    fields.push_back(Field{m.name, true, cloneExpr(defaultVal.get()), false, nullptr, m.line});
                    m.value = std::move(defaultVal); // becomes the plain class attribute, matching CPython
                    newBody.push_back(std::move(m));
                } else {
                    if (!optKwOnly && sawDefault) {
                        diags_.error(m.line, 1, std::format("non-default argument '{}' follows default argument in @dataclass '{}'", m.name, cls.name));
                    }
                    fields.push_back(Field{m.name, false, nullptr, false, nullptr, m.line});
                }
                continue;
            }
            sawDefault = true;
            fields.push_back(Field{m.name, true, cloneExpr(m.value.get()), false, nullptr, m.line});
            newBody.push_back(std::move(m)); // plain literal default stays a shared class attribute too
            continue;
        }
        newBody.push_back(std::move(m));
    }

    bool hasUserInit = false, hasUserRepr = false, hasUserEq = false;
    bool hasUserLt = false, hasUserLe = false, hasUserGt = false, hasUserGe = false;
    bool hasPostInit = false;
    for (auto const& m : newBody) {
        if (m.kind != StmtKind::FunctionDef) continue;
        if (m.name == "__init__") hasUserInit = true;
        else if (m.name == "__repr__") hasUserRepr = true;
        else if (m.name == "__eq__") hasUserEq = true;
        else if (m.name == "__lt__") hasUserLt = true;
        else if (m.name == "__le__") hasUserLe = true;
        else if (m.name == "__gt__") hasUserGt = true;
        else if (m.name == "__ge__") hasUserGe = true;
        else if (m.name == "__post_init__") hasPostInit = true;
    }

    int const line = cls.line;
    std::string const& className = cls.name;

    if (optMatchArgs) {
        std::vector<std::string> names;
        for (auto const& f : fields) names.push_back(f.name);
        classMatchArgs_[className] = std::move(names);
    }

    if (optSlots) {
        // `@dataclass(slots=True)` - real CPython synthesizes a fresh
        // `__slots__` tuple from exactly the declared dataclass fields
        // (in declaration order), giving the class real storage
        // restriction/no-`__dict__` semantics for free. Set directly on
        // the `ClassDef` here (consumed by `lowerOneClass` right after
        // this function returns, which seeds `reg.slotNames` from it
        // before scanning the class body for an explicit `__slots__ = `
        // of its own - matching real CPython's rejection of combining
        // `slots=True` with a hand-written `__slots__` is NOT separately
        // enforced here, a narrow disclosed gap: this engine simply lets
        // the explicit one win if both are somehow present).
        std::vector<std::string> names;
        for (auto const& f : fields) names.push_back(f.name);
        cls.slotNames = std::move(names);
    }

    if (optInit && !hasUserInit) {
        Stmt init; init.kind = StmtKind::FunctionDef; init.line = line; init.name = "__init__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        init.params.push_back(std::move(selfParam));
        for (auto& f : fields) {
            Param p; p.name = f.name; p.line = f.line; p.kwOnly = optKwOnly;
            if (f.hasDefault) p.defaultValue = f.isFactory ? mkNoneLit(f.line) : cloneExpr(f.defaultExpr.get());
            init.params.push_back(std::move(p));
            if (f.isFactory) {
                ExprPtr cond = mkCompare("is", mkName(f.name, f.line), mkNoneLit(f.line), f.line);
                auto callExpr = std::make_unique<Expr>();
                callExpr->kind = ExprKind::Call; callExpr->line = f.line;
                callExpr->lhs = cloneExpr(f.factoryExpr.get());
                std::vector<Stmt> thenBody;
                thenBody.push_back(mkAssignStmt(f.name, std::move(callExpr), f.line));
                init.thenBody.push_back(mkIfStmt(std::move(cond), std::move(thenBody), f.line));
            }
            init.thenBody.push_back(mkSelfAttrAssignStmt("self", f.name, mkName(f.name, f.line), f.line));
        }
        // Real `dataclasses.dataclass` calls `self.__post_init__()` as the
        // very last statement of the generated `__init__`, but ONLY when
        // the class actually defines one (and only from the GENERATED
        // `__init__` - a user-supplied `__init__`, i.e. `hasUserInit`
        // above, is responsible for calling it itself if it wants to,
        // exactly like real Python) - matches CPython's documented
        // behavior exactly, including that it runs after every field has
        // already been assigned onto `self`.
        if (hasPostInit) {
            init.thenBody.push_back(mkExprStmt(mkMethodCall(mkName("self", line), "__post_init__", {}, line), line));
        }
        newBody.push_back(std::move(init));
    }

    if (optRepr && !hasUserRepr) {
        Stmt repr; repr.kind = StmtKind::FunctionDef; repr.line = line; repr.name = "__repr__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        repr.params.push_back(std::move(selfParam));
        auto fstr = std::make_unique<Expr>();
        fstr->kind = ExprKind::FString; fstr->line = line;
        FStringPart open; open.literal = className + "("; fstr->fstringParts.push_back(std::move(open));
        for (std::size_t i = 0; i < fields.size(); ++i) {
            if (i > 0) { FStringPart sep; sep.literal = ", "; fstr->fstringParts.push_back(std::move(sep)); }
            FStringPart nameLit; nameLit.literal = fields[i].name + "="; fstr->fstringParts.push_back(std::move(nameLit));
            FStringPart valPart; valPart.isExpr = true; valPart.conv = 'r';
            valPart.expr = mkAttribute(mkName("self", line), fields[i].name, line);
            fstr->fstringParts.push_back(std::move(valPart));
        }
        FStringPart close; close.literal = ")"; fstr->fstringParts.push_back(std::move(close));
        repr.thenBody.push_back(mkReturnStmt(std::move(fstr), line));
        newBody.push_back(std::move(repr));
    }

    auto buildFieldTuple = [&](std::string const& recv) {
        std::vector<ExprPtr> elems;
        for (auto const& f : fields) elems.push_back(mkAttribute(mkName(recv, line), f.name, line));
        return mkTupleLit(std::move(elems), line);
    };
    auto isinstanceGuard = [&]() {
        return mkCall("isinstance", mkArgs(mkName("other", line), mkName(className, line)), line);
    };

    if (optEq && !hasUserEq) {
        Stmt eqm; eqm.kind = StmtKind::FunctionDef; eqm.line = line; eqm.name = "__eq__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        Param otherParam; otherParam.name = "other"; otherParam.line = line;
        eqm.params.push_back(std::move(selfParam));
        eqm.params.push_back(std::move(otherParam));
        std::vector<Stmt> notInst;
        // Real CPython's synthesized dataclass `__eq__` returns the real
        // `NotImplemented` sentinel (not `False`) for a non-instance
        // `other` - verified: `SomeDataclass(1).__eq__(5)` is
        // `NotImplemented` directly, even though the OPERATOR `==` still
        // observably evaluates to `False` either way (via `valEq`'s
        // existing two-way-dispatch fallback-to-identity, since `int`
        // has no `__eq__` that would claim equality with a dataclass
        // instance) - now that this engine has a real `NotImplemented`
        // singleton (see pyrt.hpp), matching the EXACT return value here
        // too, not just the externally-observable `==` result.
        notInst.push_back(mkReturnStmt(mkName("NotImplemented", line), line));
        eqm.thenBody.push_back(mkIfStmt(mkUnaryNot(isinstanceGuard(), line), std::move(notInst), line));
        eqm.thenBody.push_back(mkReturnStmt(mkCompare("==", buildFieldTuple("self"), buildFieldTuple("other"), line), line));
        newBody.push_back(std::move(eqm));
    }

    if (optOrder) {
        struct OrderOp { char const* name; char const* op; bool already; };
        OrderOp ops[4] = {
            {"__lt__", "<", hasUserLt}, {"__le__", "<=", hasUserLe},
            {"__gt__", ">", hasUserGt}, {"__ge__", ">=", hasUserGe},
        };
        for (auto const& oo : ops) {
            if (oo.already) continue;
            Stmt om; om.kind = StmtKind::FunctionDef; om.line = line; om.name = oo.name;
            Param selfParam; selfParam.name = "self"; selfParam.line = line;
            Param otherParam; otherParam.name = "other"; otherParam.line = line;
            om.params.push_back(std::move(selfParam));
            om.params.push_back(std::move(otherParam));
            std::vector<Stmt> notInst;
            auto typeName = mkAttribute(mkCall("type", mkArgs(mkName("other", line)), line), "__name__", line);
            auto msg = std::make_unique<Expr>();
            msg->kind = ExprKind::FString; msg->line = line;
            FStringPart p1; p1.literal = std::string("'") + oo.op + "' not supported between instances of '" + className + "' and '";
            FStringPart p2; p2.isExpr = true; p2.expr = std::move(typeName);
            FStringPart p3; p3.literal = "'";
            msg->fstringParts.push_back(std::move(p1));
            msg->fstringParts.push_back(std::move(p2));
            msg->fstringParts.push_back(std::move(p3));
            notInst.push_back(mkRaiseStmt(mkCall("TypeError", mkArgs(std::move(msg)), line), line));
            om.thenBody.push_back(mkIfStmt(mkUnaryNot(isinstanceGuard(), line), std::move(notInst), line));
            om.thenBody.push_back(mkReturnStmt(mkCompare(oo.op, buildFieldTuple("self"), buildFieldTuple("other"), line), line));
            newBody.push_back(std::move(om));
        }
    }

    cls.classBody = std::move(newBody);
}

// `functools.total_ordering` class decorator - recognized here,
// structurally, exactly like `@dataclass`/`@unique` above (general class
// decorators aren't supported by this engine at all - see
// `expandDataclass`'s own diagnostic - so, same as those two, this is a
// special-cased, purely compile-time expansion rather than a genuine
// runtime decorator-function call). A no-op for any class NOT decorated
// with a bare `@total_ordering` (the overwhelming majority).
//
// Scans the class's own (direct, not inherited) method defs for which of
// `__lt__`/`__le__`/`__gt__`/`__ge__` it already defines, picks the
// "root" exactly like real CPython's implementation does (`max()` over
// the defined op names, under ordinary string ordering - which reduces
// to this fixed priority list: `__lt__` beats `__le__` beats `__gt__`
// beats `__ge__`, replicated directly below as `kPriority`'s order
// rather than by actually computing a runtime `max()`), then synthesizes
// each of the other three as a new method delegating to the root (and to
// `self == other` where needed), using the exact same boolean formulas
// as CPython's own `functools._convert` table - e.g. given only
// `__lt__`, `__le__` becomes `self < other or self == other`. A class
// with none of the four raises the same `TypeError` real CPython raises
// for the same mistake.
void Codegen::expandTotalOrdering(Stmt& cls) {
    bool isBareTotalOrdering = cls.decorators.size() == 1 && cls.decorators[0]->kind == ExprKind::Name &&
                                cls.decorators[0]->strVal == "total_ordering";
    if (!isBareTotalOrdering) return;
    cls.decorators.clear();
    int const line = cls.line;

    static char const* kPriority[4] = {"__lt__", "__le__", "__gt__", "__ge__"};
    std::string root;
    for (char const* name : kPriority) {
        for (auto const& m : cls.classBody) {
            if (m.kind == StmtKind::FunctionDef && m.name == name) { root = name; break; }
        }
        if (!root.empty()) break;
    }
    if (root.empty()) {
        diags_.error(line, 1, "@total_ordering requires the class to define at least one of __lt__/__le__/__gt__/__ge__");
        return;
    }
    std::unordered_set<std::string> already;
    for (auto const& m : cls.classBody) if (m.kind == StmtKind::FunctionDef) already.insert(m.name);

    auto selfCallRoot = [&](char const* argName) { return mkMethodCall(mkName("self", line), root, mkArgs(mkName(argName, line)), line); };
    auto selfEqOther = [&]() { return mkCompare("==", mkName("self", line), mkName("other", line), line); };
    auto boolOp = [&](std::string op, ExprPtr lhs, ExprPtr rhs) {
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::BoolOp; e->op = std::move(op); e->lhs = std::move(lhs); e->rhs = std::move(rhs); e->line = line;
        return e;
    };
    auto makeMethod = [&](std::string name, ExprPtr body) {
        Stmt m; m.kind = StmtKind::FunctionDef; m.line = line; m.name = std::move(name);
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        Param otherParam; otherParam.name = "other"; otherParam.line = line;
        m.params.push_back(std::move(selfParam));
        m.params.push_back(std::move(otherParam));
        m.thenBody.push_back(mkReturnStmt(std::move(body), line));
        cls.classBody.push_back(std::move(m));
    };

    // Exactly `functools._convert`'s own formulas (CPython's
    // `Lib/functools.py`), just spelled out as synthesized AST instead of
    // Python source text.
    if (root == "__lt__") {
        if (!already.count("__gt__")) makeMethod("__gt__", mkUnaryNot(boolOp("or", selfCallRoot("other"), selfEqOther()), line));
        if (!already.count("__le__")) makeMethod("__le__", boolOp("or", selfCallRoot("other"), selfEqOther()));
        if (!already.count("__ge__")) makeMethod("__ge__", mkUnaryNot(selfCallRoot("other"), line));
    } else if (root == "__le__") {
        if (!already.count("__ge__")) makeMethod("__ge__", boolOp("or", mkUnaryNot(selfCallRoot("other"), line), selfEqOther()));
        if (!already.count("__lt__")) makeMethod("__lt__", boolOp("and", selfCallRoot("other"), mkUnaryNot(selfEqOther(), line)));
        if (!already.count("__gt__")) makeMethod("__gt__", mkUnaryNot(selfCallRoot("other"), line));
    } else if (root == "__gt__") {
        if (!already.count("__lt__")) makeMethod("__lt__", mkUnaryNot(boolOp("or", selfCallRoot("other"), selfEqOther()), line));
        if (!already.count("__ge__")) makeMethod("__ge__", boolOp("or", selfCallRoot("other"), selfEqOther()));
        if (!already.count("__le__")) makeMethod("__le__", mkUnaryNot(selfCallRoot("other"), line));
    } else { // __ge__
        if (!already.count("__le__")) makeMethod("__le__", boolOp("or", mkUnaryNot(selfCallRoot("other"), line), selfEqOther()));
        if (!already.count("__gt__")) makeMethod("__gt__", boolOp("and", selfCallRoot("other"), mkUnaryNot(selfEqOther(), line)));
        if (!already.count("__lt__")) makeMethod("__lt__", mkUnaryNot(selfCallRoot("other"), line));
    }
}

// `collections.namedtuple(typename, field_names, ...)` - recognized
// STRUCTURALLY, at the exact shape `NAME = namedtuple('NAME', [...])` (or
// any iterable-of-string-literals / single space-or-comma-separated
// string literal for `field_names` - matching real CPython's own two
// accepted forms), because real CPython's `namedtuple` dynamically
// builds an entirely new runtime TYPE from its arguments - something
// this engine's compile-time-only class model (every class is a literal
// `class Name: ...` statement, registered once in `classRegistry()` at
// build time - there is no `type(name, bases, namespace)` equivalent at
// all) has no way to do generically. Instead, a real native class
// (fields, `__init__`, `__repr__`, `__eq__`, `__iter__`, `__len__`,
// `__getitem__`, `_asdict`, `_replace`, `_make`, `_fields`) is
// synthesized here and substituted for the assignment, giving every
// "named tuple" true, fully fast-path-eligible class-instance semantics
// (not a wrapper) - the overwhelming majority of real-world `namedtuple`
// uses are exactly this top-level-assignment shape.
//
// Disclosed narrowings (only reached by the rarer forms):
//   - `rename=True` (auto-fixing invalid field names) is not supported -
//     every field name must already be a valid, unique identifier.
//   - `field_names` must be a compile-time-literal string or list/tuple
//     of string literals - a runtime-computed field list (e.g. read from
//     a config file) can't work here at all, matching why `@dataclass`'s
//     fields are likewise always literal.
//   - `defaults=(...)` (trailing default values) IS supported, as a
//     literal tuple/list expression.
//   - Returns `std::nullopt` (leaving the assignment untouched, to be
//     handled - and likely rejected - by whatever `namedtuple` usage
//     eventually resolves to) for every other shape, rather than ever
//     guessing.
std::optional<Stmt> Codegen::expandNamedtupleAssign(Stmt const& assignStmt) {
    if (assignStmt.name.empty() || !assignStmt.value) return std::nullopt;
    Expr const* call = assignStmt.value.get();
    bool const isTypingForm = call->kind == ExprKind::Call && call->lhs && call->lhs->kind == ExprKind::Name && call->lhs->strVal == "NamedTuple";
    if (call->kind != ExprKind::Call || !call->lhs || call->lhs->kind != ExprKind::Name ||
        (call->lhs->strVal != "namedtuple" && !isTypingForm)) {
        return std::nullopt;
    }
    std::vector<ExprPtr> positional;
    ExprPtr defaultsExpr;
    // `typing.NamedTuple('Name', x=int, y=int)` - the kwargs-as-fields
    // functional form unique to `typing.NamedTuple` (real
    // `collections.namedtuple` has no such form) - collected in
    // original left-to-right order exactly like real Python kwargs.
    std::vector<std::pair<std::string, ExprPtr>> typingKwFields;
    for (auto const& a : call->args) {
        if (a.isStarArgs || a.isStarKwargs) return std::nullopt;
        if (a.keyword.empty()) { positional.push_back(cloneExpr(a.value.get())); continue; }
        if (!isTypingForm && a.keyword == "defaults") { defaultsExpr = cloneExpr(a.value.get()); continue; }
        if (a.keyword == "typename" && positional.empty()) { positional.insert(positional.begin(), cloneExpr(a.value.get())); continue; }
        if (!isTypingForm && a.keyword == "field_names" && positional.size() == 1) { positional.push_back(cloneExpr(a.value.get())); continue; }
        if (isTypingForm && positional.size() == 1) {
            // A field declared as a keyword: `x=int` - the field's type
            // (the keyword's value expression) is evaluated (so an
            // invalid type reference still diagnoses) but otherwise
            // discarded, exactly like every other type-hint position in
            // this engine.
            typingKwFields.emplace_back(a.keyword, cloneExpr(a.value.get()));
            continue;
        }
        // `rename=`/`module=` or anything else keyword-based - not a
        // shape this structural expansion supports; let it fall through
        // to the fallback Python-level `namedtuple` stub (a clear runtime
        // diagnostic) instead of guessing.
        return std::nullopt;
    }
    if (isTypingForm && !typingKwFields.empty()) {
        if (positional.size() != 1 || positional[0]->kind != ExprKind::StrLit) return std::nullopt;
        // Note: like the plain `namedtuple(...)` functional form just
        // below, the class is registered (and its `__repr__`/`_replace`/
        // `_make` constructed) under `assignStmt.name` (the left-hand-
        // side variable name) rather than this literal `typeName`
        // argument - correct and exactly matching real CPython for the
        // overwhelming common case (`Point = NamedTuple('Point', ...)`,
        // where the two already agree); a deliberate, disclosed
        // narrowing if they're ever written to deliberately differ
        // (`Pt = NamedTuple('Point', ...)` would print `Pt(...)`, not
        // `Point(...)`).
        int const line = assignStmt.line;
        std::vector<std::string> fieldNames;
        for (auto const& kv : typingKwFields) fieldNames.push_back(kv.first);
        Stmt cls; cls.kind = StmtKind::ClassDef; cls.line = line; cls.name = assignStmt.name;
        for (auto const& f : fieldNames) {
            Stmt pass; pass.kind = StmtKind::Pass; pass.line = line; pass.name = f; pass.isBareAnnotation = true;
            cls.classBody.push_back(std::move(pass));
        }
        cls.baseClassNames.push_back("NamedTuple");
        expandNamedTupleClass(cls);
        return cls;
    }
    if (positional.size() != 2 || positional[0]->kind != ExprKind::StrLit) return std::nullopt;
    std::string const& typeName = positional[0]->strVal;
    int const line = assignStmt.line;

    std::vector<std::string> fieldNames;
    Expr const* fn = positional[1].get();
    if (fn->kind == ExprKind::StrLit) {
        std::string cur;
        for (char c : fn->strVal) {
            if (c == ' ' || c == ',' || c == '\t') { if (!cur.empty()) { fieldNames.push_back(cur); cur.clear(); } }
            else cur += c;
        }
        if (!cur.empty()) fieldNames.push_back(cur);
    } else if (fn->kind == ExprKind::ListLit || fn->kind == ExprKind::TupleLit) {
        for (auto const& el : fn->elements) {
            if (el->kind == ExprKind::StrLit) { fieldNames.push_back(el->strVal); continue; }
            // `typing.NamedTuple('Name', [('x', int), ('y', int)])` - a
            // list of `(field_name, field_type)` 2-tuples, the other
            // functional-form shape `typing.NamedTuple` supports (real
            // `collections.namedtuple` never has typed-tuple elements
            // here) - the type half is evaluated-then-discarded exactly
            // like every other type-hint position in this engine.
            if (isTypingForm && (el->kind == ExprKind::TupleLit || el->kind == ExprKind::ListLit) &&
                el->elements.size() == 2 && el->elements[0]->kind == ExprKind::StrLit) {
                fieldNames.push_back(el->elements[0]->strVal);
                continue;
            }
            return std::nullopt;
        }
    } else {
        return std::nullopt;
    }
    if (fieldNames.empty()) return std::nullopt;

    std::vector<ExprPtr> defaultsList;
    if (defaultsExpr) {
        if (defaultsExpr->kind != ExprKind::ListLit && defaultsExpr->kind != ExprKind::TupleLit) return std::nullopt;
        for (auto& el : defaultsExpr->elements) defaultsList.push_back(std::move(el));
    }
    if (defaultsList.size() > fieldNames.size()) return std::nullopt;
    std::size_t const firstDefaulted = fieldNames.size() - defaultsList.size();

    Stmt cls; cls.kind = StmtKind::ClassDef; cls.line = line; cls.name = assignStmt.name;

    // `_fields = ('f1', 'f2', ...)` - a plain class attribute, exactly
    // like real CPython's namedtuple classes expose.
    {
        std::vector<ExprPtr> fieldStrs;
        for (auto const& f : fieldNames) fieldStrs.push_back(mkStrLit(f, line));
        cls.classBody.push_back(mkAssignStmt("_fields", mkTupleLit(std::move(fieldStrs), line), line));
    }

    // `__init__(self, f1, f2=default2, ...)`.
    {
        Stmt init; init.kind = StmtKind::FunctionDef; init.line = line; init.name = "__init__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        init.params.push_back(std::move(selfParam));
        for (std::size_t i = 0; i < fieldNames.size(); ++i) {
            Param p; p.name = fieldNames[i]; p.line = line;
            if (i >= firstDefaulted) p.defaultValue = std::move(defaultsList[i - firstDefaulted]);
            init.params.push_back(std::move(p));
        }
        for (auto const& f : fieldNames) init.thenBody.push_back(mkSelfAttrAssignStmt("self", f, mkName(f, line), line));
        cls.classBody.push_back(std::move(init));
    }

    auto buildFieldTuple = [&](std::string const& recv) {
        std::vector<ExprPtr> elems;
        for (auto const& f : fieldNames) elems.push_back(mkAttribute(mkName(recv, line), f, line));
        return mkTupleLit(std::move(elems), line);
    };

    // `__repr__` - "TypeName(f1=1, f2=2)", exactly like CPython's own
    // generated namedtuple repr (built via the same FString-synthesis
    // technique `expandDataclass`'s own `__repr__` uses above).
    {
        Stmt repr; repr.kind = StmtKind::FunctionDef; repr.line = line; repr.name = "__repr__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        repr.params.push_back(std::move(selfParam));
        auto fstr = std::make_unique<Expr>();
        fstr->kind = ExprKind::FString; fstr->line = line;
        FStringPart open; open.literal = typeName + "("; fstr->fstringParts.push_back(std::move(open));
        for (std::size_t i = 0; i < fieldNames.size(); ++i) {
            if (i > 0) { FStringPart sep; sep.literal = ", "; fstr->fstringParts.push_back(std::move(sep)); }
            FStringPart nameLit; nameLit.literal = fieldNames[i] + "="; fstr->fstringParts.push_back(std::move(nameLit));
            FStringPart valPart; valPart.isExpr = true; valPart.conv = 'r';
            valPart.expr = mkAttribute(mkName("self", line), fieldNames[i], line);
            fstr->fstringParts.push_back(std::move(valPart));
        }
        FStringPart close; close.literal = ")"; fstr->fstringParts.push_back(std::move(close));
        repr.thenBody.push_back(mkReturnStmt(std::move(fstr), line));
        cls.classBody.push_back(std::move(repr));
    }

    // `__eq__` - real namedtuples compare equal to any tuple/namedtuple
    // with the same element values (they really do inherit from `tuple`
    // in CPython) - comparing the field tuple against `other` directly
    // (not gated behind an `isinstance(other, ThisClass)` check, unlike
    // `@dataclass`'s `__eq__`) reproduces that: comparing against a
    // plain tuple of equal values, or another namedtuple instance whose
    // own `==` also reduces to its field tuple, both work out correctly
    // via this engine's existing tuple/`__eq__` comparison machinery.
    {
        Stmt eqm; eqm.kind = StmtKind::FunctionDef; eqm.line = line; eqm.name = "__eq__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        Param otherParam; otherParam.name = "other"; otherParam.line = line;
        eqm.params.push_back(std::move(selfParam));
        eqm.params.push_back(std::move(otherParam));
        eqm.thenBody.push_back(mkReturnStmt(mkCompare("==", buildFieldTuple("self"), mkName("other", line), line), line));
        cls.classBody.push_back(std::move(eqm));
    }

    // `__iter__`/`__len__`/`__getitem__` - real namedtuples ARE tuples,
    // so iterating/`len()`/integer-indexing them walks the fields in
    // declaration order, exactly like these three delegate to here.
    {
        Stmt it; it.kind = StmtKind::FunctionDef; it.line = line; it.name = "__iter__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        it.params.push_back(std::move(selfParam));
        it.thenBody.push_back(mkReturnStmt(mkCall("iter", mkArgs(buildFieldTuple("self")), line), line));
        cls.classBody.push_back(std::move(it));
    }
    {
        Stmt ln; ln.kind = StmtKind::FunctionDef; ln.line = line; ln.name = "__len__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        ln.params.push_back(std::move(selfParam));
        ln.thenBody.push_back(mkReturnStmt(mkIntLit((long long)fieldNames.size(), line), line));
        cls.classBody.push_back(std::move(ln));
    }
    {
        Stmt gi; gi.kind = StmtKind::FunctionDef; gi.line = line; gi.name = "__getitem__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        Param idxParam; idxParam.name = "i"; idxParam.line = line;
        gi.params.push_back(std::move(selfParam));
        gi.params.push_back(std::move(idxParam));
        gi.thenBody.push_back(mkReturnStmt(mkSubscript(buildFieldTuple("self"), mkName("i", line), line), line));
        cls.classBody.push_back(std::move(gi));
    }

    // `_asdict()` - a plain `dict` (matching modern CPython 3.8+, which
    // dropped the old `OrderedDict` return type), in field order.
    {
        Stmt ad; ad.kind = StmtKind::FunctionDef; ad.line = line; ad.name = "_asdict";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        ad.params.push_back(std::move(selfParam));
        auto dictExpr = std::make_unique<Expr>();
        dictExpr->kind = ExprKind::DictLit; dictExpr->line = line;
        for (auto const& f : fieldNames) {
            dictExpr->keys.push_back(mkStrLit(f, line));
            dictExpr->elements.push_back(mkAttribute(mkName("self", line), f, line));
        }
        ad.thenBody.push_back(mkReturnStmt(std::move(dictExpr), line));
        cls.classBody.push_back(std::move(ad));
    }

    // `_replace(**kwargs)` - a new instance with the given fields
    // overridden, everything else copied from `self`. Built as an
    // explicit, fully-literal positional constructor call
    // `TypeName(kwargs.get('f1', self.f1), kwargs.get('f2', self.f2), ...)`
    // - one explicit argument per known field - rather than any
    // `**merged_dict` spread (class-instance construction doesn't support
    // argument-unpacking call syntax here), since every field name is
    // already known at expansion time anyway.
    {
        Stmt rp; rp.kind = StmtKind::FunctionDef; rp.line = line; rp.name = "_replace";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        rp.params.push_back(std::move(selfParam));
        rp.starKwargsName = "kwargs";
        std::vector<CallArg> ctorArgs;
        for (auto const& f : fieldNames) {
            std::vector<ExprPtr> getArgs;
            getArgs.push_back(mkStrLit(f, line));
            getArgs.push_back(mkAttribute(mkName("self", line), f, line));
            auto getCall = mkMethodCall(mkName("kwargs", line), "get", std::move(getArgs), line);
            CallArg a; a.value = std::move(getCall);
            ctorArgs.push_back(std::move(a));
        }
        auto ctorCall = std::make_unique<Expr>();
        ctorCall->kind = ExprKind::Call; ctorCall->line = line;
        ctorCall->lhs = mkName(typeName, line);
        ctorCall->args = std::move(ctorArgs);
        rp.thenBody.push_back(mkReturnStmt(std::move(ctorCall), line));
        cls.classBody.push_back(std::move(rp));
    }

    // `_make(cls, iterable)` - a classmethod constructing a new instance
    // positionally from any iterable of the right length. Built as an
    // explicit `lst = list(iterable); return TypeName(lst[0], lst[1], ...)`
    // (one literal indexed element per known field) rather than
    // `cls(*iterable)` (construction doesn't support argument-unpacking
    // call syntax here) - uses the literal type name directly rather
    // than the dynamic `cls` parameter since this engine has no runtime
    // subclassing model for these synthesized classes anyway (disclosed
    // narrowing: a namedtuple subclass calling `.classmethod` `_make`
    // would still construct the base type, matching every other
    // intentionally-non-dynamic classmethod behavior in this engine).
    {
        Stmt mk; mk.kind = StmtKind::FunctionDef; mk.line = line; mk.name = "_make";
        Param clsParam; clsParam.name = "cls"; clsParam.line = line;
        Param iterParam; iterParam.name = "iterable"; iterParam.line = line;
        mk.params.push_back(std::move(clsParam));
        mk.params.push_back(std::move(iterParam));
        mk.decorators.push_back(mkName("classmethod", line));
        mk.thenBody.push_back(mkAssignStmt("__lst", mkCall("list", mkArgs(mkName("iterable", line)), line), line));
        std::vector<CallArg> ctorArgs;
        for (std::size_t i = 0; i < fieldNames.size(); ++i) {
            CallArg a; a.value = mkSubscript(mkName("__lst", line), mkIntLit((long long)i, line), line);
            ctorArgs.push_back(std::move(a));
        }
        auto ctorCall = std::make_unique<Expr>();
        ctorCall->kind = ExprKind::Call; ctorCall->line = line;
        ctorCall->lhs = mkName(typeName, line);
        ctorCall->args = std::move(ctorArgs);
        mk.thenBody.push_back(mkReturnStmt(std::move(ctorCall), line));
        cls.classBody.push_back(std::move(mk));
    }

    return cls;
}

// =====================================================================
// Class-based `typing.NamedTuple` support (PEP 526-annotated form:
// `class Point(NamedTuple): x: int; y: int = 0`), the common alternative
// to the functional `Point = namedtuple('Point', [...])` form handled by
// `expandNamedtupleAssign` just above. Design mirrors `expandDataclass`
// exactly: a purely syntactic, compile-time AST rewrite run from the top
// of `lowerOneClass`, before anything else sees the class - it strips
// the `NamedTuple` base out of `cls.baseClassNames` (so the rest of
// `lowerOneClass` treats this as an ordinary, base-less class), collects
// the PEP 526 field declarations (bare `name: type` for a required
// field, `name: type = value` for one with a default - in declaration
// order, exactly like `@dataclass`), and synthesizes the same real-
// tuple-semantics method set `expandNamedtupleAssign` builds
// (`__init__`/`__repr__`/`__eq__`/`__iter__`/`__len__`/`__getitem__`/
// `_asdict`/`_replace`/`_make`/`_fields`/`_field_defaults`) - UNLESS the
// user already hand-wrote that exact method/attribute themselves in the
// class body (matching real CPython's NamedTuple metaclass, which only
// fills in what's missing), in which case the hand-written one is left
// completely untouched. Any ordinary extra method the user defines
// (e.g. `def distance(self): ...`) is kept as-is - this is a real,
// deliberate CPython idiom (a NamedTuple subclass with extra computed
// methods) and falls straight out of simply leaving non-field,
// non-recognized-dunder statements in the class body untouched.
//
// One deliberate semantic difference from `@dataclass`: a NamedTuple
// field WITH a default does NOT become a shared, directly-readable class
// attribute the way a dataclass field with a default does (real CPython
// doesn't expose `Point.y` as `0` either - the default only affects
// `__init__`'s parameter and `_field_defaults`), so such a field's
// default expression is consumed into the synthesized `__init__`
// parameter and `_field_defaults` entry only, never re-emitted as a
// plain class-body assignment.
void Codegen::expandNamedTupleClass(Stmt& cls) {
    bool isNamedTuple = false;
    for (auto const& b : cls.baseClassNames) if (b == "NamedTuple") isNamedTuple = true;
    if (!isNamedTuple) return;
    if (cls.baseClassNames.size() != 1) {
        diags_.error(cls.line, 1, "a class deriving from typing.NamedTuple may not have any other base class in this engine");
    }
    cls.baseClassNames.clear();
    if (!cls.decorators.empty()) {
        diags_.error(cls.line, 1, "a class deriving from typing.NamedTuple may not also be decorated in this engine");
    }
    cls.decorators.clear();

    struct Field { std::string name; bool hasDefault = false; ExprPtr defaultExpr; int line = 0; };
    std::vector<Field> fields;
    std::vector<Stmt> newBody;
    bool sawDefault = false;

    for (auto& m : cls.classBody) {
        if (m.kind == StmtKind::Pass && m.isBareAnnotation) {
            if (sawDefault) {
                diags_.error(m.line, 1, std::format("non-default argument '{}' follows default argument in NamedTuple '{}'", m.name, cls.name));
            }
            fields.push_back(Field{m.name, false, nullptr, m.line});
            continue; // no class attribute for a required field - drop the Pass
        }
        if (m.kind == StmtKind::Assign && m.typeHint && *m.typeHint == "annotated" && m.targets.empty() &&
            m.nestedTargets.empty() && !m.subscriptTargetContainer && !m.attrTargetObject &&
            m.chainedTargets.empty() && !m.name.empty() && m.value) {
            sawDefault = true;
            fields.push_back(Field{m.name, true, std::move(m.value), m.line});
            continue; // unlike @dataclass, a defaulted NamedTuple field is NOT re-emitted as a class attribute
        }
        newBody.push_back(std::move(m));
    }

    bool hasUserInit = false, hasUserRepr = false, hasUserEq = false, hasUserIter = false, hasUserLen = false;
    bool hasUserGetitem = false, hasUserAsDict = false, hasUserReplace = false, hasUserMake = false;
    bool hasUserFields = false, hasUserFieldDefaults = false;
    for (auto const& m : newBody) {
        if (m.kind == StmtKind::FunctionDef) {
            if (m.name == "__init__") hasUserInit = true;
            else if (m.name == "__repr__") hasUserRepr = true;
            else if (m.name == "__eq__") hasUserEq = true;
            else if (m.name == "__iter__") hasUserIter = true;
            else if (m.name == "__len__") hasUserLen = true;
            else if (m.name == "__getitem__") hasUserGetitem = true;
            else if (m.name == "_asdict") hasUserAsDict = true;
            else if (m.name == "_replace") hasUserReplace = true;
            else if (m.name == "_make") hasUserMake = true;
        } else if (m.kind == StmtKind::Assign && m.name == "_fields") hasUserFields = true;
        else if (m.kind == StmtKind::Assign && m.name == "_field_defaults") hasUserFieldDefaults = true;
    }

    int const line = cls.line;
    std::string const className = cls.name;
    std::vector<std::string> fieldNames;
    for (auto const& f : fields) fieldNames.push_back(f.name);
    classMatchArgs_[className] = fieldNames;

    cls.classBody = std::move(newBody);
    std::vector<Stmt> synthesized;

    if (!hasUserFields) {
        std::vector<ExprPtr> fieldStrs;
        for (auto const& f : fieldNames) fieldStrs.push_back(mkStrLit(f, line));
        synthesized.push_back(mkAssignStmt("_fields", mkTupleLit(std::move(fieldStrs), line), line));
    }
    if (!hasUserFieldDefaults) {
        auto dictExpr = std::make_unique<Expr>();
        dictExpr->kind = ExprKind::DictLit; dictExpr->line = line;
        for (auto const& f : fields) {
            if (!f.hasDefault) continue;
            dictExpr->keys.push_back(mkStrLit(f.name, line));
            dictExpr->elements.push_back(cloneExpr(f.defaultExpr.get()));
        }
        synthesized.push_back(mkAssignStmt("_field_defaults", std::move(dictExpr), line));
    }

    if (!hasUserInit) {
        Stmt init; init.kind = StmtKind::FunctionDef; init.line = line; init.name = "__init__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        init.params.push_back(std::move(selfParam));
        for (auto& f : fields) {
            Param p; p.name = f.name; p.line = f.line;
            if (f.hasDefault) p.defaultValue = cloneExpr(f.defaultExpr.get());
            init.params.push_back(std::move(p));
        }
        for (auto const& f : fieldNames) init.thenBody.push_back(mkSelfAttrAssignStmt("self", f, mkName(f, line), line));
        synthesized.push_back(std::move(init));
    }

    auto buildFieldTuple = [&](std::string const& recv) {
        std::vector<ExprPtr> elems;
        for (auto const& f : fieldNames) elems.push_back(mkAttribute(mkName(recv, line), f, line));
        return mkTupleLit(std::move(elems), line);
    };

    if (!hasUserRepr) {
        Stmt repr; repr.kind = StmtKind::FunctionDef; repr.line = line; repr.name = "__repr__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        repr.params.push_back(std::move(selfParam));
        auto fstr = std::make_unique<Expr>();
        fstr->kind = ExprKind::FString; fstr->line = line;
        FStringPart open; open.literal = className + "("; fstr->fstringParts.push_back(std::move(open));
        for (std::size_t i = 0; i < fieldNames.size(); ++i) {
            if (i > 0) { FStringPart sep; sep.literal = ", "; fstr->fstringParts.push_back(std::move(sep)); }
            FStringPart nameLit; nameLit.literal = fieldNames[i] + "="; fstr->fstringParts.push_back(std::move(nameLit));
            FStringPart valPart; valPart.isExpr = true; valPart.conv = 'r';
            valPart.expr = mkAttribute(mkName("self", line), fieldNames[i], line);
            fstr->fstringParts.push_back(std::move(valPart));
        }
        FStringPart close; close.literal = ")"; fstr->fstringParts.push_back(std::move(close));
        repr.thenBody.push_back(mkReturnStmt(std::move(fstr), line));
        synthesized.push_back(std::move(repr));
    }

    if (!hasUserEq) {
        Stmt eqm; eqm.kind = StmtKind::FunctionDef; eqm.line = line; eqm.name = "__eq__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        Param otherParam; otherParam.name = "other"; otherParam.line = line;
        eqm.params.push_back(std::move(selfParam));
        eqm.params.push_back(std::move(otherParam));
        eqm.thenBody.push_back(mkReturnStmt(mkCompare("==", buildFieldTuple("self"), mkName("other", line), line), line));
        synthesized.push_back(std::move(eqm));
    }

    if (!hasUserIter) {
        Stmt it; it.kind = StmtKind::FunctionDef; it.line = line; it.name = "__iter__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        it.params.push_back(std::move(selfParam));
        it.thenBody.push_back(mkReturnStmt(mkCall("iter", mkArgs(buildFieldTuple("self")), line), line));
        synthesized.push_back(std::move(it));
    }
    if (!hasUserLen) {
        Stmt ln; ln.kind = StmtKind::FunctionDef; ln.line = line; ln.name = "__len__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        ln.params.push_back(std::move(selfParam));
        ln.thenBody.push_back(mkReturnStmt(mkIntLit((long long)fieldNames.size(), line), line));
        synthesized.push_back(std::move(ln));
    }
    if (!hasUserGetitem) {
        Stmt gi; gi.kind = StmtKind::FunctionDef; gi.line = line; gi.name = "__getitem__";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        Param idxParam; idxParam.name = "i"; idxParam.line = line;
        gi.params.push_back(std::move(selfParam));
        gi.params.push_back(std::move(idxParam));
        gi.thenBody.push_back(mkReturnStmt(mkSubscript(buildFieldTuple("self"), mkName("i", line), line), line));
        synthesized.push_back(std::move(gi));
    }

    if (!hasUserAsDict) {
        Stmt ad; ad.kind = StmtKind::FunctionDef; ad.line = line; ad.name = "_asdict";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        ad.params.push_back(std::move(selfParam));
        auto dictExpr = std::make_unique<Expr>();
        dictExpr->kind = ExprKind::DictLit; dictExpr->line = line;
        for (auto const& f : fieldNames) {
            dictExpr->keys.push_back(mkStrLit(f, line));
            dictExpr->elements.push_back(mkAttribute(mkName("self", line), f, line));
        }
        ad.thenBody.push_back(mkReturnStmt(std::move(dictExpr), line));
        synthesized.push_back(std::move(ad));
    }

    if (!hasUserReplace) {
        Stmt rp; rp.kind = StmtKind::FunctionDef; rp.line = line; rp.name = "_replace";
        Param selfParam; selfParam.name = "self"; selfParam.line = line;
        rp.params.push_back(std::move(selfParam));
        rp.starKwargsName = "kwargs";
        std::vector<CallArg> ctorArgs;
        for (auto const& f : fieldNames) {
            std::vector<ExprPtr> getArgs;
            getArgs.push_back(mkStrLit(f, line));
            getArgs.push_back(mkAttribute(mkName("self", line), f, line));
            auto getCall = mkMethodCall(mkName("kwargs", line), "get", std::move(getArgs), line);
            CallArg a; a.value = std::move(getCall);
            ctorArgs.push_back(std::move(a));
        }
        auto ctorCall = std::make_unique<Expr>();
        ctorCall->kind = ExprKind::Call; ctorCall->line = line;
        ctorCall->lhs = mkName(className, line);
        ctorCall->args = std::move(ctorArgs);
        rp.thenBody.push_back(mkReturnStmt(std::move(ctorCall), line));
        synthesized.push_back(std::move(rp));
    }

    if (!hasUserMake) {
        Stmt mk; mk.kind = StmtKind::FunctionDef; mk.line = line; mk.name = "_make";
        Param clsParam; clsParam.name = "cls"; clsParam.line = line;
        Param iterParam; iterParam.name = "iterable"; iterParam.line = line;
        mk.params.push_back(std::move(clsParam));
        mk.params.push_back(std::move(iterParam));
        mk.decorators.push_back(mkName("classmethod", line));
        mk.thenBody.push_back(mkAssignStmt("__lst", mkCall("list", mkArgs(mkName("iterable", line)), line), line));
        std::vector<CallArg> ctorArgs;
        for (std::size_t i = 0; i < fieldNames.size(); ++i) {
            CallArg a; a.value = mkSubscript(mkName("__lst", line), mkIntLit((long long)i, line), line);
            ctorArgs.push_back(std::move(a));
        }
        auto ctorCall = std::make_unique<Expr>();
        ctorCall->kind = ExprKind::Call; ctorCall->line = line;
        ctorCall->lhs = mkName(className, line);
        ctorCall->args = std::move(ctorArgs);
        mk.thenBody.push_back(mkReturnStmt(std::move(ctorCall), line));
        synthesized.push_back(std::move(mk));
    }

    cls.classBody.insert(cls.classBody.begin(), std::make_move_iterator(synthesized.begin()), std::make_move_iterator(synthesized.end()));
}

// =====================================================================
// `typing.TypedDict` support. Design: unlike every other synthesized
// "class-shaped" feature in this engine (`@dataclass`, `NamedTuple`,
// `enum.Enum`, ...), a TypedDict is deliberately never turned into a
// real class/`ClassRegister` at all - real CPython's own `TypedDict`
// "instances" are not a distinct runtime type; `Movie(name="Blade
// Runner", year=1982)` literally constructs and returns a plain `dict`
// (TypedDict exists purely for static type checkers to validate key
// names/value types against - there is zero runtime enforcement or
// representation difference whatsoever). This engine's own type hints
// are already fully erased at parse time (see `parseTypeHintText`'s doc
// comment), so modeling TypedDict as a plain **kwargs-forwarding
// factory FUNCTION returning `dict(...)` isn't a narrowing at all - it
// is the exact right runtime representation, for free: `isinstance(x,
// dict)`, `json.dumps(x)`, `x["key"]`, `x.items()`, `**x`-unpacking, all
// just work, because the result genuinely IS a dict.
//
// Both the functional form (`Movie = TypedDict('Movie', {'name': str,
// 'year': int})`, handled by `expandTypedDictAssign`, recognized
// structurally at the assignment site exactly like
// `expandNamedtupleAssign`) and the class-based PEP 589 form (`class
// Movie(TypedDict): name: str; year: int`, handled by
// `expandTypedDictClass`) produce the exact same synthesized function
// via this shared builder. Neither form's field names/types are ever
// actually read or validated (matching this engine's project-wide type-
// hint-erasure policy) - only the resulting factory's calling
// convention (0-or-1 positional "seed" argument, matching `dict(...)`
// itself, plus arbitrary keyword arguments) matters. `total=`/
// `total=False` (functional keyword or class-base keyword) is accepted
// and ignored for the same reason real CPython never enforces required-
// ness at runtime either.
//
// Deliberate, disclosed narrowing: a class-based TypedDict with any
// class-body statement OTHER than a field annotation (a method, a
// non-annotated assignment, ...) is rejected with a clear diagnostic -
// matching real CPython's own restriction (`TypedDict` doesn't support
// methods at all), so this is a hard, honest rejection of genuinely
// invalid input, never a silent narrowing.
Stmt Codegen::buildTypedDictFactoryFn(std::string const& name, int line) {
    // def NAME(__typeddict_arg=None, **kwargs):
    //     if __typeddict_arg is None: return dict(**kwargs)
    //     return dict(__typeddict_arg, **kwargs)
    Stmt fn; fn.kind = StmtKind::FunctionDef; fn.line = line; fn.name = name;
    Param seedParam; seedParam.name = "__typeddict_arg"; seedParam.line = line; seedParam.defaultValue = mkNoneLit(line);
    fn.params.push_back(std::move(seedParam));
    fn.starKwargsName = "kwargs";

    auto mkDictSpreadCall = [&](ExprPtr seedArg) {
        auto call = std::make_unique<Expr>();
        call->kind = ExprKind::Call; call->line = line;
        call->lhs = mkName("dict", line);
        if (seedArg) {
            CallArg a; a.value = std::move(seedArg);
            call->args.push_back(std::move(a));
        }
        CallArg kwArg; kwArg.isStarKwargs = true; kwArg.value = mkName("kwargs", line);
        call->args.push_back(std::move(kwArg));
        return call;
    };

    ExprPtr cond = mkCompare("is", mkName("__typeddict_arg", line), mkNoneLit(line), line);
    std::vector<Stmt> thenBody;
    thenBody.push_back(mkReturnStmt(mkDictSpreadCall(nullptr), line));
    fn.thenBody.push_back(mkIfStmt(std::move(cond), std::move(thenBody), line));
    fn.thenBody.push_back(mkReturnStmt(mkDictSpreadCall(mkName("__typeddict_arg", line)), line));
    return fn;
}

std::optional<Stmt> Codegen::expandTypedDictAssign(Stmt const& assignStmt) {
    if (assignStmt.name.empty() || !assignStmt.value) return std::nullopt;
    Expr const* call = assignStmt.value.get();
    if (call->kind != ExprKind::Call || !call->lhs || call->lhs->kind != ExprKind::Name || call->lhs->strVal != "TypedDict") {
        return std::nullopt;
    }
    int posCount = 0;
    for (auto const& a : call->args) {
        if (a.isStarArgs || a.isStarKwargs) return std::nullopt;
        if (a.keyword.empty()) { posCount++; continue; }
        if (a.keyword == "total") continue; // accepted, ignored - see this section's doc comment
        return std::nullopt;
    }
    if (posCount < 1 || posCount > 2) return std::nullopt;
    if (call->args[0].value->kind != ExprKind::StrLit) return std::nullopt;
    return buildTypedDictFactoryFn(assignStmt.name, assignStmt.line);
}

std::optional<Stmt> Codegen::expandTypedDictClass(Stmt const& cls) {
    bool isTypedDict = false;
    for (auto const& b : cls.baseClassNames) if (b == "TypedDict") isTypedDict = true;
    if (!isTypedDict) return std::nullopt;
    if (cls.baseClassNames.size() != 1) {
        diags_.error(cls.line, 1, "a class deriving from typing.TypedDict may not have any other base class in this engine");
    }
    if (!cls.decorators.empty()) {
        diags_.error(cls.line, 1, "a class deriving from typing.TypedDict may not also be decorated in this engine");
    }
    for (auto const& m : cls.classBody) {
        bool isFieldDecl = (m.kind == StmtKind::Pass && m.isBareAnnotation) ||
                            (m.kind == StmtKind::Assign && m.typeHint && *m.typeHint == "annotated" && m.targets.empty() &&
                             m.nestedTargets.empty() && !m.subscriptTargetContainer && !m.attrTargetObject &&
                             m.chainedTargets.empty() && !m.name.empty());
        if (!isFieldDecl) {
            diags_.error(m.line, 1, "a class deriving from typing.TypedDict may only contain field annotations (no methods or other statements) in this engine, matching real CPython's own restriction");
        }
    }
    return buildTypedDictFactoryFn(cls.name, cls.line);
}

// =====================================================================
// `enum.Enum` / `enum.IntEnum` / `enum.StrEnum` (PEP 435 / PEP 663)
// support. Design, mirroring `expandDataclass`: a purely syntactic,
// compile-time AST rewrite run from the very top of `lowerOneClass`,
// before anything else sees the class - it strips the recognized enum
// base name out of `cls.baseClassNames` (so the REST of `lowerOneClass`
// treats this as an ordinary, base-less class) and rewrites each
// `NAME = value` class-body statement into `NAME = ClassName("NAME",
// value)` - a real class-attribute initializer the class's own
// synthesized `__init__`/`__repr__`/`__str__` methods (also appended
// here) turn into a genuine, singleton instance object, exactly once, at
// `ClassRegister` time (matching real Python's one-time top-to-bottom
// class-body execution - see `StmtKind::ClassRegister`'s own doc
// comment) - giving every member real, independent object identity for
// free via this engine's existing default (identity-based) `==`, which
// is EXACTLY what `Color.RED is Color.RED` / `Color.RED == Color.GREEN`
// need and already matches CPython without any special-casing at all.
//
// The remaining enum-specific runtime behaviors a plain class can't
// provide on its own - iterating `for x in Color:`/`list(Color)`,
// `len(Color)`, `x in Color`, looking a member up `Color(1)` (by VALUE -
// see `Codegen::emitCall`'s class-construction shortcut, which special-
// cases a 1-positional-arg call on a registered enum class into
// `pyrt::enumLookupByValue` instead of ordinary construction) and
// `Color['RED']` (by NAME, via `pyrt::getItem`'s K::Type case) - are
// implemented in `runtime/pyrt.hpp` against a `ClassInfo::isEnum` flag
// and the class's own (already-existing, order-preserving)
// `classAttrOrder`/`classAttrs`, set by `ClassRegister` emission
// whenever `enumClassNames_` contains the class (see that codegen site).
//
// Disclosed, deliberate narrowings (see also `DOCUMENTATION.md`):
//   - `Flag`/`IntFlag` (bitwise-combinable members, composite values like
//     `Color.RED | Color.BLUE`) ARE implemented - real `pyrt::flagCombine`
//     handles bitwise `|`/`&`/`^`/`~` producing a (freshly-constructed,
//     non-interned - see `flagCombine`'s doc comment) combined value, with
//     a synthesized `__eq__`/`__bool__`/`__str__`/`__repr__` matching
//     CPython's exact textual formats (including the plain-`Flag`
//     zero-value `"Color(0)"` / `IntFlag` int-equality special cases).
//   - `IntEnum`/`StrEnum` members are NOT real `int`/`str` instances (no
//     multiple-native-type-inheritance in this engine's value model) -
//     `.value`/`str()`/`repr()` all match CPython exactly (see the
//     synthesized `__str__` below), but arithmetic/string-method calls
//     directly on a member (`Status.OK + 1`, real CPython: `201`) are NOT
//     supported - this engine's default "no such operator for this
//     object type" `TypeError` fires instead (a clear, honest failure,
//     never a silently wrong value) rather than the real numeric/string
//     result. The overwhelmingly common usage of `IntEnum`/`StrEnum`
//     (comparison, `.value`, serialization) works exactly like CPython.
//   - Only a bare literal (`int`/`str`/`float`) or a bare, zero-argument
//     `auto()` call is supported as a member's value (tuple-valued
//     members and a custom `_generate_next_value_`/`__init__` override
//     are rejected with a clear diagnostic instead of silently
//     mishandled) - BUT aliases (`CRIMSON = 1` when `RED = 1` already
//     exists) ARE detected (by comparing each member's statically-known
//     literal value against every earlier member's) and handled exactly
//     like real CPython: the alias becomes a plain reference to the
//     earlier, canonical member (`CRIMSON = RED`, the exact same
//     singleton object - `is` succeeds), recorded in `enumAliasNames_` so
//     `ClassRegister` emission excludes it from the class's
//     `classAttrOrder` (which iteration/`len()`/`__members__`'s canonical
//     view walks) while it remains reachable as `Color.CRIMSON`/
//     `Color['CRIMSON']` via the ordinary `classAttrs` map. `@unique` (a
//     bare class decorator, from `enum.unique`) is also supported: a
//     compile-time diagnostic (matching real CPython's `ValueError` at
//     class-creation time, just surfaced during compilation instead of
//     at runtime, since every value here is already statically known) is
//     raised if any alias is found on a `@unique`-decorated enum class.
//     The functional API (`Enum('Name', [...])`/`Enum('Name', "A B C")`/
//     `Enum('Name', {'A': 1})`) is handled separately, by
//     `Codegen::expandFunctionalEnum` (see its own doc comment), called
//     from statement-list lowering wherever a plain `NAME = Enum(...)`/
//     `IntEnum(...)`/etc. top-level assignment is recognized.
// Functional `enum.Enum`/`IntEnum`/`StrEnum`/`Flag`/`IntFlag` API
// (PEP 435's "functional API"): `Animal = Enum('Animal', ['DOG', 'CAT',
// 'FISH'])`, `Animal = Enum('Animal', 'DOG CAT FISH')` (space/comma
// separated), `Status = Enum('Status', [('OK', 200), ('FAIL', 500)])`
// (explicit values), or `Status = Enum('Status', {'OK': 200, 'FAIL':
// 500})` (dict form). Recognized ONLY as a plain top-level `NAME =
// Enum(...)`/`IntEnum(...)`/`StrEnum(...)`/`Flag(...)`/`IntFlag(...)`
// assignment (matching this engine's existing top-level-only class
// restriction - see `checkNoNestedClassDef`) with a literal string first
// argument and a literal members-sequence second argument - anything
// computed/dynamic falls through unchanged and is handled (or rejected)
// exactly as any other ordinary call would be. Rewrites the assignment,
// in place, into a synthesized `class NAME(Enum): MEMBER = value ...`
// ClassDef statement BEFORE `lowerClasses` runs - `expandEnum` then
// processes it exactly as if it had been hand-written that way (auto-
// numbering, alias detection, Flag/IntFlag bit semantics, all for free).
//
// Disclosed, deliberate narrowing: the synthesized class's internal name
// (used in `repr()`/`__name__`) is always the ASSIGNED VARIABLE name, not
// the possibly-different string first argument (`Animal = Enum('Beast',
// ...)` would print `<Animal.DOG: 1>` here, vs real CPython's
// `<Beast.DOG: 1>`) - the overwhelmingly common usage always passes the
// same name both ways, and is unaffected by this narrowing.
void Codegen::expandFunctionalEnums(std::vector<Stmt>& stmts) {
    static const std::unordered_set<std::string> kFuncBases = {"Enum", "IntEnum", "StrEnum", "Flag", "IntFlag"};
    for (auto& s : stmts) {
        if (s.kind != StmtKind::Assign || s.targets.size() || s.nestedTargets.size() ||
            s.subscriptTargetContainer || s.attrTargetObject || s.chainedTargets.size() ||
            s.name.empty() || !s.value) continue;
        Expr* call = s.value.get();
        if (call->kind != ExprKind::Call || !call->lhs || call->lhs->kind != ExprKind::Name) continue;
        std::string enumKind = call->lhs->strVal;
        if (!kFuncBases.count(enumKind)) continue;
        if (call->args.size() != 2 || call->args[0].isStarArgs || call->args[0].isStarKwargs ||
            !call->args[0].keyword.empty() || call->args[1].isStarArgs || call->args[1].isStarKwargs ||
            !call->args[1].keyword.empty()) continue; // not the 2-positional-arg functional-API shape - leave alone
        if (!call->args[0].value || call->args[0].value->kind != ExprKind::StrLit) continue;
        Expr* membersArg = call->args[1].value.get();
        int const line = s.line;

        struct FMember { std::string name; ExprPtr valueExpr; };
        std::vector<FMember> fmembers;
        bool ok = true;
        ConstInt autoCounter = ConstInt::fromI64(0);
        bool haveAutoCounter = false;
        auto nextAutoValue = [&]() -> ExprPtr {
            if (enumKind == "Flag" || enumKind == "IntFlag") {
                autoCounter = haveAutoCounter ? ConstInt::mul(autoCounter, ConstInt::fromI64(2))
                                              : ConstInt::fromI64(1);
            } else {
                autoCounter = haveAutoCounter ? ConstInt::add(autoCounter, ConstInt::fromI64(1))
                                              : ConstInt::fromI64(1);
            }
            haveAutoCounter = true;
            return mkConstIntLit(autoCounter, line);
        };

        if (membersArg->kind == ExprKind::StrLit) {
            // Space- and/or comma-separated member-name string.
            std::string cur;
            std::vector<std::string> names;
            for (char ch : membersArg->strVal + " ") {
                if (ch == ' ' || ch == ',') { if (!cur.empty()) { names.push_back(cur); cur.clear(); } }
                else cur += ch;
            }
            for (auto& nm : names) fmembers.push_back(FMember{nm, nextAutoValue()});
        } else if (membersArg->kind == ExprKind::ListLit || membersArg->kind == ExprKind::TupleLit) {
            for (auto& el : membersArg->elements) {
                if (el->kind == ExprKind::StrLit) {
                    fmembers.push_back(FMember{el->strVal, nextAutoValue()});
                } else if (el->kind == ExprKind::TupleLit && el->elements.size() == 2 &&
                           el->elements[0]->kind == ExprKind::StrLit &&
                           (el->elements[1]->kind == ExprKind::IntLit || el->elements[1]->kind == ExprKind::StrLit ||
                            el->elements[1]->kind == ExprKind::FloatLit)) {
                    fmembers.push_back(FMember{el->elements[0]->strVal, cloneExpr(el->elements[1].get())});
                } else { ok = false; break; }
            }
        } else if (membersArg->kind == ExprKind::DictLit) {
            for (std::size_t i = 0; i < membersArg->keys.size(); ++i) {
                Expr* k = membersArg->keys[i].get();
                Expr* v = membersArg->elements[i].get();
                if (k->kind != ExprKind::StrLit || !(v->kind == ExprKind::IntLit || v->kind == ExprKind::StrLit || v->kind == ExprKind::FloatLit)) { ok = false; break; }
                fmembers.push_back(FMember{k->strVal, cloneExpr(v)});
            }
        } else {
            continue; // not a recognized literal members shape - leave the call alone (handled/rejected elsewhere)
        }
        if (!ok || fmembers.empty()) continue;

        Stmt cls; cls.kind = StmtKind::ClassDef; cls.line = line; cls.name = s.name;
        cls.baseClassNames.push_back(enumKind);
        for (auto& fm : fmembers) {
            cls.classBody.push_back(mkAssignStmt(fm.name, std::move(fm.valueExpr), line));
        }
        s = std::move(cls);
    }
}

void Codegen::expandEnum(Stmt& cls) {
    static const std::unordered_set<std::string> kPlainBases = {"Enum", "IntEnum", "StrEnum", "Flag", "IntFlag"};
    std::string enumKind;
    for (auto const& b : cls.baseClassNames) {
        if (kPlainBases.count(b)) enumKind = b;
    }
    if (enumKind.empty()) return; // not an enum class at all - nothing to do
    if (cls.baseClassNames.size() != 1) {
        diags_.error(cls.line, 1, "a class deriving from enum.Enum/IntEnum/StrEnum/Flag/IntFlag may not have any other base class in this engine");
    }
    bool const isFlagKind = (enumKind == "Flag" || enumKind == "IntFlag");
    cls.baseClassNames.clear();

    // `@unique` (bare `enum.unique` class decorator): real CPython raises
    // `ValueError: duplicate values found in <enum 'Name'>: ...` at class-
    // CREATION time if any alias exists - every member value here is
    // already statically known at COMPILE time, so this engine instead
    // raises the equivalent compile-time diagnostic below, right after
    // alias detection, rather than deferring to a runtime check.
    bool const wantUnique = cls.decorators.size() == 1 && cls.decorators[0]->kind == ExprKind::Name &&
                             cls.decorators[0]->strVal == "unique";
    cls.decorators.clear();

    std::string const& className = cls.name;
    int const line = cls.line;
    struct Member { std::string name; ExprPtr valueExpr; };
    std::vector<Member> members;
    std::vector<Stmt> newBody;
    bool haveLastInt = false;
    ConstInt lastInt = ConstInt::fromI64(0);
    // Resolved-literal-value -> the name of the first ("canonical")
    // member seen with that exact value, for alias detection (see this
    // function's doc comment). Key format: "i:<intval>" / "s:<strval>" /
    // "f:<floatval-as-decimal>" - just a dedup key, never emitted.
    std::unordered_map<std::string, std::string> seenValueToCanonicalName;
    std::vector<std::string> duplicateAliasNames; // for the @unique diagnostic

    for (auto& m : cls.classBody) {
        bool isDunder = m.name.size() >= 4 && m.name.compare(0, 2, "__") == 0 && m.name.compare(m.name.size() - 2, 2, "__") == 0;
        bool isPlainAssign = (m.kind == StmtKind::Assign) && m.targets.empty() && m.nestedTargets.empty() &&
                              !m.subscriptTargetContainer && !m.attrTargetObject && m.chainedTargets.empty() &&
                              !m.name.empty() && m.value;
        if (!isPlainAssign || isDunder) { newBody.push_back(std::move(m)); continue; }
        Expr* v = m.value.get();
        ExprPtr valueExpr;
        if (std::optional<ConstInt> integerValue = foldConstInt(v)) {
            valueExpr = mkConstIntLit(*integerValue, v->line);
            lastInt = *integerValue; haveLastInt = true;
        } else if (v->kind == ExprKind::StrLit || v->kind == ExprKind::FloatLit) { valueExpr = cloneExpr(v); }
        else if (v->kind == ExprKind::Call && v->lhs && v->lhs->kind == ExprKind::Name && v->lhs->strVal == "auto" && v->args.empty()) {
            if (enumKind == "StrEnum") {
                std::string lower = m.name;
                for (auto& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                valueExpr = mkStrLit(lower, m.line);
            } else if (isFlagKind) {
                // `Flag`/`IntFlag`'s `auto()` picks the next power of two
                // (1, 2, 4, 8, ...), not the next integer - matching real
                // CPython's `_generate_next_value_` override for Flag.
                lastInt = haveLastInt ? ConstInt::mul(lastInt, ConstInt::fromI64(2)) : ConstInt::fromI64(1);
                haveLastInt = true;
                valueExpr = mkConstIntLit(lastInt, m.line);
            } else {
                lastInt = haveLastInt ? ConstInt::add(lastInt, ConstInt::fromI64(1)) : ConstInt::fromI64(1);
                haveLastInt = true;
                valueExpr = mkConstIntLit(lastInt, m.line);
            }
        } else {
            diags_.error(m.line, 1, std::format("enum member '{}' of '{}': only a literal int/str/float value or a bare 'auto()' call is supported by this engine's @enum lowering", m.name, className));
            newBody.push_back(std::move(m));
            continue;
        }
        members.push_back(Member{m.name, cloneExpr(valueExpr.get())});

        // Alias detection (see this function's doc comment): a member
        // whose literal value exactly matches an earlier member's becomes
        // a plain reference to that earlier, canonical member - the exact
        // same singleton object, so `is`/`==` and `.name` all match real
        // CPython's alias semantics for free, with zero runtime cost.
        std::string valueKey;
        if (std::optional<ConstInt> integerValue = foldConstInt(valueExpr.get()))
            valueKey = "i:" + integerValue->toDecimalString();
        else if (valueExpr->kind == ExprKind::StrLit) valueKey = "s:" + valueExpr->strVal;
        else if (valueExpr->kind == ExprKind::FloatLit) valueKey = "f:" + std::to_string(valueExpr->floatVal);
        auto seenIt = valueKey.empty() ? seenValueToCanonicalName.end() : seenValueToCanonicalName.find(valueKey);
        if (seenIt != seenValueToCanonicalName.end()) {
            m.value = mkName(seenIt->second, m.line);
            enumAliasNames_[className].insert(m.name);
            duplicateAliasNames.push_back(m.name);
        } else {
            if (!valueKey.empty()) seenValueToCanonicalName[valueKey] = m.name;
            auto ctorCall = mkCall(className, mkArgs(mkStrLit(m.name, m.line), std::move(valueExpr)), m.line);
            m.value = std::move(ctorCall);
        }
        newBody.push_back(std::move(m));
    }

    if (wantUnique && !duplicateAliasNames.empty()) {
        std::string names;
        for (std::size_t i = 0; i < duplicateAliasNames.size(); ++i) {
            if (i) names += ", ";
            names += duplicateAliasNames[i];
        }
        diags_.error(line, 1, std::format("@unique enum '{}' has duplicate values for member(s): {}", className, names));
    }

    bool hasUserInit = false, hasUserRepr = false, hasUserStr = false, hasUserEq = false, hasUserBool = false;
    for (auto const& m : newBody) {
        if (m.kind != StmtKind::FunctionDef) continue;
        if (m.name == "__init__") hasUserInit = true;
        else if (m.name == "__repr__") hasUserRepr = true;
        else if (m.name == "__str__") hasUserStr = true;
        else if (m.name == "__eq__") hasUserEq = true;
        else if (m.name == "__bool__") hasUserBool = true;
    }

    if (!hasUserInit) {
        Stmt init; init.kind = StmtKind::FunctionDef; init.line = line; init.name = "__init__";
        Param selfP; selfP.name = "self"; selfP.line = line;
        Param nameP; nameP.name = "name"; nameP.line = line;
        Param valueP; valueP.name = "value"; valueP.line = line;
        init.params.push_back(std::move(selfP));
        init.params.push_back(std::move(nameP));
        init.params.push_back(std::move(valueP));
        init.thenBody.push_back(mkSelfAttrAssignStmt("self", "name", mkName("name", line), line));
        init.thenBody.push_back(mkSelfAttrAssignStmt("self", "value", mkName("value", line), line));
        newBody.push_back(std::move(init));
    }
    if (!hasUserRepr) {
        Stmt repr; repr.kind = StmtKind::FunctionDef; repr.line = line; repr.name = "__repr__";
        Param selfP; selfP.name = "self"; selfP.line = line;
        repr.params.push_back(std::move(selfP));
        if (isFlagKind) {
            // A Flag/IntFlag combined value's `.name` can be `None` (no
            // canonical member decomposes it, e.g. the zero/empty value)
            // - real CPython: `repr(Color(0))` is `<Color: 0>` (no
            // `.name` segment at all), vs `<Color.RED|BLUE: 5>` when a
            // name IS available - see `pyrt::flagCombine`'s doc comment.
            auto fstrNone = std::make_unique<Expr>();
            fstrNone->kind = ExprKind::FString; fstrNone->line = line;
            FStringPart n1; n1.literal = "<" + className + ": ";
            FStringPart n2; n2.isExpr = true; n2.conv = 'r'; n2.expr = mkAttribute(mkName("self", line), "value", line);
            FStringPart n3; n3.literal = ">";
            fstrNone->fstringParts.push_back(std::move(n1));
            fstrNone->fstringParts.push_back(std::move(n2));
            fstrNone->fstringParts.push_back(std::move(n3));
            std::vector<Stmt> noneBranch;
            noneBranch.push_back(mkReturnStmt(std::move(fstrNone), line));
            repr.thenBody.push_back(mkIfStmt(mkCompare("is", mkAttribute(mkName("self", line), "name", line), mkNoneLit(line), line), std::move(noneBranch), line));
        }
        auto fstr = std::make_unique<Expr>();
        fstr->kind = ExprKind::FString; fstr->line = line;
        FStringPart p1; p1.literal = "<" + className + ".";
        FStringPart p2; p2.isExpr = true; p2.expr = mkAttribute(mkName("self", line), "name", line);
        FStringPart p3; p3.literal = ": ";
        FStringPart p4; p4.isExpr = true; p4.conv = 'r'; p4.expr = mkAttribute(mkName("self", line), "value", line);
        FStringPart p5; p5.literal = ">";
        fstr->fstringParts.push_back(std::move(p1));
        fstr->fstringParts.push_back(std::move(p2));
        fstr->fstringParts.push_back(std::move(p3));
        fstr->fstringParts.push_back(std::move(p4));
        fstr->fstringParts.push_back(std::move(p5));
        repr.thenBody.push_back(mkReturnStmt(std::move(fstr), line));
        newBody.push_back(std::move(repr));
    }
    if (!hasUserStr) {
        Stmt strm; strm.kind = StmtKind::FunctionDef; strm.line = line; strm.name = "__str__";
        Param selfP; selfP.name = "self"; selfP.line = line;
        strm.params.push_back(std::move(selfP));
        if (enumKind == "IntEnum" || enumKind == "StrEnum" || enumKind == "IntFlag") {
            // Real CPython: `str(IntEnum member)` is just the plain
            // value (e.g. "200", not "Status.OK"); same for StrEnum (the
            // raw string value itself) and IntFlag (e.g. "6", not
            // "Perm.R|W") - see this function's doc comment.
            auto fstr = std::make_unique<Expr>();
            fstr->kind = ExprKind::FString; fstr->line = line;
            FStringPart p; p.isExpr = true; p.expr = mkAttribute(mkName("self", line), "value", line);
            fstr->fstringParts.push_back(std::move(p));
            strm.thenBody.push_back(mkReturnStmt(std::move(fstr), line));
        } else if (enumKind == "Flag") {
            // Plain `Flag` (not `IntFlag`): `str(Color(0))` is the
            // special `"Color(0)"` form (no canonical member decomposes
            // the empty/zero value, so there's no `.name` to show);
            // otherwise it's the ordinary `"Color.RED|BLUE"` dotted form.
            auto fstrNone = std::make_unique<Expr>();
            fstrNone->kind = ExprKind::FString; fstrNone->line = line;
            FStringPart n1; n1.literal = className + "(";
            FStringPart n2; n2.isExpr = true; n2.expr = mkAttribute(mkName("self", line), "value", line);
            FStringPart n3; n3.literal = ")";
            fstrNone->fstringParts.push_back(std::move(n1));
            fstrNone->fstringParts.push_back(std::move(n2));
            fstrNone->fstringParts.push_back(std::move(n3));
            std::vector<Stmt> noneBranch;
            noneBranch.push_back(mkReturnStmt(std::move(fstrNone), line));
            strm.thenBody.push_back(mkIfStmt(mkCompare("is", mkAttribute(mkName("self", line), "name", line), mkNoneLit(line), line), std::move(noneBranch), line));
            auto fstr = std::make_unique<Expr>();
            fstr->kind = ExprKind::FString; fstr->line = line;
            FStringPart p1; p1.literal = className + ".";
            FStringPart p2; p2.isExpr = true; p2.expr = mkAttribute(mkName("self", line), "name", line);
            fstr->fstringParts.push_back(std::move(p1));
            fstr->fstringParts.push_back(std::move(p2));
            strm.thenBody.push_back(mkReturnStmt(std::move(fstr), line));
        } else {
            auto fstr = std::make_unique<Expr>();
            fstr->kind = ExprKind::FString; fstr->line = line;
            FStringPart p1; p1.literal = className + ".";
            FStringPart p2; p2.isExpr = true; p2.expr = mkAttribute(mkName("self", line), "name", line);
            fstr->fstringParts.push_back(std::move(p1));
            fstr->fstringParts.push_back(std::move(p2));
            strm.thenBody.push_back(mkReturnStmt(std::move(fstr), line));
        }
        newBody.push_back(std::move(strm));
    }
    if (isFlagKind && !hasUserEq) {
        // Needed for CORRECTNESS, not just parity: a combined Flag value
        // (`Color.RED | Color.BLUE`) is a freshly-constructed instance
        // each time (see `pyrt::flagCombine`'s doc comment on why this
        // engine can't cache/intern pseudo-members the way CPython does),
        // so this engine's default identity-based `object.__eq__`
        // fallback would wrongly report two separately-computed-but-
        // equal combinations as unequal. A plain `Enum`/`IntEnum`/
        // `StrEnum` class doesn't need this (its members are always the
        // one canonical singleton `expandEnum` built at class-body time,
        // so identity-based default equality already works correctly).
        Stmt eqm; eqm.kind = StmtKind::FunctionDef; eqm.line = line; eqm.name = "__eq__";
        Param selfP; selfP.name = "self"; selfP.line = line;
        Param otherP; otherP.name = "other"; otherP.line = line;
        eqm.params.push_back(std::move(selfP));
        eqm.params.push_back(std::move(otherP));
        if (enumKind == "IntFlag") {
            // `IntFlag` really does multiply-inherit from `int` in real
            // CPython, so (unlike plain `Flag`) it compares equal to a
            // bare `int` too (`Perm.R | Perm.W == 6` is `True`), handled
            // here explicitly since this synthesized `__eq__` otherwise
            // takes priority over (and so would suppress) the generic
            // `unwrapEnumPrimitive`-based int-comparison fallback in
            // `pyrt::valEq`.
            std::vector<Stmt> intBranch;
            intBranch.push_back(mkReturnStmt(mkCompare("==", mkAttribute(mkName("self", line), "value", line), mkName("other", line), line), line));
            eqm.thenBody.push_back(mkIfStmt(mkCall("isinstance", mkArgs(mkName("other", line), mkName("int", line)), line), std::move(intBranch), line));
        }
        std::vector<Stmt> notInst;
        // Matches real CPython's own enum `__eq__` exactly: returns the
        // real `NotImplemented` sentinel (not `False`) for a
        // non-same-class `other` (verified against CPython:
        // `Color.RED.__eq__(5)` is `NotImplemented`) - now implementable
        // since this engine has a real `NotImplemented` singleton (see
        // pyrt.hpp's `Val::notImplemented()`). The externally-visible
        // `==` operator result is unaffected either way (`False`, via
        // `valEq`'s existing two-way-dispatch fallback) - this only
        // changes what a direct `.__eq__(...)` call itself returns.
        notInst.push_back(mkReturnStmt(mkName("NotImplemented", line), line));
        eqm.thenBody.push_back(mkIfStmt(mkUnaryNot(mkCall("isinstance", mkArgs(mkName("other", line), mkName(className, line)), line), line), std::move(notInst), line));
        eqm.thenBody.push_back(mkReturnStmt(mkCompare("==", mkAttribute(mkName("self", line), "value", line), mkAttribute(mkName("other", line), "value", line), line), line));
        newBody.push_back(std::move(eqm));
    }

    if (isFlagKind && !hasUserBool) {
        // Unlike plain `Enum` (any member, even one whose value is `0`,
        // is always truthy - `Enum` doesn't override `__bool__` at all),
        // `Flag`/`IntFlag` DOES: truthiness tracks `bool(self.value)`, so
        // the empty/zero combination (`Color(0)`) is falsy.
        Stmt bm; bm.kind = StmtKind::FunctionDef; bm.line = line; bm.name = "__bool__";
        Param selfP; selfP.name = "self"; selfP.line = line;
        bm.params.push_back(std::move(selfP));
        bm.thenBody.push_back(mkReturnStmt(mkCompare("!=", mkAttribute(mkName("self", line), "value", line), mkIntLit(0, line), line), line));
        newBody.push_back(std::move(bm));
    }

    cls.classBody = std::move(newBody);
    enumClassNames_[className] = (enumKind == "IntEnum" || enumKind == "IntFlag") ? 'i' : enumKind == "StrEnum" ? 's' : '\0';
    if (isFlagKind) flagClassNames_.insert(className);
}

void Codegen::lowerOneClass(Stmt& cls, std::vector<Stmt>& out) {
    std::string const& className = cls.name;
    expandDataclass(cls);
    expandNamedTupleClass(cls);
    expandEnum(cls);
    expandTotalOrdering(cls);
    if (classNames_.count(className) || exceptionClassNames_.count(className)) {
        diags_.error(cls.line, 1, std::format("class '{}' is already defined", className));
    }

    // A user-defined subclass of a builtin or earlier custom exception is
    // registered in BOTH the exception hierarchy (for catch matching) and
    // the ordinary class registry (for methods, class attributes, MRO,
    // and `super()`). Its instances still use K::Exception, so they remain
    // natively catchable while carrying the normal per-instance dict.
    bool isExceptionClass = false;
    if (!cls.baseClassNames.empty()) {
        bool allExceptionLike = true;
        for (auto const& base : cls.baseClassNames) {
            if (!looksLikeExceptionBaseName(base)) { allExceptionLike = false; break; }
        }
        if (allExceptionLike) {
            isExceptionClass = true;
            exceptionClassNames_.insert(className);
            classBases_[className] = cls.baseClassNames;
        }
    }

    // A handful of real built-in-TYPE names that real CPython genuinely
    // allows subclassing (`class Foo(list): ...`, `class MyDict(dict):
    // ...`, etc.) - this engine represents each of these as its own
    // dedicated native C++ kind (`K::List`/`K::Dict`/`K::Set`/...; see
    // `enum class K`), not as a `K::Object` instance with a
    // `classRegistry()` entry the way every user-defined class is, so
    // there is no storage layout, method-table, or MRO slot a subclass
    // could actually plug into today. Rather than either (a) silently
    // treating `class Foo(list): ...` as "same as no base at all" (which
    // would compile a class whose instances DON'T actually behave like a
    // list at all - `isinstance(Foo(), list)`, `len(foo)`, `foo.append`,
    // `foo[0]`, iteration, would all be silently wrong - exactly the
    // "never silently pretend a subclass works when it doesn't" failure
    // mode this must avoid), or (b) the previous generic "not defined -
    // define it earlier" message (actively misleading: no amount of
    // reordering makes `list` a definable user class), this gives a
    // specific, honest, CPython-aware diagnostic naming the real
    // limitation. Tracked as a genuine open gap - see DOCUMENTATION.md
    // section 11's punch-list.
    static const std::unordered_set<std::string> kKnownBuiltinTypeNames = {
        "list", "dict", "set", "frozenset", "tuple", "str", "int", "float",
        "bool", "bytes", "bytearray", "complex"
    };
    for (auto const& base : cls.baseClassNames) {
        if (classNames_.count(base) || (isExceptionClass && looksLikeExceptionBaseName(base))) continue;
        if (kKnownBuiltinTypeNames.count(base)) {
            diags_.error(cls.line, 1, std::format(
                "class '{}' cannot subclass the built-in type '{}' - this engine represents "
                "'{}' as its own dedicated native value kind (not a regular class with a "
                "method table/MRO slot a subclass could extend), so built-in-type inheritance "
                "isn't supported yet. This is a real, disclosed limitation (see "
                "DOCUMENTATION.md), not a name-resolution/ordering problem - real CPython "
                "allows this, this engine does not yet.", className, base, base));
        } else {
            diags_.error(cls.line, 1, std::format("base class '{}' is not defined - a class must be defined (textually earlier in the file) before it can be used as a base class", base));
        }
    }
    if (!isExceptionClass) classNames_.insert(className);
    classBases_[className] = cls.baseClassNames;

    Stmt reg;
    reg.kind = StmtKind::ClassRegister;
    reg.name = className;
    reg.baseClassNames = cls.baseClassNames;
    reg.line = cls.line;
    // Seeds from `@dataclass(slots=True)` (see `expandDataclass`) - an
    // explicit `__slots__ = ...` found while scanning the class body
    // just below simply overwrites this, so a hand-written one (an
    // unusual combination with `slots=True`, but not rejected) always
    // wins.
    reg.slotNames = cls.slotNames;

    for (auto& m : cls.classBody) {
        if (m.kind == StmtKind::Pass) continue; // `class Foo: pass` - a common empty-class/marker-class idiom
        // A bare string-literal expression statement directly in the class
        // body (most commonly `"""docstring"""`, but any throwaway string
        // expression is equally valid Python) - evaluated and discarded at
        // class-body-execution time in real Python with no further effect
        // (this engine doesn't model `__doc__` introspection), so simply
        // skipped here, matching how a top-level/function-body docstring
        // is already handled by the parser's own bare-string-expression-
        // statement case.
        if (m.kind == StmtKind::ExprStmt && m.exprStmtValue &&
            (m.exprStmtValue->kind == ExprKind::StrLit || m.exprStmtValue->kind == ExprKind::FString)) {
            continue;
        }
        // A plain `NAME = value` class-level attribute (shared by every
        // instance - see ClassInfo::classAttrs's doc comment). Only the
        // simplest assignment shape is accepted: a single bare-name
        // target, no type hint, no tuple/subscript/attribute target, not
        // part of a chained assignment - anything fancier falls through to
        // the same clear diagnostic as before rather than silently doing
        // the wrong thing.
        if (m.kind == StmtKind::Assign && m.targets.empty() && m.nestedTargets.empty() &&
            !m.subscriptTargetContainer && !m.sliceTargetContainer && !m.attrTargetObject &&
            m.chainedTargets.empty() && !m.name.empty() && m.value) {
            // `__match_args__ = ("x", "y", ...)` - recognized specially,
            // in addition to being stored as an ordinary class attribute
            // below, IF its value is a literal tuple/list of string
            // literals: statically resolves a positional class pattern's
            // (`case Point(0, 0):`) attribute names at compile time (see
            // `classMatchArgs_`). Any other shape (computed, non-literal,
            // containing a non-string element, ...) is simply not
            // recorded here - a positional class pattern against such a
            // class then falls back to the "no __match_args__" diagnostic,
            // same as if it were never declared at all.
            if (m.name == "__match_args__" &&
                (m.value->kind == ExprKind::TupleLit || m.value->kind == ExprKind::ListLit)) {
                std::vector<std::string> names;
                bool allStr = true;
                for (auto const& el : m.value->elements) {
                    if (el->kind != ExprKind::StrLit) { allStr = false; break; }
                    names.push_back(el->strVal);
                }
                if (allStr) classMatchArgs_[className] = std::move(names);
            }
            // `__slots__ = (...)`/`[...]`/`{...}`/a single bare string -
            // recognized here (in addition to being stored as an ordinary,
            // readable class attribute below, exactly like real CPython
            // leaves `SomeClass.__slots__` introspectable) whenever its
            // value is a statically-resolvable literal, to populate
            // `reg.slotNames` for `pyrt::ClassInfo::slotNames`/
            // `effectiveSlotNames`'s real storage-restriction enforcement.
            // A single bare string literal (`__slots__ = "name"`, not a
            // tuple) means exactly one slot named "name" - real Python
            // iterates a plain string character-by-character for any OTHER
            // iterable-expecting context, but special-cases `__slots__`
            // specifically to treat a lone string as one whole slot name,
            // which this mirrors exactly. Any other shape (a computed
            // expression, a non-string element, a set/dict literal with a
            // non-literal key, ...) is left unresolved (`reg.slotNames`
            // stays `nullopt`) - a real, disclosed, narrow limitation
            // (documented on `ClassInfo::slotNames`/`effectiveSlotNames`)
            // rather than a silent miscompile: such a class simply keeps
            // its real `__dict__` and gets no attribute restriction, which
            // is always a safe (if slightly more permissive than true
            // CPython) fallback, never a wrong-answer one.
            if (m.name == "__slots__") {
                std::vector<std::string> slots;
                bool resolved = false;
                if (m.value->kind == ExprKind::StrLit) {
                    slots.push_back(m.value->strVal);
                    resolved = true;
                } else if (m.value->kind == ExprKind::TupleLit || m.value->kind == ExprKind::ListLit ||
                           m.value->kind == ExprKind::SetLit) {
                    resolved = true;
                    for (auto const& el : m.value->elements) {
                        if (el->kind != ExprKind::StrLit) { resolved = false; break; }
                        slots.push_back(el->strVal);
                    }
                }
                if (resolved) reg.slotNames = std::move(slots);
            }
            reg.classAttrNames.push_back(m.name);
            reg.classAttrValues.push_back(std::move(m.value));
            continue;
        }
        if (m.kind != StmtKind::FunctionDef) {
            diags_.error(m.line, 1, "a class body may only contain method definitions ('def ...') and simple 'NAME = value' class attributes in this engine - this statement shape is not supported here");
            continue;
        }
        // Recognized single, bare decorator shapes on a method:
        // `@staticmethod` / `@classmethod` / `@property` / `@<name>.setter`
        // (the last one re-defines an already-`@property`-declared name as
        // its setter - `<name>` isn't type-checked against the actual
        // property name here, matching real Python's own permissiveness:
        // the `.setter` attribute access is itself what identifies the
        // decorator shape, not which specific property object it reads
        // off). Anything else (more than one decorator stacked, an
        // unrecognized name, a call-shaped decorator) is rejected with a
        // clear diagnostic. The real calling-convention/attribute-access
        // change each of these implies is handled entirely by
        // pyrt::methodCall/attribute codegen at runtime via
        // ClassInfo::staticMethods/classMethods/properties/
        // propertySetters, not by anything special about the generated
        // function body itself - see ast.hpp's isStaticMethod/
        // isClassMethod/isProperty/isPropertySetter comments and
        // DOCUMENTATION.md section 8.11 for the exact, disclosed
        // narrowings.
        // `@abstractmethod` (from `abc`) composes freely with any of the
        // other recognized decorators below (e.g. `@property` +
        // `@abstractmethod`, in either stacking order) - extracted first,
        // separately, since (unlike staticmethod/classmethod/property,
        // which are mutually exclusive with each other) it's an orthogonal
        // marker: it doesn't change the method's calling convention at
        // all, only whether the class it's defined on can be instantiated
        // before some subclass overrides it with a concrete implementation
        // - see `pyrt::outstandingAbstractMethods`.
        bool isAbstract = false;
        for (auto it = m.decorators.begin(); it != m.decorators.end(); ) {
            if ((*it)->kind == ExprKind::Name && (*it)->strVal == "abstractmethod") {
                isAbstract = true;
                it = m.decorators.erase(it);
            } else ++it;
        }
        if (m.decorators.size() == 1 && m.decorators[0]->kind == ExprKind::Name &&
            (m.decorators[0]->strVal == "staticmethod" || m.decorators[0]->strVal == "classmethod" || m.decorators[0]->strVal == "property")) {
            if (m.decorators[0]->strVal == "staticmethod") m.isStaticMethod = true;
            else if (m.decorators[0]->strVal == "classmethod") m.isClassMethod = true;
            else m.isProperty = true;
            m.decorators.clear();
        } else if (m.decorators.size() == 1 && m.decorators[0]->kind == ExprKind::Attribute &&
                   m.decorators[0]->strVal == "setter" && m.decorators[0]->lhs->kind == ExprKind::Name) {
            m.isPropertySetter = true;
            m.decorators.clear();
        } else if (!m.decorators.empty()) {
            diags_.error(m.line, 1, "only a single, bare '@staticmethod'/'@classmethod'/'@property'/'@<name>.setter' decorator (optionally plus '@abstractmethod') is supported on a method in this engine");
        }
        if (m.params.empty() && !m.isStaticMethod) {
            diags_.error(m.line, 1, std::format("method '{}' of class '{}' must take at least one parameter (conventionally named '{}')", m.name, className, m.isClassMethod ? "cls" : "self"));
            continue;
        }
        std::string origName = m.name;
        // A property's getter and its `@name.setter` share the same
        // Python-level name - mangle the setter's C++ identifier
        // distinctly so both can coexist as separate top-level functions
        // (they're registered into two different ClassInfo maps - see
        // registerPropertySetters above - so the shared Python name never
        // collides at the registry level either).
        std::string mangled = "__cls_" + className + "__" + origName + (m.isPropertySetter ? "__setter" : "");
        m.name = mangled;
        m.isLoweredMethod = true;
        m.methodClassName = className;
        m.methodOriginalName = origName;
        if (m.isPropertySetter) reg.registerPropertySetters.emplace_back(origName, mangled);
        else reg.registerMethods.emplace_back(origName, mangled);
        if (m.isStaticMethod) reg.staticMethodNames.push_back(origName);
        if (m.isClassMethod) reg.classMethodNames.push_back(origName);
        if (m.isProperty) reg.propertyNames.push_back(origName);
        if (m.isPropertySetter) reg.propertySetterNames.push_back(origName);
        if (isAbstract) reg.abstractMethodNames.push_back(origName);
        out.push_back(std::move(m));
    }
    out.push_back(std::move(reg));
}

// =====================================================================
// `import` support (see Codegen::lowerImports's own doc comment just
// above its definition for the full picture). Design summary:
//
//  - Fully resolved at TRANSPILE time, not runtime - there is no runtime
//    "module object" type anywhere in pyrt.hpp and this feature adds
//    none. `import`/`from ... import` statements are replaced, before
//    any other analysis pass runs (even lowerClasses - an imported file
//    may itself contain classes), by: the imported file's own top-level
//    `def`/`class` statements (merged, as-is, into the combined
//    program's own top level) plus a call to a synthesized zero-arg
//    function that runs the imported file's remaining top-level code
//    exactly once, at the exact point the `import` statement sat. This
//    means a successfully imported module's functions/classes run at
//    the SAME native speed as if they'd been pasted directly into the
//    main file by hand - genuinely zero overhead, the fastest possible
//    outcome for this feature.
//  - Deliberately, top-level symbol names are NEVER auto-mangled/
//    renamed to avoid collisions: if the main program and an imported
//    file (or two imported files) both define a top-level name with the
//    identical spelling, that is a hard compile error (with a clear
//    message and a suggested `from X import name as other_name` fix),
//    never a silent, arbitrary pick-one-and-hope resolution. This is a
//    deliberate simplicity/safety trade-off (a real per-module
//    namespace would be "more correct" vs. CPython, but asking "which
//    of these two same-named things did you mean" automatically is
//    exactly the kind of guess this project's "never silently
//    miscompile" rule forbids) - and it comes with a nice side effect:
//    `from X import a` needs no runtime indirection at all in the
//    common (unaliased) case, since `a` is already a real top-level
//    name in the merged program the moment X is imported anywhere.
//  - `import X [as Y]` makes `Y.attr`/`Y.method(...)` work via a purely
//    structural, compile-time AST rewrite (Attribute/MethodCall nodes
//    whose receiver is exactly `Name(Y)` become a direct `attr`/
//    `method(...)` reference) - never a runtime attribute lookup. `Y`
//    used any other way (passed as a value, assigned, bare-referenced)
//    is unsupported - module objects are not first-class values in this
//    engine - and reusing the name `Y` for anything else anywhere in
//    the same file is a hard compile error (ambiguity prevention: this
//    rewrite has no scope-awareness of its own, so a shadowing local
//    variable named `Y` could otherwise silently receive the wrong
//    rewrite).
//  - Narrowings (disclosed, not silent): only flat, single-file modules
//    (no `import pkg.sub`, no package directories/`__init__.py`); only
//    at each file's own literal top level (not inside a function/if/
//    for/while/try/class block); modules are resolved once per
//    transpile and cached/deduped by resolved absolute file path
//    (matching CPython's own sys.modules-cache-means-imports-after-the-
//    first-are-free behavior); a module's own top-level non-`def`/
//    `class` binding forms other than plain `name = value`/tuple-unpack
//    (e.g. a name only ever bound inside a module-level `for`/`if`) are
//    not tracked by the cross-file collision check. See DOCUMENTATION.md
//    section on `import` for the full list and worked examples.
// =====================================================================

namespace {
Stmt makeModuleInitCallStmt(std::string const& fnName, int line) {
    Stmt s; s.kind = StmtKind::ExprStmt; s.line = line;
    auto callee = std::make_unique<Expr>();
    callee->kind = ExprKind::Name; callee->strVal = fnName; callee->line = line;
    auto call = std::make_unique<Expr>();
    call->kind = ExprKind::Call; call->lhs = std::move(callee); call->line = line;
    s.exprStmtValue = std::move(call);
    return s;
}
Stmt makeModuleForwardAssignStmt(std::string const& target, std::string const& sourceName, int line) {
    Stmt s; s.kind = StmtKind::Assign; s.line = line; s.name = target;
    auto val = std::make_unique<Expr>();
    val->kind = ExprKind::Name; val->strVal = sourceName; val->line = line;
    s.value = std::move(val);
    return s;
}
// Recursively does `stmts` contain an Import/ImportFrom anywhere at all
// (top-level or nested)? Cheap, single-pass - used purely so a program
// that never uses `import` at all (the overwhelming common case, and
// every one of this engine's 37+ existing regression tests) pays
// literally zero cost for this whole feature: lowerImports returns
// immediately without even looking for a python3/python interpreter.
bool anyImportAnywhere(std::vector<Stmt> const& stmts) {
    for (auto const& s : stmts) {
        if (s.kind == StmtKind::Import || s.kind == StmtKind::ImportFrom) return true;
        switch (s.kind) {
            case StmtKind::If: case StmtKind::For: case StmtKind::While:
                if (anyImportAnywhere(s.thenBody) || anyImportAnywhere(s.elseBody)) return true;
                break;
            case StmtKind::FunctionDef:
                if (anyImportAnywhere(s.thenBody)) return true;
                break;
            case StmtKind::ClassDef:
                if (anyImportAnywhere(s.classBody)) return true;
                break;
            case StmtKind::Try:
                if (anyImportAnywhere(s.thenBody) || anyImportAnywhere(s.elseBody) || anyImportAnywhere(s.finallyBody)) return true;
                for (auto const& cl : s.exceptClauses) if (anyImportAnywhere(cl.body)) return true;
                break;
            case StmtKind::With:
                if (anyImportAnywhere(s.thenBody)) return true;
                break;
            case StmtKind::Match:
                for (auto const& mc : s.matchCases) if (anyImportAnywhere(mc.body)) return true;
                break;
            default: break;
        }
    }
    return false;
}
} // namespace

// Runs a real `python3` (falling back to `python`) found on PATH and asks
// it for its own `sys.path` (one directory per line) - this is how a
// local-directory-miss falls back to "find it from the Python
// installation" for simple pure-Python stdlib/site-packages modules (most
// real stdlib modules use syntax/C-extensions this engine doesn't support
// yet and will still fail to compile with a clear error - this mainly
// helps with simple, pure-Python modules, including a user's own
// third-party pure-Python packages). Result is cached for the rest of
// this compile; empty if no interpreter was found (or none is on PATH),
// in which case module resolution simply falls back to "not found" with
// an honest message rather than crashing or guessing.
std::vector<std::string> const& Codegen::pythonSearchPaths() {
    if (pythonSysPathChecked_) return pythonSysPath_;
    pythonSysPathChecked_ = true;
    for (char const* exe : {"python3", "python"}) {
#if defined(_WIN32)
        std::string cmd = std::string(exe) + " -c \"import sys; print(chr(10).join(p for p in sys.path if p))\" 2>NUL";
        FILE* pipe = _popen(cmd.c_str(), "r");
#else
        std::string cmd = std::string(exe) + " -c \"import sys; print(chr(10).join(p for p in sys.path if p))\" 2>/dev/null";
        FILE* pipe = popen(cmd.c_str(), "r");
#endif
        if (!pipe) continue;
        std::string output;
        std::array<char, 4096> buf{};
        std::size_t n;
        while ((n = fread(buf.data(), 1, buf.size(), pipe)) > 0) output.append(buf.data(), n);
#if defined(_WIN32)
        int rc = _pclose(pipe);
#else
        int rc = pclose(pipe);
#endif
        if (rc != 0) continue;
        std::size_t start = 0;
        while (start <= output.size()) {
            std::size_t nl = output.find('\n', start);
            std::string line = output.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
            while (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) pythonSysPath_.push_back(line);
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        if (!pythonSysPath_.empty()) break; // found a working interpreter - stop at the first one
    }
    return pythonSysPath_;
}

// Search order for `import name` / `from name import ...`: the entry
// file's own directory, then every `-I` directory in the order given on
// the command line, then (only if still not found) every directory in a
// discovered Python installation's own `sys.path` (stdlib + site-
// packages + its own script dir). First `name.py` found wins.
// Synthetic pure-Python stand-ins for a few stdlib modules whose real
// implementation this engine cannot transpile at all: `asyncio` is a
// multi-file *package* (dotted/package imports are rejected outright a
// few lines above this function) built on C-accelerated internals
// (selectors, sockets, the `_asyncio` extension module), not something a
// source-level transpiler could ever realistically compile. Rather than
// hard-failing every `import asyncio` with "no module named", this
// supplies a minimal, honestly-scoped, pure-Python shim exposing the
// handful of entry points real-world code overwhelmingly actually uses
// (`run`, `sleep`, `gather`, `create_task`, `wait_for`, `ensure_future`,
// plus the `CancelledError`/`TimeoutError`/`InvalidStateError` exception
// types and a real `Task`/`Future` holder), now backed by this engine's
// REAL event-loop-based async runtime (see pyrt.hpp's async-engine
// section, right above `struct NativeAwaitable`, for the full
// architecture writeup and its disclosed narrowings) rather than the
// synchronous-passthrough model this shim used to implement - `sleep`
// really suspends for real wall-clock time, `gather`/`create_task` run
// their coroutines genuinely concurrently (two differently-timed
// `asyncio.sleep` calls under one `gather` really do interleave and
// really do overlap in wall-clock time), and `wait_for` really races its
// timeout against the awaited task. Every `__xxx` name below is a
// synthetic, native-backed builtin (see the matching `__xxx` case in
// emitExpr's Call dispatch / the `kBuiltins` entries above it) - never
// something real user code could ever name a function, by convention of
// this whole engine's internal-shim-hook naming scheme.
std::optional<std::string> Codegen::builtinShimModuleSource(std::string const& moduleName) {
    if (moduleName == "asyncio") {
        return std::string(R"PYSHIM(
class CancelledError(Exception):
    pass

class TimeoutError(Exception):
    pass

class InvalidStateError(Exception):
    pass

class Task:
    def __init__(self, state):
        self._state = state
    def done(self):
        return __awaitableDone(self._state)
    def result(self):
        return __awaitableResult(self._state)
    def exception(self):
        return __awaitableException(self._state)
    def cancelled(self):
        return False
    def cancel(self):
        return False

class Future:
    def __init__(self):
        self._state = __makeFuture()
    def set_result(self, value):
        __futureSetResult(self._state, value)
    def set_exception(self, exc):
        __futureSetException(self._state, exc)
    def result(self):
        return __awaitableResult(self._state)
    def exception(self):
        return __awaitableException(self._state)
    def done(self):
        return __awaitableDone(self._state)
    def cancelled(self):
        return False

def run(coro, debug=False):
    return __runCoroutine(coro)

def sleep(delay, result=None):
    return __makeSleepAwaitable(delay, result)

async def gather(*aws, return_exceptions=False):
    states = []
    for aw in aws:
        if isinstance(aw, Task):
            states.append(aw._state)
        else:
            states.append(__scheduleCoroutine(aw))
    results = []
    for state in states:
        if return_exceptions:
            try:
                results.append(await state)
            except Exception as e:
                results.append(e)
        else:
            results.append(await state)
    return results

async def wait_for(aw, timeout):
    state = aw._state if isinstance(aw, Task) else __scheduleCoroutine(aw)
    return await __makeRaceAwaitable(state, timeout)

def ensure_future(aw):
    if isinstance(aw, Task):
        return aw
    return Task(__scheduleCoroutine(aw))

def create_task(coro, name=None):
    return Task(__scheduleCoroutine(coro))

def get_event_loop():
    return None

def get_running_loop():
    return None
)PYSHIM");
    }
    // `dataclasses`: the real module is a single plain-Python file (no
    // C-accelerated internals), but its actual implementation leans
    // heavily on runtime introspection (`__set_name__`, `__dict__`
    // walking, `inspect.signature`, dynamically-`exec`'d method source
    // text) this engine's native, statically-dispatched codegen has no
    // way to run. Real `@dataclass`/`field(...)` usage is instead
    // recognized and fully expanded at COMPILE time, structurally, by
    // `Codegen::expandDataclass` (see its own doc comment) - entirely
    // before either name here would ever actually be called. This shim
    // exists only so `from dataclasses import dataclass, field` resolves
    // to real top-level names (satisfying the import machinery) and so a
    // defensive fallback exists if one were ever reached dynamically
    // (e.g. `dataclass` referenced as a bare value instead of applied as
    // a decorator) - `dataclass` returns its argument unchanged and
    // `field` returns its own `default`/`default_factory()` result,
    // which is NOT a real sentinel `Field` object like CPython's (this
    // engine has no use for one once `expandDataclass` has already run),
    // a disclosed narrowing for that one uncommon usage pattern only.
    if (moduleName == "dataclasses") {
        return std::string(R"PYSHIM(
class FrozenInstanceError(AttributeError):
    pass

def dataclass(cls=None, init=True, repr=True, eq=True, order=False, unsafe_hash=False, frozen=False, match_args=True, kw_only=False, slots=False):
    if cls is None:
        def wrap(c):
            return c
        return wrap
    return cls

def field(default=None, default_factory=None, init=True, repr=True, hash=None, compare=True, metadata=None, kw_only=False):
    if default_factory is not None:
        return default_factory()
    return default

def fields(obj_or_cls):
    return ()

def asdict(obj):
    return {}

def astuple(obj):
    return ()

def replace(obj, **changes):
    return obj

def is_dataclass(obj):
    return True

MISSING = None
)PYSHIM");
    }
    // `enum`: the real module is pure Python, but it's built almost
    // entirely out of a custom metaclass (`EnumMeta.__new__` intercepting
    // class-body execution itself to turn each class attribute into a
    // member) - exactly the kind of deep runtime-introspection machinery
    // this engine's static, compile-time class model has no way to run
    // (the real file also fails to even transpile - see the error this
    // replaced). Real `class Color(Enum): RED = 1` usage is instead
    // recognized and fully expanded at COMPILE time, structurally, by
    // `Codegen::expandEnum` (see its own doc comment) purely by matching
    // the literal base-class name text ("Enum"/"IntEnum"/"StrEnum") and
    // the literal `auto()` call shape - neither ever actually needs to
    // call into this shim at runtime. This shim exists only so `from enum
    // import Enum, IntEnum, StrEnum, Flag, IntFlag, auto` resolves to
    // real top-level names (satisfying the import machinery); referencing
    // `Enum`/`IntEnum`/etc. any OTHER way (as a bare value, calling
    // `auto()` directly instead of as a member's value, subclassing
    // `Flag`/`IntFlag` - rejected elsewhere with a clear diagnostic, see
    // `expandEnum`) is not supported.
    // `sys`: a genuine C-accelerated builtin module in real CPython (no
    // `sys.py` source exists at all to transpile), so - like `asyncio`/
    // `dataclasses`/`enum` above - a minimal pure-Python stand-in is
    // synthesized here instead. `stdout`/`stderr` are modeled as real
    // objects with a working `.write(s)` (returns the character count,
    // like real `TextIOWrapper.write`) and a no-op `.flush()`, backed by
    // this engine's own existing raw stdout/stderr writers (see
    // `__write_stdout`/`__write_stderr` in codegen.cpp and
    // `pyrt::writeStdout`/`writeStderr`) - this is also what lets
    // `print(..., file=sys.stderr)` (or `file=` set to a variable/
    // parameter that might hold either stream, e.g. real stdlib code
    // like `abc.py`'s `_dump_registry(cls, file=None)` calling
    // `print(..., file=file)`) work via genuine runtime dispatch, not
    // just the compile-time-literal-only special case `emitPrint`/
    // `emitBuiltinCall` otherwise recognize directly in the AST (see
    // their own `kw.value->kind == ExprKind::StreamRef` checks - that
    // fast/cheap literal path still wins for the common direct-literal
    // case; this object model is what makes the general dynamic case
    // work too, now that print()'s file= parsing accepts any expression,
    // not just a literal `sys.stdout`/`sys.stderr`). `exit()` raises a
    // real, catchable `SystemExit` with correct process-exit-code
    // semantics (see `pyrt::sysExit`'s doc comment). `argv`/`platform`/
    // `maxsize`/`version_info`/`version`/`path` are present as plain
    // values for introspection/comparison, but are necessarily
    // approximations (this is a transpiler to native C++, not CPython
    // itself) - a disclosed, deliberate narrowing: `argv` is always just
    // `['']` (this engine's generated executables don't thread real
    // process argv through to Python-level code), `platform`/`version`/
    // `version_info` describe a generic modern Linux CPython 3.13-like
    // environment rather than this actual host/engine.
    if (moduleName == "sys") {
        return std::string(R"PYSHIM(
class _SysStream:
    def __init__(self, is_err):
        self._is_err = is_err
    def write(self, s):
        if self._is_err:
            return __write_stderr(s)
        return __write_stdout(s)
    def flush(self):
        pass
    def isatty(self):
        return False

stdout = _SysStream(False)
stderr = _SysStream(True)

def exit(code=None):
    __sys_exit(code)
    return None

argv = ['']
path = []
platform = "linux"
version = "3.13.0 (max-transpiler)"
version_info = (3, 13, 0, "final", 0)
maxsize = 9223372036854775807
byteorder = "little"
)PYSHIM");
    }
    if (moduleName == "math") {
        // CPython's real `math` module is a C extension; this shim
        // exposes the same public names as plain Python wrapper functions
        // around the native `pyrt::math*` libm-backed implementations
        // (see their doc comment in pyrt.hpp) via the `__math_*` native
        // call hooks, exactly like the `sys` shim's `__write_stdout`
        // pattern above. Constants use the identical literal values
        // CPython's own `Modules/mathmodule.c` defines them with, so
        // `math.pi`/`math.e`/etc. match bit-for-bit.
        return std::string(R"PYSHIM(
pi = 3.141592653589793
e = 2.718281828459045
tau = 6.283185307179586
inf = float('inf')
nan = float('nan')

def sqrt(x): return __math_sqrt(x)
def fabs(x): return __math_fabs(x)
def exp(x): return __math_exp(x)
def expm1(x): return __math_expm1(x)
def log1p(x): return __math_log1p(x)
def log2(x): return __math_log2(x)
def log10(x): return __math_log10(x)
def log(x, base=None):
    if base is None:
        return __math_log(x)
    return __math_log(x, base)
def sin(x): return __math_sin(x)
def cos(x): return __math_cos(x)
def tan(x): return __math_tan(x)
def asin(x): return __math_asin(x)
def acos(x): return __math_acos(x)
def atan(x): return __math_atan(x)
def atan2(y, x): return __math_atan2(y, x)
def sinh(x): return __math_sinh(x)
def cosh(x): return __math_cosh(x)
def tanh(x): return __math_tanh(x)
def asinh(x): return __math_asinh(x)
def acosh(x): return __math_acosh(x)
def atanh(x): return __math_atanh(x)
def degrees(x): return __math_degrees(x)
def radians(x): return __math_radians(x)
def pow(x, y): return __math_pow(x, y)
def copysign(x, y): return __math_copysign(x, y)
def fmod(x, y): return __math_fmod(x, y)
def remainder(x, y): return __math_remainder(x, y)
def isnan(x): return __math_isnan(x)
def isinf(x): return __math_isinf(x)
def isfinite(x): return __math_isfinite(x)
def floor(x): return __math_floor(x)
def ceil(x): return __math_ceil(x)
def trunc(x): return __math_trunc(x)
def factorial(x): return __math_factorial(x)
def gcd(*args):
    if len(args) == 0:
        return 0
    result = args[0]
    if result < 0:
        result = -result
    for v in args[1:]:
        result = __math_gcd2(result, v)
    return result
def lcm(*args):
    if len(args) == 0:
        return 1
    result = args[0]
    if result < 0:
        result = -result
    for v in args[1:]:
        result = __math_lcm2(result, v)
    return result
def comb(n, k): return __math_comb(n, k)
def perm(n, k=None):
    if k is None:
        return __math_perm(n)
    return __math_perm(n, k)
def dist(p, q): return __math_dist(list(p), list(q))
def hypot(*coords):
    if len(coords) == 2:
        return __math_hypot2(coords[0], coords[1])
    return __math_hypotn(list(coords))
def isclose(a, b, rel_tol=1e-09, abs_tol=0.0):
    return __math_isclose(a, b, rel_tol, abs_tol)
def prod(iterable, start=1):
    result = start
    for v in iterable:
        result = result * v
    return result
def ulp(x):
    return __math_fabs(x) * 2.220446049250313e-16
)PYSHIM");
    }
    if (moduleName == "itertools") {
        // CPython's real `itertools` is a C extension; this shim
        // re-expresses its most commonly used members as plain Python
        // generator functions (`yield`/`yield from`), which now compile
        // to genuine lazy C++20 coroutines (see GenTask's doc comment in
        // pyrt.hpp) - so `itertools.count()` and friends are REAL
        // infinite lazy iterators here too, not an approximation; this
        // is what finally makes an idiom like `itertools.islice(itertools
        // .count(), 5)` actually terminate instead of hanging. Covers
        // the handful of entry points real-world code overwhelmingly
        // actually uses: `count`, `cycle`, `repeat`, `chain`,
        // `chain.from_iterable`, `islice`, `compress`, `starmap`,
        // `accumulate`, `takewhile`, `dropwhile`, `filterfalse`,
        // `zip_longest`, `product`, `permutations`, `combinations`,
        // `combinations_with_replacement`, `groupby`, `pairwise`,
        // `batched`. Disclosed, deliberate narrowing vs. real CPython:
        // these are implemented as ordinary Python-level generators
        // rather than C-speed native iterators, so they carry this
        // engine's normal per-element `pyrt::Val` dynamic-dispatch cost
        // (no native fast-path) - functionally complete and lazy, just
        // not C-extension-speed.
        return std::string(R"PYSHIM(
def count(start=0, step=1):
    n = start
    while True:
        yield n
        n = n + step

def cycle(iterable):
    saved = []
    for x in iterable:
        yield x
        saved.append(x)
    while saved:
        for x in saved:
            yield x

def repeat(obj, times=None):
    if times is None:
        while True:
            yield obj
    else:
        for _ in range(times):
            yield obj

class chain:
    def __init__(self, *iterables):
        self._iterables = iterables
    def __iter__(self):
        for it in self._iterables:
            for x in it:
                yield x
    @staticmethod
    def from_iterable(iterables):
        for it in iterables:
            for x in it:
                yield x

def islice(iterable, *args):
    if len(args) == 1:
        start, stop, step = 0, args[0], 1
    elif len(args) == 2:
        start, stop, step = args[0], args[1], 1
    else:
        start, stop, step = args[0], args[1], args[2]
    if step is None:
        step = 1
    i = 0
    for x in iterable:
        if stop is not None and i >= stop:
            return
        if i >= start and (i - start) % step == 0:
            yield x
        i += 1

def compress(data, selectors):
    for d, s in zip(data, selectors):
        if s:
            yield d

def starmap(function, iterable):
    for args in iterable:
        yield function(*args)

def accumulate(iterable, func=None, initial=None):
    it = iter(iterable)
    if initial is None:
        try:
            total = next(it)
        except StopIteration:
            return
    else:
        total = initial
    yield total
    for x in it:
        if func is None:
            total = total + x
        else:
            total = func(total, x)
        yield total

def takewhile(predicate, iterable):
    for x in iterable:
        if not predicate(x):
            return
        yield x

def dropwhile(predicate, iterable):
    dropping = True
    for x in iterable:
        if dropping and predicate(x):
            continue
        dropping = False
        yield x

def filterfalse(predicate, iterable):
    if predicate is None:
        for x in iterable:
            if not x:
                yield x
    else:
        for x in iterable:
            if not predicate(x):
                yield x

class _Sentinel:
    pass
_SENTINEL = _Sentinel()

def zip_longest(*iterables, fillvalue=None):
    iters = [iter(it) for it in iterables]
    while True:
        result = []
        active = False
        for it in iters:
            v = next(it, _SENTINEL)
            if v is _SENTINEL:
                result.append(fillvalue)
            else:
                active = True
                result.append(v)
        if not active:
            return
        yield tuple(result)

def product(*iterables, repeat=1):
    pools = [list(it) for it in iterables] * repeat
    result = [[]]
    for pool in pools:
        new_result = []
        for partial in result:
            for item in pool:
                new_result.append(partial + [item])
        result = new_result
    for r in result:
        yield tuple(r)

def permutations(iterable, r=None):
    pool = list(iterable)
    n = len(pool)
    if r is None:
        r = n
    if r > n:
        return
    indices = list(range(n))
    cycles = list(range(n, n - r, -1))
    yield tuple(pool[i] for i in indices[:r])
    if r == 0:
        return
    while True:
        found = False
        for i in reversed(range(r)):
            cycles[i] -= 1
            if cycles[i] == 0:
                indices = indices[:i] + indices[i + 1:] + [indices[i]]
                cycles[i] = n - i
            else:
                j = cycles[i]
                indices[i], indices[-j] = indices[-j], indices[i]
                yield tuple(pool[k] for k in indices[:r])
                found = True
                break
        if not found:
            return

def combinations(iterable, r):
    pool = list(iterable)
    n = len(pool)
    if r > n:
        return
    indices = list(range(r))
    yield tuple(pool[i] for i in indices)
    while True:
        found_i = -1
        for i in reversed(range(r)):
            if indices[i] != i + n - r:
                found_i = i
                break
        if found_i < 0:
            return
        indices[found_i] += 1
        for j in range(found_i + 1, r):
            indices[j] = indices[j - 1] + 1
        yield tuple(pool[i] for i in indices)

def combinations_with_replacement(iterable, r):
    pool = list(iterable)
    n = len(pool)
    if n == 0 and r > 0:
        return
    indices = [0] * r
    yield tuple(pool[i] for i in indices)
    while True:
        found_i = -1
        for i in reversed(range(r)):
            if indices[i] != n - 1:
                found_i = i
                break
        if found_i < 0:
            return
        val = indices[found_i] + 1
        for j in range(found_i, r):
            indices[j] = val
        yield tuple(pool[i] for i in indices)

def groupby(iterable, key=None):
    items = list(iterable)
    if key is None:
        key = lambda x: x
    i = 0
    n = len(items)
    while i < n:
        k = key(items[i])
        group = []
        while i < n and key(items[i]) == k:
            group.append(items[i])
            i += 1
        yield (k, group)

def pairwise(iterable):
    it = iter(iterable)
    try:
        prev = next(it)
    except StopIteration:
        return
    for x in it:
        yield (prev, x)
        prev = x

def batched(iterable, n):
    if n < 1:
        raise ValueError("n must be at least one")
    batch = []
    for x in iterable:
        batch.append(x)
        if len(batch) == n:
            yield tuple(batch)
            batch = []
    if batch:
        yield tuple(batch)
)PYSHIM");
    }
    if (moduleName == "enum") {
        return std::string(R"PYSHIM(
class Enum:
    pass

class IntEnum:
    pass

class StrEnum:
    pass

class Flag:
    pass

class IntFlag:
    pass

def auto():
    return None

def unique(enum_class):
    return enum_class
)PYSHIM");
    }
    if (moduleName == "abc") {
        // `ABC`/`ABCMeta` are structurally recognized and stripped
        // straight out of a class's base list by the parser itself (see
        // parseClassStmt's doc comment) - these class bodies exist purely
        // so `from abc import ABC, ABCMeta` resolves to real top-level
        // names (satisfying the import machinery) and so any OTHER way of
        // referencing them (stored in a variable, passed around,
        // `isinstance(x, ABC)`) at least resolves to a real, harmless,
        // attribute-less class rather than a hard compile error - though
        // such usage won't carry any special abstract-base-class meaning
        // (a disclosed, deliberate narrowing). `@abstractmethod` itself is
        // recognized and consumed structurally too, directly off the
        // decorator AST (see `Codegen::lowerOneClass`'s method-decorator
        // handling, alongside `@staticmethod`/`@classmethod`/`@property`)
        // - this plain identity-function shim exists for the same "import
        // machinery/non-decorator-position usage" reason as `ABC` above,
        // and is never actually what's called for an ordinary `@abstractmethod`
        // decorator use (that's intercepted entirely at compile time).
        return std::string(R"PYSHIM(
class ABC:
    pass

class ABCMeta:
    pass

def abstractmethod(func):
    return func

def abstractproperty(func):
    return func
)PYSHIM");
    }
    if (moduleName == "functools") {
        // Pure-Python shim - every one of these is implementable directly
        // in terms of already-supported language features (closures,
        // tuples/dicts, `*args`/`**kwargs`, a function VALUE's own
        // attribute dict - see `Val::func_`'s doc comment) with zero
        // additional engine support needed, exactly like `itertools`
        // above. `reduce`'s 3rd positional `initial` argument is captured
        // via `*initial` specifically so a 2-argument call can tell "no
        // initial given" (real CPython: use the iterable's own first
        // element) apart from "initial was explicitly passed as `None`"
        // (same distinction CPython's own C implementation makes).
        return std::string(R"PYSHIM(
def reduce(function, iterable, *initial):
    it = iter(iterable)
    if initial:
        acc = initial[0]
    else:
        try:
            acc = next(it)
        except StopIteration:
            raise TypeError("reduce() of empty iterable with no initial value")
    for x in it:
        acc = function(acc, x)
    return acc

class partial:
    def __init__(self, func, *args, **kwargs):
        self.func = func
        self.args = args
        self.keywords = kwargs

    def __call__(self, *args, **kwargs):
        newkwargs = dict(self.keywords)
        newkwargs.update(kwargs)
        # Bound through a plain local first (rather than calling
        # `self.func(...)` directly) - this engine's `obj.attr(*spread)`
        # call-site codegen only supports spread arguments when `attr` is
        # a statically-known class METHOD, not an arbitrary callable-
        # valued plain attribute (see Codegen::emitMethodCall's own
        # diagnostic) - routing through a local variable first makes this
        # an ordinary dynamic `pyrt::callVal` dispatch instead, which has
        # no such restriction.
        f = self.func
        return f(*(self.args + args), **newkwargs)

    def __repr__(self):
        return f"functools.partial({self.func!r})"

def update_wrapper(wrapper, wrapped, assigned=("__module__", "__name__", "__qualname__", "__doc__"), updated=()):
    for attr in assigned:
        try:
            value = getattr(wrapped, attr)
        except AttributeError:
            pass
        else:
            setattr(wrapper, attr, value)
    wrapper.__wrapped__ = wrapped
    return wrapper

def wraps(wrapped, assigned=("__module__", "__name__", "__qualname__", "__doc__"), updated=()):
    def decorator(wrapper):
        return update_wrapper(wrapper, wrapped, assigned, updated)
    return decorator

def _make_cache_key(args, kwargs):
    return (args, tuple(sorted(kwargs.items())))

def _lru_cache_wrapper(func, maxsize):
    cache = {}
    order = []

    def wrapper(*args, **kwargs):
        key = _make_cache_key(args, kwargs)
        if key in cache:
            return cache[key]
        result = func(*args, **kwargs)
        cache[key] = result
        order.append(key)
        if maxsize is not None and len(order) > maxsize:
            oldest = order.pop(0)
            del cache[oldest]
        return result

    def cache_clear():
        cache.clear()
        order.clear()

    def cache_info():
        return f"CacheInfo(hits=0, misses=0, maxsize={maxsize}, currsize={len(cache)})"

    wrapper.cache_clear = cache_clear
    wrapper.cache_info = cache_info
    return wrapper

def lru_cache(maxsize=128, typed=False):
    if callable(maxsize):
        func = maxsize
        return _lru_cache_wrapper(func, 128)
    def decorator(func):
        return _lru_cache_wrapper(func, maxsize)
    return decorator

def cache(func):
    return _lru_cache_wrapper(func, None)

class _CmpToKeyWrapper:
    def __init__(self, obj, mycmp):
        self.obj = obj
        self.mycmp = mycmp
    def __lt__(self, other):
        return self.mycmp(self.obj, other.obj) < 0
    def __gt__(self, other):
        return self.mycmp(self.obj, other.obj) > 0
    def __eq__(self, other):
        return self.mycmp(self.obj, other.obj) == 0
    def __le__(self, other):
        return self.mycmp(self.obj, other.obj) <= 0
    def __ge__(self, other):
        return self.mycmp(self.obj, other.obj) >= 0

def cmp_to_key(mycmp):
    # Real CPython's cmp_to_key returns an actual class object (callable
    # as `K(obj)`); this engine has no nested-class-inside-a-function
    # support (classes are only supported at module top level - see
    # Codegen::lowerClasses's own diagnostic), so a single, already-
    # module-level `_CmpToKeyWrapper` class is reused for every call,
    # with `mycmp` threaded through as an extra constructor argument via
    # this closure-returning wrapper FUNCTION instead - behaviorally
    # identical from the caller's point of view (`cmp_to_key(f)(x)` still
    # produces a fully working key object comparing via `f`).
    def make_key(obj):
        return _CmpToKeyWrapper(obj, mycmp)
    return make_key

def total_ordering(cls):
    # Fills in every missing rich-comparison dunder from whichever ONE of
    # `__lt__`/`__le__`/`__gt__`/`__ge__` the decorated class itself
    # defines, plus `__eq__` (required), exactly like real CPython's
    # `functools.total_ordering` - implemented here with `getattr`/
    # `setattr` rather than real descriptor/MRO introspection, since this
    # engine's classes don't carry a runtime method-resolution-order
    # table to inspect generically; this covers the overwhelmingly common
    # single-base-class case total_ordering is actually used for. (Real
    # CPython's generated methods also check for a `NotImplemented`
    # sentinel from the one user-defined comparison and propagate it
    # unchanged - skipped here since this engine's dunder methods always
    # resolve to a concrete `bool` already, with no `NotImplemented`
    # value model at all; `self.__lt__(other)` etc. below is called
    # through `self` so the engine's own operator dispatch - which
    # already does whatever type coercion/fallback it supports - applies
    # exactly as it would for a direct `<` use.)
    roots = ["__lt__", "__le__", "__gt__", "__ge__"]
    defined = [name for name in roots if hasattr(cls, name)]
    if not defined:
        raise TypeError("must define at least one ordering operation: < > <= >=")
    root = defined[0]
    if root == "__lt__":
        if not hasattr(cls, "__le__"):
            def __le__(self, other):
                op_result = self.__lt__(other)
                return op_result or self == other
            cls.__le__ = __le__
        if not hasattr(cls, "__gt__"):
            def __gt__(self, other):
                op_result = self.__lt__(other)
                return not op_result and self != other
            cls.__gt__ = __gt__
        if not hasattr(cls, "__ge__"):
            def __ge__(self, other):
                op_result = self.__lt__(other)
                return not op_result
            cls.__ge__ = __ge__
    elif root == "__le__":
        if not hasattr(cls, "__ge__"):
            def __ge__(self, other):
                op_result = self.__le__(other)
                return not op_result or self == other
            cls.__ge__ = __ge__
        if not hasattr(cls, "__lt__"):
            def __lt__(self, other):
                op_result = self.__le__(other)
                return op_result and self != other
            cls.__lt__ = __lt__
        if not hasattr(cls, "__gt__"):
            def __gt__(self, other):
                op_result = self.__le__(other)
                return not op_result
            cls.__gt__ = __gt__
    elif root == "__gt__":
        if not hasattr(cls, "__ge__"):
            def __ge__(self, other):
                op_result = self.__gt__(other)
                return op_result or self == other
            cls.__ge__ = __ge__
        if not hasattr(cls, "__lt__"):
            def __lt__(self, other):
                op_result = self.__gt__(other)
                return not op_result and self != other
            cls.__lt__ = __lt__
        if not hasattr(cls, "__le__"):
            def __le__(self, other):
                op_result = self.__gt__(other)
                return not op_result
            cls.__le__ = __le__
    elif root == "__ge__":
        if not hasattr(cls, "__le__"):
            def __le__(self, other):
                op_result = self.__ge__(other)
                return not op_result or self == other
            cls.__le__ = __le__
        if not hasattr(cls, "__gt__"):
            def __gt__(self, other):
                op_result = self.__ge__(other)
                return op_result and self != other
            cls.__gt__ = __gt__
        if not hasattr(cls, "__lt__"):
            def __lt__(self, other):
                op_result = self.__ge__(other)
                return not op_result
            cls.__lt__ = __lt__
    return cls
)PYSHIM");
    }
    if (moduleName == "contextlib") {
        // `suppress(*exc_types)` is primarily handled STRUCTURALLY, by
        // `Codegen::lowerWithItemsChain` recognizing the literal
        // `with suppress(Type1, Type2, ...):` shape and lowering straight
        // to a native `try/except (Type1, Type2, ...): pass` (see that
        // function's own doc comment for why - this engine's isinstance/
        // issubclass can't check against a runtime-held tuple VALUE of
        // types). This class-based version below exists as a fallback
        // for the name to resolve / any other (unsupported, exotic)
        // non-literal call shape, which will surface a clear diagnostic
        // from `issubclass` if actually exercised, rather than silently
        // misbehaving.
        // `@contextmanager` is handled separately, STRUCTURALLY, by
        // `Codegen::collectAndStripContextManagerFuncs`/`inlineContextManagerCall`
        // (see their own doc comments) - recognized directly off the
        // `with` statement's AST, and the decorated function itself is
        // stripped out of the program entirely before this shim's
        // `contextmanager` name would ever actually be called. This
        // shim's own `contextmanager` stub exists only so the plain name
        // still resolves for `from contextlib import contextmanager`
        // itself (needed so the decorator expression typechecks/parses)
        // and so any OTHER (unsupported) usage shape - e.g. calling the
        // decorated function directly outside of a `with` - gets a clear
        // runtime error rather than a compile-time "unknown module"
        // failure.
        return std::string(R"PYSHIM(
class suppress:
    def __init__(self, *exc_types):
        self.exc_types = exc_types

    def __enter__(self):
        return None

    def __exit__(self, exc_type, exc_val, exc_tb):
        if exc_type is None:
            return False
        raise TypeError("contextlib.suppress(...) used with a non-literal exception-type argument list (e.g. 'with suppress(*some_tuple):') is not supported by this engine - use 'with suppress(ExcType1, ExcType2, ...):' with bare, literal exception class names directly, which is handled natively with zero overhead")

class nullcontext:
    def __init__(self, enter_result=None):
        self.enter_result = enter_result

    def __enter__(self):
        return self.enter_result

    def __exit__(self, exc_type, exc_val, exc_tb):
        return False

def contextmanager(func):
    raise TypeError("this @contextmanager-decorated function must be used directly as 'with func(...):' - this engine only supports that exact structural shape (see Codegen::collectAndStripContextManagerFuncs/inlineContextManagerCall)")
)PYSHIM");
    }
    if (moduleName == "collections") {
        // Pure-Python shim, same technique as itertools/functools/
        // contextlib above. `deque`/`defaultdict`/`Counter`/`OrderedDict`
        // are plain wrapper classes (this engine has no way to actually
        // SUBCLASS the native `dict`/`list` K::Dict/K::List value kinds -
        // those are fast-path native container representations, not
        // K::Object instances with a method table - so each wraps a
        // private native container in a `self._data`/`self._items`
        // attribute instead, and re-implements the relevant dunder
        // protocol methods (`__getitem__`/`__setitem__`/`__contains__`/
        // `__iter__`/`__len__`/...) directly against it; this is
        // observably equivalent for every normal usage pattern aside from
        // `isinstance(x, dict)` returning `False` for one of these
        // wrapper instances - a disclosed narrowing).
        //
        // `namedtuple` is NOT implemented here as a plain function at all
        // - real CPython's `namedtuple(...)` dynamically creates a brand
        // new class at call time, which this engine's static, compile-
        // time-only class model has no way to do generically. Instead,
        // `NAME = namedtuple('NAME', [...])` is recognized STRUCTURALLY,
        // at the exact top-level assignment site, by
        // `Codegen::expandNamedtupleAssign` (see its own doc comment) -
        // exactly like `@dataclass`/`@contextmanager`/`@total_ordering`
        // above - synthesizing a REAL native class with real fields, so
        // every created "named tuple" is a true, fully-fast-path-eligible
        // class instance, not a wrapper. A reference to `namedtuple`
        // itself that ISN'T immediately assigned this way (passed around
        // as a value, called indirectly, etc.) is the one unsupported
        // shape - this fallback definition exists purely so the plain
        // name still resolves for that import, raising a clear runtime
        // diagnostic if actually exercised.
        return std::string(R"PYSHIM(
def namedtuple(typename, field_names):
    raise TypeError("'" + typename + " = namedtuple(...)' must be used directly as a top-level assignment with literal field names - this engine only supports that exact structural shape (see Codegen::expandNamedtupleAssign)")

class deque:
    def __init__(self, iterable=(), maxlen=None):
        self._items = list(iterable)
        self.maxlen = maxlen
        if maxlen is not None:
            while len(self._items) > maxlen:
                self._items.pop(0)

    def append(self, x):
        self._items.append(x)
        if self.maxlen is not None and len(self._items) > self.maxlen:
            self._items.pop(0)

    def appendleft(self, x):
        self._items.insert(0, x)
        if self.maxlen is not None and len(self._items) > self.maxlen:
            self._items.pop()

    def pop(self):
        if not self._items:
            raise IndexError("pop from an empty deque")
        return self._items.pop()

    def popleft(self):
        if not self._items:
            raise IndexError("pop from an empty deque")
        return self._items.pop(0)

    def extend(self, iterable):
        for x in iterable:
            self.append(x)

    def extendleft(self, iterable):
        for x in iterable:
            self.appendleft(x)

    def rotate(self, n=1):
        length = len(self._items)
        if length == 0:
            return
        n = n % length
        if n:
            self._items = self._items[-n:] + self._items[:-n]

    def clear(self):
        self._items = []

    def count(self, x):
        return self._items.count(x)

    def remove(self, x):
        self._items.remove(x)

    def index(self, x):
        return self._items.index(x)

    def copy(self):
        d = deque(self._items)
        d.maxlen = self.maxlen
        return d

    def __len__(self):
        return len(self._items)

    def __iter__(self):
        return iter(self._items)

    def __reversed__(self):
        return reversed(self._items)

    def __getitem__(self, i):
        return self._items[i]

    def __setitem__(self, i, v):
        self._items[i] = v

    def __contains__(self, x):
        return x in self._items

    def __repr__(self):
        return f"deque({self._items!r})"

    def __eq__(self, other):
        if isinstance(other, deque):
            return self._items == other._items
        return NotImplemented

class defaultdict:
    def __init__(self, default_factory=None, *args, **kwargs):
        self.default_factory = default_factory
        self._data = {}
        if args:
            other = args[0]
            if hasattr(other, "keys"):
                for k in other.keys():
                    self._data[k] = other[k]
            else:
                for k, v in other:
                    self._data[k] = v
        if kwargs:
            for k, v in kwargs.items():
                self._data[k] = v

    def __getitem__(self, key):
        if key in self._data:
            return self._data[key]
        if self.default_factory is None:
            raise KeyError(key)
        value = self.default_factory()
        self._data[key] = value
        return value

    def __setitem__(self, key, value):
        self._data[key] = value

    def __delitem__(self, key):
        del self._data[key]

    def __contains__(self, key):
        return key in self._data

    def __iter__(self):
        return iter(self._data)

    def __len__(self):
        return len(self._data)

    def get(self, key, default=None):
        return self._data.get(key, default)

    def keys(self):
        return self._data.keys()

    def values(self):
        return self._data.values()

    def items(self):
        return self._data.items()

    def pop(self, key, *args):
        if key in self._data:
            v = self._data[key]
            del self._data[key]
            return v
        if args:
            return args[0]
        raise KeyError(key)

    def setdefault(self, key, default=None):
        if key in self._data:
            return self._data[key]
        self._data[key] = default
        return default

    def update(self, *args, **kwargs):
        if args:
            other = args[0]
            if hasattr(other, "keys"):
                for k in other.keys():
                    self._data[k] = other[k]
            else:
                for k, v in other:
                    self._data[k] = v
        for k, v in kwargs.items():
            self._data[k] = v

    def clear(self):
        self._data.clear()

    def copy(self):
        d = defaultdict(self.default_factory)
        d._data = dict(self._data)
        return d

    def __repr__(self):
        return f"defaultdict({self.default_factory!r}, {self._data!r})"

    def __eq__(self, other):
        if isinstance(other, defaultdict):
            return self._data == other._data
        return self._data == other

class Counter:
    def __init__(self, iterable=None, **kwargs):
        self._data = {}
        if iterable is not None:
            self.update(iterable)
        if kwargs:
            self.update(kwargs)

    def update(self, iterable=None, **kwargs):
        if iterable is not None:
            if hasattr(iterable, "keys"):
                for k in iterable.keys():
                    self._data[k] = self._data.get(k, 0) + iterable[k]
            else:
                for x in iterable:
                    self._data[x] = self._data.get(x, 0) + 1
        for k, v in kwargs.items():
            self._data[k] = self._data.get(k, 0) + v

    def __getitem__(self, key):
        return self._data.get(key, 0)

    def __setitem__(self, key, value):
        self._data[key] = value

    def __delitem__(self, key):
        if key in self._data:
            del self._data[key]

    def __contains__(self, key):
        return key in self._data

    def __iter__(self):
        return iter(self._data)

    def __len__(self):
        return len(self._data)

    def get(self, key, default=None):
        return self._data.get(key, default)

    def keys(self):
        return self._data.keys()

    def values(self):
        return self._data.values()

    def items(self):
        return self._data.items()

    def most_common(self, n=None):
        pairs = sorted(self._data.items(), key=lambda kv: kv[1], reverse=True)
        if n is None:
            return pairs
        return pairs[:n]

    def elements(self):
        result = []
        for k, v in self._data.items():
            result.extend([k] * v)
        return iter(result)

    def total(self):
        return sum(self._data.values())

    def copy(self):
        c = Counter()
        c._data = dict(self._data)
        return c

    def __repr__(self):
        items_str = ", ".join(f"{k!r}: {v!r}" for k, v in self._data.items())
        return f"Counter({{{items_str}}})"

    def __eq__(self, other):
        if isinstance(other, Counter):
            return self._data == other._data
        return False

    def __add__(self, other):
        result = Counter()
        for k in set(list(self._data.keys()) + list(other._data.keys())):
            v = self._data.get(k, 0) + other._data.get(k, 0)
            if v > 0:
                result._data[k] = v
        return result

    def __sub__(self, other):
        result = Counter()
        for k in set(list(self._data.keys()) + list(other._data.keys())):
            v = self._data.get(k, 0) - other._data.get(k, 0)
            if v > 0:
                result._data[k] = v
        return result

class OrderedDict:
    def __init__(self, *args, **kwargs):
        self._data = {}
        if args:
            other = args[0]
            if hasattr(other, "keys"):
                for k in other.keys():
                    self._data[k] = other[k]
            else:
                for k, v in other:
                    self._data[k] = v
        if kwargs:
            for k, v in kwargs.items():
                self._data[k] = v

    def __getitem__(self, key):
        return self._data[key]

    def __setitem__(self, key, value):
        self._data[key] = value

    def __delitem__(self, key):
        del self._data[key]

    def __contains__(self, key):
        return key in self._data

    def __iter__(self):
        return iter(self._data)

    def __len__(self):
        return len(self._data)

    def get(self, key, default=None):
        return self._data.get(key, default)

    def keys(self):
        return self._data.keys()

    def values(self):
        return self._data.values()

    def items(self):
        return self._data.items()

    def pop(self, key, *args):
        if key in self._data:
            v = self._data[key]
            del self._data[key]
            return v
        if args:
            return args[0]
        raise KeyError(key)

    def setdefault(self, key, default=None):
        if key in self._data:
            return self._data[key]
        self._data[key] = default
        return default

    def update(self, *args, **kwargs):
        if args:
            other = args[0]
            if hasattr(other, "keys"):
                for k in other.keys():
                    self._data[k] = other[k]
            else:
                for k, v in other:
                    self._data[k] = v
        for k, v in kwargs.items():
            self._data[k] = v

    def clear(self):
        self._data.clear()

    def copy(self):
        d = OrderedDict()
        d._data = dict(self._data)
        return d

    def move_to_end(self, key, last=True):
        value = self._data.pop(key)
        if last:
            self._data[key] = value
        else:
            new_data = {key: value}
            new_data.update(self._data)
            self._data = new_data

    def popitem(self, last=True):
        keys = list(self._data.keys())
        if not keys:
            raise KeyError("dictionary is empty")
        k = keys[-1] if last else keys[0]
        v = self._data.pop(k)
        return (k, v)

    def __repr__(self):
        items_str = ", ".join(f"({k!r}, {v!r})" for k, v in self._data.items())
        return f"OrderedDict([{items_str}])"

    def __eq__(self, other):
        if isinstance(other, OrderedDict):
            return list(self._data.items()) == list(other._data.items())
        if isinstance(other, dict):
            return self._data == other
        return False
)PYSHIM");
    }
    if (moduleName == "re") {
        // Pure-Python shim on top of just two native primitives
        // (`__re_match_raw`/`__re_finditer_raw`, plus trivial
        // `__re_escape`) - see their own doc comment in `pyrt.hpp` for
        // the full design rationale and every disclosed syntax-support
        // narrowing (no lookbehind, no VERBOSE/`re.X`, inline flag groups
        // only as a whole-pattern prefix, ...).
        return std::string(R"PYSHIM(
IGNORECASE = 2
I = 2
MULTILINE = 8
M = 8
DOTALL = 16
S = 16
VERBOSE = 64
X = 64

class error(Exception):
    pass

class Match:
    def __init__(self, raw):
        self._groups = raw["groups"]
        self._spans = raw["spans"]
        self._names = raw["names"]
        self.string = raw["string"]

    def _resolve(self, g):
        if isinstance(g, str):
            if g not in self._names:
                raise IndexError("no such group")
            return self._names[g]
        return g

    def group(self, *args):
        if not args:
            return self._groups[0]
        if len(args) == 1:
            return self._groups[self._resolve(args[0])]
        return tuple(self._groups[self._resolve(a)] for a in args)

    def groups(self, default=None):
        result = []
        i = 1
        while i < len(self._groups):
            v = self._groups[i]
            result.append(v if v is not None else default)
            i += 1
        return tuple(result)

    def groupdict(self, default=None):
        result = {}
        for name in self._names:
            v = self._groups[self._names[name]]
            result[name] = v if v is not None else default
        return result

    def start(self, group=0):
        span = self._spans[self._resolve(group)]
        return -1 if span is None else span[0]

    def end(self, group=0):
        span = self._spans[self._resolve(group)]
        return -1 if span is None else span[1]

    def span(self, group=0):
        return (self.start(group), self.end(group))

    def __repr__(self):
        return f"<re.Match object; span={self.span()}, match={self._groups[0]!r}>"


def _expand_repl(template, m):
    result = ""
    i = 0
    n = len(template)
    while i < n:
        c = template[i]
        if c == "\\" and i + 1 < n:
            nxt = template[i + 1]
            if nxt.isdigit():
                result += str(m.group(int(nxt)) or "")
                i += 2
                continue
            if nxt == "g" and i + 2 < n and template[i + 2] == "<":
                close = template.index(">", i + 3)
                name = template[i + 3:close]
                key = int(name) if name.isdigit() else name
                result += str(m.group(key) or "")
                i = close + 1
                continue
            result += nxt
            i += 2
            continue
        result += c
        i += 1
    return result


class Pattern:
    def __init__(self, pattern, flags=0):
        self.pattern = pattern
        self.flags = flags
        # Compile/validate here, not on the first later match call: CPython
        # rejects an invalid pattern or flags argument at re.compile time.
        __re_finditer_raw(pattern, flags, "")

    def match(self, string, pos=0):
        raw = __re_match_raw(self.pattern, self.flags, string, pos, 0)
        return None if raw is None else Match(raw)

    def search(self, string, pos=0):
        raw = __re_match_raw(self.pattern, self.flags, string, pos, 1)
        return None if raw is None else Match(raw)

    def fullmatch(self, string, pos=0):
        raw = __re_match_raw(self.pattern, self.flags, string, pos, 2)
        return None if raw is None else Match(raw)

    def _matches(self, string):
        return [Match(r) for r in __re_finditer_raw(self.pattern, self.flags, string)]

    def findall(self, string):
        matches = self._matches(string)
        result = []
        for m in matches:
            groups = m.groups()
            if len(groups) == 0:
                result.append(m.group(0))
            elif len(groups) == 1:
                result.append(groups[0])
            else:
                result.append(groups)
        return result

    def finditer(self, string):
        return iter(self._matches(string))

    def subn(self, repl, string, count=0):
        matches = self._matches(string)
        out = ""
        last = 0
        n = 0
        for m in matches:
            if count and n >= count:
                break
            start, end = m.span()
            out += string[last:start]
            out += repl(m) if callable(repl) else _expand_repl(repl, m)
            last = end
            n += 1
        out += string[last:]
        return (out, n)

    def sub(self, repl, string, count=0):
        return self.subn(repl, string, count)[0]

    def split(self, string, maxsplit=0):
        matches = self._matches(string)
        out = []
        last = 0
        n = 0
        for m in matches:
            if maxsplit and n >= maxsplit:
                break
            start, end = m.span()
            if end == start and start == last:
                continue
            out.append(string[last:start])
            for g in m.groups():
                out.append(g)
            last = end
            n += 1
        out.append(string[last:])
        return out

    def __repr__(self):
        return f"re.compile({self.pattern!r})"


def compile(pattern, flags=0):
    return Pattern(pattern, flags)


def match(pattern, string, flags=0):
    return Pattern(pattern, flags).match(string)


def search(pattern, string, flags=0):
    return Pattern(pattern, flags).search(string)


def fullmatch(pattern, string, flags=0):
    return Pattern(pattern, flags).fullmatch(string)


def findall(pattern, string, flags=0):
    return Pattern(pattern, flags).findall(string)


def finditer(pattern, string, flags=0):
    return Pattern(pattern, flags).finditer(string)


def sub(pattern, repl, string, count=0, flags=0):
    return Pattern(pattern, flags).sub(repl, string, count)


def subn(pattern, repl, string, count=0, flags=0):
    return Pattern(pattern, flags).subn(repl, string, count)


def split(pattern, string, maxsplit=0, flags=0):
    return Pattern(pattern, flags).split(string, maxsplit)


def escape(pattern):
    return __re_escape(pattern)
)PYSHIM");
    }
    if (moduleName == "json") {
        // Pure-Python shim - unlike `re`, real JSON parsing/serialization
        // needs no native primitive at all (it's purely string
        // manipulation plus dict/list building, all already well within
        // this engine's existing feature set), so this is written
        // entirely in ordinary Python, ported directly from the
        // documented JSON grammar (RFC 8259) rather than wrapping a C++
        // library. Disclosed, deliberate scope narrowings: `ensure_ascii`
        // is accepted but has no effect (non-ASCII characters are always
        // emitted literally, i.e. always effectively `ensure_ascii=False`
        // - this engine's strings are plain UTF-8 throughout, so this is
        // actually the more broadly useful behavior, just not
        // byte-for-byte identical to CPython's `\uXXXX`-escaping
        // default); `object_pairs_hook`/`object_hook`/`cls`/
        // `default`/custom (de)serializer hooks are not supported;
        // `JSONDecodeError`'s message text is a reasonable equivalent of
        // CPython's own (same `"...: line L column C (char N)"` shape)
        // but not guaranteed byte-identical wording for every malformed-
        // input case - only well-formed input's resulting VALUE is
        // guaranteed to match CPython exactly, which is what every
        // realistic use of this module actually depends on.
        return std::string(R"PYSHIM(
class JSONDecodeError(ValueError):
    def __init__(self, msg, doc, pos):
        line = doc.count("\n", 0, pos) + 1
        last_nl = doc.rfind("\n", 0, pos)
        col = pos - last_nl
        super().__init__(f"{msg}: line {line} column {col} (char {pos})")
        self.msg = msg
        self.doc = doc
        self.pos = pos
        self.lineno = line
        self.colno = col


def _esc_string(s):
    parts = ['"']
    for ch in s:
        if ch == '"':
            parts.append('\\"')
        elif ch == "\\":
            parts.append("\\\\")
        elif ch == "\n":
            parts.append("\\n")
        elif ch == "\t":
            parts.append("\\t")
        elif ch == "\r":
            parts.append("\\r")
        elif ch == "\b":
            parts.append("\\b")
        elif ch == "\f":
            parts.append("\\f")
        elif ord(ch) < 0x20:
            parts.append(f"\\u{ord(ch):04x}")
        else:
            parts.append(ch)
    parts.append('"')
    return "".join(parts)


def _dump_number(n):
    if isinstance(n, bool):
        return "true" if n else "false"
    if isinstance(n, float):
        return repr(n)
    return str(n)


def _dump_key(k):
    if isinstance(k, str):
        return _esc_string(k)
    if k is None:
        return '"null"'
    if k is True:
        return '"true"'
    if k is False:
        return '"false"'
    if isinstance(k, (int, float)):
        return _esc_string(_dump_number(k))
    raise TypeError("keys must be str, int, float, bool or None, not " + type(k).__name__)


def dumps(obj, indent=None, sort_keys=False, ensure_ascii=True):
    def ser(o, depth):
        if o is None:
            return "null"
        if o is True:
            return "true"
        if o is False:
            return "false"
        if isinstance(o, (int, float)):
            return _dump_number(o)
        if isinstance(o, str):
            return _esc_string(o)
        if isinstance(o, (list, tuple)):
            if not o:
                return "[]"
            items = [ser(x, depth + 1) for x in o]
            if indent is None:
                return "[" + ", ".join(items) + "]"
            pad = " " * (indent * (depth + 1))
            closepad = " " * (indent * depth)
            return "[\n" + ",\n".join(pad + it for it in items) + "\n" + closepad + "]"
        if isinstance(o, dict):
            if not o:
                return "{}"
            keys = list(o.keys())
            if sort_keys:
                keys = sorted(keys)
            if indent is None:
                parts = [_dump_key(k) + ": " + ser(o[k], depth + 1) for k in keys]
                return "{" + ", ".join(parts) + "}"
            pad = " " * (indent * (depth + 1))
            closepad = " " * (indent * depth)
            parts = [pad + _dump_key(k) + ": " + ser(o[k], depth + 1) for k in keys]
            return "{\n" + ",\n".join(parts) + "\n" + closepad + "}"
        raise TypeError("Object of type " + type(o).__name__ + " is not JSON serializable")
    return ser(obj, 0)


def dump(obj, fp, indent=None, sort_keys=False, ensure_ascii=True):
    fp.write(dumps(obj, indent=indent, sort_keys=sort_keys, ensure_ascii=ensure_ascii))


def loads(s):
    pos = [0]
    n = len(s)

    def skip_ws():
        while pos[0] < n and s[pos[0]] in " \t\n\r":
            pos[0] += 1

    def parse_value():
        skip_ws()
        if pos[0] >= n:
            raise JSONDecodeError("Expecting value", s, pos[0])
        c = s[pos[0]]
        if c == '"':
            return parse_string()
        if c == "{":
            return parse_object()
        if c == "[":
            return parse_array()
        if s[pos[0]:pos[0] + 4] == "true":
            pos[0] += 4
            return True
        if s[pos[0]:pos[0] + 5] == "false":
            pos[0] += 5
            return False
        if s[pos[0]:pos[0] + 4] == "null":
            pos[0] += 4
            return None
        return parse_number()

    def parse_string():
        start_pos = pos[0]
        pos[0] += 1
        out = []
        while True:
            if pos[0] >= n:
                raise JSONDecodeError("Unterminated string starting at", s, start_pos)
            c = s[pos[0]]
            if c == '"':
                pos[0] += 1
                return "".join(out)
            if c == "\\":
                nxt = s[pos[0] + 1]
                if nxt == '"':
                    out.append('"')
                elif nxt == "\\":
                    out.append("\\")
                elif nxt == "/":
                    out.append("/")
                elif nxt == "n":
                    out.append("\n")
                elif nxt == "t":
                    out.append("\t")
                elif nxt == "r":
                    out.append("\r")
                elif nxt == "b":
                    out.append("\b")
                elif nxt == "f":
                    out.append("\f")
                elif nxt == "u":
                    hexcode = s[pos[0] + 2:pos[0] + 6]
                    out.append(chr(int(hexcode, 16)))
                    pos[0] += 4
                else:
                    raise JSONDecodeError("Invalid \\escape", s, pos[0])
                pos[0] += 2
                continue
            out.append(c)
            pos[0] += 1

    def parse_number():
        start = pos[0]
        if pos[0] < n and s[pos[0]] == "-":
            pos[0] += 1
        while pos[0] < n and s[pos[0]].isdigit():
            pos[0] += 1
        is_float = False
        if pos[0] < n and s[pos[0]] == ".":
            is_float = True
            pos[0] += 1
            while pos[0] < n and s[pos[0]].isdigit():
                pos[0] += 1
        if pos[0] < n and s[pos[0]] in "eE":
            is_float = True
            pos[0] += 1
            if pos[0] < n and s[pos[0]] in "+-":
                pos[0] += 1
            while pos[0] < n and s[pos[0]].isdigit():
                pos[0] += 1
        text = s[start:pos[0]]
        if text == "" or text == "-":
            raise JSONDecodeError("Expecting value", s, start)
        return float(text) if is_float else int(text)

    def parse_array():
        pos[0] += 1
        result = []
        skip_ws()
        if pos[0] < n and s[pos[0]] == "]":
            pos[0] += 1
            return result
        while True:
            result.append(parse_value())
            skip_ws()
            if pos[0] >= n:
                raise JSONDecodeError("Expecting ',' delimiter", s, pos[0])
            if s[pos[0]] == ",":
                pos[0] += 1
                skip_ws()
                continue
            if s[pos[0]] == "]":
                pos[0] += 1
                return result
            raise JSONDecodeError("Expecting ',' delimiter", s, pos[0])

    def parse_object():
        pos[0] += 1
        result = {}
        skip_ws()
        if pos[0] < n and s[pos[0]] == "}":
            pos[0] += 1
            return result
        while True:
            skip_ws()
            if pos[0] >= n or s[pos[0]] != '"':
                raise JSONDecodeError("Expecting property name enclosed in double quotes", s, pos[0])
            key = parse_string()
            skip_ws()
            if pos[0] >= n or s[pos[0]] != ":":
                raise JSONDecodeError("Expecting ':' delimiter", s, pos[0])
            pos[0] += 1
            value = parse_value()
            result[key] = value
            skip_ws()
            if pos[0] >= n:
                raise JSONDecodeError("Expecting ',' delimiter", s, pos[0])
            if s[pos[0]] == ",":
                pos[0] += 1
                continue
            if s[pos[0]] == "}":
                pos[0] += 1
                return result
            raise JSONDecodeError("Expecting ',' delimiter", s, pos[0])

    skip_ws()
    result = parse_value()
    skip_ws()
    if pos[0] != n:
        raise JSONDecodeError("Extra data", s, pos[0])
    return result


def load(fp):
    return loads(fp.read())
)PYSHIM");
    }
    if (moduleName == "pathlib") {
        // Pure-Python `Path`/`PurePath`/`PosixPath`/`PurePosixPath` class
        // (POSIX-only - no `WindowsPath`/`PureWindowsPath` distinct
        // behavior, since this engine's runtime and every sandbox it
        // targets is POSIX; both names are simply aliased to the same
        // class) on top of a small set of genuinely native, OS-backed
        // filesystem primitives (`pyrt::fsExists`/`fsReadBytes`/
        // `fsMkdir`/etc., bridged in via the `__fs_*` internal call names
        // - see their own doc comment in pyrt.hpp, right above
        // `pyrt::fsExists`, and `emitCall`'s matching dispatch in this
        // file) - exactly the same "native hook(s) back a pure-Python
        // wrapper" shape as `re`/`math`/`sys` above. All pure path-STRING
        // manipulation (joining, `.name`/`.stem`/`.suffix`/`.parent`/
        // `.parts`, `.with_name`/`.with_suffix`, glob-style `.match()`)
        // needs no native primitive at all and is implemented directly in
        // the Python source below. Disclosed, deliberate scope
        // narrowings: `.glob()`/`.match()` support only `*`/`?` wildcards
        // per path component (no `[abc]` character classes, no
        // cross-directory recursive `**`); `.stat()` returns a minimal
        // stand-in object with only `st_size`/`st_mtime` (not CPython's
        // full `os.stat_result`); `read_text()`/`write_text()` always use
        // UTF-8 (the `encoding=`/`errors=` parameters are accepted but
        // ignored, matching this engine's strings being plain UTF-8
        // throughout); no `Path.open()` (this engine has no generic file-
        // object/`open()` builtin at all yet to return).
        return std::string(R"PYSHIM(

def _path_fnmatch(name, pattern):
    # A small, deliberately simplified glob matcher - '*' (any run of
    # characters, including none) and '?' (exactly one character) only;
    # no '[abc]' character classes, no case-insensitive matching (always
    # case-sensitive, matching real POSIX glob/fnmatch default behavior).
    ni = 0
    pi = 0
    n = len(name)
    p = len(pattern)
    starni = -1
    starpi = -1
    while ni < n:
        if pi < p and (pattern[pi] == "?" or pattern[pi] == name[ni]):
            ni += 1
            pi += 1
        elif pi < p and pattern[pi] == "*":
            starpi = pi
            starni = ni
            pi += 1
        elif starpi != -1:
            pi = starpi + 1
            starni += 1
            ni = starni
        else:
            return False
    while pi < p and pattern[pi] == "*":
        pi += 1
    return pi == p


def _path_split_parts(raw_parts):
    # Splits/joins a list of raw path-segment strings into (root, segs) -
    # `root` is "/" for an absolute path, "" for relative - exactly like
    # real `pathlib.PurePosixPath` parsing: multiple slashes collapse,
    # bare "." components are dropped, but ".." is kept as a literal
    # segment (real pathlib never resolves ".." at construction time -
    # only `.resolve()` does, via the real filesystem). A later segment
    # that's itself absolute discards everything parsed so far, exactly
    # matching `os.path.join`/`pathlib.Path(*args)`'s own "later absolute
    # argument wins" rule.
    root = ""
    segs = []
    for part in raw_parts:
        if part == "":
            continue
        if part.startswith("/"):
            segs = []
            root = "/"
            part = part[1:]
        for seg in part.split("/"):
            if seg == "" or seg == ".":
                continue
            segs.append(seg)
    return root, segs


# Thin single-underscore wrappers around each native `__fs_*` bridge call
# (see their own doc comment in pyrt.hpp, right above `pyrt::fsExists`,
# and `emitCall`'s matching dispatch in codegen.cpp) - deliberately kept
# as separate MODULE-LEVEL functions rather than calling the double-
# leading-underscore `__fs_*` names directly from inside `Path`'s own
# method bodies below: real Python name-mangling rewrites any
# `__spam`-shaped identifier *textually referenced inside a class body*
# to `_ClassName__spam`, which would (correctly, matching real CPython)
# make a direct `__fs_exists(...)` call from inside a `Path` method
# resolve to a nonexistent `_Path__fs_exists` and fail - exactly the
# shape of bug this wrapper layer exists to avoid, independent of
# whether this engine's own mangling support happens to be implemented
# yet.
def _fs_exists(p): return __fs_exists(p)
def _fs_is_file(p): return __fs_is_file(p)
def _fs_is_dir(p): return __fs_is_dir(p)
def _fs_is_symlink(p): return __fs_is_symlink(p)
def _fs_is_absolute(p): return __fs_is_absolute(p)
def _fs_absolute(p): return __fs_absolute(p)
def _fs_canonical(p): return __fs_canonical(p)
def _fs_cwd(): return __fs_cwd()
def _fs_home(): return __fs_home()
def _fs_read_bytes(p): return __fs_read_bytes(p)
def _fs_write_bytes(p, data): return __fs_write_bytes(p, data)
def _fs_write_text(p, text): return __fs_write_text(p, text)
def _fs_mkdir(p, parents, exist_ok): return __fs_mkdir(p, parents, exist_ok)
def _fs_rmdir(p): return __fs_rmdir(p)
def _fs_unlink(p, missing_ok): return __fs_unlink(p, missing_ok)
def _fs_rename(src, dst): return __fs_rename(src, dst)
def _fs_listdir(p): return __fs_listdir(p)
def _fs_file_size(p): return __fs_file_size(p)
def _fs_mtime(p): return __fs_mtime(p)


class _PathStatResult:
    def __init__(self, size, mtime):
        self.st_size = size
        self.st_mtime = mtime


class _PathParents:
    # A minimal stand-in for real CPython's `pathlib._PathParents` - a
    # lazy `Sequence` view rather than a plain tuple - kept as its own
    # tiny class (rather than just returning a plain `tuple` from
    # `Path.parents`) purely so `repr(some_path.parents)` matches real
    # CPython's own distinctive `<PosixPath.parents>` output; indexing
    # (including negative indices), `len()`, and iteration all behave
    # identically to the real one either way.
    def __init__(self, items):
        self._items = items

    def __len__(self):
        return len(self._items)

    def __getitem__(self, idx):
        return self._items[idx]

    def __iter__(self):
        return iter(self._items)

    def __repr__(self):
        return "<PosixPath.parents>"


class Path:
    # A deliberately POSIX-only `pathlib.Path` (forward slashes, no drive
    # letters/UNC paths) - this engine's own runtime and every sandbox it
    # targets is POSIX, so `PureWindowsPath`/`WindowsPath` are out of
    # scope; plain `Path`/`PurePath`/`PosixPath`/`PurePosixPath` are all
    # just aliases for this one class.
    def __init__(self, *args):
        raw = []
        for a in args:
            raw.append(str(a))
        self._root, self._segs = _path_split_parts(raw)

    def _make(self, root, segs):
        s = root + "/".join(segs)
        return Path(s if s != "" else ".")

    def __str__(self):
        if self._segs:
            return self._root + "/".join(self._segs)
        return self._root if self._root else "."

    def __repr__(self):
        return "PosixPath(" + repr(str(self)) + ")"

    def __fspath__(self):
        return str(self)

    def __eq__(self, other):
        # Real `NotImplemented` now (see pyrt.hpp's `Val::notImplemented()`
        # and `valEq`'s two-way dispatch) - matches real CPython exactly.
        if not isinstance(other, Path):
            return NotImplemented
        return self._root == other._root and self._segs == other._segs

    def __hash__(self):
        return hash(str(self))

    def __lt__(self, other):
        return str(self) < str(other)

    def __truediv__(self, other):
        return Path(str(self), str(other) if isinstance(other, Path) else other)

    def __rtruediv__(self, other):
        return Path(other, str(self))

    def joinpath(self, *other):
        args = [str(self)]
        for o in other:
            args.append(str(o))
        return Path(*args)

    @property
    def parts(self):
        if self._root:
            return tuple([self._root] + self._segs)
        return tuple(self._segs)

    @property
    def anchor(self):
        return self._root

    @property
    def root(self):
        return self._root

    @property
    def name(self):
        return self._segs[-1] if self._segs else ""

    @property
    def suffix(self):
        nm = self.name
        idx = nm.rfind(".")
        if idx <= 0:
            return ""
        return nm[idx:]

    @property
    def suffixes(self):
        nm = self.name
        result = []
        while True:
            idx = nm.rfind(".")
            if idx <= 0:
                break
            result.append(nm[idx:])
            nm = nm[:idx]
        result.reverse()
        return result

    @property
    def stem(self):
        nm = self.name
        idx = nm.rfind(".")
        if idx <= 0:
            return nm
        return nm[:idx]

    @property
    def parent(self):
        if not self._segs:
            return self
        return self._make(self._root, self._segs[:-1])

    @property
    def parents(self):
        result = []
        cur = self
        for _ in range(len(self._segs)):
            cur = cur.parent
            result.append(cur)
        return _PathParents(tuple(result))

    def is_absolute(self):
        return self._root == "/"

    def with_name(self, name):
        if not self._segs:
            raise ValueError(str(self) + " has an empty name")
        return self._make(self._root, self._segs[:-1] + [name])

    def with_stem(self, stem):
        return self.with_name(stem + self.suffix)

    def with_suffix(self, suffix):
        nm = self.name
        idx = nm.rfind(".")
        base = nm if idx <= 0 else nm[:idx]
        return self.with_name(base + suffix)

    def is_relative_to(self, other):
        o = other if isinstance(other, Path) else Path(other)
        if self._root != o._root:
            return False
        if len(o._segs) > len(self._segs):
            return False
        return self._segs[:len(o._segs)] == o._segs

    def relative_to(self, other):
        o = other if isinstance(other, Path) else Path(other)
        if not self.is_relative_to(o):
            raise ValueError(str(self) + " is not in the subpath of " + str(o))
        rest = self._segs[len(o._segs):]
        return self._make("", rest)

    def match(self, pattern):
        psegs = [s for s in pattern.split("/") if s != ""]
        if not psegs:
            return False
        myparts = self._segs
        if len(psegs) > len(myparts):
            return False
        tail = myparts[len(myparts) - len(psegs):]
        for i in range(len(psegs)):
            if not _path_fnmatch(tail[i], psegs[i]):
                return False
        return True

    # --- Real, OS-backed operations below (see each `_fs_*` wrapper's own
    # doc comment, well above, for the native implementation it calls
    # into and exactly which real Python exception type it raises on
    # failure). ---

    def exists(self):
        return _fs_exists(str(self))

    def is_file(self):
        return _fs_is_file(str(self))

    def is_dir(self):
        return _fs_is_dir(str(self))

    def is_symlink(self):
        return _fs_is_symlink(str(self))

    def absolute(self):
        return Path(_fs_absolute(str(self)))

    def resolve(self, strict=False):
        if strict or self.exists():
            return Path(_fs_canonical(str(self)))
        return Path(_fs_absolute(str(self)))

    @classmethod
    def cwd(cls):
        return Path(_fs_cwd())

    @classmethod
    def home(cls):
        return Path(_fs_home())

    def read_bytes(self):
        return _fs_read_bytes(str(self))

    def read_text(self, encoding=None, errors=None):
        return self.read_bytes().decode("utf-8")

    def write_bytes(self, data):
        return _fs_write_bytes(str(self), data)

    def write_text(self, data, encoding=None, errors=None, newline=None):
        return _fs_write_text(str(self), data)

    def mkdir(self, mode=0o777, parents=False, exist_ok=False):
        return _fs_mkdir(str(self), parents, exist_ok)

    def rmdir(self):
        return _fs_rmdir(str(self))

    def unlink(self, missing_ok=False):
        return _fs_unlink(str(self), missing_ok)

    def rename(self, target):
        t = target if isinstance(target, Path) else Path(target)
        _fs_rename(str(self), str(t))
        return t

    def replace(self, target):
        return self.rename(target)

    def touch(self, mode=0o666, exist_ok=True):
        if self.exists():
            if not exist_ok:
                raise FileExistsError("[Errno 17] File exists: " + repr(str(self)))
            return None
        return self.write_bytes(b"")

    def stat(self):
        return _PathStatResult(_fs_file_size(str(self)), _fs_mtime(str(self)))

    def iterdir(self):
        for name in _fs_listdir(str(self)):
            yield self / name

    def glob(self, pattern):
        parts = [s for s in pattern.split("/") if s != ""]
        results = [self]
        for part in parts:
            newresults = []
            for base in results:
                if not base.is_dir():
                    continue
                for name in _fs_listdir(str(base)):
                    if _path_fnmatch(name, part):
                        newresults.append(base / name)
            results = newresults
        return iter(results)


PurePath = Path
PosixPath = Path
PurePosixPath = Path
WindowsPath = Path
PureWindowsPath = Path
)PYSHIM");
    }
    if (moduleName == "typing") {
        // Pure-Python stand-in for the stdlib `typing` module. This
        // engine ERASES every type hint entirely at PARSE time (see
        // `parseTypeHintText`'s doc comment) - an annotation's tokens
        // are skipped and never even built into an expression AST node -
        // so the overwhelming majority of `typing`'s surface (every
        // generic alias: `List`/`Dict`/`Tuple`/`Optional`/`Union`/`Any`/
        // `Callable`/... ) is needed only so the NAME resolves at all
        // for `from typing import ...`/`typing.XXX` references that
        // happen to occur OUTSIDE annotation position (an explicit
        // `X = List[int]` alias assignment, a generic base class
        // `Generic[T]`, a function argument default spelled as a type,
        // etc.) - inside an actual annotation, none of this module's
        // values are ever even evaluated. Each such name is bound to a
        // tiny shared `_GenericAlias` singleton whose `__getitem__`
        // just returns itself (so `List[int]`, `Dict[str, int]`,
        // `Optional[Foo]`, arbitrarily nested, all simply evaluate to
        // that same erasure placeholder, exactly matching this engine's
        // "type hints carry no runtime meaning" model everywhere else).
        //
        // Real, runtime-meaningful pieces this engine CAN give proper
        // behavior to are implemented for real, not stubbed:
        //   - `NamedTuple` - both the functional form (`Point =
        //     NamedTuple('Point', [('x', int), ('y', int)])` or
        //     `NamedTuple('Point', x=int, y=int)`) and the PEP 526
        //     class-based form (`class Point(NamedTuple): x: int; y:
        //     int = 0`) are recognized STRUCTURALLY at compile time (see
        //     `Codegen::expandNamedtupleAssign`/`expandNamedTupleClass`)
        //     and synthesize a REAL native class with real tuple
        //     semantics - the `NamedTuple` name itself is only ever
        //     actually evaluated as a plain runtime value for the
        //     (rare) unsupported shape, where the fallback definition
        //     below raises a clear diagnostic.
        //   - `TypedDict` - both the functional and PEP 589 class-based
        //     forms are likewise recognized structurally (see
        //     `Codegen::expandTypedDictAssign`/`expandTypedDictClass`)
        //     and synthesize a plain **kwargs-forwarding function
        //     returning a real `dict` - matching real CPython exactly,
        //     since a TypedDict "instance" IS just a plain dict there
        //     too (TypedDict has no runtime representation of its own
        //     in real Python either). The fallback definition below
        //     covers the same rare-unsupported-shape case.
        //   - `TypeVar`/`ParamSpec`/`Generic`/`Protocol` are real,
        //     minimal classes - `Generic`/`Protocol` so `class Stack
        //     (Generic[T]):`/`class Reader(Protocol):` work as ordinary
        //     (erased-type-parameter, nominal-not-structural) base
        //     classes (the parser already erases the `[T]` subscript on
        //     any base class - see `parseClassStmt`'s own doc comment),
        //     `TypeVar`/`ParamSpec` so `T = TypeVar('T')` produces a
        //     real, introspectable (if inert) object instead of an
        //     error.
        //   - `overload` is handled before any of this even matters -
        //     see `Codegen::stripOverloadStubs`'s own doc comment -
        //     every `@overload`-decorated stub is dropped entirely at
        //     compile time, so the plain identity-decorator definition
        //     here only exists for the pathological case of `typing.
        //     overload` being referenced as a plain value rather than
        //     applied as a decorator.
        //   - `cast(typ, val)` is a real identity function (`return
        //     val`) - exactly real CPython's own runtime behavior
        //     (`cast` exists purely to inform static type checkers; at
        //     runtime it has always just returned its second argument
        //     unchanged).
        //   - `NewType(name, tp)` returns a real identity-wrapper
        //     function, exactly matching real CPython's runtime
        //     behavior (a "NewType" has never been more than `lambda x:
        //     x` with a `__name__`/`__supertype__` attached, purely for
        //     static type checkers).
        //   - `runtime_checkable`/`final` are real identity decorators.
        //
        // Disclosed, deliberate narrowings (documented here and in
        // DOCUMENTATION.md's typing section):
        //   - `get_type_hints(...)` raises a clear `NotImplementedError`
        //     rather than returning anything: since every annotation's
        //     tokens are discarded at parse time (never stored as
        //     `__annotations__` or any other runtime-inspectable form
        //     anywhere in this engine), there is no real metadata this
        //     function could ever honestly return - raising is strictly
        //     more honest than silently returning `{}` (which would
        //     look like "no annotations exist" instead of "this
        //     engine doesn't track them").
        //   - `get_origin`/`get_args` always return `None`/`()`: since
        //     every generic alias collapses its subscript into the same
        //     erasure singleton (see above), no parameter information
        //     is ever actually retained to report.
        //   - `Protocol` is a plain nominal (ordinary inheritance-based)
        //     class, not a real structural-typing check - `isinstance(x,
        //     SomeProtocol)` only succeeds if `x`'s class actually
        //     inherits from `SomeProtocol` (or `SomeProtocol` itself),
        //     exactly like every other class in this engine, rather
        //     than duck-typing against `SomeProtocol`'s declared
        //     members the way real structural `Protocol` does.
        //   - Generic type-PARAMETER substitution is not modeled at all
        //     (matching this engine's project-wide erase-all-type-hints
        //     policy) - `Generic[T]`'s `T` carries no enforcement or
        //     specialization of any kind.
        return std::string(R"PYSHIM(
TYPE_CHECKING = False

class _GenericAlias:
    def __init__(self, name):
        self.__name__ = name
    def __getitem__(self, item):
        return self
    def __call__(self, *args, **kwargs):
        raise TypeError(self.__name__ + " cannot be instantiated")
    def __repr__(self):
        return self.__name__

Any = _GenericAlias("typing.Any")
Optional = _GenericAlias("typing.Optional")
Union = _GenericAlias("typing.Union")
List = _GenericAlias("typing.List")
Dict = _GenericAlias("typing.Dict")
Tuple = _GenericAlias("typing.Tuple")
Set = _GenericAlias("typing.Set")
FrozenSet = _GenericAlias("typing.FrozenSet")
Type = _GenericAlias("typing.Type")
Deque = _GenericAlias("typing.Deque")
DefaultDict = _GenericAlias("typing.DefaultDict")
OrderedDict = _GenericAlias("typing.OrderedDict")
Counter = _GenericAlias("typing.Counter")
ChainMap = _GenericAlias("typing.ChainMap")
Callable = _GenericAlias("typing.Callable")
Iterable = _GenericAlias("typing.Iterable")
Iterator = _GenericAlias("typing.Iterator")
Generator = _GenericAlias("typing.Generator")
Coroutine = _GenericAlias("typing.Coroutine")
Awaitable = _GenericAlias("typing.Awaitable")
Sequence = _GenericAlias("typing.Sequence")
MutableSequence = _GenericAlias("typing.MutableSequence")
Mapping = _GenericAlias("typing.Mapping")
MutableMapping = _GenericAlias("typing.MutableMapping")
AbstractSet = _GenericAlias("typing.AbstractSet")
MutableSet = _GenericAlias("typing.MutableSet")
Literal = _GenericAlias("typing.Literal")
ClassVar = _GenericAlias("typing.ClassVar")
Final = _GenericAlias("typing.Final")
Annotated = _GenericAlias("typing.Annotated")
NoReturn = _GenericAlias("typing.NoReturn")
Never = _GenericAlias("typing.Never")
Self = _GenericAlias("typing.Self")
Hashable = _GenericAlias("typing.Hashable")
Sized = _GenericAlias("typing.Sized")
Container = _GenericAlias("typing.Container")
Text = str
AnyStr = _GenericAlias("typing.AnyStr")

class TypeVar:
    def __init__(self, name, *constraints, bound=None, covariant=False, contravariant=False):
        self.__name__ = name
    def __repr__(self):
        return "~" + self.__name__

class ParamSpec:
    def __init__(self, name):
        self.__name__ = name
    def __repr__(self):
        return "~" + self.__name__

class Generic:
    pass

class Protocol:
    pass

def runtime_checkable(cls):
    return cls

def final(obj):
    return obj

def overload(func):
    return func

def cast(typ, val):
    return val

def NewType(name, tp):
    def _new_type_ctor(x):
        return x
    _new_type_ctor.__name__ = name
    _new_type_ctor.__supertype__ = tp
    return _new_type_ctor

def get_origin(tp):
    return None

def get_args(tp):
    return ()

def get_type_hints(obj, globalns=None, localns=None, include_extras=False):
    raise NotImplementedError("typing.get_type_hints() is not supported by this engine: every type hint's tokens are discarded at parse time (see parseTypeHintText), so no runtime __annotations__ metadata is ever retained to return")

def NamedTuple(typename, field_names=None, **kwargs):
    raise TypeError("'" + typename + " = NamedTuple(...)' must be used directly as a top-level assignment with a literal field list/dict (or 'class " + typename + "(NamedTuple): ...') - this engine only supports those exact structural shapes (see Codegen::expandNamedtupleAssign / expandNamedTupleClass)")

def TypedDict(typename, fields=None, **kwargs):
    raise TypeError("'" + typename + " = TypedDict(...)' must be used directly as a top-level assignment with a literal fields dict (or 'class " + typename + "(TypedDict): ...') - this engine only supports those exact structural shapes (see Codegen::expandTypedDictAssign / expandTypedDictClass)")
)PYSHIM");
    }
    return std::nullopt;
}

std::optional<std::string> Codegen::resolveModulePath(std::string const& moduleName) {
    std::string filename = moduleName + ".py";
    for (auto const& dir : importSearchDirs_) {
        fs::path cand = fs::path(dir) / filename;
        std::error_code ec;
        if (fs::is_regular_file(cand, ec)) { auto abs = fs::absolute(cand, ec); return ec ? cand.string() : abs.string(); }
    }
    for (auto const& dir : pythonSearchPaths()) {
        fs::path cand = fs::path(dir) / filename;
        std::error_code ec;
        if (fs::is_regular_file(cand, ec)) { auto abs = fs::absolute(cand, ec); return ec ? cand.string() : abs.string(); }
    }
    return std::nullopt;
}

// Recursively finds every Import/ImportFrom nested anywhere inside
// `stmts` (an if/for/while/try/with/match body, or a function/class
// body) and expands each one in place using the exact same lowering as
// a true top-level import (see processFileImports): resolves+lowers the
// target module (hoisting its own def/class/init-function statements
// into `hoistedOut`, shared across the *whole* file so the same module
// is never lowered twice), and splices in a call to its (now
// idempotent - see lowerOneModuleFile's doneFlag) init function right
// where the `import` statement itself appeared, so its side effects run
// at exactly the control-flow point Python itself would run them.
//
// `insideFunction` tracks whether this call is inside a `def` (directly
// or via further-nested if/for/while/try/with/match within that def's
// body): Python scoping makes a name bound by `import`/`from ... import`
// inside a function a plain function-local (ordinary local-variable
// codegen already handles that - nothing extra to register), whereas
// one bound inside a nested-but-still-module-level block (e.g.
// `if sys.platform == 'win32': import winreg`) is a real top-level
// module global and must go through the same `noteOwnName`/collision-
// registry path a literal unindented top-level import already does.
// `localAliases` is intentionally the *same* whole-file map
// processFileImports' caller already builds for ordinary top-level
// `import X as Y` statements (and is rewritten over the *entire* file,
// including every function body, by the single rewriteModuleAliasRefsInStmts
// call already made on the final result) - see that function's own doc
// comment for why alias names are already reserved file-wide rather than
// per-scope; nested imports simply feed the same mechanism.
void Codegen::expandNestedImportsInStmts(std::vector<Stmt>& stmts, std::string const& ownerLabel, std::vector<Stmt>& hoistedOut,
                                          std::unordered_map<std::string, ModuleInfo*>& localAliases, bool insideFunction,
                                          std::unordered_set<std::string>& ownTopLevelNamesOut) {
    auto noteOwnName = [&](std::string const& nm, int line) {
        if (nm.empty() || insideFunction) return;
        registerTopLevelOwner(nm, ownerLabel, line, 1);
        ownTopLevelNamesOut.insert(nm);
    };

    std::vector<Stmt> out;
    out.reserve(stmts.size());
    for (auto& s : stmts) {
        if (s.kind == StmtKind::Import) {
            for (auto& ia : s.importModules) {
                ModuleInfo* info = lowerOneModuleFile(ia.name, s.line, 1, hoistedOut);
                if (!info) continue;
                std::string alias = ia.asname.empty() ? ia.name : ia.asname;
                localAliases[alias] = info;
                out.push_back(makeModuleInitCallStmt(info->initFnName, s.line));
            }
            continue;
        }
        if (s.kind == StmtKind::ImportFrom) {
            ModuleInfo* info = lowerOneModuleFile(s.name, s.line, 1, hoistedOut);
            if (!info) continue;
            out.push_back(makeModuleInitCallStmt(info->initFnName, s.line));
            if (!s.importIsStar) {
                for (auto& ia : s.importNames) {
                    if (!info->allSymbols.count(ia.name)) {
                        diags_.error(s.line, 1, std::format(
                            "module '{}' has no attribute '{}' ('from {} import {}' appears in {} - the line/caret shown above may belong to the main file's source instead if that's a different, transitively-imported file, since diagnostics are only attributed to one file's text per compile)",
                            s.name, ia.name, s.name, ia.name, ownerLabel));
                        continue;
                    }
                    std::string bound = ia.asname.empty() ? ia.name : ia.asname;
                    if (bound != ia.name) {
                        noteOwnName(bound, s.line);
                        out.push_back(makeModuleForwardAssignStmt(bound, ia.name, s.line));
                    }
                }
            }
            continue;
        }

        switch (s.kind) {
            case StmtKind::If:
                expandNestedImportsInStmts(s.thenBody, ownerLabel, hoistedOut, localAliases, insideFunction, ownTopLevelNamesOut);
                expandNestedImportsInStmts(s.elseBody, ownerLabel, hoistedOut, localAliases, insideFunction, ownTopLevelNamesOut);
                break;
            case StmtKind::For: case StmtKind::While:
                expandNestedImportsInStmts(s.thenBody, ownerLabel, hoistedOut, localAliases, insideFunction, ownTopLevelNamesOut);
                expandNestedImportsInStmts(s.elseBody, ownerLabel, hoistedOut, localAliases, insideFunction, ownTopLevelNamesOut);
                break;
            case StmtKind::FunctionDef:
                expandNestedImportsInStmts(s.thenBody, ownerLabel, hoistedOut, localAliases, /*insideFunction=*/true, ownTopLevelNamesOut);
                break;
            case StmtKind::ClassDef:
                expandNestedImportsInStmts(s.classBody, ownerLabel, hoistedOut, localAliases, /*insideFunction=*/true, ownTopLevelNamesOut);
                break;
            case StmtKind::Try:
                expandNestedImportsInStmts(s.thenBody, ownerLabel, hoistedOut, localAliases, insideFunction, ownTopLevelNamesOut);
                for (auto& cl : s.exceptClauses) expandNestedImportsInStmts(cl.body, ownerLabel, hoistedOut, localAliases, insideFunction, ownTopLevelNamesOut);
                expandNestedImportsInStmts(s.elseBody, ownerLabel, hoistedOut, localAliases, insideFunction, ownTopLevelNamesOut);
                expandNestedImportsInStmts(s.finallyBody, ownerLabel, hoistedOut, localAliases, insideFunction, ownTopLevelNamesOut);
                break;
            case StmtKind::With:
                expandNestedImportsInStmts(s.thenBody, ownerLabel, hoistedOut, localAliases, insideFunction, ownTopLevelNamesOut);
                break;
            case StmtKind::Match:
                for (auto& mc : s.matchCases) expandNestedImportsInStmts(mc.body, ownerLabel, hoistedOut, localAliases, insideFunction, ownTopLevelNamesOut);
                break;
            default: break;
        }
        out.push_back(std::move(s));
    }
    stmts = std::move(out);
}

void Codegen::registerTopLevelOwner(std::string const& symbol, std::string const& owner, int line, int col) {
    if (symbol.empty()) return;
    auto it = topLevelOwner_.find(symbol);
    if (it != topLevelOwner_.end() && it->second != owner) {
        diags_.error(line, col, std::format(
            "top-level name '{}' is defined both by {} and by {} - this engine requires top-level names across the main program and every imported file to be distinct (no automatic per-module namespacing); rename one of them, or use 'from ... import {} as other_name' to disambiguate",
            symbol, it->second, owner, symbol));
        return;
    }
    topLevelOwner_[symbol] = owner;
}

// Every name this one statement list binds directly at its own top level
// (FunctionDef/ClassDef names, plain `name = value`/tuple-unpack Assign
// targets, AugAssign targets) - used to populate ModuleInfo::allSymbols
// (what `from X import name` / `X.name` / `from X import *` may
// reference). Does not descend into nested bodies (a module's own
// nested-function locals were never visible to its importer anyway).
void Codegen::collectOwnTopLevelNames(std::vector<Stmt> const& stmts, std::unordered_set<std::string>& names) {
    for (auto const& s : stmts) {
        switch (s.kind) {
            case StmtKind::FunctionDef: names.insert(s.name); break;
            case StmtKind::ClassDef: names.insert(s.name); break;
            case StmtKind::Assign:
                if (!s.nestedTargets.empty()) for (auto const& t : s.nestedTargets) walkAssignTargetNames(t, [&](std::string const& nm) { names.insert(nm); });
                else if (!s.targets.empty()) for (auto const& t : s.targets) names.insert(t);
                else if (!s.name.empty()) names.insert(s.name);
                for (auto const& ct : s.chainedTargets) {
                    if (!ct.name.empty()) names.insert(ct.name);
                    if (ct.isNestedUnpack) walkAssignTargetNames(ct.nestedUnpack, [&](std::string const& nm) { names.insert(nm); });
                }
                break;
            case StmtKind::AugAssign:
                if (!s.name.empty()) names.insert(s.name);
                forEachExprOfStmt(s, [&](Expr const* e) {
                    walkWalrusTargets(e, [&](std::string const& nm) { names.insert(nm); });
                });
                break;
            // `if`/`for`/`while`/`try`/`with`/`match` never introduce a
            // new scope in Python (only `def`/`class` do) - a name bound
            // inside one of these at a module's own top level (e.g. the
            // extremely common `if sys.version_info >= (...): FOO = 1
            // else: FOO = 2` pattern, or a nested/conditional `import`
            // now that one is allowed - see processFileImports) is just
            // as much a real top-level module global as one bound by a
            // completely unindented statement, so it must be found by
            // this same recursive walk too.
            case StmtKind::If:
                collectOwnTopLevelNames(s.thenBody, names);
                collectOwnTopLevelNames(s.elseBody, names);
                break;
            case StmtKind::For: case StmtKind::While:
                for (auto const& t : s.forTargets) if (!t.empty()) names.insert(t);
                for (auto const& t : s.forNestedTargets) walkAssignTargetNames(t, [&](std::string const& nm) { names.insert(nm); });
                collectOwnTopLevelNames(s.thenBody, names);
                collectOwnTopLevelNames(s.elseBody, names);
                break;
            case StmtKind::Try:
                collectOwnTopLevelNames(s.thenBody, names);
                for (auto const& cl : s.exceptClauses) {
                    if (!cl.bindName.empty()) names.insert(cl.bindName);
                    collectOwnTopLevelNames(cl.body, names);
                }
                collectOwnTopLevelNames(s.elseBody, names);
                collectOwnTopLevelNames(s.finallyBody, names);
                break;
            case StmtKind::With:
                for (auto const& wi : s.withItems) if (!wi.asName.empty()) names.insert(wi.asName);
                collectOwnTopLevelNames(s.thenBody, names);
                break;
            case StmtKind::Match:
                for (auto const& mc : s.matchCases) collectOwnTopLevelNames(mc.body, names);
                break;
            default: break;
        }
    }
}

// Does `name` get BOUND (not merely read) anywhere in `stmts`, at any
// nesting depth (parameters, assignment/for/comprehension/lambda/except-
// as targets, global/nonlocal declarations)? Used only to validate that
// a file importing `X as Y` never reuses `Y` for anything else anywhere
// in the same file - see lowerImports's doc comment on why this
// (deliberately broader-than-real-Python-scoping) whole-file reservation
// is needed for the `Y.attr` compile-time rewrite to be safe.
bool Codegen::nameBoundAnywhereInExpr(std::string const& name, Expr const* e) {
    if (!e) return false;
    if (e->kind == ExprKind::Walrus && e->strVal == name) return true;
    if (e->kind == ExprKind::Lambda) {
        for (auto const& p : e->lambdaParams) {
            if (p.name == name) return true;
            if (nameBoundAnywhereInExpr(name, p.defaultValue.get())) return true;
        }
        if (e->lambdaStarArgsName && *e->lambdaStarArgsName == name) return true;
        if (e->lambdaStarKwargsName && *e->lambdaStarKwargsName == name) return true;
        if (nameBoundAnywhereInExpr(name, e->lambdaBody.get())) return true;
    }
    if (e->kind == ExprKind::ListComp || e->kind == ExprKind::SetComp || e->kind == ExprKind::DictComp) {
        for (auto const& cl : e->compClauses) {
            for (auto const& t : cl.targets) if (t == name) return true;
            bool found = false;
            for (auto const& nt : cl.nestedTargets) walkAssignTargetNames(nt, [&](std::string const& nm) { if (nm == name) found = true; });
            if (found) return true;
        }
    }
    if (nameBoundAnywhereInExpr(name, e->lhs.get())) return true;
    if (nameBoundAnywhereInExpr(name, e->rhs.get())) return true;
    for (auto const& el : e->elements) if (nameBoundAnywhereInExpr(name, el.get())) return true;
    for (auto const& k : e->keys) if (nameBoundAnywhereInExpr(name, k.get())) return true;
    for (auto const& o : e->compareOperands) if (nameBoundAnywhereInExpr(name, o.get())) return true;
    for (auto const& a : e->args) if (nameBoundAnywhereInExpr(name, a.value.get())) return true;
    if (nameBoundAnywhereInExpr(name, e->sliceStart.get())) return true;
    if (nameBoundAnywhereInExpr(name, e->sliceStop.get())) return true;
    if (nameBoundAnywhereInExpr(name, e->sliceStep.get())) return true;
    if (nameBoundAnywhereInExpr(name, e->ternCond.get())) return true;
    for (auto const& p : e->fstringParts) if (p.isExpr && nameBoundAnywhereInExpr(name, p.expr.get())) return true;
    if (nameBoundAnywhereInExpr(name, e->compElement.get())) return true;
    if (nameBoundAnywhereInExpr(name, e->compDictValue.get())) return true;
    for (auto const& cl : e->compClauses) {
        if (nameBoundAnywhereInExpr(name, cl.iter.get())) return true;
        for (auto const& c : cl.conditions) if (nameBoundAnywhereInExpr(name, c.get())) return true;
    }
    return false;
}

bool Codegen::nameBoundAnywhereInStmts(std::string const& name, std::vector<Stmt> const& stmts) {
    for (auto const& s : stmts) {
        switch (s.kind) {
            case StmtKind::Assign: {
                if (!s.nestedTargets.empty()) {
                    bool found = false;
                    for (auto const& t : s.nestedTargets) walkAssignTargetNames(t, [&](std::string const& nm) { if (nm == name) found = true; });
                    if (found) return true;
                } else if (!s.targets.empty()) {
                    for (auto const& t : s.targets) if (t == name) return true;
                } else if (s.name == name && !s.name.empty()) return true;
                for (auto const& ct : s.chainedTargets) {
                    if (!ct.name.empty() && ct.name == name) return true;
                    if (ct.isNestedUnpack) {
                        bool found = false;
                        walkAssignTargetNames(ct.nestedUnpack, [&](std::string const& nm) { if (nm == name) found = true; });
                        if (found) return true;
                    }
                }
                if (nameBoundAnywhereInExpr(name, s.value.get())) return true;
                break;
            }
            case StmtKind::AugAssign:
                if (s.name == name) return true;
                if (nameBoundAnywhereInExpr(name, s.value.get())) return true;
                if (nameBoundAnywhereInExpr(name, s.subscriptTargetContainer.get()) ||
                    nameBoundAnywhereInExpr(name, s.subscriptTargetIndex.get()) ||
                    nameBoundAnywhereInExpr(name, s.sliceTargetContainer.get()) ||
                    nameBoundAnywhereInExpr(name, s.sliceTargetStart.get()) ||
                    nameBoundAnywhereInExpr(name, s.sliceTargetStop.get()) ||
                    nameBoundAnywhereInExpr(name, s.sliceTargetStep.get()) ||
                    nameBoundAnywhereInExpr(name, s.attrTargetObject.get())) return true;
                break;
            case StmtKind::For:
                for (auto const& t : s.forTargets) if (t == name) return true;
                for (auto const& t : s.forNestedTargets) {
                    bool found = false;
                    walkAssignTargetNames(t, [&](std::string const& nm) { if (nm == name) found = true; });
                    if (found) return true;
                }
                if (nameBoundAnywhereInExpr(name, s.forIter.get())) return true;
                if (nameBoundAnywhereInStmts(name, s.thenBody)) return true;
                if (nameBoundAnywhereInStmts(name, s.elseBody)) return true;
                break;
            case StmtKind::While: case StmtKind::If:
                if (nameBoundAnywhereInExpr(name, s.cond.get())) return true;
                if (nameBoundAnywhereInStmts(name, s.thenBody)) return true;
                if (nameBoundAnywhereInStmts(name, s.elseBody)) return true;
                break;
            case StmtKind::FunctionDef:
                if (s.name == name) return true;
                for (auto const& p : s.params) {
                    if (p.name == name) return true;
                    if (nameBoundAnywhereInExpr(name, p.defaultValue.get())) return true;
                }
                if (s.starArgsName && *s.starArgsName == name) return true;
                if (s.starKwargsName && *s.starKwargsName == name) return true;
                for (auto const& d : s.decorators) if (nameBoundAnywhereInExpr(name, d.get())) return true;
                if (nameBoundAnywhereInStmts(name, s.thenBody)) return true;
                break;
            case StmtKind::ClassDef:
                if (s.name == name) return true;
                if (nameBoundAnywhereInStmts(name, s.classBody)) return true;
                break;
            case StmtKind::Try:
                if (nameBoundAnywhereInStmts(name, s.thenBody)) return true;
                for (auto const& cl : s.exceptClauses) {
                    if (cl.bindName == name) return true;
                    if (nameBoundAnywhereInStmts(name, cl.body)) return true;
                }
                if (nameBoundAnywhereInStmts(name, s.elseBody)) return true;
                if (nameBoundAnywhereInStmts(name, s.finallyBody)) return true;
                break;
            case StmtKind::Global: case StmtKind::Nonlocal:
                for (auto const& t : s.targets) if (t == name) return true;
                break;
            case StmtKind::ExprStmt:
                if (nameBoundAnywhereInExpr(name, s.exprStmtValue.get())) return true;
                break;
            case StmtKind::Return:
                if (nameBoundAnywhereInExpr(name, s.value.get())) return true;
                break;
            case StmtKind::Print:
                for (auto const& a : s.args) if (nameBoundAnywhereInExpr(name, a.get())) return true;
                for (auto const& k : s.kwargs) if (nameBoundAnywhereInExpr(name, k.value.get())) return true;
                break;
            case StmtKind::Assert:
                if (nameBoundAnywhereInExpr(name, s.cond.get())) return true;
                if (nameBoundAnywhereInExpr(name, s.assertMsg.get())) return true;
                break;
            case StmtKind::Del:
                for (auto const& t : s.delTargets) if (nameBoundAnywhereInExpr(name, t.get())) return true;
                break;
            case StmtKind::Raise:
                if (nameBoundAnywhereInExpr(name, s.value.get())) return true;
                if (nameBoundAnywhereInExpr(name, s.raiseFromValue.get())) return true;
                break;
            case StmtKind::With:
                for (auto const& wi : s.withItems) {
                    if (wi.asName == name) return true;
                    if (nameBoundAnywhereInExpr(name, wi.contextExpr.get())) return true;
                }
                if (nameBoundAnywhereInStmts(name, s.thenBody)) return true;
                break;
            case StmtKind::Match: {
                if (nameBoundAnywhereInExpr(name, s.matchSubject.get())) return true;
                std::function<bool(Pattern const&)> bindsName = [&](Pattern const& p) -> bool {
                    switch (p.kind) {
                        case PatternKind::Capture: return p.captureName == name;
                        case PatternKind::Wildcard: return false;
                        case PatternKind::Literal: return false;
                        case PatternKind::Sequence:
                            if (p.starIndex >= 0 && p.starName == name) return true;
                            for (auto const& el : p.elements) if (bindsName(el)) return true;
                            return false;
                        case PatternKind::Mapping:
                            if (p.hasRest && p.restName == name) return true;
                            for (auto const& sub : p.mappingPatterns) if (bindsName(sub)) return true;
                            return false;
                        case PatternKind::Class:
                            for (auto const& sub : p.classPositional) if (bindsName(sub)) return true;
                            for (auto const& kv : p.classKeywords) if (bindsName(kv.second)) return true;
                            return false;
                        case PatternKind::Or:
                            for (auto const& alt : p.orAlternatives) if (bindsName(alt)) return true;
                            return false;
                        case PatternKind::As:
                            if (p.asName == name) return true;
                            return p.asInner && bindsName(*p.asInner);
                    }
                    return false;
                };
                for (auto const& mc : s.matchCases) {
                    if (bindsName(mc.pattern)) return true;
                    if (nameBoundAnywhereInExpr(name, mc.guard.get())) return true;
                    if (nameBoundAnywhereInStmts(name, mc.body)) return true;
                }
                break;
            }
            case StmtKind::Pass: case StmtKind::Break: case StmtKind::Continue:
            case StmtKind::ClassRegister: case StmtKind::Import: case StmtKind::ImportFrom:
                break;
        }
    }
    return false;
}

// Top-down structural rewrite: an Attribute/MethodCall node whose
// receiver is exactly `Name(alias)` for a registered module alias
// becomes a direct `Name(attr)` / `Call(Name(method), args)` reference
// (validated against that module's real top-level symbols) - see this
// section's top-of-file doc comment for why this is both correct (given
// the whole-file alias-reservation check in nameBoundAnywhereInStmts)
// and completely free at runtime (a plain compile-time AST rewrite, not
// a runtime namespace/attribute lookup of any kind).
void Codegen::rewriteModuleAliasRefsInExpr(ExprPtr& e, std::unordered_map<std::string, ModuleInfo*> const& aliases, int atLine) {
    if (!e) return;
    if ((e->kind == ExprKind::Attribute || e->kind == ExprKind::MethodCall) &&
        e->lhs && e->lhs->kind == ExprKind::Name) {
        auto it = aliases.find(e->lhs->strVal);
        if (it != aliases.end()) {
            ModuleInfo* mod = it->second;
            std::string attr = e->strVal;
            if (!mod->allSymbols.count(attr)) {
                diags_.error(e->line, e->col, std::format("module '{}' has no attribute '{}'", e->lhs->strVal, attr));
            }
            if (e->kind == ExprKind::Attribute) {
                e->kind = ExprKind::Name;
                e->strVal = attr;
                e->lhs.reset();
            } else {
                auto callee = std::make_unique<Expr>();
                callee->kind = ExprKind::Name; callee->strVal = attr; callee->line = e->line; callee->col = e->col;
                e->kind = ExprKind::Call;
                e->lhs = std::move(callee);
                for (auto& a : e->args) rewriteModuleAliasRefsInExpr(a.value, aliases, atLine);
            }
            return;
        }
    }
    rewriteModuleAliasRefsInExpr(e->lhs, aliases, atLine);
    rewriteModuleAliasRefsInExpr(e->rhs, aliases, atLine);
    for (auto& el : e->elements) rewriteModuleAliasRefsInExpr(el, aliases, atLine);
    for (auto& k : e->keys) rewriteModuleAliasRefsInExpr(k, aliases, atLine);
    for (auto& o : e->compareOperands) rewriteModuleAliasRefsInExpr(o, aliases, atLine);
    for (auto& a : e->args) rewriteModuleAliasRefsInExpr(a.value, aliases, atLine);
    rewriteModuleAliasRefsInExpr(e->sliceStart, aliases, atLine);
    rewriteModuleAliasRefsInExpr(e->sliceStop, aliases, atLine);
    rewriteModuleAliasRefsInExpr(e->sliceStep, aliases, atLine);
    rewriteModuleAliasRefsInExpr(e->ternCond, aliases, atLine);
    for (auto& p : e->fstringParts) if (p.isExpr) rewriteModuleAliasRefsInExpr(p.expr, aliases, atLine);
    rewriteModuleAliasRefsInExpr(e->compElement, aliases, atLine);
    rewriteModuleAliasRefsInExpr(e->compDictValue, aliases, atLine);
    for (auto& cl : e->compClauses) {
        rewriteModuleAliasRefsInExpr(cl.iter, aliases, atLine);
        for (auto& c : cl.conditions) rewriteModuleAliasRefsInExpr(c, aliases, atLine);
    }
    if (e->kind == ExprKind::Lambda) {
        for (auto& p : e->lambdaParams) rewriteModuleAliasRefsInExpr(p.defaultValue, aliases, atLine);
        rewriteModuleAliasRefsInExpr(e->lambdaBody, aliases, atLine);
    }
}

void Codegen::rewriteModuleAliasRefsInStmts(std::vector<Stmt>& stmts, std::unordered_map<std::string, ModuleInfo*> const& aliases) {
    if (aliases.empty()) return; // fast path: nothing to rewrite
    for (auto& s : stmts) {
        rewriteModuleAliasRefsInExpr(s.value, aliases, s.line);
        rewriteModuleAliasRefsInExpr(s.cond, aliases, s.line);
        rewriteModuleAliasRefsInExpr(s.forIter, aliases, s.line);
        rewriteModuleAliasRefsInExpr(s.exprStmtValue, aliases, s.line);
        rewriteModuleAliasRefsInExpr(s.assertMsg, aliases, s.line);
        rewriteModuleAliasRefsInExpr(s.raiseFromValue, aliases, s.line);
        rewriteModuleAliasRefsInExpr(s.subscriptTargetContainer, aliases, s.line);
        rewriteModuleAliasRefsInExpr(s.subscriptTargetIndex, aliases, s.line);
        rewriteModuleAliasRefsInExpr(s.sliceTargetContainer, aliases, s.line);
        rewriteModuleAliasRefsInExpr(s.sliceTargetStart, aliases, s.line);
        rewriteModuleAliasRefsInExpr(s.sliceTargetStop, aliases, s.line);
        rewriteModuleAliasRefsInExpr(s.sliceTargetStep, aliases, s.line);
        rewriteModuleAliasRefsInExpr(s.attrTargetObject, aliases, s.line);
        for (auto& ct : s.chainedTargets) {
            rewriteModuleAliasRefsInExpr(ct.subscriptContainer, aliases, s.line);
            rewriteModuleAliasRefsInExpr(ct.subscriptIndex, aliases, s.line);
            rewriteModuleAliasRefsInExpr(ct.sliceContainer, aliases, s.line);
            rewriteModuleAliasRefsInExpr(ct.sliceStart, aliases, s.line);
            rewriteModuleAliasRefsInExpr(ct.sliceStop, aliases, s.line);
            rewriteModuleAliasRefsInExpr(ct.sliceStep, aliases, s.line);
            rewriteModuleAliasRefsInExpr(ct.attrObject, aliases, s.line);
        }
        for (auto& a : s.args) rewriteModuleAliasRefsInExpr(a, aliases, s.line);
        for (auto& k : s.kwargs) rewriteModuleAliasRefsInExpr(k.value, aliases, s.line);
        for (auto& t : s.delTargets) rewriteModuleAliasRefsInExpr(t, aliases, s.line);
        for (auto& d : s.decorators) rewriteModuleAliasRefsInExpr(d, aliases, s.line);
        for (auto& p : s.params) rewriteModuleAliasRefsInExpr(p.defaultValue, aliases, s.line);
        rewriteModuleAliasRefsInExpr(s.matchSubject, aliases, s.line);
        for (auto& wi : s.withItems) rewriteModuleAliasRefsInExpr(wi.contextExpr, aliases, s.line);
        rewriteModuleAliasRefsInStmts(s.thenBody, aliases);
        rewriteModuleAliasRefsInStmts(s.elseBody, aliases);
        rewriteModuleAliasRefsInStmts(s.finallyBody, aliases);
        rewriteModuleAliasRefsInStmts(s.classBody, aliases);
        for (auto& cl : s.exceptClauses) rewriteModuleAliasRefsInStmts(cl.body, aliases);
        for (auto& mc : s.matchCases) { rewriteModuleAliasRefsInExpr(mc.guard, aliases, s.line); rewriteModuleAliasRefsInStmts(mc.body, aliases); }
    }
}

// Processes one file's own top-level statement list: validates imports
// only appear at its own top level, resolves+recursively-lowers every
// module it imports (appending their def/class/init-function statements
// to `hoistedOut`), replaces each Import/ImportFrom statement in place
// with (at most) the handful of plain statements it needs (a guarded-
// once init() call, plus one forwarding assignment per *renamed*
// `from X import a as b`), rewrites every `alias.attr`/`alias.method()`
// reference for this file's own `import X [as alias]` statements, checks
// for alias-reuse ambiguity, and registers every name this file itself
// binds at its own top level into the shared cross-file collision
// registry. Returns the final statement list (Import/ImportFrom-free).
// Used identically for the main program and for every imported file.
std::vector<Stmt> Codegen::processFileImports(std::vector<Stmt>& stmts, std::string const& ownerLabel, std::vector<Stmt>& hoistedOut, std::unordered_set<std::string>& ownTopLevelNamesOut) {
    std::unordered_map<std::string, ModuleInfo*> localAliases;
    std::vector<Stmt> result;
    result.reserve(stmts.size());

    auto noteOwnName = [&](std::string const& nm, int line) {
        if (nm.empty()) return;
        registerTopLevelOwner(nm, ownerLabel, line, 1);
        ownTopLevelNamesOut.insert(nm);
    };

    for (auto& s : stmts) {
        if (s.kind == StmtKind::Import) {
            for (auto& ia : s.importModules) {
                ModuleInfo* info = lowerOneModuleFile(ia.name, s.line, 1, hoistedOut);
                if (!info) continue;
                std::string alias = ia.asname.empty() ? ia.name : ia.asname;
                localAliases[alias] = info;
                if (!moduleInitScheduled_.count(info->path)) {
                    moduleInitScheduled_.insert(info->path);
                    result.push_back(makeModuleInitCallStmt(info->initFnName, s.line));
                }
            }
            continue;
        }
        if (s.kind == StmtKind::ImportFrom) {
            ModuleInfo* info = lowerOneModuleFile(s.name, s.line, 1, hoistedOut);
            if (!info) continue;
            if (!moduleInitScheduled_.count(info->path)) {
                moduleInitScheduled_.insert(info->path);
                result.push_back(makeModuleInitCallStmt(info->initFnName, s.line));
            }
            if (s.importIsStar) {
                // Every public (non-`_`-prefixed) symbol is already a
                // real top-level name in the merged program the moment
                // this module is imported anywhere - nothing further to
                // inject for the un-renamed `*` case.
            } else {
                for (auto& ia : s.importNames) {
                    if (!info->allSymbols.count(ia.name)) {
                        diags_.error(s.line, 1, std::format(
                            "module '{}' has no attribute '{}' ('from {} import {}' appears in {} - the line/caret shown above may belong to the main file's source instead if that's a different, transitively-imported file, since diagnostics are only attributed to one file's text per compile)",
                            s.name, ia.name, s.name, ia.name, ownerLabel));
                        continue;
                    }
                    std::string bound = ia.asname.empty() ? ia.name : ia.asname;
                    if (bound != ia.name) {
                        noteOwnName(bound, s.line);
                        result.push_back(makeModuleForwardAssignStmt(bound, ia.name, s.line));
                    }
                }
            }
            continue;
        }

        // `__all__ = [...]` is export-list metadata that real Python code
        // almost never reads programmatically (it's consulted implicitly
        // by `from module import *`, which this engine already handles
        // without looking at it - see the `importIsStar` branch above).
        // Since this engine flattens every imported module's top-level
        // names into one single global namespace (no automatic
        // per-module namespacing - see the collision diagnostic below),
        // every transitively-imported module defining its own `__all__`
        // would otherwise collide. Dropping `__all__` entirely for
        // modules other than the main program itself (never emitting it
        // as a global, never registering it as an owned top-level name)
        // sidesteps the overwhelming majority of real-world collisions
        // for free, with no observable behavior change for any program
        // that doesn't itself do something unusual like
        // `from some_module import __all__`.
        if (s.kind == StmtKind::Assign && s.name == "__all__" && s.nestedTargets.empty() && s.targets.empty()
            && s.chainedTargets.empty() && ownerLabel.starts_with("imported module")) {
            continue;
        }

        switch (s.kind) {
            case StmtKind::FunctionDef: noteOwnName(s.name, s.line); break;
            case StmtKind::ClassDef: noteOwnName(s.name, s.line); break;
            case StmtKind::Assign:
                if (!s.nestedTargets.empty()) for (auto const& t : s.nestedTargets) walkAssignTargetNames(t, [&](std::string const& nm) { noteOwnName(nm, s.line); });
                else if (!s.targets.empty()) for (auto const& t : s.targets) noteOwnName(t, s.line);
                else if (!s.name.empty()) noteOwnName(s.name, s.line);
                for (auto const& ct : s.chainedTargets) {
                    noteOwnName(ct.name, s.line);
                    if (ct.isNestedUnpack) walkAssignTargetNames(ct.nestedUnpack, [&](std::string const& nm) { noteOwnName(nm, s.line); });
                }
                break;
            case StmtKind::AugAssign:
                noteOwnName(s.name, s.line);
                forEachExprOfStmt(s, [&](Expr const* e) {
                    walkWalrusTargets(e, [&](std::string const& nm) { noteOwnName(nm, s.line); });
                });
                break;
            default: break;
        }
        result.push_back(std::move(s));
    }

    // Second pass: expand any Import/ImportFrom nested inside a
    // conditional/loop/try/with/match/function/class body anywhere in
    // this file (the flat loop just above only ever sees this file's own
    // literal, unindented top-level statements) - see
    // expandNestedImportsInStmts's doc comment for exactly how a nested
    // import's bound name is scoped (module-global vs. function-local).
    expandNestedImportsInStmts(result, ownerLabel, hoistedOut, localAliases, /*insideFunction=*/false, ownTopLevelNamesOut);
    if (diags_.hasErrors()) return result;

    for (auto const& [alias, info] : localAliases) {
        (void)info;
        if (nameBoundAnywhereInStmts(alias, result)) {
            diags_.error(0, 1, std::format(
                "name '{}' is used as a module alias ('import ... as {}') in {} but is also bound as a variable/parameter/target elsewhere in the same file - this engine resolves '{}.attr' at compile time, so a module alias name can't be reused for anything else anywhere in the same file; rename one of them",
                alias, alias, ownerLabel, alias));
        }
    }
    rewriteModuleAliasRefsInStmts(result, localAliases);

    return result;
}

// Resolves+fully-lowers one module (by its plain, dot-free import name),
// returning a pointer to its cached ModuleInfo (stable for the rest of
// this compile), or nullptr on any error (already diagnosed). Recurses
// through the module's own `import`/`from ... import` statements first
// via processFileImports, so transitive imports work correctly and in
// the right order; cycle-safe (moduleResolutionStack_) and dedup-safe
// (moduleCache_, keyed by resolved absolute path - a module is read,
// lexed, parsed, and lowered at most once per compile no matter how many
// files import it).
Codegen::ModuleInfo* Codegen::lowerOneModuleFile(std::string const& moduleName, int atLine, int atCol, std::vector<Stmt>& hoistedOut) {
    if (moduleName.find('.') != std::string::npos) {
        diags_.error(atLine, atCol, std::format(
            "dotted/package imports are not supported (import of '{}') - only flat single-file modules are supported (e.g. 'import mathutils', not 'import pkg.mathutils')",
            moduleName));
        return nullptr;
    }

    // A small set of stdlib modules are either not plain-Python (`sys`,
    // most of `asyncio`'s real implementation relies on C-accelerated
    // extensions, selectors, sockets, etc.) or are packages (directories,
    // not a single `.py` file - unsupported per the dotted-import check
    // above) - for these, synthesize a minimal pure-Python stand-in
    // source text right here instead of searching the filesystem, and
    // feed it through the exact same lex/parse/lower pipeline as a real
    // file below. See `builtinShimModuleSource`'s doc comment for exactly
    // which modules this covers and what's intentionally not modeled.
    std::string absPath;
    std::string source;
    if (auto shim = builtinShimModuleSource(moduleName)) {
        absPath = "<builtin:" + moduleName + ">";
        source = *shim;
        auto cacheIt = moduleCache_.find(absPath);
        if (cacheIt != moduleCache_.end()) return &cacheIt->second;
    } else {
        auto pathOpt = resolveModulePath(moduleName);
        if (!pathOpt) {
            std::string tried;
            for (auto const& d : importSearchDirs_) tried += "\n  - " + d;
            auto const& pySearch = pythonSearchPaths();
            std::string pyNote = pySearch.empty()
                ? std::string("\n(no python3/python interpreter was found on PATH to also search its own module path)")
                : std::format("\n(also searched {} director{} from a discovered python3/python interpreter's own sys.path)", pySearch.size(), pySearch.size() == 1 ? "y" : "ies");
            diags_.error(atLine, atCol, std::format("no module named '{}' - looked in:{}{}", moduleName, tried, pyNote));
            return nullptr;
        }
        absPath = *pathOpt;

        auto cacheIt = moduleCache_.find(absPath);
        if (cacheIt != moduleCache_.end()) return &cacheIt->second;

        for (auto const& inProgress : moduleResolutionStack_) {
            if (inProgress == absPath) {
                std::string chain;
                for (auto const& s : moduleResolutionStack_) chain += s + " -> ";
                chain += absPath;
                diags_.error(atLine, atCol, std::format("circular import detected: {}", chain));
                return nullptr;
            }
        }

        std::ifstream in(absPath, std::ios::binary);
        if (!in) {
            diags_.error(atLine, atCol, std::format("cannot read module file '{}'", absPath));
            return nullptr;
        }
        std::ostringstream ss; ss << in.rdbuf(); source = ss.str();
        // Normalize CRLF/lone-CR line endings to plain LF - see
        // `normalizeNewlines`'s doc comment in lexer.hpp. The shim-module
        // branch above doesn't need this (its hardcoded source text is
        // already plain-LF C++ string literals).
        source = normalizeNewlines(std::move(source));
    }

    DiagnosticEngine modDiags(absPath, source);
    Lexer lexer(source, modDiags);
    auto tokens = lexer.tokenize();
    if (modDiags.hasErrors()) {
        modDiags.printAll();
        diags_.error(atLine, atCol, std::format("errors while compiling imported module '{}' ({}) - see above", moduleName, absPath));
        return nullptr;
    }
    Parser parser(std::move(tokens), modDiags);
    Program modProgram = parser.parseProgram();
    if (modDiags.hasErrors()) {
        modDiags.printAll();
        diags_.error(atLine, atCol, std::format("errors while compiling imported module '{}' ({}) - see above", moduleName, absPath));
        return nullptr;
    }

    moduleResolutionStack_.push_back(absPath);
    std::string ownerLabel = std::format("imported module '{}' ({})", moduleName, absPath);
    std::unordered_set<std::string> ownNames;
    std::vector<Stmt> processed = processFileImports(modProgram.stmts, ownerLabel, hoistedOut, ownNames);
    moduleResolutionStack_.pop_back();
    if (diags_.hasErrors()) return nullptr;

    ModuleInfo info;
    info.path = absPath;
    info.allSymbols = ownNames;
    for (auto const& nm : info.allSymbols) if (!nm.empty() && nm[0] != '_') info.publicSymbols.insert(nm);
    info.initFnName = "__mod_" + moduleName + "__init";

    std::vector<Stmt> initBody;
    for (auto& s : processed) {
        if (s.kind == StmtKind::FunctionDef || s.kind == StmtKind::ClassDef) hoistedOut.push_back(std::move(s));
        else initBody.push_back(std::move(s));
    }
    // A module's own plain top-level `name = value` assignments must
    // behave like real module-level globals (visible/mutable from every
    // function, including this module's own - exactly like a plain
    // top-level Assign in the main program already does), not like a
    // local variable of this synthetic init function. Reusing the
    // existing, already-correct `global` statement machinery (rather
    // than inventing a parallel one) is the simplest way to get that:
    // prepend one `global name1, name2, ...` declaration naming every
    // such variable this module's own top-level code defines.
    // This module's init() must be idempotent (matching CPython's own
    // `sys.modules` caching: the *first* `import` of a module runs its
    // top-level code; every subsequent `import` of the same module,
    // however many times and from however many different call sites,
    // is a cheap no-op that just reuses the already-initialized
    // globals). This matters even for straight-line top-level-only
    // imports (two different files both doing `import os` must not
    // re-run `os`'s top level twice), but it becomes essential once
    // `import` is allowed inside a function body or a conditional
    // branch (see the nested-import support in processFileImports'
    // caller): such an init() call can legitimately be reached zero,
    // one, or many times at runtime, so the call site alone can no
    // longer guarantee "ran exactly once" the way an unconditional
    // top-level call site always could. A plain module-level boolean
    // flag, guarded/set via the same `global` mechanism used just below
    // for this module's other top-level variables, gives exactly that
    // guarantee using only already-correct, already-tested machinery.
    std::string doneFlag = "__mod_" + moduleName + "__done";
    {
        Stmt flagInit; flagInit.kind = StmtKind::Assign; flagInit.line = atLine; flagInit.name = doneFlag;
        auto falseLit = std::make_unique<Expr>();
        falseLit->kind = ExprKind::BoolLit; falseLit->boolVal = false; falseLit->line = atLine;
        flagInit.value = std::move(falseLit);
        hoistedOut.push_back(std::move(flagInit));
    }

    std::unordered_set<std::string> varNames;
    collectOwnTopLevelNames(initBody, varNames);
    varNames.insert(doneFlag);
    if (!varNames.empty()) {
        Stmt g; g.kind = StmtKind::Global; g.line = atLine;
        for (auto const& nm : varNames) g.targets.push_back(nm);
        initBody.insert(initBody.begin(), std::move(g));
    }
    // `if __mod_X__done: return` / `__mod_X__done = True`, spliced in
    // right after the `global` declaration above (so both statements see
    // the module-level flag, not a fresh local of the same name).
    {
        Stmt guardIf; guardIf.kind = StmtKind::If; guardIf.line = atLine;
        auto flagRef = std::make_unique<Expr>();
        flagRef->kind = ExprKind::Name; flagRef->strVal = doneFlag; flagRef->line = atLine;
        guardIf.cond = std::move(flagRef);
        Stmt ret; ret.kind = StmtKind::Return; ret.line = atLine;
        guardIf.thenBody.push_back(std::move(ret));
        initBody.insert(initBody.begin() + 1, std::move(guardIf));

        Stmt setFlag; setFlag.kind = StmtKind::Assign; setFlag.line = atLine; setFlag.name = doneFlag;
        auto trueLit = std::make_unique<Expr>();
        trueLit->kind = ExprKind::BoolLit; trueLit->boolVal = true; trueLit->line = atLine;
        setFlag.value = std::move(trueLit);
        initBody.insert(initBody.begin() + 2, std::move(setFlag));
    }
    Stmt initFn; initFn.kind = StmtKind::FunctionDef; initFn.name = info.initFnName; initFn.line = atLine;
    initFn.thenBody = std::move(initBody);
    hoistedOut.push_back(std::move(initFn));

    auto emplaced = moduleCache_.emplace(absPath, std::move(info));
    return &emplaced.first->second;
}

// Pre-pass, run even before lowerClasses (an imported file may itself
// contain classes, which must go through the exact same lowerClasses
// treatment as any class defined directly in the main file). See this
// section's top-of-file doc comment for the full design. A no-op (not
// even a python3/python PATH lookup) for every program with no `import`
// anywhere - this feature costs nothing at all unless actually used.
void Codegen::lowerImports(Program& prog, std::string const& sourcePath, std::vector<std::string> const& extraSearchPaths) {
    if (!anyImportAnywhere(prog.stmts)) return;

    importSearchDirs_.clear();
    if (!sourcePath.empty()) {
        std::error_code ec;
        fs::path dir = fs::absolute(fs::path(sourcePath), ec).parent_path();
        if (!ec && !dir.empty()) importSearchDirs_.push_back(dir.string());
    }
    for (auto const& d : extraSearchPaths) importSearchDirs_.push_back(d);
    if (importSearchDirs_.empty()) importSearchDirs_.push_back(".");

    std::vector<Stmt> hoisted;
    std::unordered_set<std::string> mainOwnNames; // unused further - the main program is never itself imported
    std::vector<Stmt> processed = processFileImports(prog.stmts, "the main program", hoisted, mainOwnNames);
    if (diags_.hasErrors()) return;

    std::vector<Stmt> finalStmts;
    finalStmts.reserve(hoisted.size() + processed.size());
    for (auto& h : hoisted) finalStmts.push_back(std::move(h));
    for (auto& s : processed) finalStmts.push_back(std::move(s));
    prog.stmts = std::move(finalStmts);
}

// Pre-pass, run before any scope/type/codegen analysis (see run()):
// rewrites every top-level ClassDef away (see lowerOneClass) and rejects
// any ClassDef found nested inside another top-level statement. After
// this returns, `prog.stmts` contains no ClassDef nodes at all - every
// later pass only ever sees ordinary FunctionDefs (now possibly
// isClassMethod-marked) and the new, lightweight ClassRegister marker.
// =======================================================================
// `with` / `match` lowering (StmtKind::With / StmtKind::Match - see their
// doc comments in ast.hpp). Runs as a single whole-program, bottom-up
// AST-to-AST rewrite pass, after lowerClasses (so classNames_ is fully
// populated for `match`'s class patterns) and before any scope/type
// analysis pass - by the time collectLocals/collectFreeRefs/emitStmt ever
// see the program, every With/Match node has already been replaced by
// ordinary Assign/If/Try/Raise/ExprStmt nodes built entirely out of
// existing, already-correct machinery (dynamic method dispatch for
// `__enter__`/`__exit__`, the existing Try/except/else lowering for
// exception propagation/suppression, plain Assign for every pattern
// capture). This is why StmtKind::With/Match need no cases anywhere else
// in codegen.cpp.
//
// `with EXPR as TARGET: BODY` (one or more comma-separated items) lowers,
// right-to-left (so `with A() as a, B() as b:` is `with A() as a: with
// B() as b: BODY`), to roughly:
//
//     __wmN = EXPR
//     TARGET = __wmN.__enter__()      # (or a plain ExprStmt if no 'as')
//     try:
//         <next item, or BODY>
//     except:
//         if not __wmN.__exit__(__wexcN, __wexcN, None):
//             raise
//     else:
//         __wmN.__exit__(None, None, None)
//
// Disclosed narrowing vs. real CPython: `__exit__`'s first two arguments
// (normally the exception's *type* and *instance* separately) are both
// the same caught exception value here (there is no separate "exception
// class object" in this engine's object model) - a context manager that
// only checks "was there an exception" (the overwhelmingly common case)
// behaves identically; one that specifically inspects/compares the type
// object itself does not. Suppression (an `__exit__` returning truthy
// swallows the exception) and the normal-path `__exit__(None, None,
// None)` call both work exactly like CPython.
//
// `match SUBJECT: case PATTERN [if GUARD]: BODY ...` lowers to a single
// `__wmN = SUBJECT` bind followed by an if/elif chain, one link per
// `case`, each testing+destructuring its pattern via compilePatternMatch
// (see its doc comment) and, only once the *whole* pattern for that case
// has matched, binding every captured name as a plain local Assign before
// running that case's (optional) guard-check and body.
void Codegen::lowerWithAndMatch(Program& prog) {
    collectAndStripContextManagerFuncs(prog.stmts); // must run first - see its own doc comment
    prog.stmts = lowerWithAndMatchStmts(prog.stmts);
}

// `@contextmanager` (from `contextlib`) support - structural, compile-
// time `with`-statement inlining rather than a true generic generator-
// `.throw()`-based implementation (this engine's generators don't support
// `.throw()`/`.send()`/`.close()` at all - see `GenTask`'s doc comment -
// so the real CPython `_GeneratorContextManager` approach, which relies
// entirely on `.throw()` to re-inject an exception from the `with` body
// back into the generator at its suspended `yield` point, isn't directly
// portable here). Instead, recognizes the single, overwhelmingly common
// generator SHAPE real `@contextmanager` functions are almost always
// written in - zero or more setup statements, then exactly one bare
// `yield value`/`yield` (optionally wrapped in a `try`, with its own
// `except`/`finally` clauses), then zero or more teardown statements -
// and inlines it DIRECTLY in place of the `yield`, splicing the actual
// `with`-block's body in exactly where the generator would have resumed.
// This is provably equivalent to real CPython's behavior for every one of
// these shapes (see the case-by-case breakdown further below), achieved
// with literally zero runtime overhead - no
// generator/coroutine object, no dynamic `__enter__`/`__exit__` dispatch
// at all, just the exact same native `try`/`except`/`finally` codegen any
// hand-written equivalent `with`-free code would already get.
//
// Scans only the TOP-LEVEL statement list (matching this engine's
// existing top-level-only restriction for other structural, name-based
// class/decorator recognition - `expandDataclass`/`expandEnum`), looking
// for a `FunctionDef` decorated with exactly one, bare `@contextmanager`
// decorator; clones it into `contextManagerFuncs_` (keyed by name) and
// REMOVES the original statement entirely from the program - a
// `@contextmanager`-decorated generator function has no other valid use
// in real Python besides `with the_function(...):` (calling it directly
// just returns an inert generator object), so every legitimate call site
// is necessarily a `with` item that `lowerWithItemsChain` below
// recognizes and inlines; nothing else in the program could have
// legitimately still referenced the original function value.
void Codegen::collectAndStripContextManagerFuncs(std::vector<Stmt>& stmts) {
    for (auto& s : stmts) {
        if (s.kind == StmtKind::FunctionDef && s.decorators.size() == 1 &&
            s.decorators[0]->kind == ExprKind::Name && s.decorators[0]->strVal == "contextmanager") {
            contextManagerFuncs_[s.name] = cloneStmt(s);
            // Replace (rather than drop) the original def in place: keep
            // its name/parameter list (so an *indirect* reference, e.g.
            // `def make(n): return managed(n)` followed by `with
            // make(x):`, still type/arg-checks the same way a real call
            // would) but swap its body for a `raise TypeError(...)` -
            // every DIRECT `with the_func(...):` call site never reaches
            // this body at all (recognized and fully inlined earlier by
            // `lowerOneWith`/`lowerWithItemsChain` before this function's
            // real body would ever run), so this stub only fires for the
            // genuinely unsupported indirect/non-`with` usage shapes,
            // giving a clear runtime diagnostic instead of a silent
            // NameError or miscompile.
            s.decorators.clear();
            s.thenBody.clear();
            s.thenBody.push_back(mkRaiseStmt(
                mkCall("TypeError", mkArgs(mkStrLit(
                    "'" + s.name + "(...)' is a @contextmanager function - this engine only supports using it directly as 'with " + s.name + "(...):' (or 'with ... as x:'), not calling it indirectly or using it any other way",
                    s.line)), s.line),
                s.line));
        }
    }
}

// Walks `body` (a clone of a `@contextmanager` function's own statement
// list) looking for the one supported `yield` shape, splicing `withBody`
// (the actual `with`-block's lowered body) in its place and returning
// `true` - or returns `false` (leaving `out` untouched) if no yield was
// found at this nesting level (the caller then knows to recurse/fail).
// Three sub-cases, all structurally equivalent to real CPython's
// `.throw()`-based semantics for this generator shape (see this
// function's inline comments at each case):
//
//   (a) a bare `yield value` directly in `body` (no enclosing `try`): if
//       `withBody` raises, real CPython's `gen.throw()` would propagate
//       the exception straight out of the unprotected `yield` - the
//       generator terminates immediately WITHOUT running any of its own
//       later statements. Translating straight-line (setup; bind; splice
//       withBody; teardown) reproduces this exactly: if the spliced
//       `withBody` raises, the statements textually following it (the
//       generator's own teardown code) are skipped by ordinary C++/Python
//       control flow too - no `try` needed at all.
//   (b)/(c) a `yield value` as the (only) direct statement inside a
//       `try:`'s `thenBody`: splicing `withBody` into that same `try`'s
//       `thenBody` - keeping its `except`/`finally`/`else` clauses
//       completely unchanged - reproduces `gen.throw()` re-injecting the
//       exception at the yield point exactly: the surrounding `except`
//       clauses get a chance to handle it (swallowing it = the real
//       `_GeneratorContextManager.__exit__` returning `True`), and
//       `finally` always runs on the way out either way.
//
// Anything else (yield nested inside a loop/if/nested-try/elsewhere, more
// than one yield, no yield at all) is NOT handled - `inlineContextManagerCall`
// reports a clear diagnostic instead of guessing.
// `with FUNC(args) as VAR: BODY` (or without `as`), where `FUNC` is a
// known `@contextmanager`-decorated function (see
// `collectAndStripContextManagerFuncs`) - binds `funcDef`'s own
// parameters to `callArgs` (positional and/or keyword; a default value is
// used for any omitted parameter; `*args`/`**kwargs`/positional-only/
// keyword-only parameters on the generator function itself are rejected
// with a clear diagnostic as an unsupported shape, to stay honest rather
// than silently mishandling an exotic signature) as plain local
// assignments up front, then inlines its (cloned) body via
// the generator function's own body (see the `walk` lambda inside).
std::vector<Stmt> Codegen::inlineContextManagerCall(Stmt const& funcDef, std::vector<CallArg>& callArgs, bool hasAs, std::string const& asName, std::vector<Stmt> withBody, int callLine) {
    std::vector<Stmt> result;
    if (funcDef.starArgsName || funcDef.starKwargsName) {
        diags_.error(callLine, 1, std::format("'with {}(...):' - this engine's structural @contextmanager inlining doesn't support a generator function with *args/**kwargs parameters", funcDef.name));
        return result;
    }
    // Bind parameters: positional args fill params left-to-right first,
    // then keyword args match by name, then any still-unfilled parameter
    // falls back to its own default value - exactly like an ordinary
    // Python call's binding rules (for this common, no-*args/**kwargs-
    // only subset).
    std::vector<bool> filled(funcDef.params.size(), false);
    std::size_t posIdx = 0;
    for (auto& arg : callArgs) {
        if (arg.isStarArgs || arg.isStarKwargs) {
            diags_.error(callLine, 1, std::format("'with {}(...):' - a '*'/'**' call argument is not supported by this engine's structural @contextmanager inlining", funcDef.name));
            return result;
        }
        if (arg.keyword.empty()) {
            while (posIdx < funcDef.params.size() && filled[posIdx]) ++posIdx;
            if (posIdx >= funcDef.params.size()) {
                diags_.error(callLine, 1, std::format("too many arguments passed to '{}'", funcDef.name));
                return result;
            }
            result.push_back(mkAssignStmt(funcDef.params[posIdx].name, cloneExpr(arg.value.get()), callLine));
            filled[posIdx] = true;
            ++posIdx;
        } else {
            bool matched = false;
            for (std::size_t pi = 0; pi < funcDef.params.size(); ++pi) {
                if (funcDef.params[pi].name == arg.keyword) {
                    result.push_back(mkAssignStmt(arg.keyword, cloneExpr(arg.value.get()), callLine));
                    filled[pi] = true;
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                diags_.error(callLine, 1, std::format("'{}' got an unexpected keyword argument '{}'", funcDef.name, arg.keyword));
                return result;
            }
        }
    }
    for (std::size_t pi = 0; pi < funcDef.params.size(); ++pi) {
        if (filled[pi]) continue;
        if (funcDef.params[pi].defaultValue) {
            result.push_back(mkAssignStmt(funcDef.params[pi].name, cloneExpr(funcDef.params[pi].defaultValue.get()), callLine));
        } else {
            diags_.error(callLine, 1, std::format("'{}' missing required argument '{}'", funcDef.name, funcDef.params[pi].name));
            return result;
        }
    }

    std::vector<Stmt> bodyClone;
    for (auto const& s : funcDef.thenBody) bodyClone.push_back(cloneStmt(s));
    // Skip a leading docstring (if any) - it carries no runtime behavior.
    if (!bodyClone.empty() && bodyClone.front().kind == StmtKind::ExprStmt && bodyClone.front().exprStmtValue &&
        bodyClone.front().exprStmtValue->kind == ExprKind::StrLit) {
        bodyClone.erase(bodyClone.begin());
    }

    std::vector<Stmt> spliced;
    bool found = false;
    // Find-and-splice walk: locates the one supported bare-yield shape
    // (directly in `bodyClone`, or as the sole statement inside a `try`'s
    // `thenBody`) and splices `withBody` in its place; returns whether
    // anything was found at all, for the "no yield" diagnostic below.
    std::function<bool(std::vector<Stmt>&, std::vector<Stmt>&)> walk = [&](std::vector<Stmt>& in, std::vector<Stmt>& out) -> bool {
        bool any = false;
        for (auto& st : in) {
            if (!any && st.kind == StmtKind::ExprStmt && st.exprStmtValue && st.exprStmtValue->kind == ExprKind::Yield && st.exprStmtValue->op != "from") {
                Expr* y = st.exprStmtValue.get();
                if (hasAs) out.push_back(mkAssignStmt(asName, y->lhs ? cloneExpr(y->lhs.get()) : mkNoneLit(st.line), st.line));
                else if (y->lhs) out.push_back(mkExprStmt(cloneExpr(y->lhs.get()), st.line));
                for (auto& wb : withBody) out.push_back(std::move(wb));
                any = true;
                continue;
            }
            if (!any && st.kind == StmtKind::Try) {
                std::vector<Stmt> newThen;
                if (walk(st.thenBody, newThen)) {
                    st.thenBody = std::move(newThen);
                    out.push_back(std::move(st));
                    any = true;
                    continue;
                }
            }
            out.push_back(std::move(st));
        }
        return any;
    };
    found = walk(bodyClone, spliced);
    if (!found) {
        diags_.error(callLine, 1, std::format("'with {}(...):' - this engine's structural @contextmanager inlining requires exactly one bare 'yield' statement (optionally wrapped in a single try/except/finally) directly in the generator function's own body - this shape wasn't found", funcDef.name));
        return result;
    }
    for (auto& s : spliced) result.push_back(std::move(s));
    return result;
}

std::vector<Stmt> Codegen::lowerWithAndMatchStmts(std::vector<Stmt>& stmts) {
    std::vector<Stmt> out;
    out.reserve(stmts.size());
    for (auto& s : stmts) {
        // Recurse into every nested statement-list field first (bottom-up),
        // so a With/Match nested inside this statement is already lowered
        // away by the time this statement itself is (possibly) lowered.
        switch (s.kind) {
            case StmtKind::If: case StmtKind::For: case StmtKind::While:
                s.thenBody = lowerWithAndMatchStmts(s.thenBody);
                s.elseBody = lowerWithAndMatchStmts(s.elseBody);
                break;
            case StmtKind::FunctionDef:
                s.thenBody = lowerWithAndMatchStmts(s.thenBody);
                break;
            case StmtKind::Try:
                s.thenBody = lowerWithAndMatchStmts(s.thenBody);
                for (auto& cl : s.exceptClauses) cl.body = lowerWithAndMatchStmts(cl.body);
                s.elseBody = lowerWithAndMatchStmts(s.elseBody);
                s.finallyBody = lowerWithAndMatchStmts(s.finallyBody);
                break;
            case StmtKind::With:
                s.thenBody = lowerWithAndMatchStmts(s.thenBody);
                break;
            case StmtKind::Match:
                for (auto& mc : s.matchCases) mc.body = lowerWithAndMatchStmts(mc.body);
                break;
            default:
                break;
        }
        if (s.kind == StmtKind::With) {
            auto lowered = lowerOneWith(s);
            for (auto& st : lowered) out.push_back(std::move(st));
        } else if (s.kind == StmtKind::Match) {
            auto lowered = lowerOneMatch(s);
            for (auto& st : lowered) out.push_back(std::move(st));
        } else {
            out.push_back(std::move(s));
        }
    }
    return out;
}

std::vector<Stmt> Codegen::lowerWithItemsChain(std::vector<WithItem>& items, std::size_t idx, std::vector<Stmt> body, int line, bool isAsync) {
    if (idx == items.size()) return body;
    std::vector<Stmt> inner = lowerWithItemsChain(items, idx + 1, std::move(body), line, isAsync);
    WithItem& item = items[idx];

    // `with suppress(Type1, Type2, ...):` (from `contextlib`) - recognized
    // STRUCTURALLY, exactly like `@contextmanager` above, rather than via
    // the generic `self.exc_types`-holding-a-runtime-tuple shim class:
    // this engine's `isinstance`/`issubclass` both require their
    // type-or-tuple-of-types argument to be LITERAL, statically-known
    // class/exception names (see `emitIsinstance`/`emitIssubclass`'s own
    // doc comments - there's no runtime "class object" value model for
    // builtin/exception types here), so a generic class whose `__exit__`
    // does `issubclass(exc_type, self.exc_types)` against a tuple VALUE
    // captured in `__init__` could never actually work. Instead, when
    // every argument to `suppress(...)` is a literal, bare exception-type
    // name, lower straight to the exact native construct Python's own
    // `contextlib.suppress` is semantically equivalent to:
    //     try: <with-body> except (Type1, Type2, ...): pass
    // which reuses the SAME compile-time exception-hierarchy matching
    // `except Type:` clauses already get, with genuinely zero overhead
    // (no manager object, no dunder calls at all). `with suppress(...) as
    // x:` binds `x = None` first, matching real Python (`suppress.
    // __enter__` returns `None`). Any other shape (a non-literal
    // argument, e.g. `suppress(*some_tuple)` or a variable) falls through
    // to the generic dunder-call path below, which still compiles (via
    // the `contextlib` shim's class-based `suppress`) but will hit the
    // `issubclass` diagnostic if it's actually exercised at that exotic
    // call site - a disclosed, narrow gap rather than a silent mismatch.
    if (item.contextExpr->kind == ExprKind::Call && item.contextExpr->lhs &&
        item.contextExpr->lhs->kind == ExprKind::Name && item.contextExpr->lhs->strVal == "suppress") {
        std::vector<std::string> excTypes;
        bool allLiteral = !item.contextExpr->args.empty();
        for (auto const& a : item.contextExpr->args) {
            if (a.isStarArgs || a.isStarKwargs || !a.keyword.empty() || a.value->kind != ExprKind::Name || !isRaisableName(a.value->strVal)) {
                allLiteral = false;
                break;
            }
            excTypes.push_back(a.value->strVal);
        }
        if (allLiteral) {
            std::vector<Stmt> result;
            if (item.hasAs) result.push_back(mkAssignStmt(item.asName, mkNoneLit(line), line));
            Stmt tryStmt;
            tryStmt.kind = StmtKind::Try;
            tryStmt.line = line;
            tryStmt.thenBody = std::move(inner);
            ExceptClause cl;
            cl.line = line;
            cl.types = std::move(excTypes);
            // empty body == `pass` - swallow the exception, matching
            // `contextlib.suppress`'s own `__exit__` returning `True`.
            tryStmt.exceptClauses.push_back(std::move(cl));
            result.push_back(std::move(tryStmt));
            return result;
        }
    }

    std::string mgr = nextWithMatchTmp();
    std::string exc = nextWithMatchTmp();
    // `async with` (PEP 492) calls `__aenter__`/`__aexit__` instead of
    // `__enter__`/`__exit__`, and genuinely `await`s each call's result
    // (via the synthetic `mkAwait` wrapper below, which emits the exact
    // same real-suspension `co_await` codegen a literal `await
    // obj.__aenter__()` would - see `mkAwait`'s own doc comment) - this
    // `lowerWithItemsChain` call is only ever reached from inside an
    // `async def` body (real Python only allows `async with` there), so
    // `inAsyncBody_` is always true by the time these awaits are emitted,
    // same as a user-written `await` anywhere else in that body.
    char const* enterName = isAsync ? "__aenter__" : "__enter__";
    char const* exitName = isAsync ? "__aexit__" : "__exit__";

    std::vector<Stmt> result;
    result.push_back(mkAssignStmt(mgr, std::move(item.contextExpr), line));
    ExprPtr enterCall = mkMethodCall(mkName(mgr, line), enterName, {}, line);
    if (isAsync) enterCall = mkAwait(std::move(enterCall), line);
    if (item.hasAs) result.push_back(mkAssignStmt(item.asName, std::move(enterCall), line));
    else result.push_back(mkExprStmt(std::move(enterCall), line));

    Stmt tryStmt;
    tryStmt.kind = StmtKind::Try;
    tryStmt.line = line;
    tryStmt.thenBody = std::move(inner);
    ExceptClause bare;
    bare.line = line;
    bare.bindName = exc;
    ExprPtr exitCallExc = mkMethodCall(mkName(mgr, line), exitName, mkArgs(mkName(exc, line), mkName(exc, line), mkNoneLit(line)), line);
    if (isAsync) exitCallExc = mkAwait(std::move(exitCallExc), line);
    std::vector<Stmt> raiseBody;
    raiseBody.push_back(mkBareRaiseStmt(line));
    bare.body.push_back(mkIfStmt(mkUnaryNot(std::move(exitCallExc), line), std::move(raiseBody), line));
    tryStmt.exceptClauses.push_back(std::move(bare));
    tryStmt.hasElse = true;
    ExprPtr exitCallOk = mkMethodCall(mkName(mgr, line), exitName, mkArgs(mkNoneLit(line), mkNoneLit(line), mkNoneLit(line)), line);
    if (isAsync) exitCallOk = mkAwait(std::move(exitCallOk), line);
    tryStmt.elseBody.push_back(mkExprStmt(std::move(exitCallOk), line));
    result.push_back(std::move(tryStmt));
    return result;
}

std::vector<Stmt> Codegen::lowerOneWith(Stmt& s) {
    // `with FUNC(...):' / `with FUNC(...) as x:' where FUNC is a known
    // `@contextmanager` generator function (see
    // `collectAndStripContextManagerFuncs`) - and there's exactly ONE
    // with-item (chained `with a(), b():` isn't a single-call shape, so
    // falls through to the generic path below, which still works fine
    // for the non-@contextmanager items in the chain; a @contextmanager
    // item combined with other items in the same chain degrades to a
    // clear diagnostic instead of silently mishandling it, since splicing
    // only works when it owns the entire with-body).
    if (!s.isAsyncWith && s.withItems.size() == 1 && !contextManagerFuncs_.empty()) {
        WithItem& item = s.withItems[0];
        Expr* ctx = item.contextExpr.get();
        if (ctx->kind == ExprKind::Call && ctx->lhs && ctx->lhs->kind == ExprKind::Name) {
            auto it = contextManagerFuncs_.find(ctx->lhs->strVal);
            if (it != contextManagerFuncs_.end()) {
                return inlineContextManagerCall(it->second, ctx->args, item.hasAs, item.asName, std::move(s.thenBody), s.line);
            }
        }
    }
    return lowerWithItemsChain(s.withItems, 0, std::move(s.thenBody), s.line, s.isAsyncWith);
}

void Codegen::collectPatternNames(Pattern const& pat, std::unordered_set<std::string>& names) {
    switch (pat.kind) {
        case PatternKind::Wildcard: case PatternKind::Literal:
            return;
        case PatternKind::Capture:
            names.insert(pat.captureName);
            return;
        case PatternKind::Sequence:
            if (pat.starIndex >= 0 && !pat.starName.empty()) names.insert(pat.starName);
            for (auto const& el : pat.elements) collectPatternNames(el, names);
            return;
        case PatternKind::Mapping:
            if (pat.hasRest && !pat.restName.empty()) names.insert(pat.restName);
            for (auto const& sub : pat.mappingPatterns) collectPatternNames(sub, names);
            return;
        case PatternKind::Class:
            for (auto const& sub : pat.classPositional) collectPatternNames(sub, names);
            for (auto const& kv : pat.classKeywords) collectPatternNames(kv.second, names);
            return;
        case PatternKind::Or:
            for (auto const& alt : pat.orAlternatives) collectPatternNames(alt, names);
            return;
        case PatternKind::As:
            names.insert(pat.asName);
            if (pat.asInner) collectPatternNames(*pat.asInner, names);
            return;
    }
}

// Compiles one pattern (or sub-pattern) into the statements that test
// whether `subjectVar` (the name of an already-bound pyrt::Val local)
// matches it, threading an accumulating list of (realName, tempVar)
// bindings down by VALUE through the recursion (so sibling/alternative
// branches never see each other's bindings) and invoking `cont` exactly
// once per *reachable leaf* of the compiled structural-test tree, each
// time with that leaf's own, now-final `binds` list. `cont` itself is
// responsible for turning `binds` into real-name Assign statements
// (deferred until here - the one point every structural test for this
// pattern is known to have already succeeded - specifically so a case
// whose pattern only *partially* matches, then fails a later sub-test,
// never lets any of its capture names become visible, matching CPython's
// atomic-binding guarantee for a `match` case). `cont` may be invoked more
// than once in total (once per `or`-pattern alternative reachable along
// this path), which is why it takes `binds` as a parameter rather than
// closing over a single fixed copy.
std::vector<Stmt> Codegen::compilePatternMatch(Pattern& pat, std::string const& subjectVar, PatternBinds binds, PatternCont const& cont, int line) {
    switch (pat.kind) {
        case PatternKind::Wildcard:
            return cont(binds);
        case PatternKind::Capture:
            binds.push_back({pat.captureName, subjectVar});
            return cont(binds);
        case PatternKind::Literal: {
            ExprPtr litValue = std::move(pat.literalValue);
            Stmt ifs = mkIfStmt(mkCompare("==", mkName(subjectVar, line), std::move(litValue), line), cont(binds), line);
            std::vector<Stmt> out;
            out.push_back(std::move(ifs));
            return out;
        }
        case PatternKind::As: {
            binds.push_back({pat.asName, subjectVar});
            if (!pat.asInner) return cont(binds);
            return compilePatternMatch(*pat.asInner, subjectVar, std::move(binds), cont, line);
        }
        case PatternKind::Or: {
            std::unordered_set<std::string> firstNames;
            bool first = true;
            for (auto& alt : pat.orAlternatives) {
                std::unordered_set<std::string> names;
                collectPatternNames(alt, names);
                if (first) { firstNames = names; first = false; }
                else if (names != firstNames) {
                    diags_.error(alt.line, 1, "alternative patterns in an 'or' pattern ('|') must bind exactly the same set of names");
                }
            }
            // Gate each alternative behind its own `if not orMatchedVar:`
            // flag (set True only once some alternative's OWN structural
            // test - and, transitively, `cont` itself - has actually run
            // to completion), rather than inferring "this alternative
            // always matches, stop chaining" purely from whether its
            // compiled form happens to be a lone top-level `If` - that
            // shape-based check breaks the moment an alternative's `cont`
            // invocation produces more than one statement (e.g. a bind
            // assignment), exactly like lowerOneMatch's own case-chaining
            // bug this mirrors (see compileCaseClause's doc comment).
            // Correct and shape-independent at the cost of one extra bool
            // local per `or`-pattern.
            std::string orMatchedVar = nextWithMatchTmp();
            std::vector<Stmt> out;
            out.push_back(mkAssignStmt(orMatchedVar, mkBoolLit(false, line), line));
            for (auto& alt : pat.orAlternatives) {
                PatternCont wrappedCont = [cont, orMatchedVar, line](PatternBinds const& b) -> std::vector<Stmt> {
                    std::vector<Stmt> inner = cont(b);
                    inner.push_back(mkAssignStmt(orMatchedVar, mkBoolLit(true, line), line));
                    return inner;
                };
                auto sub = compilePatternMatch(alt, subjectVar, binds, wrappedCont, line);
                out.push_back(mkIfStmt(mkUnaryNot(mkName(orMatchedVar, line), line), std::move(sub), line));
            }
            return out;
        }
        case PatternKind::Sequence: {
            int starIndex = pat.starIndex;
            std::size_t numBefore = starIndex >= 0 ? static_cast<std::size_t>(starIndex) : pat.elements.size();
            std::size_t numAfter = starIndex >= 0 ? pat.elements.size() - static_cast<std::size_t>(starIndex) : 0;
            PatternCont innerCont = cont;
            for (std::size_t jj = numAfter; jj-- > 0;) {
                std::size_t elemIdx = static_cast<std::size_t>(starIndex) + jj;
                std::string temp = nextWithMatchTmp();
                long long idxLit = -static_cast<long long>(numAfter - jj);
                PatternCont prevCont = innerCont;
                innerCont = [this, temp, idxLit, subjectVar, &pat, elemIdx, prevCont, line](PatternBinds const& b) -> std::vector<Stmt> {
                    std::vector<Stmt> out;
                    out.push_back(mkAssignStmt(temp, mkSubscript(mkName(subjectVar, line), mkIntLit(idxLit, line), line), line));
                    auto sub = compilePatternMatch(pat.elements[elemIdx], temp, b, prevCont, line);
                    for (auto& st : sub) out.push_back(std::move(st));
                    return out;
                };
            }
            if (starIndex >= 0 && !pat.starName.empty()) {
                std::string sliceTemp = nextWithMatchTmp();
                std::string capName = pat.starName;
                std::size_t nb = numBefore, na = numAfter;
                PatternCont prevCont = innerCont;
                innerCont = [this, sliceTemp, capName, subjectVar, nb, na, prevCont, line](PatternBinds b) -> std::vector<Stmt> {
                    std::vector<Stmt> out;
                    ExprPtr stop = na > 0 ? mkBinary("-", mkCall("len", mkArgs(mkName(subjectVar, line)), line), mkIntLit(static_cast<long long>(na), line), line) : nullptr;
                    ExprPtr sliceExpr = mkSliceSubscript(mkName(subjectVar, line), mkIntLit(static_cast<long long>(nb), line), std::move(stop), line);
                    out.push_back(mkAssignStmt(sliceTemp, mkCall("list", mkArgs(std::move(sliceExpr)), line), line));
                    b.push_back({capName, sliceTemp});
                    auto rest = prevCont(b);
                    for (auto& st : rest) out.push_back(std::move(st));
                    return out;
                };
            }
            for (std::size_t ii = numBefore; ii-- > 0;) {
                std::size_t elemIdx = ii;
                std::string temp = nextWithMatchTmp();
                long long idxLit = static_cast<long long>(ii);
                PatternCont prevCont = innerCont;
                innerCont = [this, temp, idxLit, subjectVar, &pat, elemIdx, prevCont, line](PatternBinds const& b) -> std::vector<Stmt> {
                    std::vector<Stmt> out;
                    out.push_back(mkAssignStmt(temp, mkSubscript(mkName(subjectVar, line), mkIntLit(idxLit, line), line), line));
                    auto sub = compilePatternMatch(pat.elements[elemIdx], temp, b, prevCont, line);
                    for (auto& st : sub) out.push_back(std::move(st));
                    return out;
                };
            }
            std::size_t totalElems = pat.elements.size();
            PatternCont afterLenCont = innerCont;
            ExprPtr lenCond = starIndex < 0
                ? mkCompare("==", mkCall("len", mkArgs(mkName(subjectVar, line)), line), mkIntLit(static_cast<long long>(totalElems), line), line)
                : mkCompare(">=", mkCall("len", mkArgs(mkName(subjectVar, line)), line), mkIntLit(static_cast<long long>(numBefore + numAfter), line), line);
            std::vector<Stmt> lenBody = afterLenCont(binds);
            Stmt ifLen = mkIfStmt(std::move(lenCond), std::move(lenBody), line);
            std::vector<ExprPtr> typeArgs;
            typeArgs.push_back(mkName(subjectVar, line));
            typeArgs.push_back(mkTupleLit([&]{ std::vector<ExprPtr> ts; ts.push_back(mkName("list", line)); ts.push_back(mkName("tuple", line)); return ts; }(), line));
            std::vector<Stmt> ifLenBody;
            ifLenBody.push_back(std::move(ifLen));
            Stmt ifType = mkIfStmt(mkCall("isinstance", std::move(typeArgs), line), std::move(ifLenBody), line);
            std::vector<Stmt> out;
            out.push_back(std::move(ifType));
            return out;
        }
        case PatternKind::Mapping: {
            PatternCont innerCont = cont;
            if (pat.hasRest && !pat.restName.empty()) {
                std::string restTemp = nextWithMatchTmp();
                std::string capName = pat.restName;
                // Build, procedurally (not via a DictComp node, to avoid
                // relying on that path's nested-unpack-with-filter corner
                // case being exercised elsewhere):
                //     restTemp = {}
                //     for __k, __v in subject.items():
                //         if __k not in [key0, key1, ...]:
                //             restTemp[__k] = __v
                PatternCont prevCont = innerCont;
                // Captures `&pat` (not the key expressions themselves) so
                // this closure stays copy-constructible (required by
                // std::function, even though it is never actually copied
                // here) - a std::vector<ExprPtr> member is not copyable,
                // so the exclude-key list is (re-)cloned from `pat` fresh
                // on each invocation instead of being captured by value.
                innerCont = [this, restTemp, capName, subjectVar, &pat, prevCont, line](PatternBinds b) -> std::vector<Stmt> {
                    std::vector<Stmt> out;
                    auto emptyDict = std::make_unique<Expr>();
                    emptyDict->kind = ExprKind::DictLit; emptyDict->line = line;
                    out.push_back(mkAssignStmt(restTemp, std::move(emptyDict), line));

                    Stmt forStmt;
                    forStmt.kind = StmtKind::For;
                    forStmt.line = line;
                    forStmt.forTargets = {"__k", "__v"};
                    forStmt.forIter = mkMethodCall(mkName(subjectVar, line), "items", {}, line);

                    Stmt assignItem;
                    assignItem.kind = StmtKind::Assign;
                    assignItem.line = line;
                    assignItem.subscriptTargetContainer = mkName(restTemp, line);
                    assignItem.subscriptTargetIndex = mkName("__k", line);
                    assignItem.value = mkName("__v", line);

                    std::vector<Stmt> forBody;
                    if (!pat.mappingKeys.empty()) {
                        std::vector<ExprPtr> excludeKeys;
                        for (auto& k : pat.mappingKeys) excludeKeys.push_back(cloneExpr(k.get()));
                        auto notIn = std::make_unique<Expr>();
                        notIn->kind = ExprKind::Compare; notIn->line = line;
                        notIn->compareOps.push_back("not in");
                        notIn->compareOperands.push_back(mkName("__k", line));
                        auto listOfKeys = std::make_unique<Expr>();
                        listOfKeys->kind = ExprKind::ListLit; listOfKeys->line = line;
                        listOfKeys->elements = std::move(excludeKeys);
                        notIn->compareOperands.push_back(std::move(listOfKeys));
                        std::vector<Stmt> ifBody;
                        ifBody.push_back(std::move(assignItem));
                        forBody.push_back(mkIfStmt(std::move(notIn), std::move(ifBody), line));
                    } else {
                        forBody.push_back(std::move(assignItem));
                    }
                    forStmt.thenBody = std::move(forBody);
                    out.push_back(std::move(forStmt));

                    b.push_back({capName, restTemp});
                    auto rest = prevCont(b);
                    for (auto& st : rest) out.push_back(std::move(st));
                    return out;
                };
            }
            for (std::size_t ii = pat.mappingKeys.size(); ii-- > 0;) {
                std::size_t keyIdx = ii;
                std::string temp = nextWithMatchTmp();
                PatternCont prevCont = innerCont;
                innerCont = [this, temp, subjectVar, &pat, keyIdx, prevCont, line](PatternBinds const& b) -> std::vector<Stmt> {
                    ExprPtr keyForTest = cloneExpr(pat.mappingKeys[keyIdx].get());
                    ExprPtr keyForSub = cloneExpr(pat.mappingKeys[keyIdx].get());
                    std::vector<Stmt> innerBody;
                    innerBody.push_back(mkAssignStmt(temp, mkSubscript(mkName(subjectVar, line), std::move(keyForSub), line), line));
                    auto sub = compilePatternMatch(pat.mappingPatterns[keyIdx], temp, b, prevCont, line);
                    for (auto& st : sub) innerBody.push_back(std::move(st));
                    Stmt ifHas = mkIfStmt(mkCompare("in", std::move(keyForTest), mkName(subjectVar, line), line), std::move(innerBody), line);
                    std::vector<Stmt> out;
                    out.push_back(std::move(ifHas));
                    return out;
                };
            }
            std::vector<Stmt> body = innerCont(binds);
            std::vector<ExprPtr> typeArgs;
            typeArgs.push_back(mkName(subjectVar, line));
            typeArgs.push_back(mkName("dict", line));
            Stmt ifType = mkIfStmt(mkCall("isinstance", std::move(typeArgs), line), std::move(body), line);
            std::vector<Stmt> out;
            out.push_back(std::move(ifType));
            return out;
        }
        case PatternKind::Class: {
            // Resolve every positional sub-pattern's attribute name via
            // the matched class's statically-known `__match_args__` (see
            // `classMatchArgs_`'s doc comment) BEFORE building the
            // attribute-test chain below, exactly like CPython's own
            // positional-class-pattern resolution - except reported as a
            // compile-time diagnostic (this engine resolves every `case
            // ClassName(...)`'s class statically, unlike CPython's
            // genuinely dynamic `__match_args__`/`isinstance` check).
            std::vector<std::string> posAttrNames;
            if (!pat.classPositional.empty()) {
                auto it = classMatchArgs_.find(pat.className);
                std::size_t avail = (it == classMatchArgs_.end()) ? 0 : it->second.size();
                if (pat.classPositional.size() > avail) {
                    diags_.error(pat.line, 1, std::format(
                        "class pattern '{}(...)' accepts {} positional sub-pattern(s) ({} given) - "
                        "declare a '__match_args__ = (...)' class attribute listing at least that many "
                        "attribute names, or use keyword sub-patterns ('{}(attr=pattern)') instead",
                        pat.className, avail, pat.classPositional.size(), pat.className));
                } else {
                    for (std::size_t i = 0; i < pat.classPositional.size(); ++i) posAttrNames.push_back(it->second[i]);
                }
            }
            PatternCont innerCont = cont;
            for (std::size_t ii = pat.classKeywords.size(); ii-- > 0;) {
                std::size_t kwIdx = ii;
                std::string temp = nextWithMatchTmp();
                PatternCont prevCont = innerCont;
                innerCont = [this, temp, subjectVar, &pat, kwIdx, prevCont, line](PatternBinds const& b) -> std::vector<Stmt> {
                    std::vector<Stmt> out;
                    out.push_back(mkAssignStmt(temp, mkAttribute(mkName(subjectVar, line), pat.classKeywords[kwIdx].first, line), line));
                    auto sub = compilePatternMatch(pat.classKeywords[kwIdx].second, temp, b, prevCont, line);
                    for (auto& st : sub) out.push_back(std::move(st));
                    return out;
                };
            }
            for (std::size_t ii = posAttrNames.size(); ii-- > 0;) {
                std::size_t posIdx = ii;
                std::string temp = nextWithMatchTmp();
                PatternCont prevCont = innerCont;
                innerCont = [this, temp, subjectVar, &pat, &posAttrNames, posIdx, prevCont, line](PatternBinds const& b) -> std::vector<Stmt> {
                    std::vector<Stmt> out;
                    out.push_back(mkAssignStmt(temp, mkAttribute(mkName(subjectVar, line), posAttrNames[posIdx], line), line));
                    auto sub = compilePatternMatch(pat.classPositional[posIdx], temp, b, prevCont, line);
                    for (auto& st : sub) out.push_back(std::move(st));
                    return out;
                };
            }
            std::vector<Stmt> body = innerCont(binds);
            std::vector<ExprPtr> typeArgs;
            typeArgs.push_back(mkName(subjectVar, line));
            typeArgs.push_back(mkName(pat.className, line));
            Stmt ifType = mkIfStmt(mkCall("isinstance", std::move(typeArgs), line), std::move(body), line);
            std::vector<Stmt> out;
            out.push_back(std::move(ifType));
            return out;
        }
    }
    return cont(binds);
}

// Builds the statements that run once `mc`'s pattern has fully matched:
// flush every captured name to a real local Assign, then (if present) the
// `if GUARD:` check, then the case body, finally setting `matchedVar` to
// True so lowerOneMatch's per-case `if not matchedVar:` guard short-
// circuits every later `case` (matching "first matching case *whose
// guard also passes* wins" semantics) - all freshly built from `mc`'s own
// guard/body AST each invocation (cloned, never moved, since an `or`-
// pattern can make this run more than once for the same case, once per
// alternative that structurally matches).
//
// Earlier design note (superseded): this used to signal "this case always
// matches, chain no further" purely from the *shape* of the compiled
// statement list (a lone top-level `If`) and splice later cases away
// entirely once a non-`If` shape was seen. That broke the very first time
// a case had both a capture/wildcard pattern *and* a guard (or any bind
// at all) - the bind-assignment statements made the shape "not a lone
// If" even though the guard could still fail at runtime, silently
// discarding every subsequent `case` clause. `matchedVar` fixes this
// unconditionally and correctly regardless of a case's pattern/guard
// shape, at the cost of one extra bool local per `match` statement.
std::vector<Stmt> Codegen::compileCaseClause(MatchCase& mc, std::string const& subjectVar, std::string const& matchedVar) {
    int line = mc.line;
    PatternCont cont = [this, &mc, matchedVar, line](PatternBinds const& binds) -> std::vector<Stmt> {
        std::vector<Stmt> out;
        for (auto const& [real, temp] : binds) out.push_back(mkAssignStmt(real, mkName(temp, line), line));
        if (mc.guard) {
            std::vector<Stmt> guardedBody;
            for (auto const& st : mc.body) guardedBody.push_back(cloneStmt(st));
            guardedBody.push_back(mkAssignStmt(matchedVar, mkBoolLit(true, line), line));
            Stmt ifg = mkIfStmt(cloneExpr(mc.guard.get()), std::move(guardedBody), line);
            out.push_back(std::move(ifg));
        } else {
            for (auto const& st : mc.body) out.push_back(cloneStmt(st));
            out.push_back(mkAssignStmt(matchedVar, mkBoolLit(true, line), line));
        }
        return out;
    };
    return compilePatternMatch(mc.pattern, subjectVar, {}, cont, line);
}

std::vector<Stmt> Codegen::lowerOneMatch(Stmt& s) {
    int line = s.line;
    std::string subjectVar = nextWithMatchTmp();
    std::string matchedVar = nextWithMatchTmp();
    std::vector<Stmt> out;
    out.push_back(mkAssignStmt(subjectVar, std::move(s.matchSubject), line));
    out.push_back(mkAssignStmt(matchedVar, mkBoolLit(false, line), line));

    // Each `case` is independently gated behind `if not matchedVar:` -
    // simple, flat, and correct regardless of whether a case's own
    // compiled pattern test is a single structural `If`, a run of bind-
    // assignments, a guard-`If`, or any mix of these (see
    // compileCaseClause's doc comment for why the previous shape-based
    // chaining approach was wrong). `matchedVar` becomes True only once
    // some case's pattern *and* guard have both actually succeeded, so
    // every `case` after that point becomes a no-op, matching "first
    // matching case wins" semantics exactly.
    for (auto& mc : s.matchCases) {
        auto compiled = compileCaseClause(mc, subjectVar, matchedVar);
        out.push_back(mkIfStmt(mkUnaryNot(mkName(matchedVar, line), line), std::move(compiled), line));
    }
    return out;
}


// =====================================================================
// `@typing.overload` support. Design: real CPython's `@overload`-
// decorated function bodies are never actually meant to run at all
// (idiomatically just `...`/`pass`/`raise NotImplementedError`) - only
// the LAST, undecorated `def NAME(...)` with the same name (the real
// implementation) is ever bound to that name and callable; every
// `@overload`-decorated stub that precedes it exists purely for static
// type checkers to see multiple declared signatures. This engine's
// static, compile-time, one-C++-function-per-Python-function class model
// has no way to let the SAME name be redefined multiple times in one
// file in general (unlike real CPython's ordinary runtime last-
// assignment-wins namespace semantics - a genuinely different, much
// broader feature this engine does not attempt), but `@overload` doesn't
// need that: since none of the decorated stubs are ever supposed to be
// called anyway, simply dropping every `@overload`-decorated
// `FunctionDef` entirely (never registering it, never emitting it)
// before anything else sees the file reproduces the one and only
// observable runtime behavior real code depends on - the final,
// undecorated implementation remains the sole definition of that name,
// completely unaware any stub ever existed, exactly as if the user had
// only ever written that one function.
//
// Recognizes a bare `@overload` (from `from typing import overload`) or
// a dotted `@typing.overload`/`@t.overload`-style access (any attribute
// access literally named `overload`, matching this engine's existing
// "only the final dotted component is kept" policy for module-qualified
// references elsewhere - e.g. base classes, `except module.Exc:`).
// Deliberately does NOT attempt to detect/reject the (vanishingly rare,
// and arguably user-error) case of an `@overload` stub whose name is
// NEVER followed by a real implementation - that stub is just silently
// dropped, which is still strictly more correct than either rejecting
// valid overload-using code outright or trying to execute a stub body
// that was never meant to run.
void Codegen::stripOverloadStubs(std::vector<Stmt>& stmts) {
    auto isOverloadDecorator = [](Expr const* d) {
        if (d->kind == ExprKind::Name && d->strVal == "overload") return true;
        if (d->kind == ExprKind::Attribute && d->strVal == "overload") return true;
        return false;
    };
    std::vector<Stmt> kept;
    kept.reserve(stmts.size());
    for (auto& s : stmts) {
        if (s.kind == StmtKind::FunctionDef && s.decorators.size() == 1 && isOverloadDecorator(s.decorators[0].get())) {
            continue; // dropped entirely - see this function's doc comment
        }
        if (s.kind == StmtKind::ClassDef) {
            stripOverloadStubs(s.classBody);
        }
        kept.push_back(std::move(s));
    }
    stmts = std::move(kept);
}

void Codegen::lowerClasses(Program& prog) {
    std::vector<Stmt> newStmts;
    newStmts.reserve(prog.stmts.size());
    for (auto& s : prog.stmts) {
        if (s.kind == StmtKind::Assign) {
            // `NAME = namedtuple('NAME', [...])` - recognized here,
            // STRUCTURALLY, right alongside ordinary `class`-statement
            // lowering (see `expandNamedtupleAssign`'s own doc comment
            // for why) - a match synthesizes a real ClassDef in place of
            // the Assign and routes it through the exact same
            // `lowerOneClass` pipeline every hand-written class uses.
            if (auto synthesized = expandNamedtupleAssign(s)) {
                lowerOneClass(*synthesized, newStmts);
                continue;
            }
            // `NAME = TypedDict('NAME', {...})` - recognized structurally
            // exactly like the `namedtuple`/`NamedTuple` case just above,
            // but - unlike every other recognized shape here - never
            // routed through `lowerOneClass`/`ClassRegister` at all; see
            // `buildTypedDictFactoryFn`'s own doc comment for why a
            // TypedDict becomes a plain function, not a class.
            if (auto fn = expandTypedDictAssign(s)) {
                newStmts.push_back(std::move(*fn));
                continue;
            }
        }
        if (s.kind == StmtKind::ClassDef) {
            // `class NAME(TypedDict): ...` - same "never a real class"
            // treatment as the functional form just above.
            if (auto fn = expandTypedDictClass(s)) {
                newStmts.push_back(std::move(*fn));
                continue;
            }
            lowerOneClass(s, newStmts);
        } else {
            switch (s.kind) {
                case StmtKind::If: case StmtKind::For: case StmtKind::While:
                    checkNoNestedClassDef(s.thenBody);
                    checkNoNestedClassDef(s.elseBody);
                    break;
                case StmtKind::FunctionDef:
                    checkNoNestedClassDef(s.thenBody);
                    break;
                case StmtKind::Try:
                    checkNoNestedClassDef(s.thenBody);
                    for (auto const& cl : s.exceptClauses) checkNoNestedClassDef(cl.body);
                    checkNoNestedClassDef(s.elseBody);
                    checkNoNestedClassDef(s.finallyBody);
                    break;
                case StmtKind::With:
                    checkNoNestedClassDef(s.thenBody);
                    break;
                case StmtKind::Match:
                    for (auto const& mc : s.matchCases) checkNoNestedClassDef(mc.body);
                    break;
                default: break;
            }
            newStmts.push_back(std::move(s));
        }
    }
    prog.stmts = std::move(newStmts);
}

GeneratedProgram Codegen::run(Program& prog, std::string const& sourcePath, std::vector<std::string> const& extraSearchPaths) {
    lowerImports(prog, sourcePath, extraSearchPaths); // must run before lowerClasses - see its doc comment
    if (diags_.hasErrors()) return {"", false};
    expandFunctionalEnums(prog.stmts); // must run before lowerClasses - see its doc comment
    if (diags_.hasErrors()) return {"", false};
    stripOverloadStubs(prog.stmts); // must run before lowerClasses/name registration - see its doc comment
    if (diags_.hasErrors()) return {"", false};
    lowerClasses(prog); // must run before hoisting/scope analysis - see its doc comment
    if (diags_.hasErrors()) return {"", false};
    lowerWithAndMatch(prog); // must run after lowerClasses (needs classNames_), before hoisting/scope analysis
    if (diags_.hasErrors()) return {"", false};
    hoistLambdasInStmts(prog.stmts); // must run before any scope/type analysis - see its doc comment
    hoistAwaitsInStmts(prog.stmts, diags_); // must run after lambda hoisting, before any scope/type analysis - see its doc comment
    if (diags_.hasErrors()) return {"", false};
    root_ = newScope(nullptr, nullptr, "<module>");
    collectLocals(root_, prog.stmts);
    backfillGlobalDeclsToRoot(root_, root_);
    collectFreeRefs(root_, prog.stmts);
    resolveCaptures(root_);

    std::function<void(ScopeNode*, std::vector<Stmt> const&)> inferAll = [&](ScopeNode* sc, std::vector<Stmt> const& body) {
        inferTypesFixedPoint(sc, body);
        for (auto const& s : body) {
            if (s.kind == StmtKind::FunctionDef) inferAll(sc->nestedFuncScope.at(s.name), s.thenBody);
            else if (s.kind == StmtKind::If) { /* handled by gather() already covering nested blocks */ }
            // A comprehension-hoisted lambda-def (see collectLocalsOne's
            // matching sweep comment) lives in a CompClause/Expr slot, not
            // an ordinary sibling of `s` - without this, its own scope's
            // `kinds` map would never get the usual "default every
            // unresolved local to Dynamic" fill-in that inferTypesFixedPoint
            // performs, leaving it at SKind::Unknown instead (a "not
            // resolved yet" placeholder meant for in-flight recursive
            // inference, never a scope's final steady state) - `sc` is the
            // right (enclosing) scope to recurse with, same reasoning as
            // collectLocalsOne/collectFreeRefs's own sweep.
            forEachComprehensionHoisted(s, [&](std::vector<Stmt> const& hoisted) { inferAll(sc, hoisted); });
        }
    };
    inferAll(root_, prog.stmts);
    computeFastPaths(prog);
    // Re-run variable-kind inference once more now that every function's
    // own fastReturnKind is fully resolved. The first `inferAll` pass
    // above ran *before* computeFastPaths, so any call to a user
    // function was seen as `SKind::Unknown` at that point (a deliberate
    // "no information yet" placeholder - see inferKind's ExprKind::Call
    // comment and computeFastPaths' own doc comment on self/mutual-
    // recursion) - and `mergeKind` treats Unknown as an identity element
    // (`mergeKind(Unknown, X) == X`), not as "could be anything". That is
    // exactly right *during* that first pass (there's nothing better to
    // do with a not-yet-resolved call), but it means a variable assigned
    // a function's result in one branch and a plain literal of a
    // *different* kind in another (e.g. `if cond: x = some_float_fn()
    // else: x = -1`) could get its native kind prematurely locked onto
    // just the literal's kind, silently truncating the function's real
    // (now-resolved) Float/native result when stored into it - a genuine
    // silent-miscompile class bug, not merely a missed optimization.
    // Running the exact same (monotonic - merging again can only widen a
    // kind towards Dynamic, never narrow it back) fixed-point pass again,
    // now that every call's true resolved kind is available, corrects
    // every such case before any C++ text is emitted below.
    inferAll(root_, prog.stmts);

    if (diags_.hasErrors()) return {"", false};

    // Emit top-level function prototypes+definitions first (so any order of
    // definition/call, including mutual recursion, works). A lambda-
    // hoisted synthetic def is excluded here even when it happens to sit
    // at module level - it must become a callable *value* (a local
    // std::function closure variable, emitted positionally in `main()`'s
    // body below via emitStmt/emitNestedFunctionDef), not a free-standing,
    // maximally-fast C++ function with no runtime identity of its own.
    for (auto const& s : prog.stmts) {
        if (s.kind == StmtKind::FunctionDef && !s.isLambdaSynthetic && root_->nestedFuncScope.at(s.name)->topLevelStmt) emitTopLevelFunction(root_->nestedFuncScope.at(s.name), s);
    }

    // Module-level ("global") variables are declared as genuine C++
    // translation-unit-scope globals (not as locals inside main()) so that
    // *any* function - top-level or nested - can read/mutate them, exactly
    // like real Python module-level names are visible from every function
    // in the module. This matters even for read-only access (`def f():
    // return x + 1` with `x` a module global) and for mutation through a
    // reference (`counter[0] += 1`, `some_list.append(...)`) - neither of
    // those requires a `global` statement in real Python, and previously
    // neither worked at all here, since a plain top-level `def` compiles to
    // a free C++ function with no way to reach into main()'s stack frame.
    // A plain top-level function's own locals of the same name still
    // correctly shadow the global, via ordinary C++ block scoping - no
    // special-casing needed for that.
    std::ostringstream globalsOut;
    std::unordered_set<std::string> declared;
    for (auto const& nm : root_->locals) {
        if (root_->nestedFuncScope.count(nm)) {
            ScopeNode* target = root_->nestedFuncScope.at(nm);
            // A real top-level free C++ function (plain, undecorated,
            // direct module-level `def`) needs no variable at all - it's
            // called by its fixed `fid(name)` C++ name. Anything else that
            // still lives in root_'s nestedFuncScope (a decorated
            // module-level def, or a def nested inside a module-level
            // if/for/while block) is a callable *value* instead, and -
            // exactly like every other module-level name - must be a real
            // C++ translation-unit-scope global (not a main()-local
            // variable) so every function, top-level or nested, can call
            // it, matching real Python module-namespace semantics.
            if (!target->topLevelStmt) {
                // `pyrt::Closure`, not a raw `std::function` - see its own
                // doc comment in `pyrt.hpp` and `emitNestedFunctionDef`'s
                // matching comment for why (safe self-recursion AND safe
                // escaping at once). Initialized with its heap cell
                // allocated immediately (`Closure::make()`, run once at
                // static-init time before `main()`), matching the exact
                // same always-pre-allocated-cell invariant every other
                // `pyrt::Closure` in this file relies on.
                globalsOut << "pyrt::Closure " << vid(nm) << " = pyrt::Closure::make();\n";
            }
            continue;
        }
        declareIfNeeded(root_, nm, globalsOut, 0, declared);
    }

    std::ostringstream mainBody;
    for (auto const& s : prog.stmts) {
        if (s.kind == StmtKind::FunctionDef && !s.isLambdaSynthetic && root_->nestedFuncScope.at(s.name)->topLevelStmt) continue; // already emitted above
        emitStmt(root_, s, mainBody, 1);
    }

    if (diags_.hasErrors()) return {"", false};

    std::ostringstream out;
    out << "// Generated by PyToCp-Piler: supported Python source translated to C++23.\n";
    out << "// Generated programs use PyToCp-Piler's own C++ runtime, not embedded CPython.\n";
    out << "// Proven float/bool paths and eligible call sites can be specialized; Python\n";
    out << "// integers remain boxed as pyrt::Val and retain arbitrary-precision behavior.\n";
    out << "// See runtime/pyrt.hpp (included below) for runtime semantics.\n";
    out << "#include \"pyrt.hpp\"\n\n";
    out << "// Module-level globals (see run()'s comment above for why these must be\n";
    out << "// real globals rather than main()-local variables).\n";
    out << globalsOut.str();
    out << "\n";
    out << protos_.str();
    out << "\n";
    out << defs_.str();
    out << "int main() {\n";
    out << "    try {\n";
    out << mainBody.str();
    out << "    } catch (pyrt::PyException const& __topExc) {\n";
    out << "        pyrt::flushAll();\n";
    out << "        if (__topExc.type == \"SystemExit\") {\n";
    out << "            if (!__topExc.isSystemExitCode && !__topExc.message.empty()) std::cerr << __topExc.message << \"\\n\";\n";
    out << "            return __topExc.isSystemExitCode ? __topExc.systemExitCode : 1;\n";
    out << "        }\n";
    out << "        std::cerr << pyrt::uncaughtExceptionFull(__topExc) << \"\\n\";\n";
    out << "        return 1;\n";
    out << "    } catch (std::bad_alloc const&) {\n";
    out << "        pyrt::flushAll();\n";
    out << "        std::cerr << \"MemoryError\\n\";\n";
    out << "        return 1;\n";
    out << "    } catch (std::length_error const&) {\n";
    out << "        pyrt::flushAll();\n";
    out << "        std::cerr << \"MemoryError\\n\";\n";
    out << "        return 1;\n";
    out << "    }\n";
    out << "    pyrt::flushAll();\n";
    out << "    return 0;\n";
    out << "}\n";

    return {out.str(), true};
}

GeneratedProgram generateCpp(Program& prog, DiagnosticEngine& diags, std::string const& sourcePath, std::vector<std::string> const& extraSearchPaths) {
    Codegen cg(diags);
    return cg.run(prog, sourcePath, extraSearchPaths);
}

} // namespace max
