// parser.hpp - recursive-descent parser: print(), variables, all core data
// types, if/elif/else, for/while loops, functions (def), f-strings,
// dict/tuple/set, input(), is/in.
#pragma once
#include <vector>
#include "pytocppiler/token.hpp"
#include "pytocppiler/ast.hpp"
#include "pytocppiler/diagnostics.hpp"

namespace max {

class Parser {
public:
    Parser(std::vector<Token> tokens, DiagnosticEngine& diags)
        : toks_(std::move(tokens)), diags_(diags) {}

    [[nodiscard]] Program parseProgram();

private:
    [[nodiscard]] Token const& peek(int off = 0) const;
    [[nodiscard]] Token const& previous() const;
    Token const& advance();
    [[nodiscard]] bool check(TokenType t) const;
    bool match(TokenType t);
    Token const& expect(TokenType t, std::string const& what);
    void skipNewlines();
    void synchronizeToNextLine();
    void expectStmtEnd();
    // Set by `expectStmtEnd()` every time it successfully consumes a
    // statement terminator: true when that terminator was an inline `;`
    // (lexed as a Newline-kind token whose text is ";" rather than "\\n" -
    // see lexer.cpp's `;`-handling comment), false for a real end-of-line
    // or EOF. Reset to false at the top of every `parseStmt()` call, so a
    // compound statement (which never calls `expectStmtEnd()` itself) only
    // ever leaves it false. `parseSuite()`'s single-line-suite loop uses
    // this to know whether another simple statement follows on the same
    // physical line (a bare `if x: a; b` - keep going) or the line (and
    // the inline suite) has ended (a real newline/EOF - stop).
    bool lastStmtEndWasSemicolon_ = false;

    std::vector<Stmt> parseStmtList(bool topLevel);
    // Enforces PEP 810's non-grammar lazy-import placement rules after the
    // full statement tree is available: lazy imports are forbidden inside
    // functions, classes, and try/except/finally suites, and may not be
    // star imports or future imports.
    void validateLazyImportsInStmts(std::vector<Stmt> const& stmts, bool insideFunction,
                                    bool insideClass, bool insideTryBlock);
    // The body of any compound statement (`if`/`for`/`while`/`def`/`class`/
    // `try`/`except`/`with`/`match`-`case`, right after the ':'): either a
    // real indented block (delegates to `parseStmtList(false)`, unchanged),
    // or - when the ':' is immediately followed by something other than a
    // real newline - a single-line suite (`if x: a; b; c`), matching
    // CPython's own `simple_stmt (';' simple_stmt)* [';'] NEWLINE` grammar
    // rule for this position. See `lastStmtEndWasSemicolon_`'s comment for
    // how consecutive inline statements are detected.
    std::vector<Stmt> parseSuite();
    Stmt parseStmt();
    Stmt parseNameLedStmt(); // assignment / aug-assign / expr-statement / subscript-assign
    Stmt parseIfStmt();      // also used to parse 'elif'
    Stmt parseForStmt();
    Stmt parseAsyncStmt(std::vector<ExprPtr> decs);
    Stmt parseWhileStmt();
    Stmt parseDefStmt();
    Stmt parseReturnStmt();
    Stmt parseTryStmt();
    std::string parseExceptTypeName(); // accepts dotted exception type names, keeping only the final component - see its own doc comment
    Stmt parseRaiseStmt();
    Stmt parseClassStmt();
    Stmt parseImportStmt();
    Stmt parseFromImportStmt();
    Stmt parseWithStmt();
    Stmt parseMatchStmt();
    // Pure token-level lookahead (no AST built, no diagnostics emitted) to
    // disambiguate the `match`/`case` *soft* keywords from ordinary
    // identifiers of the same spelling (`match = 5`, `match(x)`, a
    // variable/function literally named `match`, ...) - see its doc
    // comment in parser.cpp. Called only when the current token is the
    // Name "match".
    bool looksLikeMatchStatement() const;
    // Pure lookahead (consumes nothing), called only when the current
    // token is the `(` right after `with`: disambiguates PEP 617's
    // parenthesized multiple-context-manager form (`with (a as x, b as
    // y):` / `with (a, b):` with no `as` on anything) from an ordinary
    // single parenthesized context-manager expression (`with (a + b) as
    // x:`, or even just `with (a):`) - see `parseWithStmt`'s doc comment.
    bool looksLikeParenthesizedWithItems() const;
    // PEP 695 generic parameter list for `def f[T]`, `class C[T]`, and
    // `type Alias[T]`. Parses the pinned grammar's NAME/*NAME/**NAME,
    // optional bound, and optional default forms, diagnoses duplicate names,
    // forbidden bounds, empty lists, and non-trailing defaults, and retains
    // the parameter kinds and expression source text in the AST. The runtime
    // TypeVar/ParamSpec metadata/lazy evaluation remains an explicit semantic
    // limitation; syntax is not skipped without validation.
    std::vector<TypeParam> parseGenericTypeParamList();
    // Pure lookahead (consumes nothing), called only when the current
    // token is the soft keyword `type` (an ordinary Name): true for PEP
    // 695's `type Alias = ...` / `type Alias[T] = ...` statement form,
    // false for `type` used as the ordinary builtin (`type(x)`, `x = type`,
    // `isinstance(x, type)`, a variable/parameter genuinely named `type`,
    // ...) - same soft-keyword-disambiguation approach as `looksLikeMatchStatement`.
    bool looksLikeTypeAliasStatement() const;
    // `type Alias = EXPR` / `type Alias[T] = EXPR` (PEP 695): validates and
    // retains the alias RHS and generic parameters in a dedicated AST
    // representation, then lowers the current supported runtime subset to
    // the internal TypeAliasType value. Its lazy `__value__` and generic
    // parameter metadata are not yet equivalent to CPython and remain
    // explicitly incomplete in the coverage map.
    Stmt parseTypeAliasStmt();
    Pattern parseCasePatterns();  // top-level `case <this>:` - allows a bare comma list (implicit sequence pattern)
    Pattern parsePattern();       // as_pattern: or_pattern ['as' NAME]
    Pattern parseOrPattern();     // closed_pattern ('|' closed_pattern)*
    Pattern parseClosedPattern();
    std::vector<Pattern> parsePatternSequenceElements(TokenType closer, int& starIndex, std::string& starName);
    // Small pattern-grammar helpers factored out of parseClosedPattern:
    // a bare literal (int/float/str/True/False/None, optionally
    // '-'-prefixed for a negative number) as a plain Expr (used both for
    // `case 1:`-style Literal patterns and for a mapping pattern's keys).
    ExprPtr parsePatternLiteralExpr();
    // A dotted `Name.Name...` "value pattern" (`case Color.RED:`),
    // compared with `==` like any other Literal pattern - built as nested
    // ExprKind::Attribute nodes, same shape ordinary dotted attribute
    // access would produce.
    ExprPtr parsePatternDottedValue();
    // `case ClassName(attr=pattern, ...)` or `case ClassName(pattern, ...)`;
    // caller has consumed the class-name component (plain or the final
    // component of a dotted class name) and confirmed the next token is '('.
    // Positional attribute names are resolved later from `__match_args__`.
    Pattern parseClassPatternTail(std::string className, int line);
    std::string parseDottedModuleName(); // `a.b.c` -> "a.b.c" (dots validated/rejected later, at module-resolution time)
    std::vector<ExprPtr> parseDecorators();
    // Parses one Python expression in annotation/type-expression position and
    // returns its canonical token text for the AST. Unlike the old token-skip
    // path, malformed/missing annotations now produce parser diagnostics.
    // `await` and `yield` are forbidden in annotations, type aliases, and
    // PEP 695 type parameter bounds/defaults regardless of the enclosing
    // scope; context names are passed through so diagnostics match CPython.
    std::string parseTypeHintText(std::string const& context = "an annotation");
    void rejectSuspensionInTypeTokens(std::size_t begin, std::size_t end,
                                     std::string const& context);

    ExprPtr parseExpr();          // single expression (no bare tuple)
    ExprPtr parseExprOrTuple();   // allows bare `a, b` -> implicit TupleLit
    // One element of a list/set/tuple display, call-like sequence, or
    // subscript index sequence: `*expr`/`**expr` (wrapped in an
    // ExprKind::Starred node) or a plain expression - see ExprKind::Starred.
    ExprPtr parseStarOrExpr();
    ExprPtr parseOr();
    ExprPtr parseAnd();
    ExprPtr parseNot();
    ExprPtr parseComparison();
    ExprPtr parseBitOr();
    ExprPtr parseBitXor();
    ExprPtr parseBitAnd();
    ExprPtr parseShift();
    ExprPtr parseAdditive();
    ExprPtr parseTerm();
    ExprPtr parseUnary();
    ExprPtr parsePower();
    ExprPtr parsePostfix();
    ExprPtr parseAtom();
    ExprPtr parseListLiteral();
    ExprPtr parseBraceLiteral();  // {..} -> dict or set
    ExprPtr parseParenExpr();     // (..) -> group or tuple
    std::vector<CompClause> parseCompClauses(); // `for`/`async for ... in ... (if ...)*` (one or more, for comprehensions)
    ExprPtr parseFString(Token const& tok);
    void appendFStringParts(Token const& tok, Expr* result); // shared formatted-string scanner for f-strings and t-strings
    ExprPtr parseConcatenatedString(); // handles adjacent str/f/bytes literals and same-kind t-string concatenation
    std::vector<CallArg> parseCallArgs();
    std::optional<AssignTarget> exprToAssignTarget(Expr* e); // converts an already-parsed Expr into an AssignTarget, for a fully-parenthesized/bracketed assignment target like `(a, b, c) = ...` or `[a, b] = ...` - see its own doc comment
    // Shared by every `Assign`-statement parse path that can end in a
    // chained assignment (`a = b = c = value`, or a fast-path bare-name-
    // tuple-unpack target chained the same way, e.g. CPython's own
    // `heapq.py`: `value, order, next = s = h[0]`): given every
    // already-parsed extra target expression to the left of the final
    // value, converts each into a `Stmt::ChainedTarget` (erroring on any
    // target shape that isn't a name/subscript/slice/attribute/nested-
    // tuple-or-list-unpack) and appends them to `s.chainedTargets`.
    void buildChainedTargets(Stmt& s, std::vector<ExprPtr>& extraTargets, int line);

    // Nested tuple-unpack assignment target support (`a, (b, c) = ...`).
    // Speculative: tries to parse a top-level comma-separated target list
    // (each item a Name or a parenthesized/bracketed nested target list)
    // followed by '='. Restores `pos_` and returns std::nullopt if it
    // doesn't match (so the caller can fall back to other statement forms)
    // or if the match turns out to be a plain flat name list (that stays on
    // the pre-existing `Stmt::targets` fast path instead).
    AssignTarget parseOneAssignTarget(bool& ok);
    std::optional<std::vector<AssignTarget>> tryParseNestedTargetList();

    std::vector<Token> toks_;
    DiagnosticEngine& diags_;
    std::size_t pos_ = 0;
};

} // namespace max
