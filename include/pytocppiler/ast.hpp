// ast.hpp - syntax tree for PyToCp-Piler: print(), variables, all core
// data types (int/float/bool/str/list/tuple/dict/set/None), if/elif/else,
// for/while loops with break/continue, functions (def) with defaults,
// *args/**kwargs and closures, f-strings, input(), and is/in.
#pragma once
#include <memory>
#include <vector>
#include <string>
#include <optional>
#include <utility>

namespace max {

enum class ExprKind {
    IntLit, FloatLit, ComplexLit, StrLit, BytesLit, BoolLit, NoneLit, EllipsisLit, ListLit, TupleLit, SetLit, DictLit,
    Unary, Binary, BoolOp, Compare, Group, StreamRef, Name,
    Call, Subscript, Slice, MethodCall, FString, Ternary, Walrus,
    ListComp, SetComp, DictComp, Lambda,
    Attribute,  // `obj.name` read in value position (not immediately called -
                // see MethodCall for the `obj.name(...)` call form). `lhs` is
                // the object expression, `strVal` is the attribute name.
                // Only meaningful for a class-instance object in this
                // engine (see StmtKind::ClassDef) - there's no general
                // attribute-access model for other types (e.g. `fn.__name__`).
                // `super().method(...)` is recognized directly in codegen
                // as a special shape of Call-then-MethodCall (a zero-arg
                // call to the bare name `super`, immediately followed by a
                // method access) rather than as its own Expr kind.
    Starred,    // `*expr` or `**expr` used as one element of a list/set/
                // tuple display or a dict display's `**expr` entry (e.g.
                // `[*a, b]`, `(*a, *b)`, `{*a, *b}`, `{**a, **b}`), as one
                // item of a bare/`return` tuple (`return 1, *rest`), or as
                // one item of a subscript's implicit tuple index (`obj[*ix]`).
                // `lhs` is the wrapped expression; `op` is "*" or "**".
                // Only meaningful directly inside a display/index tuple or
                // in the explicitly supported comprehension-result shape;
                // reaching general expression emission any other way (e.g.
                // `x = *a`) is a hard compile error, exactly like real
                // Python's "can't use starred expression here" SyntaxError.
    Yield       // `yield value` / bare `yield` / `yield from iterable`.
                // `lhs` is the yielded value expression (null for a bare
                // `yield`, which evaluates to `None`); `op` is `"from"` for
                // `yield from`, empty otherwise. Ordinary `yield` and
                // supported `yield from` forms can appear in broader
                // generator-body expressions: codegen lowers suspension
                // into ordered statement preludes so it stays out of
                // generated C++ expression lambdas. Generator functions use
                // real C++20 coroutines; `.send(value)` resumes ordinary
                // yield expressions, while `.throw()`/`.close()` and full
                // PEP 380 send forwarding are unsupported.
};

struct Expr;
using ExprPtr = std::unique_ptr<Expr>;
struct Stmt; // forward declaration - CompClause's hoisted-lambda slots (below) and
             // Expr's own matching slots need it ahead of Stmt's real definition,
             // same pattern as MatchCase::body further down this file.

// A single assignment target, possibly nested, e.g. for
// `a, (b, c) = (1, (2, 3))`: [Name"a", Tuple[Name"b", Name"c"]].
// Only used for the nested-unpack case (`Stmt::nestedTargets`); the plain
// flat case (`a, b = ...`) still goes through the simpler, pre-existing
// `Stmt::targets` (vector<string>) path unchanged. Also reused by
// comprehension `for` clauses (`CompClause::nestedTargets`) for the same
// `for k, (a, b) in ...` nested-unpack case.
struct AssignTarget {
    bool isTuple = false;
    bool isStarred = false;           // this target is `*name` within its parent's items list -
                                       // captures every element not claimed by a sibling as a new list
    std::string name;                 // when !isTuple && !isSubscript && !isSlice && !isAttribute
    std::vector<AssignTarget> items;  // when isTuple
    // One element of a multi-target tuple-unpack assignment can itself be
    // a subscript, slice, or attribute target, not just a bare name or
    // nested tuple - e.g. `item, heap[0] = ...`, `a, heap[1:3] = ...`, or
    // `a.x, b.y = ...`. These target forms are mutually exclusive with each
    // other, with isTuple, and with a plain `name`.
    bool isSubscript = false;
    ExprPtr subscriptContainer;        // when isSubscript
    ExprPtr subscriptIndex;            // when isSubscript
    // Lambda/await lowering places synthetic statements in per-expression
    // slots so target receiver/index/bound expressions still run at the
    // target's actual evaluation point (after the assignment RHS and once
    // per loop/comprehension iteration where applicable).
    std::vector<Stmt> subscriptContainerHoisted, subscriptIndexHoisted;
    bool isSlice = false;
    ExprPtr sliceContainer, sliceStart, sliceStop, sliceStep; // when isSlice
    std::vector<Stmt> sliceContainerHoisted, sliceStartHoisted, sliceStopHoisted, sliceStepHoisted;
    bool isAttribute = false;
    ExprPtr attrObject;                // when isAttribute
    std::vector<Stmt> attrObjectHoisted;
    std::string attrName;              // when isAttribute
};

// One `for ... in ... (if ...)*` clause of a list/set/dict comprehension or
// generator expression. A comprehension has one or more of these, evaluated
// left-to-right with later clauses nested inside earlier ones (matching
// Python's exact scoping/evaluation order for `[x*y for x in a for y in b]`).
struct CompClause {
    bool isAsync = false;                     // true for `async for` (PEP 530); async iterables are drained via the runtime's async-iteration helper
    std::vector<std::string> targets;         // simple for-target(s); supports `for k, v in d.items()`
    std::vector<AssignTarget> nestedTargets;   // nested unpack (`for k, (a, b) in ...`); targets empty when used
    ExprPtr iter;
    std::vector<ExprPtr> conditions;           // zero or more `if` filters attached to this clause
    // A `lambda` found nested inside `iter` or one of `conditions` is
    // rewritten by `hoistLambdasInExpr` (codegen.cpp) into a synthetic
    // `def`, same as everywhere else in the AST - but it must NOT land in
    // the enclosing statement's own sibling list (that would define the
    // closure only ONCE, before the comprehension's generated loop even
    // starts running, instead of freshly on every pass through this
    // clause - the exact bug this field exists to fix, e.g. the
    // `{lambda i=i: i*i for i in range(5)}` default-argument-freezing
    // idiom). Instead each hoists into its own slot here, which
    // `emitComprehension` re-emits (via `emitStmt`) at the matching point
    // inside the generated nested loop/if-chain on every single pass
    // through it, exactly where the original Python `lambda` expression
    // itself would have been evaluated. `iterHoisted` holds defs hoisted
    // from `iter` (re-run every time this clause is (re-)entered, i.e.
    // once per iteration of the enclosing clause, if any); `condHoisted`
    // is parallel to `conditions` (`condHoisted[i]` holds defs hoisted
    // from `conditions[i]`, re-run immediately before that condition is
    // tested on every pass through this clause).
    std::vector<Stmt> iterHoisted;
    std::vector<std::vector<Stmt>> condHoisted;
};

// One segment of an f-string: either a literal text run, or a `{expr}`
// substitution (with optional !s/!r/!a conversion and :format_spec).
struct FStringPart {
    bool isExpr = false;
    std::string literal;      // when !isExpr
    ExprPtr expr;             // when isExpr
    char conv = 0;            // 's', 'r', 'a', or 0 for none
    std::string formatSpec;   // raw text after ':' (may be empty)
    ExprPtr formatExpr;       // parsed f-string expression for a possibly dynamic format spec
    std::string expressionText; // original t-string interpolation expression, including surrounding whitespace
    bool isDebug = false;     // self-documenting `{expr=}` specifier (PEP 501/3.8+)
    std::string debugText;    // verbatim source text (incl. trailing '=') to print before the value
    int line = 0, col = 0;
};

struct CallArg {
    ExprPtr value;
    std::string keyword; // empty if positional
    bool isStarArgs = false;   // `f(*value)` - value must be an iterable, spread as positional args
    bool isStarKwargs = false; // `f(**value)` - value must be a dict, spread as keyword args
};

// A single function/lambda parameter: `name` or `name=defaultValue`.
// Defined here (ahead of Expr) so a Lambda expression node can embed a
// `std::vector<Param>` directly for its parameter list, same shape as
// `Stmt::params` for a `def`.
struct Param {
    std::string name;
    ExprPtr defaultValue; // null if required
    std::string annotationSource; // token-preserving type-expression syntax; runtime annotation evaluation is a separately audited feature
    int line = 0;
    // True for every parameter listed before a bare `/` separator
    // (`def f(a, b, /, c):` - a and b are positional-only: passing them by
    // keyword at the call site is a TypeError, exactly like CPython).
    bool posOnly = false;
    // True for every parameter listed after a bare `*` separator or after
    // a `*args` collector (`def f(a, *, b):` / `def f(a, *args, b):` - b
    // is keyword-only: passing it positionally at the call site is a
    // TypeError, exactly like CPython).
    bool kwOnly = false;
};

enum class TypeParamKind { TypeVar, TypeVarTuple, ParamSpec };

// PEP 695 generic parameter syntax is retained rather than skipped. Bounds,
// defaults, and alias expressions are currently preserved as canonical token
// text; runtime TypeVar/ParamSpec creation and lazy evaluation are tracked as
// incomplete semantics in the grammar audit until emitted metadata is added.
struct TypeParam {
    std::string name;
    TypeParamKind kind = TypeParamKind::TypeVar;
    std::string boundSource;
    std::string defaultSource;
    int line = 0;
};

struct Expr {
    ExprKind kind;
    int line = 0, col = 0;

    // literals
    long long intVal = 0;
    double floatVal = 0.0; // FloatLit: the value. ComplexLit: the imaginary magnitude of this `<number>j` literal (see ExprKind::ComplexLit's own comment).
    std::string strVal;   // also used for Name (identifier text), StreamRef, MethodCall (method name)
    bool boolVal = false;
    // IntLit only: set when this literal's magnitude exceeds the 64-bit
    // `int` range (see Token::intTooLarge's comment) - `intVal` is then
    // meaningless and `strVal` instead holds the exact unsigned digit
    // text (reusing the field rather than adding another one, since a
    // plain IntLit never otherwise needs `strVal`), with `bigRadix`
    // giving its base. Codegen emits a call that builds a real
    // arbitrary-precision `pyrt::BigInt` from this text at the generated
    // program's own runtime.
    bool intTooLarge = false;
    int bigRadix = 10;

    // ListLit / TupleLit / SetLit: elements. DictLit: keys[i] -> elements[i]
    std::vector<ExprPtr> elements;
    std::vector<ExprPtr> keys; // DictLit only

    // Unary: op in {"-","+","not"}; Binary: op in {"+","-","*","/","//","%","**"}
    // BoolOp: op in {"and","or"}
    std::string op;
    std::unique_ptr<Expr> lhs;
    std::unique_ptr<Expr> rhs;

    // Compare chain support: a OP1 b OP2 c ...  (ops may be "==","!=","<","<=",
    // ">",">=","in","not in","is","is not")
    std::vector<std::string> compareOps;
    std::vector<ExprPtr> compareOperands;

    // Call: lhs = callee expression (usually a Name), args = call arguments
    // Subscript: lhs = container, rhs = index (or a tuple index containing
    //            starred values and/or Slice nodes); a single slice uses the
    //            node's sliceStart/sliceStop/sliceStep fields and isSlice.
    // Slice: sliceStart/sliceStop/sliceStep hold one slice item used inside
    //        an extended tuple index (any of the three may be null).
    // MethodCall: lhs = receiver, strVal = method name, args = call arguments
    std::vector<CallArg> args;
    bool hasStarArgs = false;   // call site f(*a) - spread not evaluated; parse-only flag
    bool hasStarKwargs = false; // call site f(**a) - spread not evaluated; parse-only flag
    ExprPtr sliceStart, sliceStop, sliceStep;
    bool isSlice = false;
    // Set only on the synthetic Call node the parser creates for source
    // `await expr`. Keeping an explicit marker distinguishes that syntax
    // from a user-written call to the internal-looking name `__awaitVal`.
    bool isAwaitExpression = false;

    // FString / Python 3.14+ TemplateStr (t-string). Both share the same
    // expression-part structure; `isTemplateString` changes the value
    // produced by code generation from a rendered str to Template and keeps
    // the interpolation values/source metadata intact.
    std::vector<FStringPart> fstringParts;
    bool isTemplateString = false;

    // Ternary (`lhs if ternCond else rhs`): lhs = value-if-true,
    // rhs = value-if-false, ternCond = the condition.
    ExprPtr ternCond;

    // Walrus / assignment expression (`strVal := rhs`): assigns rhs to the
    // variable named strVal (declared as a local in whatever function/
    // top-level scope contains this expression) and evaluates to that
    // value.

    // ListComp / SetComp: compElement is the result expression. In a
    // CPython 3.15 / PEP 798 comprehension it may also be a direct Starred
    // node: `[*items for items in groups]` / `{*items for ...}` expands
    // that iterable into the result container on each innermost pass.
    // DictComp: compElement is the key expression, compDictValue the value;
    // a direct `Starred("**", ...)` compElement with a null compDictValue
    // represents PEP 798's `{**mapping for mapping in mappings}` form.
    // A generator expression (`(x for x in it)`) parses to a ListComp with
    // isGenExp set, but codegen lowers it to a true lazy, one-shot `generator`
    // iterator. Its outermost iterable is evaluated and converted to an
    // iterator immediately; later clauses, filters, and result expressions
    // execute on demand. Async generator expressions remain unsupported.
    std::vector<CompClause> compClauses;
    ExprPtr compElement;
    ExprPtr compDictValue;
    bool isGenExp = false;
    // Lambda-def slots hoisted out of `compElement`/`compDictValue` - see
    // CompClause::iterHoisted's doc comment just above for the full
    // rationale (same mechanism, same bug it fixes). Re-emitted by
    // `emitComprehension` immediately before `compElement`/`compDictValue`
    // is evaluated, on every single pass through every clause (the
    // innermost position of the generated nested loop).
    std::vector<Stmt> elementHoisted;
    std::vector<Stmt> dictValueHoisted;

    // Lambda (`lambda params: body`): same parameter grammar as `def`
    // (positional params with optional defaults, optional `*args`/
    // `**kwargs`), but the body is a single expression rather than a
    // statement block. Lower in the codegen pipeline, each Lambda node is
    // hoisted into a synthetic top-level-shaped nested `def` (see
    // `hoistLambdas` in codegen.cpp) so it goes through the exact same
    // closures/defaults/*args/**kwargs machinery as a real nested
    // function, then this node is replaced by a plain Name reference to
    // that synthetic function - no separate lambda-calling-convention
    // code path is needed anywhere else in codegen.
    std::vector<Param> lambdaParams;
    std::optional<std::string> lambdaStarArgsName;
    std::optional<std::string> lambdaStarKwargsName;
    ExprPtr lambdaBody;
};

struct KeywordArg {
    std::string name;
    ExprPtr value;
    int line = 0, col = 0;
};

enum class StmtKind {
    Print, Assign, AugAssign, If, Pass, For, While, Break, Continue,
    FunctionDef, Return, ExprStmt, Global, Nonlocal, Assert, Del,
    Try, Raise, ClassDef,
    // Synthetic statement produced by codegen's class-lowering pre-pass
    // (never produced by the parser): a ClassDef is rewritten, before any
    // other analysis pass runs, into its methods as plain top-level
    // `StmtKind::FunctionDef` nodes (mangled, dynamic-dispatch calling
    // convention - see Codegen::lowerClasses) followed immediately by one
    // ClassRegister node in the original class's position. This keeps
    // every other AST pass (scope/free-var analysis, type inference,
    // fast-path selection, lambda hoisting, ...) completely unaware that
    // classes exist at all - they only ever see ordinary FunctionDefs -
    // at the cost of ClassRegister needing one real case in codegen's
    // final emission switch (emitStmt) to emit the few lines of C++ that
    // populate pyrt::classRegistry() for this class right at the point
    // the original `class Name: ...` block finished executing (matching
    // real Python's class-body-runs-top-to-bottom-once timing).
    ClassRegister,
    // `import a [as x], b [as y], ...` and `from a import b [as x], ... | *`.
    // Both are fully resolved and rewritten away by codegen.cpp's
    // `lowerImports` pre-pass (which runs even before `lowerClasses`) -
    // see that function's doc comment for the whole-program design. An
    // Import/ImportFrom node never survives to reach the final emission
    // switch (same pattern as ClassDef/lowerClasses).
    Import, ImportFrom,
    // `with EXPR [as TARGET], EXPR2 [as TARGET2], ...: BODY`. Rewritten
    // away by codegen.cpp's `lowerWithAndMatch` pre-pass (runs after
    // `lowerClasses`, before scope analysis) into ordinary Assign/Try/
    // Raise/ExprStmt nodes that call `__enter__`/`__exit__` through the
    // same dynamic method-dispatch machinery as any other method call -
    // see that function's doc comment. A With node never survives to
    // reach the final emission switch (same pattern as ClassDef/Import).
    With,
    // `match SUBJECT: case PATTERN [if GUARD]: BODY ...`. Rewritten away
    // by the same `lowerWithAndMatch` pre-pass into a chain of ordinary
    // If/Assign nodes performing the structural tests/bindings - see
    // that function's doc comment and the `Pattern` struct below. A
    // Match node never survives to reach the final emission switch
    // (same pattern as With/ClassDef/Import).
    Match
};

// One pattern of a `match`/`case` statement (see StmtKind::Match). Patterns
// nest (sequence/mapping/class/or/as patterns all contain sub-patterns),
// hence `Pattern` containing `std::vector<Pattern>`/`unique_ptr<Pattern>`
// members referring to its own, still-being-defined type - exactly the
// same self-referential shape `AssignTarget` above already uses.
enum class PatternKind { Literal, Capture, Wildcard, Sequence, Mapping, Class, Or, As };
struct Pattern;

// `std::pair<std::string, Pattern>` is ill-formed for some standard-library/
// compiler combinations while Pattern is incomplete. Keep the recursive
// payload behind unique_ptr and define destruction after Pattern is complete.
struct PatternKeyword {
    std::string name;
    std::unique_ptr<Pattern> pattern;

    PatternKeyword(std::string name, Pattern pattern);
    ~PatternKeyword();
    PatternKeyword(PatternKeyword&&) noexcept;
    PatternKeyword& operator=(PatternKeyword&&) noexcept;
    PatternKeyword(PatternKeyword const&) = delete;
    PatternKeyword& operator=(PatternKeyword const&) = delete;
};

struct Pattern {
    PatternKind kind = PatternKind::Wildcard;
    int line = 0;

    // Literal (`case 1:`, `case "x":`, `case True:`, `case None:`): the
    // literal expression itself (IntLit/Unary-minus/FloatLit/StrLit/
    // BoolLit/NoneLit only - see Parser::parsePattern for what's accepted).
    // Oversized integer tokens retain Expr::intTooLarge/bigRadix exactly
    // like ordinary expression literals, so match patterns share the same
    // arbitrary-precision BigInt comparison path. Compared with
    // `==` (CPython's own rule, except for None/True/False which compare
    // with `is`, also matched here via pyrt's existing identity-correct
    // equality for singletons).
    ExprPtr literalValue;

    // Capture (`case x:`): binds the whole subject (or sub-value, when
    // nested) to this name unconditionally - always matches. A bare `_`
    // is parsed as Wildcard (below), not Capture, matching real Python.
    std::string captureName;

    // Sequence (`case [a, b]:` / `case (a, *rest, b):`): one sub-pattern
    // per element; `starIndex` is the index within `elements` that was
    // written as `*name`/`*_` (capturing every item not claimed by a
    // sibling, like AssignTarget's starred-unpack target), or -1 if none.
    std::vector<Pattern> elements;
    int starIndex = -1;
    std::string starName; // name bound by the star element ("" for `*_`)

    // Mapping (`case {"k": p, **rest}:`): parallel key-expression/
    // sub-pattern lists (keys must be literal-ish expressions - see
    // Parser::parsePattern); `hasRest`/`restName` record an optional
    // `**name` capturing every remaining key not matched above.
    std::vector<ExprPtr> mappingKeys;
    std::vector<Pattern> mappingPatterns;
    bool hasRest = false;
    std::string restName;

    // Class (`case Point(x=0, y=y):` / `case Point(0, 0):` / `case
    // package.Point()`): `className` is the final simple class-name
    // component. Dotted class-pattern syntax is accepted by the parser;
    // the qualifier is discarded because this engine flattens imports into
    // one global namespace.
    // `classPositional` holds positional sub-patterns, in source order
    // (must all precede any keyword ones, exactly like CPython);
    // `classKeywords` holds `attr=pattern` keyword sub-patterns. A
    // positional sub-pattern's attribute name is resolved at codegen time
    // via the matched class's own `__match_args__ = (...)` class
    // attribute (a tuple-of-string-literals class body assignment,
    // recognized specially by `Codegen::lowerOneClass` - see
    // `Codegen::classMatchArgs_`) - exactly like real Python, EXCEPT that
    // mismatch (too many positional sub-patterns, or no `__match_args__`
    // declared at all) is reported as a compile-time diagnostic rather
    // than CPython's runtime `TypeError`, since this engine resolves
    // every `case ClassName(...)`'s class statically.
    std::string className;
    std::vector<Pattern> classPositional;
    std::vector<PatternKeyword> classKeywords;

    // Or (`case 1 | 2 | "x":`): every alternative must bind exactly the
    // same set of names (checked at lowering time, a hard error
    // otherwise, exactly like CPython's own rule).
    std::vector<Pattern> orAlternatives;

    // As (`case [a, b] as whole:`): `asInner` is the wrapped pattern,
    // `asName` the extra name the whole matched value is also bound to.
    std::unique_ptr<Pattern> asInner;
    std::string asName;
};

struct Stmt; // forward declaration - MatchCase's `body` needs it below (Stmt itself is fully defined further down, after ImportAlias/ExceptClause)

// One `case PATTERN [if GUARD]: BODY` clause of a `match` statement.
struct MatchCase {
    Pattern pattern;
    ExprPtr guard; // null if no "if" guard
    std::vector<Stmt> body;
    int line = 0;
    int col = 1;
};

// One `EXPR [as TARGET]` item of a `with` statement's comma-separated list.
struct WithItem {
    ExprPtr contextExpr;
    std::string asName;
    bool hasAs = false;
};

struct Stmt;

// One entry of an `import a, b as c` or `from x import a, b as c` list:
// `name` is the module name (Import) or the symbol name (ImportFrom);
// `asname` is the `as` alias, empty if none was given.
struct ImportAlias {
    std::string name;
    std::string asname;
};

// One `except [Type[, Type2, ...]] [as name]:` clause of a `try` statement.
// `types` empty means a bare `except:` (catches everything). Matching
// against a hardcoded small hierarchy of the common builtin exception
// names (see `pyrt::excIsA` in runtime/pyrt.hpp) - `except Exception:`
// also catches any custom/unrecognized raised type name, matching the
// common `class Foo(Exception): ...` pattern's effective behavior even
// though this engine has no real `class` statement.
struct ExceptClause {
    std::vector<std::string> types;
    std::string bindName; // empty if no "as name"
    std::vector<Stmt> body;
    int line = 0;
    int col = 1;
    // True for `except* Type:` (PEP 654 exception groups, Python 3.11+).
    // See `lowerOneTry`'s (codegen.cpp) doc comment on except* handling
    // for the full, disclosed scope: the common case - a single plain
    // exception propagating through a `try`/`except*` block - matches
    // CPython exactly (the caught exception is auto-wrapped in a real
    // `ExceptionGroup`/`BaseExceptionGroup` object with the right
    // `.message`/`.exceptions`/`repr()`/`str()`, exactly like real
    // Python's implicit wrapping); explicitly raising/catching an
    // already-multi-member group is supported too, but true PEP 654
    // "split" semantics across several `except*` clauses (partially
    // matching a group, forwarding the unmatched remainder to the next
    // clause or re-raising it) is NOT modeled - the first clause whose
    // type matches ANY member catches the WHOLE group.
    bool isStarred = false;
};

struct Stmt {
    StmtKind kind;
    int line = 0;
    int col = 1; // starting source column for context-sensitive semantic diagnostics

    // Print
    std::vector<ExprPtr> args;
    std::vector<KeywordArg> kwargs;

    // Assign / AugAssign
    std::string name;                     // simple target
    std::vector<std::string> targets;     // tuple-unpack targets (a, b = ...); empty => simple `name`
                                           // ALSO reused for Global/Nonlocal: the declared name list
    std::vector<AssignTarget> nestedTargets; // nested tuple-unpack (a, (b, c) = ...); empty unless used
    ExprPtr subscriptTargetContainer;     // set => this is `container[index] = value`
    ExprPtr subscriptTargetIndex;
    std::vector<Stmt> subscriptTargetContainerHoisted, subscriptTargetIndexHoisted;
    // Slice assignment target: `container[start:stop:step] = value` or an
    // augmented slice target (`container[start:stop:step] += value`).
    // sliceTargetContainer set => use these instead of the item-subscript
    // target fields above.
    ExprPtr sliceTargetContainer;
    ExprPtr sliceTargetStart, sliceTargetStop, sliceTargetStep;
    std::vector<Stmt> sliceTargetContainerHoisted, sliceTargetStartHoisted,
                      sliceTargetStopHoisted, sliceTargetStepHoisted;
    // Attribute-assignment target: `object.name = value` (e.g. `self.x =
    // 5`). attrTargetObject set => use these instead of the above.
    ExprPtr attrTargetObject;
    std::vector<Stmt> attrTargetObjectHoisted;
    std::string attrTargetName;

    // Chained assignment (`a = b = c = value`): extra targets beyond the
    // primary one represented by the fields above, each assigned the same
    // already-evaluated value, left-to-right (matching CPython: the RHS is
    // evaluated exactly once, then stored to each target in sequence).
    struct ChainedTarget {
        std::string name;                                   // simple name target
        ExprPtr subscriptContainer, subscriptIndex;          // container[index] = value
        std::vector<Stmt> subscriptContainerHoisted, subscriptIndexHoisted;
        ExprPtr sliceContainer, sliceStart, sliceStop, sliceStep; // container[a:b:c] = value
        std::vector<Stmt> sliceContainerHoisted, sliceStartHoisted, sliceStopHoisted, sliceStepHoisted;
        ExprPtr attrObject; std::vector<Stmt> attrObjectHoisted; std::string attrName; // object.name = value
        bool isSlice = false;
        bool isSubscript = false;
        bool isAttr = false;
        // A tuple/list-unpack target appearing as one link of a chained
        // assignment (e.g. `value, order, next = s = h[0]` - real CPython
        // stdlib code, from `heapq.py`'s `_heapify`/`heappop`-family
        // generators). Mutually exclusive with all of the above.
        bool isNestedUnpack = false;
        AssignTarget nestedUnpack;
    };
    std::vector<ChainedTarget> chainedTargets;
    std::optional<std::string> typeHint;  // sentinel used by dataclass lowering for annotated assignments
    std::string annotationSource;         // canonical token text for an annotated assignment target
    std::string returnAnnotationSource;   // canonical token text for a function return annotation
    std::string typeAliasExpressionSource; // canonical token text for the RHS of a PEP 695 type statement
    std::vector<TypeParam> typeParams;    // PEP 695 parameters on a def/class/type alias
    std::string augOp;                    // AugAssign only
    ExprPtr value;
    std::vector<Stmt> augRhsHoisted;       // yield/await/lambda prelude at the augmented RHS evaluation point

    // If / For / While / FunctionDef body + If/While condition
    ExprPtr cond;
    // Yield-expression lowering can move condition subexpressions into a
    // per-iteration prelude. Only While uses this slot; the emitter runs
    // it at the top of every iteration before testing `cond`.
    std::vector<Stmt> whileCondHoisted;
    std::vector<Stmt> thenBody; // If-then / loop body / function body
    std::vector<Stmt> elseBody;
    bool hasElse = false;

    // For
    std::vector<std::string> forTargets; // supports `for k, v in d.items():`
    std::vector<AssignTarget> forNestedTargets; // nested: `for k, (a, b) in ...:` (forTargets empty when this is used)
    ExprPtr forIter;

    // FunctionDef
    std::vector<Param> params;
    std::optional<std::string> starArgsName;
    std::optional<std::string> starKwargsName;
    // True for `async def` (PEP 492). Codegen emits it as a lazy C++20
    // coroutine; when the body contains `yield`, it is an async generator
    // with the runtime's awaited `__anext__`/`asend` protocol. See
    // DOCUMENTATION.md sections 8.16-8.17 for supported behavior and
    // documented runtime narrowings.
    bool isAsync = false;
    // True only for a synthetic `def` created by hoisting a `lambda`
    // expression out of its enclosing expression (see `hoistLambdasInExpr`
    // in codegen.cpp). Such a def must always be emitted as a callable
    // *value* (a local std::function closure variable), even when it sits
    // at module/top level, so it can be assigned/stored/passed like any
    // other value - unlike a real top-level `def`, which stays a plain,
    // maximally-fast free C++ function since it never needs to be a value.
    bool isLambdaSynthetic = false;
    // True for a `Pass` statement synthesized from a bare `NAME: type`
    // annotation with no value (PEP 526) - see the parser's annotated-
    // assignment handling. Everywhere else this is exactly a no-op `pass`
    // (matching real CPython: a bare annotation at module/function scope
    // binds nothing), but `@dataclass`'s field-synthesis logic
    // (`lowerOneClass`) specifically looks for these directly inside a
    // class body, using `name` (reused from the Assign-statement fields
    // below) for the field's name, to recover the complete, in-order
    // field list PEP 526 class-body declarations are built from even when
    // a field has no default value.
    bool isBareAnnotation = false;

    // Decorators (`@dec` / `@dec(args)`, one or more, stacked top-to-
    // bottom - applied bottom-up at codegen time, matching CPython: `f =
    // dec1(dec2(f))` for `@dec1\n@dec2\ndef f(): ...`). Only a bare Name
    // or a Call whose callee is a Name/dotted-Name-less expression is
    // supported as the decorator expression (most real-world decorators);
    // a decorated `def` is always emitted as a first-class closure value
    // (like a `lambda`-hoisted or block-nested def), never as a plain
    // top-level free function, since the decorator call needs a real
    // callable value to wrap.
    std::vector<ExprPtr> decorators;

    // ExprStmt (bare call statement, e.g. `lst.append(x)`)
    ExprPtr exprStmtValue;

    // Assert (`assert cond` / `assert cond, message`): cond reuses the
    // shared `cond` field above; assertMsg is null for the one-argument
    // form.
    ExprPtr assertMsg;
    std::vector<Stmt> assertMsgHoisted; // emitted only on the failing assertion path

    // Del (`del a`, `del a[i]`, `del a, b, c`): one or more targets, each
    // either a bare Name or a Subscript (list/dict item deletion).
    std::vector<ExprPtr> delTargets;
    std::vector<std::vector<Stmt>> delTargetHoisted; // per-target prelude, run immediately before that target is evaluated

    // Try (`try: ... except Type as name: ... else: ... finally: ...`):
    // thenBody is the try-body; elseBody/hasElse is the (optional)
    // try-else (runs only if the try-body completed with no exception,
    // reusing the same fields If/For/While already use); finallyBody is
    // the (optional) finally-body, which always runs via a C++ RAII guard
    // so it fires on every exit path (normal completion, return, break/
    // continue, or exception propagation) - see codegen.cpp's emitTry.
    std::vector<ExceptClause> exceptClauses;
    std::vector<Stmt> finallyBody;
    bool hasFinally = false;

    // Raise (`raise`, `raise Expr`, `raise Expr from Expr`): a bare
    // `raise` (re-raise the currently-handled exception; only meaningful
    // inside an `except` body) has `value` null. `raise Expr` evaluates
    // `value` - matched against two recognized shapes at codegen time: a
    // bare Name or a Call whose callee is a Name (e.g. `raise
    // ValueError("msg")`), both treated as constructing a fresh exception
    // tagged with that name (which need not be a real, pre-declared
    // identifier - this engine has no `class` statement, so any
    // capitalized name works as a lightweight exception "tag", covering
    // the common `raise MyError("oops")` custom-exception idiom without
    // needing a real class hierarchy); any other expression is evaluated
    // normally and expected to produce a previously-caught exception
    // value (from `except ... as e:`) being re-raised. `raise X from Y`
    // stores `Y` here; codegen records its yield suspension preludes
    // separately so the exception is constructed first, then the explicit
    // cause is evaluated in Python's order.
    ExprPtr raiseFromValue;
    std::vector<Stmt> raiseFromHoisted; // emitted after the raised exception is constructed

    // ClassDef (`class Name:` / `class Name(Base1, Base2, ...):`): `name`
    // (reused from Assign above) is the class name; `baseClassNames` is
    // the (possibly empty, possibly multi-element) list of base classes'
    // names in left-to-right source order - multiple inheritance is
    // supported, resolved via real C3 linearization (see
    // `pyrt::classMRO`); metaclasses are not supported (a `metaclass=...`
    // keyword argument in the base list is rejected). `classBody` holds
    // the class's own statements - in this engine's narrower-than-CPython
    // model, only `def` (methods; `self` is just an ordinary first
    // parameter, no special-cased binding at parse/AST level) is
    // supported inside a class body, plus a plain `NAME = value`
    // class-level attribute (`class Foo: X = 1`) - shared by every
    // instance that doesn't shadow it with its own same-named instance
    // attribute, exactly like CPython's class-`__dict__` fallback (see
    // runtime/pyrt.hpp's `ClassInfo::classAttrs`/`findClassAttr`). Any
    // other class-body statement shape (tuple-unpack/subscript/attribute
    // assignment target, augmented assignment, a bare expression
    // statement other than a docstring, ...) is rejected with a clear
    // diagnostic rather than silently miscompiling. See codegen.cpp's
    // `lowerClasses` for how this gets rewritten away before the rest of
    // codegen ever runs.
    std::vector<std::string> baseClassNames;
    std::vector<Stmt> classBody;

    // --- fields used only by codegen.cpp's post-parse `lowerClasses`
    // pass, never set by the parser ---
    //
    // On a StmtKind::FunctionDef: true when this def is a method that
    // `lowerClasses` extracted out of a ClassDef's `classBody` into a
    // plain top-level statement (with its `name` mangled to a unique
    // C++-safe identifier). `methodClassName`/`methodOriginalName` record
    // the owning class and the method's original (unmangled) Python name,
    // needed so the method's body can resolve `super().x(...)` (which
    // must start its lookup one level above `methodClassName` in the
    // base chain - the class the method is *lexically defined in*, per
    // real Python's `super()` semantics, not `type(self)`) and so
    // ClassRegister (below) can register it in pyrt::classRegistry()
    // under its real Python name.
    bool isLoweredMethod = false;
    std::string methodClassName;
    std::string methodOriginalName;

    // On a StmtKind::ClassRegister: `name` (reused from Assign) is the
    // class name again; `baseClassNames` (reused from ClassDef above) is
    // its list of base classes' names. `registerMethods` lists every method
    // of this class as (original Python name, mangled C++ identifier of
    // the std::function global variable `lowerClasses` emitted it as)
    // pairs, in declaration order - emitStmt's ClassRegister case turns
    // each pair into one `pyrt::classRegistry()[name].methods[orig] =
    // mangledId;` line.
    std::vector<std::pair<std::string, std::string>> registerMethods;
    // Like registerMethods, but for `@<name>.setter` methods specifically
    // (kept in their own list rather than merged into registerMethods
    // because a property's getter and setter are both ordinary Python
    // methods sharing the SAME name - they'd collide if stored under one
    // shared `ClassInfo::methods` map keyed by that name; see
    // `ClassInfo::propertySetterMethods` in pyrt.hpp).
    std::vector<std::pair<std::string, std::string>> registerPropertySetters;
    // Original Python names (a subset of registerMethods' first elements)
    // that were decorated `@staticmethod`/`@classmethod` - emitStmt's
    // ClassRegister case additionally emits one
    // `pyrt::classRegistry()[name].staticMethods.insert(orig);` /
    // `.classMethods.insert(orig);` line per entry.
    std::vector<std::string> staticMethodNames;
    std::vector<std::string> classMethodNames;
    // Original Python names decorated `@property` (zero-arg getter) or
    // `@<name>.setter` (one-arg setter for an already-declared property)
    // - emitStmt's ClassRegister case emits the matching
    // `.properties.insert(orig)` / `.propertySetters.insert(orig)` line
    // per entry. See `isProperty`/`isPropertySetter` below.
    std::vector<std::string> propertyNames;
    std::vector<std::string> propertySetterNames;
    // Original Python names decorated `@abstractmethod` (from `abc`) -
    // emitStmt's ClassRegister case emits a matching
    // `.declaredAbstractMethods.insert(orig)` line per entry. See
    // `pyrt::ClassInfo::declaredAbstractMethods`/
    // `pyrt::outstandingAbstractMethods` and `Codegen::lowerOneClass`'s
    // recognition of `@abstractmethod` alongside `@staticmethod`/
    // `@classmethod`/`@property`.
    std::vector<std::string> abstractMethodNames;
    // Class-body name assignments, in source order - each name is paired
    // with its (not-yet-evaluated) initializer expression. Ordinary class
    // attributes are stored into `classAttrs`; a `true` entry in
    // `classAttrIsGlobal` instead records `global name; name = value` and
    // writes the evaluated value to module storage without creating a class
    // attribute. Keeping both operations in one ordered sequence preserves
    // class-body lookup/evaluation order between class locals and globals.
    std::vector<std::string> classAttrNames;
    std::vector<ExprPtr> classAttrValues;
    std::vector<bool> classAttrIsGlobal;
    // Names named by `global` anywhere directly in this class suite. Even a
    // declaration without an assignment must reserve module storage so a
    // class-body read reports the normal unbound-global error at runtime.
    std::vector<std::string> classGlobalNames;

    // `__slots__ = (...)`/`[...]`/`"single_name"` declared directly in
    // this class's own body, IF its value is a statically-resolvable
    // list/tuple/set literal of string literals (or a single bare string
    // literal, meaning one slot) - populated by `Codegen::lowerOneClass`,
    // consumed by the `ClassRegister` emission to populate
    // `pyrt::ClassInfo::slotNames`. `std::nullopt` means either no
    // `__slots__` was declared on this class at all, or it was declared
    // with a value this engine can't statically resolve (a disclosed,
    // narrow limitation - see pyrt.hpp's `effectiveSlotNames` doc
    // comment) - both cases correctly leave this class dict-backed with
    // no attribute restriction, exactly matching real CPython's rule for
    // "a class in the MRO doesn't declare real, resolvable `__slots__`".
    std::optional<std::vector<std::string>> slotNames;

    // Import (`import a [as x], b [as y], ...`): one or more modules, each
    // with an optional alias (empty `asname` => bare module name is the
    // alias too).
    std::vector<ImportAlias> importModules;

    // ImportFrom (`from a import b [as x], ...` / `from a import *`):
    // `name` (reused from Assign above) is the module name being imported
    // from, including any leading dots for a relative import (the parser
    // preserves those valid forms even though flat-module resolution
    // rejects them later); `importNames` holds the imported symbol list
    // (empty when `importIsStar` is set); `importIsStar` => `from a import *`.
    std::vector<ImportAlias> importNames;
    bool importIsStar = false;
    // CPython 3.15 / PEP 810's soft-keyword form (`lazy import x` or
    // `lazy from x import y`). The parser retains the distinction for its
    // scope/grammar validation. Codegen deliberately lowers it like an
    // ordinary import today: this compiler's import model is a
    // transpile-time module expansion, not CPython's runtime lazy proxy.
    bool isLazyImport = false;

    // With (`with EXPR [as TARGET], ...: BODY`): one or more context-
    // manager items; `thenBody` (reused from If/For/While above) is the
    // with-body. Lowered away by `lowerWithAndMatch` before this ever
    // reaches emitStmt - see StmtKind::With's comment.
    std::vector<WithItem> withItems;
    // True for `async with ...:` (PEP 492/530) - `lowerWithAndMatch` calls
    // `__aenter__`/`__aexit__` instead of `__enter__`/`__exit__` when this
    // is set. See `parseAsyncStmt`'s doc comment for the overall
    // async/await execution model (coroutines run synchronously to
    // completion, so by the time a value is produced there's nothing left
    // to actually await - only the *names* of the dunder methods invoked
    // differ between the sync and async forms).
    bool isAsyncWith = false;
    // True for `async for ...:` (PEP 492) - the lowered/emitted for-loop
    // uses `__aiter__`/`__anext__` instead of `__iter__`/`__next__`, and
    // `StopAsyncIteration` instead of `StopIteration` to detect the end of
    // iteration. Same execution model note as `isAsyncWith` above.
    bool isAsyncFor = false;

    // Match (`match SUBJECT: case ... `): `matchSubject` is the value
    // being matched; `matchCases` holds each `case` clause in source
    // order. Lowered away by `lowerWithAndMatch` before this ever
    // reaches emitStmt - see StmtKind::Match's comment.
    ExprPtr matchSubject;
    std::vector<MatchCase> matchCases;

    // --- fields used only by codegen.cpp's post-parse `lowerClasses`
    // pass on a method FunctionDef, never set by the parser ---
    //
    // True when this method was decorated `@staticmethod`/`@classmethod`
    // (that one decorator is stripped out of `decorators` above once
    // recognized - the real class-level `std::function` calling
    // convention change these imply is handled entirely by
    // `pyrt::methodCall` at runtime via `ClassInfo::staticMethods`/
    // `classMethods`, not by anything special about the generated
    // function body itself). See DOCUMENTATION.md section 8.11 for the
    // exact, disclosed narrowings (no real `cls` class object; no
    // `ClassName.method(...)` call syntax - only `instance.method(...)`).
    bool isStaticMethod = false;
    bool isClassMethod = false;
    // True when this method was decorated `@property` (a zero-arg getter
    // invoked by plain attribute *read* syntax, `obj.name`) or
    // `@<name>.setter` (a one-arg setter invoked by attribute *write*
    // syntax, `obj.name = value`, for a property of the same name
    // already declared with `@property` earlier in the same class body).
    bool isProperty = false;
    bool isPropertySetter = false;
};

// Define these after Stmt (used by Expr's hoisted slots) is complete so
// compilers need not instantiate recursive AST move/destructor traits early.
inline PatternKeyword::PatternKeyword(std::string keywordName, Pattern keywordPattern)
    : name(std::move(keywordName)), pattern(std::make_unique<Pattern>(std::move(keywordPattern))) {}
inline PatternKeyword::~PatternKeyword() = default;
inline PatternKeyword::PatternKeyword(PatternKeyword&&) noexcept = default;
inline PatternKeyword& PatternKeyword::operator=(PatternKeyword&&) noexcept = default;

struct Program {
    std::vector<Stmt> stmts;
};

} // namespace max
