#include "pytocppiler/parser.hpp"
#include "pytocppiler/lexer.hpp"
#include <format>
#include <cctype>

namespace max {

Token const& Parser::peek(int off) const {
    std::size_t idx = pos_ + static_cast<std::size_t>(off);
    if (idx >= toks_.size()) return toks_.back();
    return toks_[idx];
}
Token const& Parser::previous() const { return toks_[pos_ - 1]; }
Token const& Parser::advance() { if (!check(TokenType::EndOfFile)) pos_++; return previous(); }
bool Parser::check(TokenType t) const { return peek().type == t; }
bool Parser::match(TokenType t) { if (check(t)) { advance(); return true; } return false; }

Token const& Parser::expect(TokenType t, std::string const& what) {
    if (check(t)) return advance();
    Token const& cur = peek();
    diags_.error(cur.line, cur.col, std::format("expected {} but found {}", what, tokenTypeName(cur.type)));
    return cur;
}

void Parser::skipNewlines() { while (match(TokenType::Newline)) {} }

void Parser::synchronizeToNextLine() {
    while (!check(TokenType::Newline) && !check(TokenType::EndOfFile)) advance();
    match(TokenType::Newline);
}

void Parser::expectStmtEnd() {
    if (!check(TokenType::Newline) && !check(TokenType::EndOfFile)) {
        Token const& t = peek();
        diags_.error(t.line, t.col, std::format("unexpected {} at end of statement", tokenTypeName(t.type)));
        synchronizeToNextLine();
        lastStmtEndWasSemicolon_ = false;
    } else {
        lastStmtEndWasSemicolon_ = check(TokenType::Newline) && peek().text == ";";
        match(TokenType::Newline);
    }
}

// See parser.hpp's doc comment on this function and on
// `lastStmtEndWasSemicolon_` for the full design.
std::vector<Stmt> Parser::parseSuite() {
    if (check(TokenType::Newline)) return parseStmtList(/*topLevel=*/false);
    std::vector<Stmt> stmts;
    for (;;) {
        stmts.push_back(parseStmt());
        if (!lastStmtEndWasSemicolon_) break;
        if (check(TokenType::EndOfFile)) break; // trailing ';' right before EOF
    }
    return stmts;
}

Program Parser::parseProgram() {
    Program prog;
    prog.stmts = parseStmtList(/*topLevel=*/true);
    validateLazyImportsInStmts(prog.stmts, /*insideFunction=*/false,
                               /*insideClass=*/false, /*insideTryBlock=*/false);
    return prog;
}

void Parser::validateLazyImportsInStmts(std::vector<Stmt> const& stmts, bool insideFunction,
                                        bool insideClass, bool insideTryBlock) {
    for (Stmt const& s : stmts) {
        if (s.isLazyImport) {
            if (s.kind == StmtKind::ImportFrom && s.importIsStar) {
                diags_.error(s.line, 1, "lazy from ... import * is not allowed");
            } else if (s.kind == StmtKind::ImportFrom && s.name == "__future__") {
                diags_.error(s.line, 1, "lazy from __future__ import is not allowed");
            } else if (insideTryBlock) {
                diags_.error(s.line, 1, "lazy import not allowed inside try/except blocks");
            } else if (insideFunction) {
                diags_.error(s.line, 1, "lazy import not allowed inside functions");
            } else if (insideClass) {
                diags_.error(s.line, 1, "lazy import not allowed inside classes");
            }
        }

        switch (s.kind) {
            case StmtKind::If:
            case StmtKind::For:
            case StmtKind::While:
            case StmtKind::With:
                validateLazyImportsInStmts(s.thenBody, insideFunction, insideClass, insideTryBlock);
                validateLazyImportsInStmts(s.elseBody, insideFunction, insideClass, insideTryBlock);
                break;
            case StmtKind::Try:
                // PEP 810 rejects lazy imports anywhere in a try/except/
                // else/finally suite, including imports nested in ordinary
                // blocks inside one of those suites.
                validateLazyImportsInStmts(s.thenBody, insideFunction, insideClass, /*insideTryBlock=*/true);
                for (auto const& cl : s.exceptClauses) {
                    validateLazyImportsInStmts(cl.body, insideFunction, insideClass, /*insideTryBlock=*/true);
                }
                validateLazyImportsInStmts(s.elseBody, insideFunction, insideClass, /*insideTryBlock=*/true);
                validateLazyImportsInStmts(s.finallyBody, insideFunction, insideClass, /*insideTryBlock=*/true);
                break;
            case StmtKind::FunctionDef:
                validateLazyImportsInStmts(s.thenBody, /*insideFunction=*/true, insideClass, insideTryBlock);
                break;
            case StmtKind::ClassDef:
                validateLazyImportsInStmts(s.classBody, insideFunction, /*insideClass=*/true, insideTryBlock);
                break;
            case StmtKind::Match:
                for (auto const& mc : s.matchCases) {
                    validateLazyImportsInStmts(mc.body, insideFunction, insideClass, insideTryBlock);
                }
                break;
            default:
                break;
        }
    }
}

std::vector<Stmt> Parser::parseStmtList(bool topLevel) {
    std::vector<Stmt> stmts;
    if (!topLevel) {
        expect(TokenType::Newline, "newline after ':'");
        expect(TokenType::Indent, "an indented block");
    }
    skipNewlines();
    for (;;) {
        if (topLevel && check(TokenType::EndOfFile)) break;
        if (!topLevel && (check(TokenType::Dedent) || check(TokenType::EndOfFile))) break;
        if (check(TokenType::Indent) || check(TokenType::Dedent)) {
            Token const& t = peek();
            diags_.error(t.line, t.col, "unexpected indentation");
            advance();
            continue;
        }
        stmts.push_back(parseStmt());
        skipNewlines();
    }
    if (!topLevel) expect(TokenType::Dedent, "dedent (end of indented block)");
    return stmts;
}

Stmt Parser::parseStmt() {
    // See `lastStmtEndWasSemicolon_`'s doc comment: reset here so that any
    // compound statement (which never calls `expectStmtEnd()` itself)
    // reliably leaves it false, correctly ending a `parseSuite()` inline
    // loop rather than carrying over a stale value from a prior statement.
    lastStmtEndWasSemicolon_ = false;
    if (check(TokenType::KwIf)) return parseIfStmt();
    if (check(TokenType::KwFor)) return parseForStmt();
    if (check(TokenType::KwWhile)) return parseWhileStmt();
    if (check(TokenType::KwDef)) return parseDefStmt();
    if (check(TokenType::KwAsync)) return parseAsyncStmt(/*decorators=*/{});
    if (check(TokenType::At)) {
        std::vector<ExprPtr> decs = parseDecorators();
        if (check(TokenType::KwAsync)) return parseAsyncStmt(std::move(decs));
        if (check(TokenType::KwClass)) {
            Stmt s = parseClassStmt();
            s.decorators = std::move(decs);
            return s;
        }
        if (!check(TokenType::KwDef)) {
            Token const& t = peek();
            diags_.error(t.line, t.col, "expected 'def' or 'class' after decorator(s)");
            return parseStmt();
        }
        Stmt s = parseDefStmt();
        s.decorators = std::move(decs);
        return s;
    }
    if (check(TokenType::KwTry)) return parseTryStmt();
    if (check(TokenType::KwRaise)) return parseRaiseStmt();
    if (check(TokenType::KwClass)) return parseClassStmt();
    // `lazy` is a CPython 3.15 soft keyword, not a reserved identifier.
    // Disambiguate only the statement-leading `lazy import ...` and
    // `lazy from ... import ...` forms; assignments, calls, attributes, and
    // every other use of a name spelled `lazy` stay ordinary Python names.
    if (check(TokenType::Name) && peek().text == "lazy" &&
        (peek(1).type == TokenType::KwImport || peek(1).type == TokenType::KwFrom)) {
        advance(); // soft keyword `lazy`
        Stmt s = check(TokenType::KwImport) ? parseImportStmt() : parseFromImportStmt();
        s.isLazyImport = true;
        return s;
    }
    if (check(TokenType::KwImport)) return parseImportStmt();
    if (check(TokenType::KwFrom)) return parseFromImportStmt();
    if (check(TokenType::KwWith)) return parseWithStmt();
    if (check(TokenType::Name) && peek().text == "match" && looksLikeMatchStatement()) return parseMatchStmt();
    if (check(TokenType::Name) && peek().text == "type" && looksLikeTypeAliasStatement()) return parseTypeAliasStmt();
    if (check(TokenType::KwReturn)) return parseReturnStmt();
    if (check(TokenType::KwYield)) {
        int line = peek().line;
        Stmt s; s.kind = StmtKind::ExprStmt; s.line = line;
        s.exprStmtValue = parseExpr(); // parseExpr()'s own KwYield check builds the Yield node
        expectStmtEnd();
        return s;
    }
    if (check(TokenType::KwBreak)) {
        Stmt s; s.kind = StmtKind::Break; s.line = peek().line;
        advance(); expectStmtEnd();
        return s;
    }
    if (check(TokenType::KwContinue)) {
        Stmt s; s.kind = StmtKind::Continue; s.line = peek().line;
        advance(); expectStmtEnd();
        return s;
    }
    if (check(TokenType::KwGlobal) || check(TokenType::KwNonlocal)) {
        Stmt s;
        s.kind = check(TokenType::KwGlobal) ? StmtKind::Global : StmtKind::Nonlocal;
        s.line = peek().line;
        advance();
        for (;;) {
            Token const& nameTok = expect(TokenType::Name, "identifier");
            s.targets.push_back(nameTok.text);
            if (!match(TokenType::Comma)) break;
        }
        expectStmtEnd();
        return s;
    }
    if (check(TokenType::KwPass)) {
        Stmt s; s.kind = StmtKind::Pass; s.line = peek().line;
        advance(); expectStmtEnd();
        return s;
    }
    if (check(TokenType::KwAssert)) {
        Stmt s; s.kind = StmtKind::Assert; s.line = peek().line;
        advance();
        s.cond = parseExpr();
        if (match(TokenType::Comma)) s.assertMsg = parseExpr();
        expectStmtEnd();
        return s;
    }
    if (check(TokenType::KwDel)) {
        Stmt s; s.kind = StmtKind::Del; s.line = peek().line;
        advance();
        for (;;) {
            s.delTargets.push_back(parseOr());
            if (!match(TokenType::Comma)) break;
        }
        expectStmtEnd();
        return s;
    }
    // A leading `*` only ever appears validly as a starred-unpack
    // assignment target (`*rest, last = [...]`) - parseNameLedStmt's first
    // action (tryParseNestedTargetList) handles this regardless of the
    // leading token, so route it there too (not just plain-Name leads).
    if (check(TokenType::Name) || check(TokenType::Star)) return parseNameLedStmt();

    // Bare string-literal expression statement - most commonly a docstring
    // (module/function/class-level `"""..."""` right after the `:`/at the
    // top of the file). Python evaluates it as an ordinary (unused)
    // expression statement; we don't yet support `__doc__` attribute
    // access, so this is simply parsed and its value discarded, matching
    // CPython's runtime behavior (the string has no side effect) if not
    // its introspection behavior.
    if (check(TokenType::Str) || check(TokenType::FString) || check(TokenType::BytesStr)) {
        int line = peek().line;
        Stmt s; s.kind = StmtKind::ExprStmt; s.line = line;
        s.exprStmtValue = parseExpr();
        expectStmtEnd();
        return s;
    }

    // Any other bare expression-statement: a plain value-producing
    // expression used only for its side effects (or, in real CPython,
    // sometimes for none at all - `1 / 0` to force an error, a stray
    // literal, etc.), whose leading token isn't a plain Name (handled
    // above by parseNameLedStmt, which additionally covers assignment
    // target shapes a bare expression statement never needs). Any token
    // that can legally start an expression at all is accepted here and
    // handed to the ordinary expression parser - this is deliberately a
    // broad allow-list (numbers, unary operators, parenthesized/bracketed/
    // braced literals, `lambda`, `await`, `not`, boolean/`None` literals
    // tokenized as keywords rather than Name) rather than enumerating
    // every real-world case one at a time, so a legally-parseable Python
    // expression statement is never rejected merely because of which
    // token it happens to start with.
    if (check(TokenType::Int) || check(TokenType::Float) || check(TokenType::Imag) ||
        check(TokenType::Minus) || check(TokenType::Plus) || check(TokenType::Tilde) ||
        check(TokenType::LParen) || check(TokenType::LBracket) || check(TokenType::LBrace) ||
        check(TokenType::KwLambda) || check(TokenType::KwAwait) || check(TokenType::KwNot) ||
        check(TokenType::KwTrue) || check(TokenType::KwFalse) || check(TokenType::Ellipsis)) {
        int line = peek().line;
        bool parenOrBracketLead = check(TokenType::LParen) || check(TokenType::LBracket);
        ExprPtr e = parseExprOrTuple();
        // A fully-parenthesized/bracketed assignment target - e.g. real
        // CPython stdlib code like `(time_low, time_mid, ...) = fields`
        // (uuid.py) or `[a, b] = pair` - whose leading token is `(`/`[`
        // rather than a Name, so it was parsed as an ordinary expression
        // above (a TupleLit/ListLit/Group) rather than reaching
        // parseNameLedStmt's own nested-target-list handling. Converting
        // it after the fact (only attempted when '=' actually follows,
        // so a genuine parenthesized expression-statement value is never
        // affected) keeps both paths correct without duplicating the
        // target-parsing grammar.
        if (parenOrBracketLead && check(TokenType::Assign)) {
            if (auto target = exprToAssignTarget(e.get())) {
                advance(); // '='
                Stmt s; s.kind = StmtKind::Assign; s.line = line;
                if (!target->isTuple && !target->isSubscript && !target->isAttribute) {
                    s.name = target->name;
                } else if (target->isSubscript) {
                    s.subscriptTargetContainer = std::move(target->subscriptContainer);
                    s.subscriptTargetIndex = std::move(target->subscriptIndex);
                } else if (target->isAttribute) {
                    s.attrTargetObject = std::move(target->attrObject);
                    s.attrTargetName = target->attrName;
                } else {
                    // The whole parenthesized/bracketed expression IS the
                    // single top-level LHS, and `Stmt::nestedTargets`
                    // represents the flat list of top-level comma-
                    // separated targets (see emitStmt's wrapper-tuple
                    // destructure) - so unwrap one level: its `items` are
                    // what the top-level list would normally have been,
                    // not `target` itself (which would wrongly nest it in
                    // an extra, non-existent outer 1-tuple).
                    s.nestedTargets = std::move(target->items);
                }
                s.value = parseExprOrTuple();
                expectStmtEnd();
                return s;
            }
            diags_.error(line, 1, "cannot assign to this expression");
        }
        Stmt s; s.kind = StmtKind::ExprStmt; s.line = line;
        s.exprStmtValue = std::move(e);
        expectStmtEnd();
        return s;
    }

    Token const& t = peek();
    diags_.error(t.line, t.col, std::format("unsupported statement starting with {}", tokenTypeName(t.type)));
    synchronizeToNextLine();
    Stmt s;
    s.kind = StmtKind::Pass;
    s.line = t.line;
    return s;
}

std::string Parser::parseTypeHintText() {
    int depth = 0;
    while (!check(TokenType::EndOfFile)) {
        if (depth == 0 && (check(TokenType::Comma) || check(TokenType::RParen) ||
                            check(TokenType::Assign) || check(TokenType::Colon) || check(TokenType::Newline)))
            break;
        if (check(TokenType::LBracket) || check(TokenType::LParen)) depth++;
        else if (check(TokenType::RBracket) || check(TokenType::RParen)) depth--;
        advance();
    }
    return "annotated";
}

AssignTarget Parser::parseOneAssignTarget(bool& ok) {
    AssignTarget t;
    // Starred target (`*name` or, rarely, `*(a, b)`): captures every
    // element not claimed by a sibling target in the same items list as a
    // new `list`. At most one is allowed per items list - CPython raises
    // "multiple starred expressions in assignment" as a SyntaxError for
    // more than one; enforced where items lists are assembled (see
    // tryParseNestedTargetList and the tuple/list branch below).
    if (check(TokenType::Star)) {
        advance();
        bool innerOk = false;
        AssignTarget inner = parseOneAssignTarget(innerOk);
        if (!innerOk) { ok = false; return t; }
        inner.isStarred = true;
        ok = true;
        return inner;
    }
    // A bare name is by far the common case, and the speculative
    // `tryParseNestedTargetList` caller needs a cheap, unambiguous way to
    // bail out when this ISN'T one (ordinary expression statements like
    // `foo()` also start with a Name) - so only take the fast bare-name
    // path when the name is NOT immediately followed by `.`/`[` (which
    // would make it a Subscript/Attribute target instead, see below).
    if (check(TokenType::Name) && peek(1).type != TokenType::Dot && peek(1).type != TokenType::LBracket) {
        t.name = advance().text;
        t.isTuple = false;
        ok = true;
        return t;
    }
    // One element of a multi-target tuple-unpack assignment can itself be
    // a subscript or attribute target, not just a bare name - e.g. real
    // CPython stdlib code like `item, heap[0] = heap[0], item` (heapq.py)
    // or `a.x, b.y = b.y, a.x`. Parse the whole postfix chain (so
    // `a.b[c].d` works too) and classify the result; anything else
    // (a bare Call, a BinOp, ...) is not a valid assignment target.
    if (check(TokenType::Name)) {
        ExprPtr e = parsePostfix();
        if (e->kind == ExprKind::Subscript && !e->isSlice) {
            t.isSubscript = true;
            t.subscriptContainer = std::move(e->lhs);
            t.subscriptIndex = std::move(e->rhs);
            ok = true;
            return t;
        }
        if (e->kind == ExprKind::Attribute) {
            t.isAttribute = true;
            t.attrObject = std::move(e->lhs);
            t.attrName = e->strVal;
            ok = true;
            return t;
        }
        // A slice target (`a[1:2], b = ...`) or anything else postfix
        // can produce (a bare Call, etc.) isn't a supported tuple-unpack
        // element - report failure so the speculative caller can
        // correctly reject/fall back rather than silently miscompiling.
        ok = false;
        return t;
    }
    if (check(TokenType::LParen) || check(TokenType::LBracket)) {
        TokenType close = check(TokenType::LParen) ? TokenType::RParen : TokenType::RBracket;
        advance();
        t.isTuple = true;
        int starCount = 0;
        for (;;) {
            if (check(close)) break; // trailing comma before close, e.g. `(a, b,)`
            bool subOk = false;
            t.items.push_back(parseOneAssignTarget(subOk));
            if (!subOk) { ok = false; return t; }
            if (t.items.back().isStarred) starCount++;
            if (match(TokenType::Comma)) { if (check(close)) break; continue; }
            break;
        }
        if (starCount > 1) diags_.error(peek().line, peek().col, "multiple starred expressions in assignment");
        if (!check(close)) { ok = false; return t; }
        advance();
        ok = true;
        return t;
    }
    ok = false;
    return t;
}

std::optional<std::vector<AssignTarget>> Parser::tryParseNestedTargetList() {
    std::size_t save = pos_;
    std::vector<AssignTarget> items;
    bool sawNesting = false;
    bool anyComplex = false; // saw a Subscript/Attribute element anywhere in the list - see below
    bool trailingComma = false;
    int starCount = 0;
    for (;;) {
        bool ok = false;
        AssignTarget t = parseOneAssignTarget(ok);
        if (!ok) { pos_ = save; return std::nullopt; }
        if (t.isTuple) sawNesting = true;
        if (t.isStarred) { sawNesting = true; starCount++; } // a flat `a, *b, c = ...` also needs this richer path
        if (t.isSubscript || t.isAttribute) anyComplex = true;
        items.push_back(std::move(t));
        if (match(TokenType::Comma)) {
            if (check(TokenType::Assign)) { trailingComma = true; break; } // trailing comma: `a, (b, c), = ...`
            continue;
        }
        break;
    }
    if (!check(TokenType::Assign)) { pos_ = save; return std::nullopt; }
    // A single bare name with one trailing comma (`a, = value`) is a
    // genuine 1-element tuple-unpack target (CPython: `a, = (1,)` binds
    // `a = 1`, requiring the RHS to be an exactly-1-element iterable -
    // very different from a plain `a = value`), not just "a plain name
    // with punctuation to ignore". The single-target fast paths below
    // (`Stmt::targets`'s bare-name-list path, and the plain `target =
    // value` path) only ever recognize an *un-decorated* single name or
    // a *2-or-more*-name comma list, so this one specific shape (exactly
    // one item, no nesting of its own, but *with* that trailing comma)
    // must be forced through this richer destructuring path instead of
    // falling through to them and hitting "unexpected ',' at end of
    // statement" (the `,` would otherwise never get consumed at all).
    if (items.size() == 1 && trailingComma) sawNesting = true;
    // Only commit to this path when real nesting is present - a flat
    // `a, b = ...` list (or a bare single name) keeps using the simpler,
    // pre-existing `Stmt::targets` path below instead. A Subscript/
    // Attribute element (`item, heap[0] = heap[0], item`, `a.x, b.y =
    // b.y, a.x`) only needs this richer destructuring path when it's
    // genuinely part of a multi-element tuple-unpack - a LONE Subscript/
    // Attribute target (`heap[0] = value`, `a.x = value`, no comma at
    // all) must keep using the simpler, pre-existing plain-assignment
    // path below instead (that path's `pyrt::setItem`/attribute-store
    // codegen is a direct single-value store, NOT an iterable-unpack -
    // routing a solitary target through here would wrongly demand
    // `value` be a 1-element iterable via `unpackExact`).
    if (anyComplex && items.size() > 1) sawNesting = true;
    if (!sawNesting) { pos_ = save; return std::nullopt; }
    if (starCount > 1) diags_.error(peek().line, peek().col, "multiple starred expressions in assignment");
    advance(); // '='
    return items;
}

// Converts an already-parsed expression tree into an AssignTarget, for
// the case where a statement's LHS target was parsed as an ordinary
// expression first (specifically: the fully-parenthesized/bracketed
// shape `(a, b, c) = ...` / `[a, b] = ...` / `(a, (b, c)) = ...`, whose
// leading token is `(`/`[` rather than a Name - see parseSimpleStmt's
// comment on why that one shape can't go through parseNameLedStmt's
// tryParseNestedTargetList the way a leading-Name target can). Handles
// Name/Subscript/Attribute leaves and recurses through TupleLit/ListLit/
// Group/Starred wrapper nodes exactly like parseOneAssignTarget's own
// shapes; returns std::nullopt for anything else (a Call, a BinOp, ...),
// matching real Python's "cannot assign to ..." SyntaxError for an
// invalid target.
std::optional<AssignTarget> Parser::exprToAssignTarget(Expr* e) {
    if (!e) return std::nullopt;
    if (e->kind == ExprKind::Name) {
        AssignTarget t; t.name = e->strVal;
        return t;
    }
    if (e->kind == ExprKind::Subscript && !e->isSlice) {
        AssignTarget t; t.isSubscript = true;
        t.subscriptContainer = std::move(e->lhs);
        t.subscriptIndex = std::move(e->rhs);
        return t;
    }
    if (e->kind == ExprKind::Attribute) {
        AssignTarget t; t.isAttribute = true;
        t.attrObject = std::move(e->lhs);
        t.attrName = e->strVal;
        return t;
    }
    if (e->kind == ExprKind::Group) {
        return exprToAssignTarget(e->lhs.get());
    }
    if (e->kind == ExprKind::Starred) {
        auto inner = exprToAssignTarget(e->lhs.get());
        if (!inner) return std::nullopt;
        inner->isStarred = true;
        return inner;
    }
    if (e->kind == ExprKind::TupleLit || e->kind == ExprKind::ListLit) {
        AssignTarget t; t.isTuple = true;
        int starCount = 0;
        for (auto& el : e->elements) {
            auto sub = exprToAssignTarget(el.get());
            if (!sub) return std::nullopt;
            if (sub->isStarred) starCount++;
            t.items.push_back(std::move(*sub));
        }
        if (starCount > 1) diags_.error(e->line, e->col, "multiple starred expressions in assignment");
        return t;
    }
    return std::nullopt;
}

void Parser::buildChainedTargets(Stmt& s, std::vector<ExprPtr>& extraTargets, int line) {
    for (auto& extra : extraTargets) {
        Stmt::ChainedTarget ct;
        if (extra->kind == ExprKind::Name) {
            ct.name = extra->strVal;
        } else if (extra->kind == ExprKind::Subscript && !extra->isSlice) {
            ct.isSubscript = true;
            ct.subscriptContainer = std::move(extra->lhs);
            ct.subscriptIndex = std::move(extra->rhs);
        } else if (extra->kind == ExprKind::Subscript && extra->isSlice) {
            ct.isSlice = true;
            ct.sliceContainer = std::move(extra->lhs);
            ct.sliceStart = std::move(extra->sliceStart);
            ct.sliceStop = std::move(extra->sliceStop);
            ct.sliceStep = std::move(extra->sliceStep);
        } else if (extra->kind == ExprKind::TupleLit || extra->kind == ExprKind::ListLit) {
            // Tuple/list-unpacking combined with chained assignment -
            // e.g. real CPython stdlib code from `heapq.py`:
            // `value, order, next = s = h[0]` (the primary target
            // `value, order, next` unpacks `h[0]`'s 3 elements; the
            // extra chained target `s` separately gets the *whole*
            // un-unpacked value - both targets are assigned from the
            // same, once-evaluated RHS, left-to-right, exactly as any
            // other chained assignment). This branch instead fires when
            // the *tuple* itself is one of the extra (non-final) chained
            // targets, e.g. `a = b, c = value`.
            auto nested = exprToAssignTarget(extra.get());
            if (!nested) {
                diags_.error(line, 1, "invalid assignment target in chained assignment");
                continue;
            }
            ct.isNestedUnpack = true;
            ct.nestedUnpack = std::move(*nested);
        } else if (extra->kind == ExprKind::Attribute) {
            ct.isAttr = true;
            ct.attrObject = std::move(extra->lhs);
            ct.attrName = extra->strVal;
        } else {
            diags_.error(line, 1, "invalid assignment target in chained assignment");
            continue;
        }
        s.chainedTargets.push_back(std::move(ct));
    }
}

Stmt Parser::parseNameLedStmt() {
    int line = peek().line;

    // Nested tuple-unpack assignment: `a, (b, c) = ...`, `(a, b), c = ...`
    // when the statement starts with a bare name (the `(a, b), c = ...`
    // form, starting with '(' as the very first token, isn't reachable from
    // here since dispatch to parseNameLedStmt only happens for a leading
    // Name token - that form is rare enough in practice to accept as a
    // known, narrow gap for now).
    if (auto nested = tryParseNestedTargetList()) {
        Stmt s; s.kind = StmtKind::Assign; s.line = line;
        s.nestedTargets = std::move(*nested);
        // This nested/starred primary target can itself be chained with
        // further `= ...` targets, exactly like the bare-name-tuple path
        // just below handles `value, order, next = s = h[0]` - e.g.
        // `a, *b = c, d = [1, 2, 3]` (primary target `a, *b` handled by
        // `s.nestedTargets` above; `c, d` is one extra chained target,
        // itself a tuple-unpack, receiving the same once-evaluated RHS -
        // see buildChainedTargets' isNestedUnpack handling).
        std::vector<ExprPtr> chain;
        chain.push_back(parseExprOrTuple());
        while (match(TokenType::Assign)) chain.push_back(parseExprOrTuple());
        s.value = std::move(chain.back());
        chain.pop_back();
        buildChainedTargets(s, chain, line);
        expectStmtEnd();
        return s;
    }

    // Tuple-unpack assignment: NAME (',' NAME)+ '='  (bare-name targets only)
    if (check(TokenType::Name)) {
        std::size_t scan = pos_;
        std::vector<std::string> collected;
        while (scan < toks_.size() && toks_[scan].type == TokenType::Name) {
            collected.push_back(toks_[scan].text);
            scan++;
            if (scan < toks_.size() && toks_[scan].type == TokenType::Comma) { scan++; continue; }
            break;
        }
        if (collected.size() >= 2 && scan < toks_.size() && toks_[scan].type == TokenType::Assign) {
            Stmt s; s.kind = StmtKind::Assign; s.line = line;
            s.targets = std::move(collected);
            pos_ = scan;
            advance(); // '='
            // This bare-name-tuple-unpack target can itself be chained
            // with further `= ...` targets, exactly like any other
            // assignment - e.g. real CPython stdlib code from
            // `heapq.py`'s `_heapify`-family generators: `value, order,
            // next = s = h[0]` (primary target `value, order, next`
            // handled by `s.targets` above; `s` is one extra chained
            // target receiving the same, once-evaluated, un-unpacked
            // value).
            std::vector<ExprPtr> chain;
            chain.push_back(parseExprOrTuple());
            while (match(TokenType::Assign)) chain.push_back(parseExprOrTuple());
            s.value = std::move(chain.back());
            chain.pop_back();
            buildChainedTargets(s, chain, line);
            expectStmtEnd();
            return s;
        }
    }

    std::size_t nameLedStart_ = pos_;
    ExprPtr target = parsePostfix();

    // Annotated assignment: NAME ':' type ['=' expr]. The '=' is optional
    // (PEP 526 bare annotation, e.g. `x: int` with no value) - in real
    // CPython this form does NOT bind the name at module/function scope
    // (it only records an entry in `__annotations__`), but at CLASS scope
    // it's exactly the field-declaration shape `@dataclass`-style classes
    // rely on (`class Point: x: int; y: int`), where the class body is
    // scanned for annotated names regardless of whether they have a '='.
    // Since this engine doesn't model `__annotations__`, a bare
    // annotation at module/function scope is correctly a pure no-op
    // (Pass) - it was already rejected as a hard parse error before this
    // fix, which is strictly worse than a silent, correct no-op.
    if (target->kind == ExprKind::Name && check(TokenType::Colon)) {
        advance();
        parseTypeHintText();
        if (!check(TokenType::Assign)) {
            // Bare annotation, no value: `x: int` on its own. See
            // `isBareAnnotation`'s doc comment (ast.hpp) for why `name`
            // is still recorded even though this is a no-op everywhere
            // except `@dataclass` field synthesis.
            Stmt s; s.kind = StmtKind::Pass; s.line = line;
            s.name = target->strVal;
            s.isBareAnnotation = true;
            expectStmtEnd();
            return s;
        }
        Stmt s; s.kind = StmtKind::Assign; s.line = line;
        s.name = target->strVal;
        s.typeHint = "annotated";
        expect(TokenType::Assign, "'='");
        s.value = parseExprOrTuple();
        expectStmtEnd();
        return s;
    }

    // Annotated attribute assignment: `self.name: type [= expr]` - the
    // extremely common `__init__`-body pattern of declaring an instance
    // attribute's type right where it's first assigned. Same bare-
    // annotation-is-a-no-op reasoning as the plain-name case above
    // applies when there's no '='.
    if (target->kind == ExprKind::Attribute && check(TokenType::Colon)) {
        advance();
        parseTypeHintText();
        if (!check(TokenType::Assign)) {
            Stmt s; s.kind = StmtKind::Pass; s.line = line;
            expectStmtEnd();
            return s;
        }
        Stmt s; s.kind = StmtKind::Assign; s.line = line;
        s.attrTargetObject = std::move(target->lhs);
        s.attrTargetName = target->strVal;
        expect(TokenType::Assign, "'='");
        s.value = parseExprOrTuple();
        expectStmtEnd();
        return s;
    }

    std::optional<std::string> augOp;
    switch (peek().type) {
        case TokenType::PlusEq: augOp = "+"; break;
        case TokenType::MinusEq: augOp = "-"; break;
        case TokenType::StarEq: augOp = "*"; break;
        case TokenType::SlashEq: augOp = "/"; break;
        case TokenType::DoubleSlashEq: augOp = "//"; break;
        case TokenType::PercentEq: augOp = "%"; break;
        case TokenType::DoubleStarEq: augOp = "**"; break;
        case TokenType::AmpEq: augOp = "&"; break;
        case TokenType::PipeEq: augOp = "|"; break;
        case TokenType::CaretEq: augOp = "^"; break;
        case TokenType::LShiftEq: augOp = "<<"; break;
        case TokenType::RShiftEq: augOp = ">>"; break;
        case TokenType::AtEq: augOp = "@"; break;
        default: break;
    }

    if (augOp) {
        advance();
        Stmt s; s.kind = StmtKind::AugAssign; s.line = line;
        s.augOp = *augOp;
        if (target->kind == ExprKind::Name) {
            s.name = target->strVal;
        } else if (target->kind == ExprKind::Subscript && !target->isSlice) {
            s.subscriptTargetContainer = std::move(target->lhs);
            s.subscriptTargetIndex = std::move(target->rhs);
        } else if (target->kind == ExprKind::Subscript && target->isSlice) {
            s.sliceTargetContainer = std::move(target->lhs);
            s.sliceTargetStart = std::move(target->sliceStart);
            s.sliceTargetStop = std::move(target->sliceStop);
            s.sliceTargetStep = std::move(target->sliceStep);
        } else if (target->kind == ExprKind::Attribute) {
            s.attrTargetObject = std::move(target->lhs);
            s.attrTargetName = target->strVal;
        } else {
            diags_.error(line, 1, "invalid augmented assignment target");
        }
        s.value = parseExpr();
        expectStmtEnd();
        return s;
    }

    if (match(TokenType::Assign)) {
        Stmt s; s.kind = StmtKind::Assign; s.line = line;
        if (target->kind == ExprKind::Name) {
            s.name = target->strVal;
        } else if (target->kind == ExprKind::Subscript && !target->isSlice) {
            s.subscriptTargetContainer = std::move(target->lhs);
            s.subscriptTargetIndex = std::move(target->rhs);
        } else if (target->kind == ExprKind::Subscript && target->isSlice) {
            s.sliceTargetContainer = std::move(target->lhs);
            s.sliceTargetStart = std::move(target->sliceStart);
            s.sliceTargetStop = std::move(target->sliceStop);
            s.sliceTargetStep = std::move(target->sliceStep);
        } else if (target->kind == ExprKind::Attribute) {
            s.attrTargetObject = std::move(target->lhs);
            s.attrTargetName = target->strVal;
        } else {
            diags_.error(line, 1, "invalid assignment target");
        }

        // Chained assignment (`a = b = c = value`): keep parsing one more
        // expression every time another '=' follows; everything but the
        // final one is an additional target that receives the same
        // (once-evaluated) value, matching CPython's exact left-to-right
        // store order.
        std::vector<ExprPtr> chain;
        chain.push_back(parseExprOrTuple());
        while (match(TokenType::Assign)) chain.push_back(parseExprOrTuple());
        s.value = std::move(chain.back());
        chain.pop_back();
        buildChainedTargets(s, chain, line);
        expectStmtEnd();
        return s;
    }

    // `target` above is only a `parsePostfix()` result (name/call/
    // attribute/subscript chain) - the overwhelmingly common bare-
    // expression-statement shape (`foo()`, `obj.method()`, a bare `name`
    // left over from interactive-shell-style code, etc.), so using it
    // directly keeps that fast/simple path completely untouched. But a
    // bare expression statement is real, legal Python for ANY expression,
    // not just a postfix chain - `a + b`, `x == y`, `a < b`, `x and y`,
    // `a if c else b`, a bare tuple `a, b`, etc. are all completely valid
    // (if unusual/lint-worthy) statements on their own. If the next token
    // isn't already a valid statement terminator, `target` is incomplete -
    // back up to where this whole name-led statement started and re-parse
    // the FULL expression (comparisons/boolean ops/ternary/tuples and all)
    // from scratch via `parseExprOrTuple()`, rather than hard-erroring on
    // the leftover operator the way this previously did (confirmed bug:
    // `a1 < a2`, `a1 == a2`, even plain `a1 + a2` as standalone statements
    // all previously failed to parse at all with a misleading "unexpected
    // '<'/'=='/'+' at end of statement" diagnostic).
    if (!check(TokenType::Newline) && !check(TokenType::EndOfFile)) {
        pos_ = nameLedStart_;
        Stmt s; s.kind = StmtKind::ExprStmt; s.line = line;
        s.exprStmtValue = parseExprOrTuple();
        expectStmtEnd();
        return s;
    }

    Stmt s; s.kind = StmtKind::ExprStmt; s.line = line;
    s.exprStmtValue = std::move(target);
    expectStmtEnd();
    return s;
}

Stmt Parser::parseIfStmt() {
    Stmt s;
    s.line = peek().line;
    s.kind = StmtKind::If;
    advance(); // 'if' or 'elif'
    s.cond = parseExpr();
    expect(TokenType::Colon, "':'");
    s.thenBody = parseSuite();

    if (check(TokenType::KwElif)) {
        s.hasElse = true;
        s.elseBody.push_back(parseIfStmt());
    } else if (check(TokenType::KwElse)) {
        advance();
        expect(TokenType::Colon, "':'");
        s.hasElse = true;
        s.elseBody = parseSuite();
    }
    return s;
}

// `async def ...` / `async with ...:` / `async for ...:` (PEP 492/530).
// Dispatches to the ordinary parsing routine for each (the grammar is
// identical once `async` is consumed) and flags the result so later
// stages know which dunder-method family to call (`__aenter__`/
// `__aexit__` for with, `__aiter__`/`__anext__` for for) - see the
// `isAsync`/`isAsyncWith`/`isAsyncFor` field doc comments in ast.hpp for
// the full execution-model rationale (synchronous-equivalent coroutines).
// `decs` carries any decorators already consumed by the caller when this
// was reached via `@deco\nasync def f(): ...`.
Stmt Parser::parseAsyncStmt(std::vector<ExprPtr> decs) {
    advance(); // 'async'
    if (check(TokenType::KwDef)) {
        Stmt s = parseDefStmt();
        s.isAsync = true;
        if (!decs.empty()) s.decorators = std::move(decs);
        return s;
    }
    if (check(TokenType::KwWith)) {
        Stmt s = parseWithStmt();
        s.isAsyncWith = true;
        return s;
    }
    if (check(TokenType::KwFor)) {
        Stmt s = parseForStmt();
        s.isAsyncFor = true;
        return s;
    }
    Token const& t = peek();
    diags_.error(t.line, t.col, "expected 'def', 'with', or 'for' after 'async'");
    synchronizeToNextLine();
    Stmt s; s.kind = StmtKind::Pass; s.line = t.line;
    return s;
}

Stmt Parser::parseForStmt() {
    Stmt s; s.kind = StmtKind::For; s.line = peek().line;
    advance(); // 'for'
    // Loop targets: one or more comma-separated targets, each either a
    // plain name or a parenthesized/bracketed nested pattern (e.g.
    // `for name, (math, sci) in data:`). Falls back to the plain
    // `forTargets` (vector<string>) list when no nesting is present, same
    // split as nested-unpack assignment statements.
    std::vector<AssignTarget> items;
    bool anyNested = false;
    for (;;) {
        bool ok = false;
        AssignTarget t = parseOneAssignTarget(ok);
        if (!ok) { diags_.error(peek().line, peek().col, std::format("expected loop variable name but found {}", tokenTypeName(peek().type))); break; }
        if (t.isTuple || t.isStarred) anyNested = true;
        items.push_back(std::move(t));
        if (!match(TokenType::Comma)) break;
    }
    if (anyNested) s.forNestedTargets = std::move(items);
    else for (auto& it : items) s.forTargets.push_back(it.name);
    expect(TokenType::KwIn, "'in'");
    // CPython's real grammar for a `for` statement's iterable is a
    // `starred_list` (comma-separated, builds an implicit tuple if more
    // than one item), not a single `test` - e.g. CPython's own
    // `_pydecimal.py` has `for exception in Underflow, Subnormal,
    // Inexact, Rounded, Clamped:` with no enclosing parentheses at all.
    s.forIter = parseExprOrTuple();
    expect(TokenType::Colon, "':'");
    s.thenBody = parseSuite();
    if (match(TokenType::KwElse)) {
        s.hasElse = true;
        expect(TokenType::Colon, "':'");
        s.elseBody = parseSuite();
    }
    return s;
}

// Parses one or more `for target in iter (if cond)*` clauses for a
// list/set/dict comprehension or generator expression, starting right at
// the first `for` or `async for` clause (the leading element/key:value
// expression has already been consumed by the caller). Mirrors
// parseForStmt()'s target parsing (plain names and nested-unpack patterns
// both supported), but uses parseOr() - not the full parseExpr()/ternary
// level - for both the iterable and the `if` filter conditions, matching
// CPython's grammar exactly (`comp_for` uses `or_test`, not `test`, so a
// trailing `if` is never ambiguous with a ternary conditional expression).
std::vector<CompClause> Parser::parseCompClauses() {
    std::vector<CompClause> clauses;
    while (check(TokenType::KwFor) || (check(TokenType::KwAsync) && peek(1).type == TokenType::KwFor)) {
        CompClause cl;
        cl.isAsync = match(TokenType::KwAsync);
        advance(); // 'for'
        std::vector<AssignTarget> items;
        bool anyNested = false;
        for (;;) {
            bool ok = false;
            AssignTarget t = parseOneAssignTarget(ok);
            if (!ok) {
                diags_.error(peek().line, peek().col, std::format("expected loop variable name but found {}", tokenTypeName(peek().type)));
                break;
            }
            if (t.isTuple || t.isStarred) anyNested = true;
            items.push_back(std::move(t));
            if (!match(TokenType::Comma)) break;
        }
        if (anyNested) cl.nestedTargets = std::move(items);
        else for (auto& it : items) cl.targets.push_back(it.name);
        expect(TokenType::KwIn, "'in'");
        cl.iter = parseOr();
        while (check(TokenType::KwIf)) {
            advance(); // 'if'
            cl.conditions.push_back(parseOr());
        }
        clauses.push_back(std::move(cl));
    }
    return clauses;
}

Stmt Parser::parseWhileStmt() {
    Stmt s; s.kind = StmtKind::While; s.line = peek().line;
    advance(); // 'while'
    s.cond = parseExpr();
    expect(TokenType::Colon, "':'");
    s.thenBody = parseSuite();
    if (match(TokenType::KwElse)) {
        s.hasElse = true;
        expect(TokenType::Colon, "':'");
        s.elseBody = parseSuite();
    }
    return s;
}

std::vector<ExprPtr> Parser::parseDecorators() {
    std::vector<ExprPtr> decs;
    while (check(TokenType::At)) {
        advance(); // '@'
        decs.push_back(parsePostfix());
        expectStmtEnd();
    }
    return decs;
}

Stmt Parser::parseRaiseStmt() {
    Stmt s; s.kind = StmtKind::Raise; s.line = peek().line;
    advance(); // 'raise'
    if (!check(TokenType::Newline) && !check(TokenType::EndOfFile)) {
        s.value = parseOr();
        if (check(TokenType::KwFrom)) {
            advance();
            s.raiseFromValue = parseOr();
        }
    }
    expectStmtEnd();
    return s;
}

// `class Name:` / `class Name(Base1, Base2, ...):` - multiple inheritance
// is supported (resolved via real C3 linearization, see ast.hpp's
// ClassDef comment and pyrt::classMRO). `class Name(object):` is accepted
// and `object` is simply omitted from the base list (every class
// implicitly "is-a" object anyway, and `object` has no methods/
// attributes of its own in this engine). PEP 695 `class C[T]:` generic
// type-parameter lists are parsed and discarded (erased, not enforced -
// see `skipGenericTypeParamList`'s comment). A keyword argument in the
// base list (most commonly `metaclass=...`) is parsed and its value
// discarded rather than rejected - see the inline comment at that branch
// below for why. A base that is anything other than a bare name is still
// rejected with a clear diagnostic.
Stmt Parser::parseClassStmt() {
    Stmt s; s.kind = StmtKind::ClassDef; s.line = peek().line;
    advance(); // 'class'
    s.name = expect(TokenType::Name, "class name").text;
    skipGenericTypeParamList(); // PEP 695 `class C[T]:` - parsed and discarded, see its doc comment
    if (match(TokenType::LParen)) {
        while (!check(TokenType::RParen) && !check(TokenType::EndOfFile)) {
            Token baseTok = expect(TokenType::Name, "base class name");
            // `class Random(_random.Random):` / `class Fraction(numbers.
            // Rational):` - a module-qualified dotted base class name
            // (constantly seen throughout the real CPython stdlib, and
            // also valid ordinary user code: `import mymodule; class Foo
            // (mymodule.Base):`). This engine's class registry has no
            // real per-module namespacing (every module's top-level
            // names, classes included, already share one flat global
            // namespace - see registerTopLevelOwner's own diagnostic for
            // a same-name collision across files), so - exactly like
            // `except module.Exc:` above - only the final dotted
            // component is kept; if that name was never actually defined
            // as a real class anywhere (e.g. a genuine C-extension type
            // like `_random.Random`, which this engine can't model at
            // all), class lowering's own base-class-resolution already
            // raises a clear diagnostic for an unknown base, rather than
            // silently miscompiling.
            while (check(TokenType::Dot)) {
                advance();
                baseTok = expect(TokenType::Name, "base class name");
            }
            // A subscripted base - overwhelmingly `Generic[T]`/
            // `Protocol[T]`/`Generic[T, U]` (PEP 484 generic base
            // classes, from `typing`), occasionally a user's own custom
            // `Generic`-like base. This engine's class model has no
            // runtime type-parameter substitution at all (exactly like
            // PEP 695 `class C[T]:` just above, and every other type
            // hint in this engine - see `parseTypeHintText`'s doc
            // comment), so the subscript is parsed and discarded
            // (erased) here rather than rejected: `class Stack(Generic
            // [T]):` behaves exactly like `class Stack(Generic):`, with
            // `Generic`/`Protocol` kept as plain, real (empty) base
            // classes by the typing shim.
            if (check(TokenType::LBracket)) skipGenericTypeParamList();
            if (check(TokenType::Assign)) {
                // A keyword argument in the base list - most commonly
                // `metaclass=SomeMeta`, occasionally a genuinely custom
                // keyword some real-world metaclass's `__init_subclass__`
                // consumes. This engine has no metaclass-invocation model
                // at all (a class is always built the plain, ordinary way -
                // see `lowerOneClass`), so the keyword and its value are
                // simply parsed and discarded rather than rejected outright -
                // lets real-world code (and real stdlib modules this
                // engine transpiles directly, e.g. `abc.py`'s `class
                // ABC(metaclass=ABCMeta):`) get past this syntax rather
                // than hard-failing here, at the cost of the custom
                // metaclass's own construction-time behavior (e.g.
                // `ABCMeta`'s abstract-method enforcement) being silently
                // absent - a disclosed, deliberate narrowing.
                advance();
                parseOr(); // consume and discard the keyword value expression
            } else if (check(TokenType::LParen)) {
                // A base class that is the *result of an arbitrary call*
                // (e.g. CPython's own `tokenize.py`: `class TokenInfo(
                // collections.namedtuple('TokenInfo', '...')):`) is
                // genuinely incompatible with this engine's architecture:
                // every class's full base-class list (hence its whole
                // method-resolution order) is resolved once, by name, at
                // compile time (see `lowerOneClass`/`pyrt::classMRO`) -
                // there is no runtime "class object" value a call could
                // even produce here to resolve against. This is a hard,
                // honest diagnostic (never a silent narrowing/miscompile)
                // rather than an attempt to execute the call and treat
                // its result as a base.
                diags_.error(baseTok.line, baseTok.col, std::format(
                    "a base class must be a plain (optionally dotted) class name - '{}(...)' is a call expression, and this engine resolves every class's base-class list by name at compile time, so a dynamically-computed base class (e.g. the result of calling 'namedtuple(...)', a factory function, or any other call) is not supported",
                    baseTok.text));
                // Skip past the whole balanced-parenthesis call expression
                // so the outer base-list loop can still find the comma/
                // close-paren that follows it, keeping error recovery for
                // any *other*, unrelated diagnostics later in this file
                // reasonably sane rather than cascading.
                int depth = 0;
                do {
                    if (check(TokenType::LParen)) depth++;
                    else if (check(TokenType::RParen)) depth--;
                    advance();
                } while (depth > 0 && !check(TokenType::EndOfFile));
            } else if (baseTok.text != "object" && baseTok.text != "ABC" && baseTok.text != "ABCMeta") {
                // `ABC`/`ABCMeta` (from `abc`) are omitted exactly like
                // `object` above - neither contributes any real behavior
                // of its own in this engine's model beyond marking the
                // class for `@abstractmethod` enforcement, which is
                // tracked independently (per-method, via
                // `ClassInfo::declaredAbstractMethods`/
                // `pyrt::outstandingAbstractMethods`) regardless of
                // whether `ABC`/`ABCMeta`/`metaclass=ABCMeta` was ever
                // actually written on the class at all - matching real
                // CPython's behavior closely enough for every realistic
                // use (the only observable gap: a class that uses
                // `@abstractmethod` WITHOUT deriving from `ABC`/`ABCMeta`
                // is enforced here too, where real CPython would not
                // enforce it at all - a strictly stricter, safer
                // narrowing, never a silently wrong result).
                s.baseClassNames.push_back(baseTok.text);
            }
            if (!match(TokenType::Comma)) break;
        }
        expect(TokenType::RParen, "')'");
    }
    expect(TokenType::Colon, "':'");
    s.classBody = parseSuite();
    return s;
}

std::string Parser::parseDottedModuleName() {
    std::string name = expect(TokenType::Name, "module name").text;
    while (check(TokenType::Dot)) {
        advance();
        name += ".";
        name += expect(TokenType::Name, "module name").text;
    }
    return name;
}

Stmt Parser::parseImportStmt() {
    Stmt s; s.kind = StmtKind::Import; s.line = peek().line;
    advance(); // 'import'
    for (;;) {
        ImportAlias ia;
        ia.name = parseDottedModuleName();
        if (check(TokenType::Name) && peek().text == "as") {
            advance();
            ia.asname = expect(TokenType::Name, "identifier").text;
        }
        s.importModules.push_back(std::move(ia));
        if (!match(TokenType::Comma)) break;
    }
    expectStmtEnd();
    return s;
}

Stmt Parser::parseFromImportStmt() {
    Stmt s; s.kind = StmtKind::ImportFrom; s.line = peek().line;
    advance(); // 'from'
    // Relative imports are valid Python grammar even though this engine's
    // flat, single-file module model cannot resolve them. Preserve their
    // leading-dot spelling in `name`; import lowering will then issue its
    // explicit dotted/package-import diagnostic instead of misreporting a
    // parser error. `...` is one Ellipsis token, so retain its three dots.
    while (check(TokenType::Dot) || check(TokenType::Ellipsis)) {
        s.name += check(TokenType::Ellipsis) ? "..." : ".";
        advance();
    }
    if (check(TokenType::Name)) {
        s.name += parseDottedModuleName();
    } else if (s.name.empty()) {
        diags_.error(peek().line, peek().col, "expected module name or relative-import dots after 'from'");
    }
    if (!check(TokenType::KwImport)) {
        diags_.error(peek().line, peek().col, "expected 'import' after module name");
    } else {
        advance(); // 'import'
    }
    if (check(TokenType::Star)) {
        advance();
        s.importIsStar = true;
    } else {
        bool paren = match(TokenType::LParen);
        for (;;) {
            ImportAlias ia;
            ia.name = expect(TokenType::Name, "identifier").text;
            if (check(TokenType::Name) && peek().text == "as") {
                advance();
                ia.asname = expect(TokenType::Name, "identifier").text;
            }
            s.importNames.push_back(std::move(ia));
            if (!match(TokenType::Comma)) break;
            if (paren && check(TokenType::RParen)) break;
        }
        if (paren) expect(TokenType::RParen, "')'");
    }
    expectStmtEnd();
    return s;
}

// See the doc comment on the declaration (parser.hpp). Current token is
// the `(` immediately after `with`; `off` starts at 1 (the token after it).
bool Parser::looksLikeParenthesizedWithItems() const {
    int depth = 1; // already "inside" the opening '(' at off 0
    int off = 1;
    bool sawCommaOrAs = false;
    for (;;) {
        Token const& t = peek(off);
        if (t.type == TokenType::EndOfFile) return false;
        if (depth == 1 && t.type == TokenType::Newline) return false; // unterminated on this line - not this form
        if (t.type == TokenType::LParen || t.type == TokenType::LBracket || t.type == TokenType::LBrace) {
            depth++;
        } else if (t.type == TokenType::RParen || t.type == TokenType::RBracket || t.type == TokenType::RBrace) {
            depth--;
            if (depth == 0) {
                // Found the matching ')' - this is the with-items-list form
                // only if it's immediately followed by ':' AND we saw at
                // least one top-level ',' or 'as' inside (otherwise it's
                // just an ordinary single parenthesized expression, e.g.
                // `with (a):` or `with (a + b) as x:`).
                return sawCommaOrAs && peek(off + 1).type == TokenType::Colon;
            }
        } else if (depth == 1 && (t.type == TokenType::Comma || (t.type == TokenType::Name && t.text == "as"))) {
            sawCommaOrAs = true;
        }
        off++;
    }
}

// `with EXPR [as TARGET], EXPR2 [as TARGET2], ...: BODY`, or (PEP 617,
// Python 3.10+) the same thing with the whole item list wrapped in a single
// top-level pair of parentheses - `with (EXPR [as TARGET], ...):` - which
// also happens to be the only way to spread a long `with` across multiple
// physical lines. See `looksLikeParenthesizedWithItems` for exactly how
// this is told apart from an ordinary single parenthesized context-manager
// expression (`with (a + b) as x:`), which keeps working unchanged via the
// same per-item `parseExpr()` call already handling it (parens around a
// plain expression are just ordinary grouping there).
Stmt Parser::parseWithStmt() {
    Stmt s; s.kind = StmtKind::With; s.line = peek().line;
    advance(); // 'with'
    bool parenWrapped = check(TokenType::LParen) && looksLikeParenthesizedWithItems();
    if (parenWrapped) advance(); // consume the wrapping '('
    for (;;) {
        WithItem item;
        item.contextExpr = parseExpr();
        if (check(TokenType::Name) && peek().text == "as") {
            advance();
            Token const& nameTok = expect(TokenType::Name, "identifier");
            item.asName = nameTok.text;
            item.hasAs = true;
        }
        s.withItems.push_back(std::move(item));
        if (!match(TokenType::Comma)) break;
        if (parenWrapped && check(TokenType::RParen)) break; // allow a trailing comma before ')'
    }
    if (parenWrapped) expect(TokenType::RParen, "')'");
    expect(TokenType::Colon, "':'");
    s.thenBody = parseSuite();
    return s;
}

// Pure token-level lookahead (consumes nothing, emits no diagnostics) that
// decides whether the current "match" Name token actually starts a match
// statement, as opposed to ordinary identifier use (`match = 5`,
// `match(x)` as a plain call-expression-statement, `match.group()`,
// `match[0] = 1`, a function/variable genuinely named `match`, ...) -
// exactly the same kind of soft-keyword disambiguation real Python's PEG
// parser performs for `match`/`case`/`_`. The rule: scanning forward from
// (not including) the `match` token, tracking bracket nesting, a real
// match statement must reach a ':' at bracket-depth 0 - with at least one
// token (the subject expression) before it - immediately followed by
// NEWLINE, INDENT, and the soft keyword `case`. Any other shape (hitting
// NEWLINE at depth 0 before any such ':', or the block not starting with
// `case`) means this `match` is just an identifier.
bool Parser::looksLikeMatchStatement() const {
    int depth = 0;
    int off = 1;
    bool sawSubjectToken = false;
    for (;;) {
        Token const& t = peek(off);
        if (t.type == TokenType::EndOfFile) return false;
        if (depth == 0 && t.type == TokenType::Newline) return false;
        if (t.type == TokenType::LParen || t.type == TokenType::LBracket || t.type == TokenType::LBrace) {
            depth++;
        } else if (t.type == TokenType::RParen || t.type == TokenType::RBracket || t.type == TokenType::RBrace) {
            depth--;
        } else if (depth == 0 && t.type == TokenType::Colon) {
            if (!sawSubjectToken) return false; // "match:" with nothing before - not a match statement
            Token const& afterColon = peek(off + 1);
            if (afterColon.type != TokenType::Newline) return false;
            Token const& indentTok = peek(off + 2);
            if (indentTok.type != TokenType::Indent) return false;
            Token const& caseTok = peek(off + 3);
            return caseTok.type == TokenType::Name && caseTok.text == "case";
        } else {
            sawSubjectToken = true;
        }
        off++;
    }
}

Stmt Parser::parseMatchStmt() {
    Stmt s; s.kind = StmtKind::Match; s.line = peek().line;
    advance(); // 'match' (soft keyword - tokenized as an ordinary Name)
    s.matchSubject = parseExprOrTuple();
    expect(TokenType::Colon, "':'");
    expect(TokenType::Newline, "newline after ':'");
    expect(TokenType::Indent, "an indented block");
    skipNewlines();
    while (check(TokenType::Name) && peek().text == "case") {
        MatchCase mc;
        mc.line = peek().line;
        advance(); // 'case'
        mc.pattern = parseCasePatterns();
        if (check(TokenType::KwIf)) {
            advance();
            mc.guard = parseExpr();
        }
        expect(TokenType::Colon, "':'");
        mc.body = parseSuite();
        s.matchCases.push_back(std::move(mc));
        skipNewlines();
    }
    if (s.matchCases.empty()) {
        diags_.error(peek().line, peek().col, "a 'match' statement must have at least one 'case' clause");
    }
    expect(TokenType::Dedent, "dedent (end of indented block)");
    return s;
}

// Top-level `case <this>:` grammar: a single as/or-pattern, or an
// unbracketed comma-separated list of them (an "open sequence pattern",
// e.g. `case a, b:` / `case a, *rest:`), which behaves exactly like a
// bracketed `case [a, b]:` sequence pattern.
Pattern Parser::parseCasePatterns() {
    if (check(TokenType::Star)) {
        // An open sequence pattern may itself start with the starred
        // element (`case *rest:` - captures the whole subject as a list).
        Pattern seq; seq.kind = PatternKind::Sequence; seq.line = peek().line;
        advance();
        seq.starIndex = 0;
        Token const& nameTok = expect(TokenType::Name, "capture name or '_' after '*' in pattern");
        if (nameTok.text != "_") seq.starName = nameTok.text;
        while (match(TokenType::Comma)) {
            if (check(TokenType::Colon) || check(TokenType::KwIf)) break;
            if (check(TokenType::Star)) {
                advance();
                diags_.error(peek().line, peek().col, "multiple starred names in sequence pattern");
                expect(TokenType::Name, "capture name or '_' after '*' in pattern");
                continue;
            }
            seq.elements.push_back(parsePattern());
        }
        return seq;
    }
    Pattern first = parsePattern();
    if (!check(TokenType::Comma)) return first;
    Pattern seq; seq.kind = PatternKind::Sequence; seq.line = first.line;
    seq.elements.push_back(std::move(first));
    while (match(TokenType::Comma)) {
        if (check(TokenType::Colon) || check(TokenType::KwIf)) break; // trailing comma
        if (check(TokenType::Star)) {
            advance();
            if (seq.starIndex != -1) diags_.error(peek().line, peek().col, "multiple starred names in sequence pattern");
            seq.starIndex = static_cast<int>(seq.elements.size());
            Token const& nameTok = expect(TokenType::Name, "capture name or '_' after '*' in pattern");
            if (nameTok.text != "_") seq.starName = nameTok.text;
            continue;
        }
        seq.elements.push_back(parsePattern());
    }
    return seq;
}

// as_pattern: or_pattern ['as' NAME]
Pattern Parser::parsePattern() {
    Pattern p = parseOrPattern();
    if (check(TokenType::Name) && peek().text == "as") {
        advance();
        Token const& nameTok = expect(TokenType::Name, "capture name after 'as' in pattern");
        Pattern wrap; wrap.kind = PatternKind::As; wrap.line = p.line;
        wrap.asName = nameTok.text;
        wrap.asInner = std::make_unique<Pattern>(std::move(p));
        return wrap;
    }
    return p;
}

// or_pattern: closed_pattern ('|' closed_pattern)*
Pattern Parser::parseOrPattern() {
    Pattern first = parseClosedPattern();
    if (!check(TokenType::Pipe)) return first;
    Pattern orP; orP.kind = PatternKind::Or; orP.line = first.line;
    orP.orAlternatives.push_back(std::move(first));
    while (match(TokenType::Pipe)) orP.orAlternatives.push_back(parseClosedPattern());
    return orP;
}

ExprPtr Parser::parsePatternLiteralExpr() {
    Token const& t = peek();
    if (check(TokenType::Int)) {
        advance();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::IntLit; e->intVal = t.intValue; e->line = t.line; e->col = t.col;
        if (t.intTooLarge) { e->intTooLarge = true; e->strVal = t.bigDigits; e->bigRadix = t.bigRadix; }
        return e;
    }
    if (check(TokenType::Float)) {
        advance();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::FloatLit; e->floatVal = t.floatValue; e->line = t.line; e->col = t.col;
        return e;
    }
    if (check(TokenType::Str)) {
        advance();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::StrLit; e->strVal = t.strValue; e->line = t.line; e->col = t.col;
        return e;
    }
    if (check(TokenType::KwTrue) || check(TokenType::KwFalse)) {
        advance();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::BoolLit; e->boolVal = (t.type == TokenType::KwTrue); e->line = t.line; e->col = t.col;
        return e;
    }
    if (check(TokenType::Name) && t.text == "None") {
        advance();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::NoneLit; e->line = t.line; e->col = t.col;
        return e;
    }
    if (check(TokenType::Minus)) {
        advance();
        if (check(TokenType::Int)) {
            Token const& nt = peek(); advance();
            if (nt.intTooLarge) {
                auto magnitude = std::make_unique<Expr>();
                magnitude->kind = ExprKind::IntLit; magnitude->intTooLarge = true;
                magnitude->strVal = nt.bigDigits; magnitude->bigRadix = nt.bigRadix;
                magnitude->line = nt.line; magnitude->col = nt.col;
                auto negated = std::make_unique<Expr>();
                negated->kind = ExprKind::Unary; negated->op = "-";
                negated->lhs = std::move(magnitude); negated->line = nt.line; negated->col = nt.col;
                return negated;
            }
            auto e = std::make_unique<Expr>();
            e->kind = ExprKind::IntLit; e->intVal = -nt.intValue; e->line = nt.line; e->col = nt.col;
            return e;
        }
        if (check(TokenType::Float)) {
            Token const& nt = peek(); advance();
            auto e = std::make_unique<Expr>();
            e->kind = ExprKind::FloatLit; e->floatVal = -nt.floatValue; e->line = nt.line; e->col = nt.col;
            return e;
        }
        diags_.error(peek().line, peek().col, "expected a number after '-' in a pattern");
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::NoneLit; e->line = t.line; e->col = t.col;
        return e;
    }
    diags_.error(t.line, t.col, "expected a literal (number/string/True/False/None) in this pattern position");
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::NoneLit; e->line = t.line; e->col = t.col;
    return e;
}

ExprPtr Parser::parsePatternDottedValue() {
    Token const& first = expect(TokenType::Name, "name");
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::Name; e->strVal = first.text; e->line = first.line; e->col = first.col;
    while (check(TokenType::Dot)) {
        advance();
        Token const& attr = expect(TokenType::Name, "attribute name");
        auto a = std::make_unique<Expr>();
        a->kind = ExprKind::Attribute; a->strVal = attr.text; a->lhs = std::move(e); a->line = attr.line; a->col = attr.col;
        e = std::move(a);
    }
    return e;
}

Pattern Parser::parseClassPatternTail(std::string className, int line) {
    expect(TokenType::LParen, "'('");
    Pattern p; p.kind = PatternKind::Class; p.line = line; p.className = std::move(className);
    if (!check(TokenType::RParen)) {
        for (;;) {
            if (check(TokenType::Name) && peek(1).type == TokenType::Assign) {
                Token const& attrTok = peek(); advance(); advance(); // name '='
                Pattern sub = parsePattern();
                p.classKeywords.emplace_back(attrTok.text, std::move(sub));
            } else {
                // A positional sub-pattern must come before every keyword
                // one, exactly like CPython's own grammar (and like
                // positional-before-keyword call arguments generally).
                if (!p.classKeywords.empty()) {
                    diags_.error(peek().line, peek().col, "positional sub-pattern follows keyword sub-pattern in class pattern");
                }
                Pattern sub = parsePattern();
                p.classPositional.push_back(std::move(sub));
            }
            if (!match(TokenType::Comma)) break;
            if (check(TokenType::RParen)) break;
        }
    }
    expect(TokenType::RParen, "')'");
    return p;
}

std::vector<Pattern> Parser::parsePatternSequenceElements(TokenType closer, int& starIndex, std::string& starName) {
    std::vector<Pattern> elems;
    starIndex = -1;
    if (check(closer)) return elems;
    for (;;) {
        if (check(TokenType::Star)) {
            advance();
            if (starIndex != -1) diags_.error(peek().line, peek().col, "multiple starred names in sequence pattern");
            starIndex = static_cast<int>(elems.size());
            Token const& nameTok = expect(TokenType::Name, "capture name or '_' after '*' in pattern");
            if (nameTok.text != "_") starName = nameTok.text;
        } else {
            elems.push_back(parsePattern());
        }
        if (!match(TokenType::Comma)) break;
        if (check(closer)) break;
    }
    return elems;
}

Pattern Parser::parseClosedPattern() {
    Pattern p; p.line = peek().line;
    if (check(TokenType::Name) && peek().text == "_") {
        advance();
        p.kind = PatternKind::Wildcard;
        return p;
    }
    if (check(TokenType::LParen)) {
        advance();
        if (check(TokenType::RParen)) { advance(); p.kind = PatternKind::Sequence; return p; }
        int starIndex = -1;
        std::string starName;
        std::vector<Pattern> elems;
        Pattern first;
        bool firstIsStar = false;
        if (check(TokenType::Star)) {
            advance();
            starIndex = 0;
            Token const& nameTok = expect(TokenType::Name, "capture name or '_' after '*' in pattern");
            if (nameTok.text != "_") starName = nameTok.text;
            firstIsStar = true;
        } else {
            first = parsePattern();
        }
        if (!firstIsStar && check(TokenType::RParen)) {
            // A single parenthesized pattern with no comma is pure
            // grouping (`case (1):` == `case 1:`), not a 1-tuple pattern.
            advance();
            return first;
        }
        if (!firstIsStar) elems.push_back(std::move(first));
        while (match(TokenType::Comma)) {
            if (check(TokenType::RParen)) break;
            if (check(TokenType::Star)) {
                advance();
                if (starIndex != -1) diags_.error(peek().line, peek().col, "multiple starred names in sequence pattern");
                starIndex = static_cast<int>(elems.size());
                Token const& nameTok = expect(TokenType::Name, "capture name or '_' after '*' in pattern");
                if (nameTok.text != "_") starName = nameTok.text;
                continue;
            }
            elems.push_back(parsePattern());
        }
        expect(TokenType::RParen, "')'");
        p.kind = PatternKind::Sequence;
        p.elements = std::move(elems);
        p.starIndex = starIndex;
        p.starName = starName;
        return p;
    }
    if (check(TokenType::LBracket)) {
        advance();
        int starIndex = -1;
        std::string starName;
        std::vector<Pattern> elems = parsePatternSequenceElements(TokenType::RBracket, starIndex, starName);
        expect(TokenType::RBracket, "']'");
        p.kind = PatternKind::Sequence;
        p.elements = std::move(elems);
        p.starIndex = starIndex;
        p.starName = starName;
        return p;
    }
    if (check(TokenType::LBrace)) {
        advance();
        p.kind = PatternKind::Mapping;
        if (!check(TokenType::RBrace)) {
            for (;;) {
                if (check(TokenType::DoubleStar)) {
                    advance();
                    Token const& nameTok = expect(TokenType::Name, "capture name after '**' in mapping pattern");
                    if (p.hasRest) diags_.error(nameTok.line, nameTok.col, "multiple '**' rest patterns in mapping pattern");
                    p.hasRest = true;
                    p.restName = nameTok.text;
                    if (nameTok.text == "_") diags_.error(nameTok.line, nameTok.col, "'**_' is not allowed in a mapping pattern");
                } else {
                    ExprPtr key = parsePatternLiteralExpr();
                    expect(TokenType::Colon, "':'");
                    Pattern sub = parsePattern();
                    p.mappingKeys.push_back(std::move(key));
                    p.mappingPatterns.push_back(std::move(sub));
                }
                if (!match(TokenType::Comma)) break;
                if (check(TokenType::RBrace)) break;
            }
        }
        expect(TokenType::RBrace, "'}'");
        return p;
    }
    if (check(TokenType::Int) || check(TokenType::Float) || check(TokenType::Str) ||
        check(TokenType::KwTrue) || check(TokenType::KwFalse) || check(TokenType::Minus) ||
        (check(TokenType::Name) && peek().text == "None")) {
        p.kind = PatternKind::Literal;
        p.literalValue = parsePatternLiteralExpr();
        return p;
    }
    if (check(TokenType::Name)) {
        Token const& nameTok = peek();
        if (peek(1).type == TokenType::Dot) {
            int ln = nameTok.line;
            ExprPtr valueExpr = parsePatternDottedValue();
            if (check(TokenType::LParen)) {
                // The grammar permits a dotted class reference here
                // (`case package.Point(...)`). This runtime flattens module
                // namespaces, so retain the final class name for the same
                // static class/`__match_args__` lookup used by an undotted
                // class pattern; the qualifier is syntactically accepted
                // but does not create a separate runtime namespace.
                return parseClassPatternTail(valueExpr->strVal, ln);
            }
            p.kind = PatternKind::Literal,
            p.literalValue = std::move(valueExpr);
            return p;
        }
        if (peek(1).type == TokenType::LParen) {
            advance(); // consume class name
            return parseClassPatternTail(nameTok.text, nameTok.line);
        }
        advance();
        p.kind = PatternKind::Capture;
        p.captureName = nameTok.text;
        return p;
    }
    diags_.error(peek().line, peek().col, std::format("unsupported pattern starting with {}", tokenTypeName(peek().type)));
    advance();
    return p;
}

// `except socket.error:` / `except struct.error:` / `except builtins.
// ValueError:` - a module-qualified dotted exception type name (real
// CPython stdlib modules do this constantly, e.g. `except struct.error`
// in base64.py). This engine's exception model has no real per-module
// namespacing for exception CLASSES (every exception class - builtin or
// user-defined - is matched purely by its own bare class name, see
// PyException::type/ExceptClause::types and how they're compared in
// codegen's emitTry), so only the final dotted component is kept - e.g.
// `struct.error` and a bare `error` would be indistinguishable to this
// engine anyway (a disclosed, deliberate narrowing - fully qualified
// cross-module exception-name disambiguation isn't modeled), but this
// still correctly accepts and matches the overwhelmingly common real
// pattern of a plain module-qualified builtin/stdlib exception reference.
std::string Parser::parseExceptTypeName() {
    std::string name = expect(TokenType::Name, "exception type name").text;
    while (check(TokenType::Dot)) {
        advance();
        name = expect(TokenType::Name, "exception type name").text; // keep only the final component, see doc comment above
    }
    return name;
}

Stmt Parser::parseTryStmt() {
    Stmt s; s.kind = StmtKind::Try; s.line = peek().line;
    advance(); // 'try'
    expect(TokenType::Colon, "':'");
    s.thenBody = parseSuite();
    bool sawStarred = false, sawPlain = false;
    while (check(TokenType::KwExcept)) {
        ExceptClause cl;
        cl.line = peek().line;
        advance(); // 'except'
        if (check(TokenType::Star)) { advance(); cl.isStarred = true; }
        (cl.isStarred ? sawStarred : sawPlain) = true;
        if (!check(TokenType::Colon)) {
            if (match(TokenType::LParen)) {
                for (;;) {
                    cl.types.push_back(parseExceptTypeName());
                    if (!match(TokenType::Comma)) break;
                    if (check(TokenType::RParen)) break;
                }
                expect(TokenType::RParen, "')'");
            } else {
                cl.types.push_back(parseExceptTypeName());
            }
            if (check(TokenType::Name) && peek().text == "as") {
                advance();
                cl.bindName = expect(TokenType::Name, "identifier").text;
            }
        }
        expect(TokenType::Colon, "':'");
        cl.body = parseSuite();
        s.exceptClauses.push_back(std::move(cl));
    }
    if (sawStarred && sawPlain) {
        // Real CPython rejects this combination at compile time too
        // ("cannot have both 'except' and 'except*' on the same 'try'").
        diags_.error(s.line, 1, "cannot have both 'except' and 'except*' on the same 'try'");
    }
    if (match(TokenType::KwElse)) {
        s.hasElse = true;
        expect(TokenType::Colon, "':'");
        s.elseBody = parseSuite();
    }
    if (match(TokenType::KwFinally)) {
        s.hasFinally = true;
        expect(TokenType::Colon, "':'");
        s.finallyBody = parseSuite();
    }
    if (s.exceptClauses.empty() && !s.hasFinally) {
        diags_.error(s.line, 1, "'try' statement must have at least one 'except' or 'finally' clause");
    }
    return s;
}

// See the doc comment on the declaration (parser.hpp).
bool Parser::looksLikeTypeAliasStatement() const {
    if (peek(1).type != TokenType::Name) return false;
    int off = 2;
    if (peek(off).type == TokenType::LBracket) {
        int depth = 0;
        for (;;) {
            TokenType tt = peek(off).type;
            if (tt == TokenType::EndOfFile || tt == TokenType::Newline) return false;
            if (tt == TokenType::LBracket) { depth++; off++; }
            else if (tt == TokenType::RBracket) { depth--; off++; if (depth == 0) break; }
            else off++;
        }
    }
    return peek(off).type == TokenType::Assign;
}

Stmt Parser::parseTypeAliasStmt() {
    int line = peek().line;
    advance(); // 'type' (soft keyword)
    std::string aliasName = expect(TokenType::Name, "type alias name").text;
    skipGenericTypeParamList();
    expect(TokenType::Assign, "'='");
    parseExpr(); // the aliased type expression - parsed (for diagnostics on malformed syntax) and discarded
    expectStmtEnd();
    // Binds `aliasName` to a real, bare-referenceable value matching
    // CPython's `typing.TypeAliasType` in its two observable-at-runtime
    // behaviors (printing shows the bare name; calling it raises
    // `TypeError: 'typing.TypeAliasType' object is not callable`) - see
    // `pyrt::makeTypeAlias`'s doc comment for the full rationale. The
    // aliased expression's actual value is never computed/stored (this
    // engine already erases every other type-hint/annotation the exact
    // same way) - a disclosed narrowing that only matters for the rare
    // case of code introspecting `NAME.__value__` at runtime.
    Stmt s; s.kind = StmtKind::Assign; s.line = line; s.name = aliasName;
    auto call = std::make_unique<Expr>();
    call->kind = ExprKind::Call; call->line = line;
    auto callee = std::make_unique<Expr>();
    callee->kind = ExprKind::Name; callee->strVal = "__makeTypeAlias"; callee->line = line;
    call->lhs = std::move(callee);
    CallArg a; auto nameLit = std::make_unique<Expr>();
    nameLit->kind = ExprKind::StrLit; nameLit->strVal = aliasName; nameLit->line = line;
    a.value = std::move(nameLit);
    call->args.push_back(std::move(a));
    s.value = std::move(call);
    return s;
}

// See the doc comment on the declaration (parser.hpp).
void Parser::skipGenericTypeParamList() {
    if (!check(TokenType::LBracket)) return;
    int depth = 0;
    do {
        if (check(TokenType::LBracket)) depth++;
        else if (check(TokenType::RBracket)) depth--;
        advance();
    } while (depth > 0 && !check(TokenType::EndOfFile));
}

Stmt Parser::parseDefStmt() {
    Stmt s; s.kind = StmtKind::FunctionDef; s.line = peek().line;
    advance(); // 'def'
    s.name = expect(TokenType::Name, "function name").text;
    skipGenericTypeParamList(); // PEP 695 `def f[T, U](...)` - parsed and discarded, see its doc comment
    expect(TokenType::LParen, "'('");
    bool afterStar = false; // true once a bare `*` or a `*args` collector has been seen
    if (!check(TokenType::RParen)) {
        for (;;) {
            if (check(TokenType::Slash)) {
                // Positional-only parameter marker (`def f(a, b, /, c):`) -
                // every parameter collected so far is positional-only:
                // passing it by keyword at the call site is a TypeError,
                // enforced at codegen time (see emitParamBinding).
                advance();
                for (auto& p : s.params) p.posOnly = true;
            } else if (check(TokenType::Star) && (peek(1).type == TokenType::Comma || peek(1).type == TokenType::RParen)) {
                // Bare keyword-only separator (`def f(a, *, b):`) - every
                // parameter from here on is keyword-only: passing it
                // positionally at the call site is a TypeError.
                advance();
                afterStar = true;
            } else if (match(TokenType::DoubleStar)) {
                s.starKwargsName = expect(TokenType::Name, "parameter name").text;
            } else if (match(TokenType::Star)) {
                s.starArgsName = expect(TokenType::Name, "parameter name").text;
                afterStar = true; // params after `*args` are keyword-only too
            } else {
                Param p;
                p.line = peek().line;
                p.name = expect(TokenType::Name, "parameter name").text;
                if (match(TokenType::Colon)) parseTypeHintText();
                if (match(TokenType::Assign)) p.defaultValue = parseExpr();
                p.kwOnly = afterStar;
                s.params.push_back(std::move(p));
            }
            if (!match(TokenType::Comma)) break;
            if (check(TokenType::RParen)) break;
        }
    }
    expect(TokenType::RParen, "')'");
    if (match(TokenType::Arrow)) parseTypeHintText();
    expect(TokenType::Colon, "':'");
    s.thenBody = parseSuite();
    return s;
}

Stmt Parser::parseReturnStmt() {
    Stmt s; s.kind = StmtKind::Return; s.line = peek().line;
    advance(); // 'return'
    if (!check(TokenType::Newline) && !check(TokenType::EndOfFile)) {
        s.value = parseExprOrTuple();
    }
    expectStmtEnd();
    return s;
}

ExprPtr Parser::parseExpr() {
    // `yield value` / bare `yield` / `yield from iterable` - real Python's
    // `yield_expr` sits below even `lambda`'s grammar level (it isn't part
    // of `test`/`namedexpr_test` at all; it's only valid directly as an
    // expression-statement, parenthesized, or as the sole RHS of a simple
    // assignment). This engine accepts it wherever parseExpr() is called
    // for simplicity, but codegen only ever actually accepts it in the one
    // supported position (a bare expression-statement - see emitStmt's
    // StmtKind::ExprStmt case) and raises a clear diagnostic for every
    // other use (see emitExpr's own Yield case) - so parsing it broadly
    // here does not risk silently accepting an unsupported shape.
    if (check(TokenType::KwYield)) {
        int l = peek().line, c = peek().col;
        advance(); // 'yield'
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Yield;
        e->line = l; e->col = c;
        if (check(TokenType::KwFrom)) {
            advance(); // 'from'
            e->op = "from";
            e->lhs = parseExpr();
        } else if (!check(TokenType::Newline) && !check(TokenType::EndOfFile) && !check(TokenType::RParen) &&
                   !check(TokenType::RBracket) && !check(TokenType::RBrace) && !check(TokenType::Colon)) {
            e->lhs = parseExprOrTuple();
        }
        return e;
    }
    // `lambda [params]: body` sits at the same grammar level as the
    // conditional expression (Python's `test: or_test ['if' ... 'else'
    // test] | lambdef`), so it's checked first, before walrus/ternary.
    if (check(TokenType::KwLambda)) {
        int l = peek().line, c = peek().col;
        advance(); // 'lambda'
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Lambda;
        e->line = l; e->col = c;
        if (!check(TokenType::Colon)) {
            for (;;) {
                if (match(TokenType::DoubleStar)) {
                    e->lambdaStarKwargsName = expect(TokenType::Name, "parameter name").text;
                } else if (match(TokenType::Star)) {
                    e->lambdaStarArgsName = expect(TokenType::Name, "parameter name").text;
                } else {
                    Param p;
                    p.line = peek().line;
                    p.name = expect(TokenType::Name, "parameter name").text;
                    if (match(TokenType::Assign)) p.defaultValue = parseExpr();
                    e->lambdaParams.push_back(std::move(p));
                }
                if (!match(TokenType::Comma)) break;
                if (check(TokenType::Colon)) break;
            }
        }
        expect(TokenType::Colon, "':' (in lambda)");
        e->lambdaBody = parseExpr(); // body is itself a full conditional expression (may nest another lambda)
        return e;
    }
    // Walrus / assignment expression: `name := value`. Checked first since
    // it binds the loosest among supported forms (matches Python's
    // namedexpr_test sitting above the conditional-expression `test` rule).
    // Right-associative, so `(a := (b := 5))` registers and assigns both.
    if (check(TokenType::Name) && peek(1).type == TokenType::ColonEq) {
        int l = peek().line, c = peek().col;
        std::string nm = advance().text;
        advance(); // ':='
        auto val = parseExpr();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Walrus;
        e->line = l; e->col = c;
        e->strVal = nm;
        e->rhs = std::move(val);
        return e;
    }
    auto val = parseOr();
    // Ternary conditional expression: `value if cond else other`.
    // Grammar (matches Python's conditional_expression): the trailing
    // `else` branch is itself a full conditional expression, so
    // `a if c1 else b if c2 else c` parses right-associatively, same as
    // real Python.
    if (check(TokenType::KwIf)) {
        int l = val->line, c = val->col;
        advance(); // 'if'
        auto cond = parseOr();
        expect(TokenType::KwElse, "'else' (in conditional expression)");
        auto elseVal = parseExpr();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Ternary;
        e->line = l; e->col = c;
        e->lhs = std::move(val);
        e->rhs = std::move(elseVal);
        e->ternCond = std::move(cond);
        return e;
    }
    return val;
}

ExprPtr Parser::parseStarOrExpr() {
    if (check(TokenType::Star) || check(TokenType::DoubleStar)) {
        int l = peek().line, c = peek().col;
        std::string op = check(TokenType::DoubleStar) ? "**" : "*";
        advance();
        auto inner = parseExpr();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Starred; e->op = op; e->lhs = std::move(inner);
        e->line = l; e->col = c;
        return e;
    }
    return parseExpr();
}

ExprPtr Parser::parseExprOrTuple() {
    auto first = parseStarOrExpr();
    if (!check(TokenType::Comma)) {
        // A lone starred expression with nothing to its right isn't a
        // tuple display at all - real Python rejects this exact shape
        // ("can't use starred expression here") rather than silently
        // treating it as some other construct.
        if (first->kind == ExprKind::Starred) {
            diags_.error(first->line, first->col, "can't use starred expression here (it must be part of a comma-separated list)");
        }
        return first;
    }
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::TupleLit;
    e->line = first->line; e->col = first->col;
    e->elements.push_back(std::move(first));
    while (match(TokenType::Comma)) {
        if (check(TokenType::Newline) || check(TokenType::EndOfFile)) break;
        e->elements.push_back(parseStarOrExpr());
    }
    return e;
}

ExprPtr Parser::parseOr() {
    auto left = parseAnd();
    while (check(TokenType::KwOr)) {
        int l = peek().line, c = peek().col;
        advance();
        auto right = parseAnd();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::BoolOp; e->op = "or"; e->lhs = std::move(left); e->rhs = std::move(right);
        e->line = l; e->col = c;
        left = std::move(e);
    }
    return left;
}

ExprPtr Parser::parseAnd() {
    auto left = parseNot();
    while (check(TokenType::KwAnd)) {
        int l = peek().line, c = peek().col;
        advance();
        auto right = parseNot();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::BoolOp; e->op = "and"; e->lhs = std::move(left); e->rhs = std::move(right);
        e->line = l; e->col = c;
        left = std::move(e);
    }
    return left;
}

ExprPtr Parser::parseNot() {
    if (check(TokenType::KwNot)) {
        int l = peek().line, c = peek().col;
        advance();
        auto operand = parseNot();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Unary; e->op = "not"; e->lhs = std::move(operand);
        e->line = l; e->col = c;
        return e;
    }
    return parseComparison();
}

ExprPtr Parser::parseComparison() {
    auto first = parseBitOr();
    std::vector<std::string> ops;
    std::vector<ExprPtr> operands;
    for (;;) {
        if (check(TokenType::Eq) || check(TokenType::NotEq) || check(TokenType::Less) ||
            check(TokenType::LessEq) || check(TokenType::Greater) || check(TokenType::GreaterEq)) {
            ops.push_back(advance().text);
        } else if (check(TokenType::KwIn)) {
            advance();
            ops.push_back("in");
        } else if (check(TokenType::KwNot) && peek(1).type == TokenType::KwIn) {
            advance(); advance();
            ops.push_back("not in");
        } else if (check(TokenType::KwIs) && peek(1).type == TokenType::KwNot) {
            advance(); advance();
            ops.push_back("is not");
        } else if (check(TokenType::KwIs)) {
            advance();
            ops.push_back("is");
        } else {
            break;
        }
        operands.push_back(parseBitOr());
    }
    if (ops.empty()) return first;
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::Compare;
    e->line = first->line; e->col = first->col;
    e->compareOperands.push_back(std::move(first));
    for (auto& o : operands) e->compareOperands.push_back(std::move(o));
    e->compareOps = std::move(ops);
    return e;
}

// Bitwise operator precedence (loosest to tightest, matching CPython exactly):
// `|` < `^` < `&` < `<<`/`>>` < additive (`+`/`-`). All binary bitwise ops
// require both operands to be `int` (or `bool`, same as CPython treating
// bool as an int subtype) at runtime - a `TypeError` otherwise, matching
// CPython's own message for e.g. `"a" & 1`.
ExprPtr Parser::parseBitOr() {
    auto left = parseBitXor();
    while (check(TokenType::Pipe)) {
        advance();
        auto right = parseBitXor();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Binary; e->op = "|"; e->lhs = std::move(left); e->rhs = std::move(right);
        e->line = e->lhs->line; e->col = e->lhs->col;
        left = std::move(e);
    }
    return left;
}

ExprPtr Parser::parseBitXor() {
    auto left = parseBitAnd();
    while (check(TokenType::Caret)) {
        advance();
        auto right = parseBitAnd();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Binary; e->op = "^"; e->lhs = std::move(left); e->rhs = std::move(right);
        e->line = e->lhs->line; e->col = e->lhs->col;
        left = std::move(e);
    }
    return left;
}

ExprPtr Parser::parseBitAnd() {
    auto left = parseShift();
    while (check(TokenType::Amp)) {
        advance();
        auto right = parseShift();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Binary; e->op = "&"; e->lhs = std::move(left); e->rhs = std::move(right);
        e->line = e->lhs->line; e->col = e->lhs->col;
        left = std::move(e);
    }
    return left;
}

ExprPtr Parser::parseShift() {
    auto left = parseAdditive();
    while (check(TokenType::LShift) || check(TokenType::RShift)) {
        std::string op = advance().text;
        auto right = parseAdditive();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Binary; e->op = op; e->lhs = std::move(left); e->rhs = std::move(right);
        e->line = e->lhs->line; e->col = e->lhs->col;
        left = std::move(e);
    }
    return left;
}

ExprPtr Parser::parseAdditive() {
    auto left = parseTerm();
    while (check(TokenType::Plus) || check(TokenType::Minus)) {
        std::string op = advance().text;
        auto right = parseTerm();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Binary; e->op = op; e->lhs = std::move(left); e->rhs = std::move(right);
        e->line = e->lhs->line; e->col = e->lhs->col;
        left = std::move(e);
    }
    return left;
}

ExprPtr Parser::parseTerm() {
    auto left = parseUnary();
    // `@` (matrix multiplication, PEP 465) shares `*`/`/`/`//`/`%`'s
    // precedence level. No ambiguity with the decorator use of '@' - a
    // decorator is only ever recognized at the very start of a statement
    // (see parseStmt/parseDecorators), never reached while already inside
    // expression parsing.
    while (check(TokenType::Star) || check(TokenType::Slash) || check(TokenType::DoubleSlash) || check(TokenType::Percent) || check(TokenType::At)) {
        std::string op = advance().text;
        auto right = parseUnary();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Binary; e->op = op; e->lhs = std::move(left); e->rhs = std::move(right);
        e->line = e->lhs->line; e->col = e->lhs->col;
        left = std::move(e);
    }
    return left;
}

ExprPtr Parser::parseUnary() {
    if (check(TokenType::Plus) || check(TokenType::Minus) || check(TokenType::Tilde)) {
        int l = peek().line, c = peek().col;
        std::string op = advance().text;
        auto operand = parseUnary();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Unary; e->op = op; e->lhs = std::move(operand);
        e->line = l; e->col = c;
        return e;
    }
    return parsePower();
}

ExprPtr Parser::parsePower() {
    // `await EXPR` (PEP 492) binds to a single postfix/trailer expression
    // (CPython's grammar: `await_primary: 'await' primary`) - tighter
    // than `**` (so `await x ** 2` parses as `(await x) ** 2`) but no
    // tighter than that (so `await foo().bar` parses as `await
    // (foo().bar)`, consuming the whole trailer chain before the await
    // "returns"). This engine runs every `async def` function body to
    // completion synchronously at call time (see FunctionDef::isAsync's
    // doc comment), so for the overwhelmingly common case the value an
    // `await` would unwrap is already fully resolved - but `asyncio`'s
    // `create_task`/the synthetic `Task`/`Future` holders (see the
    // `asyncio` shim module's doc comment) are real values that still
    // need unwrapping via `.result()`. Rather than drop `await` as pure
    // syntax, it's lowered to a call to the synthetic `__awaitVal(...)`
    // builtin (see `pyrt::awaitVal`'s doc comment), which passes through
    // every ordinary value untouched and only does real work for those
    // two shim types - zero behavioral difference for plain values, exact
    // correctness for the shim ones. The `while` loop (rather than a
    // single `if`) additionally tolerates the legal-but-pointless `await
    // await x` double-await form some real code contains (each layer
    // wraps the previous one; `awaitVal` is itself idempotent on a
    // already-plain value, so this is still correct, just slightly
    // redundant work).
    int awaitLine = peek().line, awaitCol = peek().col;
    bool sawAwait = false;
    while (check(TokenType::KwAwait)) { advance(); sawAwait = true; }
    auto base = parsePostfix();
    if (sawAwait) {
        auto call = std::make_unique<Expr>();
        call->kind = ExprKind::Call; call->line = awaitLine; call->col = awaitCol;
        auto callee = std::make_unique<Expr>();
        callee->kind = ExprKind::Name; callee->strVal = "__awaitVal"; callee->line = awaitLine; callee->col = awaitCol;
        call->lhs = std::move(callee);
        CallArg a; a.value = std::move(base);
        call->args.push_back(std::move(a));
        base = std::move(call);
    }
    if (check(TokenType::DoubleStar)) {
        advance();
        auto exponent = parseUnary();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::Binary; e->op = "**"; e->lhs = std::move(base); e->rhs = std::move(exponent);
        e->line = e->lhs->line; e->col = e->lhs->col;
        return e;
    }
    return base;
}

std::vector<CallArg> Parser::parseCallArgs() {
    std::vector<CallArg> out;
    expect(TokenType::LParen, "'('");
    auto makeGenExp = [&](ExprPtr element) {
        auto g = std::make_unique<Expr>();
        g->kind = ExprKind::ListComp; g->isGenExp = true;
        g->line = element->line; g->col = element->col;
        g->compElement = std::move(element);
        g->compClauses = parseCompClauses();
        return g;
    };
    if (!check(TokenType::RParen)) {
        for (;;) {
            if (check(TokenType::Star) || check(TokenType::DoubleStar)) {
                bool isDoubleStar = check(TokenType::DoubleStar);
                ExprPtr spread = parseStarOrExpr();
                CallArg a;
                if (check(TokenType::KwFor) || (check(TokenType::KwAsync) && peek(1).type == TokenType::KwFor)) {
                    // A starred result can begin a bare generator-expression
                    // argument (`sum(*items for items in groups)`) under the
                    // CPython 3.15 grammar. It is distinct from a call-site
                    // spread (`sum(*args)`), because the following `for`
                    // turns the whole starred expression into the generator's
                    // result element. `**` remains invalid in generator exprs.
                    if (isDoubleStar) {
                        diags_.error(spread->line, spread->col, "cannot use dict unpacking in a generator expression");
                    }
                    a.value = makeGenExp(std::move(spread));
                } else {
                    a.isStarArgs = !isDoubleStar;
                    a.isStarKwargs = isDoubleStar;
                    a.value = std::move(spread->lhs);
                }
                out.push_back(std::move(a));
            } else if (check(TokenType::Name) && peek(1).type == TokenType::Assign) {
                CallArg a;
                a.keyword = advance().text;
                advance(); // '='
                a.value = parseExpr();
                out.push_back(std::move(a));
            } else {
                CallArg a;
                a.value = parseExpr();
                if (check(TokenType::KwFor) || (check(TokenType::KwAsync) && peek(1).type == TokenType::KwFor)) {
                    // Bare generator-expression argument without its own
                    // parens (`sum(x for x in xs)`) - legal in CPython only
                    // when it's the call's sole argument; we parse it the
                    // same way regardless (a stray extra argument alongside
                    // it is a CPython SyntaxError anyway, so there's no
                    // valid-Python program this could silently mishandle).
                    auto g = std::make_unique<Expr>();
                    g->kind = ExprKind::ListComp; g->isGenExp = true;
                    g->line = a.value->line; g->col = a.value->col;
                    g->compElement = std::move(a.value);
                    g->compClauses = parseCompClauses();
                    a.value = std::move(g);
                }
                out.push_back(std::move(a));
            }
            if (!match(TokenType::Comma)) break;
            if (check(TokenType::RParen)) break;
        }
    }
    expect(TokenType::RParen, "')'");
    return out;
}

ExprPtr Parser::parsePostfix() {
    auto e = parseAtom();
    for (;;) {
        if (check(TokenType::LParen)) {
            int l = e->line, c = e->col;
            auto args = parseCallArgs();
            auto call = std::make_unique<Expr>();
            call->kind = ExprKind::Call;
            call->lhs = std::move(e);
            call->args = std::move(args);
            call->line = l; call->col = c;
            e = std::move(call);
        } else if (check(TokenType::LBracket)) {
            advance();
            auto sub = std::make_unique<Expr>();
            sub->kind = ExprKind::Subscript;
            sub->line = e->line; sub->col = e->col;
            ExprPtr start, stop, step;
            bool isSlice = false;
            if (!check(TokenType::Colon) && !check(TokenType::RBracket)) start = parseExpr();
            if (match(TokenType::Colon)) {
                isSlice = true;
                if (!check(TokenType::Colon) && !check(TokenType::RBracket)) stop = parseExpr();
                if (match(TokenType::Colon)) {
                    if (!check(TokenType::RBracket)) step = parseExpr();
                }
            } else if (check(TokenType::Comma)) {
                // Multi-element subscript (`obj[a, b, c]`, optionally with
                // a trailing comma) - real CPython desugars the whole
                // comma-separated index list into a single plain tuple
                // argument to `__getitem__`/`__setitem__`/`__delitem__`
                // (`obj[a, b]` really is exactly `obj[(a, b)]`), used for
                // real multi-dimensional-array indexing (e.g. numpy-style
                // `arr[i, j]`) and, just as commonly in ordinary code
                // this engine must transpile, multi-argument generic
                // subscripts like `typing.Dict[str, int]`/`Callable[[int,
                // str], bool]`/`Literal["r", "w"]` wherever they appear
                // OUTSIDE annotation position (inside an annotation, this
                // is moot - the whole thing is erased as raw tokens by
                // `parseTypeHintText` and never even reaches here).
                // Deliberate, narrow limitation: a `:`-slice component
                // mixed into a multi-element subscript (`arr[1:2, 3]`) is
                // not supported (each element here is a plain expression,
                // not a slice) - a rare shape even in real numpy code, and
                // completely orthogonal to every use case this fix exists
                // for.
                std::vector<ExprPtr> elems;
                elems.push_back(std::move(start));
                while (match(TokenType::Comma)) {
                    if (check(TokenType::RBracket)) break;
                    elems.push_back(parseExpr());
                }
                auto tup = std::make_unique<Expr>();
                tup->kind = ExprKind::TupleLit;
                tup->line = sub->line; tup->col = sub->col;
                tup->elements = std::move(elems);
                start = std::move(tup);
            }
            expect(TokenType::RBracket, "']'");
            sub->lhs = std::move(e);
            if (isSlice) {
                sub->isSlice = true;
                sub->sliceStart = std::move(start);
                sub->sliceStop = std::move(stop);
                sub->sliceStep = std::move(step);
            } else {
                sub->rhs = std::move(start);
            }
            e = std::move(sub);
        } else if (check(TokenType::Dot)) {
            advance();
            Token const& nameTok = expect(TokenType::Name, "method name");
            auto mc = std::make_unique<Expr>();
            mc->kind = ExprKind::MethodCall;
            mc->strVal = nameTok.text;
            mc->line = nameTok.line; mc->col = nameTok.col;
            mc->lhs = std::move(e);
            if (check(TokenType::LParen)) {
                mc->args = parseCallArgs();
                e = std::move(mc);
            } else {
                // Plain attribute read (`obj.name`, not immediately
                // called) - meaningful for a class-instance object (see
                // StmtKind::ClassDef); any other receiver raises a clear
                // runtime TypeError/AttributeError at codegen/runtime time
                // rather than failing to parse at all.
                auto attr = std::make_unique<Expr>();
                attr->kind = ExprKind::Attribute;
                attr->strVal = nameTok.text;
                attr->line = nameTok.line; attr->col = nameTok.col;
                attr->lhs = std::move(mc->lhs);
                e = std::move(attr);
            }
        } else {
            break;
        }
    }
    return e;
}

ExprPtr Parser::parseListLiteral() {
    int l = peek().line, c = peek().col;
    expect(TokenType::LBracket, "'['");
    auto e = std::make_unique<Expr>();
    e->line = l; e->col = c;
    if (check(TokenType::RBracket)) {
        e->kind = ExprKind::ListLit;
        advance();
        return e;
    }
    auto first = parseStarOrExpr();
    if (check(TokenType::KwFor) || (check(TokenType::KwAsync) && peek(1).type == TokenType::KwFor)) {
        if (first->kind == ExprKind::Starred && first->op == "**") {
            diags_.error(first->line, first->col, "double-starred unpacking is only valid as the result of a dictionary comprehension");
        }
        e->kind = ExprKind::ListComp;
        e->compElement = std::move(first);
        e->compClauses = parseCompClauses();
        expect(TokenType::RBracket, "']'");
        return e;
    }
    e->kind = ExprKind::ListLit;
    e->elements.push_back(std::move(first));
    while (match(TokenType::Comma)) {
        if (check(TokenType::RBracket)) break;
        e->elements.push_back(parseStarOrExpr());
    }
    expect(TokenType::RBracket, "']'");
    return e;
}

ExprPtr Parser::parseBraceLiteral() {
    int l = peek().line, c = peek().col;
    expect(TokenType::LBrace, "'{'");
    if (check(TokenType::RBrace)) {
        advance();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::DictLit; e->line = l; e->col = c;
        return e;
    }
    // A leading `**expr` is normally the first merge entry of a dict
    // display, but CPython 3.15 / PEP 798 also uses exactly this shape for
    // `{**mapping for mapping in mappings}`. `parseExpr()` has no notion
    // of a leading `**`, so consume it with `parseStarOrExpr()` first and
    // decide between a dict comprehension and a dict literal by the next
    // token.
    if (check(TokenType::DoubleStar)) {
        ExprPtr first = parseStarOrExpr();
        if (check(TokenType::KwFor) || (check(TokenType::KwAsync) && peek(1).type == TokenType::KwFor)) {
            auto e = std::make_unique<Expr>();
            e->kind = ExprKind::DictComp; e->line = l; e->col = c;
            e->compElement = std::move(first); // Starred("**", mapping); null compDictValue marks PEP 798 merge form
            e->compClauses = parseCompClauses();
            expect(TokenType::RBrace, "'}'");
            return e;
        }
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::DictLit; e->line = l; e->col = c;
        e->keys.push_back(nullptr); // sentinel: no key - this entry merges a whole dict in
        e->elements.push_back(std::move(first));
        while (match(TokenType::Comma)) {
            if (check(TokenType::RBrace)) break;
            if (check(TokenType::DoubleStar)) {
                e->keys.push_back(nullptr);
                e->elements.push_back(parseStarOrExpr());
            } else {
                auto k = parseExpr();
                expect(TokenType::Colon, "':'");
                e->keys.push_back(std::move(k));
                e->elements.push_back(parseExpr());
            }
        }
        expect(TokenType::RBrace, "'}'");
        return e;
    }
    auto first = parseStarOrExpr();
    if (first->kind != ExprKind::Starred && match(TokenType::Colon)) {
        auto valueExpr = parseExpr();
        if (check(TokenType::KwFor) || (check(TokenType::KwAsync) && peek(1).type == TokenType::KwFor)) {
            auto e = std::make_unique<Expr>();
            e->kind = ExprKind::DictComp; e->line = l; e->col = c;
            e->compElement = std::move(first);
            e->compDictValue = std::move(valueExpr);
            e->compClauses = parseCompClauses();
            expect(TokenType::RBrace, "'}'");
            return e;
        }
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::DictLit; e->line = l; e->col = c;
        e->keys.push_back(std::move(first));
        e->elements.push_back(std::move(valueExpr));
        while (match(TokenType::Comma)) {
            if (check(TokenType::RBrace)) break;
            if (check(TokenType::DoubleStar)) {
                e->keys.push_back(nullptr);
                e->elements.push_back(parseStarOrExpr());
            } else {
                e->keys.push_back(parseExpr());
                expect(TokenType::Colon, "':'");
                e->elements.push_back(parseExpr());
            }
        }
        expect(TokenType::RBrace, "'}'");
        return e;
    }
    // Set literal (or set comprehension) path - `first` may itself be a
    // starred element (`{*a, 1, 2}`), but never `**` (already routed to
    // the dict path above).
    if (check(TokenType::KwFor) || (check(TokenType::KwAsync) && peek(1).type == TokenType::KwFor)) {
        if (first->kind == ExprKind::Starred && first->op == "**") {
            diags_.error(first->line, first->col, "double-starred unpacking is only valid as the result of a dictionary comprehension");
        }
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::SetComp; e->line = l; e->col = c;
        e->compElement = std::move(first);
        e->compClauses = parseCompClauses();
        expect(TokenType::RBrace, "'}'");
        return e;
    }
    auto e = std::make_unique<Expr>();
    e->kind = ExprKind::SetLit; e->line = l; e->col = c;
    e->elements.push_back(std::move(first));
    while (match(TokenType::Comma)) {
        if (check(TokenType::RBrace)) break;
        e->elements.push_back(parseStarOrExpr());
    }
    expect(TokenType::RBrace, "'}'");
    return e;
}

ExprPtr Parser::parseParenExpr() {
    int l = peek().line, c = peek().col;
    expect(TokenType::LParen, "'('");
    if (check(TokenType::RParen)) {
        advance();
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::TupleLit; e->line = l; e->col = c;
        return e;
    }
    auto first = parseStarOrExpr();
    if (check(TokenType::KwFor) || (check(TokenType::KwAsync) && peek(1).type == TokenType::KwFor)) {
        if (first->kind == ExprKind::Starred && first->op == "**") {
            diags_.error(first->line, first->col, "double-starred unpacking is only valid as the result of a dictionary comprehension");
        }
        // Parenthesized generator expression: `(x for x in it ...)`. Eagerly
        // materialized as a `list` under the hood (see ast.hpp's note on
        // `isGenExp`) - a disclosed narrowing vs. true lazy generators.
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::ListComp; e->isGenExp = true; e->line = l; e->col = c;
        e->compElement = std::move(first);
        e->compClauses = parseCompClauses();
        expect(TokenType::RParen, "')'");
        return e;
    }
    if (check(TokenType::Comma)) {
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::TupleLit; e->line = l; e->col = c;
        e->elements.push_back(std::move(first));
        while (match(TokenType::Comma)) {
            if (check(TokenType::RParen)) break;
            e->elements.push_back(parseStarOrExpr());
        }
        expect(TokenType::RParen, "')'");
        return e;
    }
    expect(TokenType::RParen, "')'");
    if (first->kind == ExprKind::Starred) {
        // `(*x)` with no comma - not a tuple (just grouping), and you
        // can't group a lone starred expression - matches CPython's own
        // "can't use starred expression here" SyntaxError for this exact
        // shape (contrast with `(*x,)`, a real 1-tuple, handled above).
        diags_.error(first->line, first->col, "can't use starred expression here (it must be part of a comma-separated list)");
    }
    auto g = std::make_unique<Expr>();
    g->kind = ExprKind::Group; g->lhs = std::move(first); g->line = l; g->col = c;
    return g;
}

// Real Python allows any run of adjacent string-literal tokens (no
// operator between them - whitespace, or even a line break as long as
// it's inside brackets/parens where NEWLINE is already suppressed, see
// the lexer's own implicit-line-joining) to implicitly concatenate into
// ONE string value at PARSE time (not runtime `+`): `"a" "b"` is exactly
// the same single two-character string literal as `"ab"`. This is a very
// common real-world pattern for wrapping a long string literal across
// multiple source lines inside parens (seen throughout the real CPython
// stdlib, e.g. `raise TypeError("long message "\n "continued")`), and
// also works mixing plain strings with f-strings (`f"a{x}" "b"` makes
// ONE f-string whose parts are the concatenation of both pieces' parts)
// - only `bytes` literals are restricted to concatenating with other
// `bytes` literals (mixing `str`/f-string with `bytes` is a SyntaxError
// in real Python, matched here too, including triple-quoted strings
// transparently mixed into the same run since quote style is irrelevant
// once tokenized).
ExprPtr Parser::parseConcatenatedString() {
    std::vector<Token> pieces;
    while (check(TokenType::Str) || check(TokenType::BytesStr) || check(TokenType::FString)) {
        pieces.push_back(peek());
        advance();
    }
    bool anyBytes = false, anyOther = false;
    for (auto const& p : pieces) {
        if (p.type == TokenType::BytesStr) anyBytes = true; else anyOther = true;
    }
    if (anyBytes && anyOther) {
        diags_.error(pieces.front().line, pieces.front().col, "cannot mix bytes and nonbytes literals");
        // Keep going with a best-effort single-string result so the rest
        // of this statement can still be parsed/diagnosed too, rather
        // than aborting entirely on this one error.
    }
    if (anyBytes) {
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::BytesLit;
        e->line = pieces.front().line; e->col = pieces.front().col;
        for (auto const& p : pieces) e->strVal += p.strValue;
        return e;
    }
    bool anyFString = false;
    for (auto const& p : pieces) if (p.type == TokenType::FString) anyFString = true;
    if (!anyFString) {
        auto e = std::make_unique<Expr>();
        e->kind = ExprKind::StrLit;
        e->line = pieces.front().line; e->col = pieces.front().col;
        for (auto const& p : pieces) e->strVal += p.strValue;
        return e;
    }
    // At least one piece is an f-string: the whole concatenated run
    // becomes one FString expr, whose parts are each piece's parts in
    // order (a plain Str piece contributes a single literal part with
    // its already-decoded text).
    auto result = std::make_unique<Expr>();
    result->kind = ExprKind::FString;
    result->line = pieces.front().line; result->col = pieces.front().col;
    for (auto const& p : pieces) {
        if (p.type == TokenType::FString) {
            appendFStringParts(p, result.get());
        } else if (!p.strValue.empty()) {
            FStringPart part;
            part.isExpr = false;
            part.literal = p.strValue;
            part.line = p.line; part.col = p.col;
            result->fstringParts.push_back(std::move(part));
        }
    }
    return result;
}

ExprPtr Parser::parseFString(Token const& tok) {
    auto result = std::make_unique<Expr>();
    result->kind = ExprKind::FString;
    result->line = tok.line; result->col = tok.col;
    appendFStringParts(tok, result.get());
    return result;
}

// Shared by parseFString (single f-string token) and
// parseConcatenatedString (an f-string token that is one piece of an
// implicitly-concatenated run of adjacent string literals, e.g. `f"a{x}"
// "b" f"c{y}"` - see that function's own doc comment) - scans one raw
// f-string token's text and appends the literal-text/`{expr}` parts it
// decodes to onto `result->fstringParts` (which may already be
// non-empty, when called for the second/third/... piece of such a run).
void Parser::appendFStringParts(Token const& tok, Expr* result) {
    std::string const& raw = tok.strValue;
    std::string literalBuf;
    std::size_t i = 0;

    auto flushLiteral = [&]() {
        if (!literalBuf.empty()) {
            FStringPart part;
            part.isExpr = false;
            part.literal = literalBuf;
            result->fstringParts.push_back(std::move(part));
            literalBuf.clear();
        }
    };

    while (i < raw.size()) {
        char c = raw[i];
        if (c == '\\' && i + 1 < raw.size()) {
            if (tok.isRawString) {
                // Raw f-string (rf"..."/fr"..."): keep the backslash and
                // the following character verbatim, same as a plain raw
                // string - only {{ / }} / {expr} get special treatment.
                literalBuf += c;
                literalBuf += raw[i + 1];
                i += 2;
                continue;
            }
            char esc = raw[i + 1];
            switch (esc) {
                case 'n': literalBuf += '\n'; break;
                case 't': literalBuf += '\t'; break;
                case '\'': literalBuf += '\''; break;
                case '"': literalBuf += '"'; break;
                case '\\': literalBuf += '\\'; break;
                default: literalBuf += esc; break;
            }
            i += 2;
            continue;
        }
        if (c == '{' && i + 1 < raw.size() && raw[i + 1] == '{') { literalBuf += '{'; i += 2; continue; }
        if (c == '}' && i + 1 < raw.size() && raw[i + 1] == '}') { literalBuf += '}'; i += 2; continue; }

        if (c == '{') {
            flushLiteral();
            std::size_t start = i + 1;
            std::size_t j = start;
            int depth = 0;
            char inStr = 0;
            while (j < raw.size()) {
                char cj = raw[j];
                if (inStr) {
                    if (cj == '\\') { j += 2; continue; }
                    if (cj == inStr) inStr = 0;
                    j++;
                    continue;
                }
                if (cj == '\'' || cj == '"') { inStr = cj; j++; continue; }
                if (cj == '(' || cj == '[' || cj == '{') { depth++; j++; continue; }
                if (cj == ')' || cj == ']') { depth--; j++; continue; }
                if (cj == '}') { if (depth == 0) break; depth--; j++; continue; }
                j++;
            }
            if (j >= raw.size()) {
                diags_.error(tok.line, tok.col, "f-string: unmatched '{'");
                break;
            }
            std::string inner = raw.substr(start, j - start);
            i = j + 1;

            std::string exprText = inner;
            std::string formatSpec;
            {
                int d = 0; char is2 = 0;
                for (std::size_t k = 0; k < inner.size(); ++k) {
                    char ck = inner[k];
                    if (is2) { if (ck == '\\') { k++; continue; } if (ck == is2) is2 = 0; continue; }
                    if (ck == '\'' || ck == '"') { is2 = ck; continue; }
                    if (ck == '(' || ck == '[' || ck == '{') { d++; continue; }
                    if (ck == ')' || ck == ']' || ck == '}') { d--; continue; }
                    if (ck == ':' && d == 0) { exprText = inner.substr(0, k); formatSpec = inner.substr(k + 1); break; }
                }
            }
            char conv = 0;
            std::size_t elen = exprText.size();
            if (elen >= 2 && exprText[elen - 2] == '!' &&
                (exprText[elen - 1] == 's' || exprText[elen - 1] == 'r' || exprText[elen - 1] == 'a')) {
                conv = exprText[elen - 1];
                exprText = exprText.substr(0, elen - 2);
            }
            // Self-documenting debug specifier (PEP 501 / Python 3.8+):
            // `f"{expr=}"` prints the exact source text up to and including
            // the '=', verbatim (whitespace and all), followed by the
            // value - defaulting to repr() formatting unless an explicit
            // `!conv` or `:format_spec` says otherwise. Grammar order is
            // `expr ["="] ["!" conv] [":" spec]`, so by this point any
            // `!conv` suffix has already been stripped above and a bare
            // trailing '=' here is unambiguously the debug marker (not
            // `==`/`!=`/`<=`/`>=`/`:=`, since those were excluded by
            // requiring the preceding character not be one of `=!<>:`).
            // CPython preserves ALL whitespace surrounding the debug '='
            // verbatim in the output - both before it (`{x = }` -> "x = 5")
            // and any trailing whitespace after it up to '!conv'/':spec'/'}'
            // (`{x =  !r}` -> "x =  'val'"). So find the last *non*-whitespace
            // character to locate the marker, but keep all whitespace intact
            // in debugText.
            bool isDebug = false;
            std::string debugText;
            {
                std::size_t lastNonWs = exprText.size();
                while (lastNonWs > 0 && std::isspace(static_cast<unsigned char>(exprText[lastNonWs - 1]))) lastNonWs--;
                if (lastNonWs > 0 && exprText[lastNonWs - 1] == '=') {
                    char prev = lastNonWs >= 2 ? exprText[lastNonWs - 2] : '\0';
                    if (prev != '=' && prev != '!' && prev != '<' && prev != '>' && prev != ':') {
                        isDebug = true;
                        debugText = exprText; // full text incl. the '=' and any surrounding whitespace, verbatim
                        exprText = exprText.substr(0, lastNonWs - 1); // drop the '=' itself for parsing
                    }
                }
            }
            while (!exprText.empty() && std::isspace(static_cast<unsigned char>(exprText.front()))) exprText.erase(exprText.begin());
            while (!exprText.empty() && std::isspace(static_cast<unsigned char>(exprText.back()))) exprText.pop_back();

            if (exprText.empty()) {
                diags_.error(tok.line, tok.col, "f-string: empty expression in '{}'");
                continue;
            }
            if (isDebug && conv == 0 && formatSpec.empty()) conv = 'r';

            DiagnosticEngine subDiags("<f-string>", exprText);
            Lexer subLexer(exprText, subDiags);
            auto subToks = subLexer.tokenize();
            Parser subParser(std::move(subToks), subDiags);
            ExprPtr subExpr = subParser.parseExpr();
            if (subDiags.hasErrors()) {
                diags_.error(tok.line, tok.col, std::format("f-string: invalid expression '{}'", exprText));
            }

            FStringPart part;
            part.isExpr = true;
            part.expr = std::move(subExpr);
            part.conv = conv;
            part.formatSpec = formatSpec;
            part.isDebug = isDebug;
            part.debugText = debugText;
            part.line = tok.line; part.col = tok.col;
            result->fstringParts.push_back(std::move(part));
            continue;
        }

        literalBuf += c;
        i++;
    }
    flushLiteral();
}

ExprPtr Parser::parseAtom() {
    Token const& t = peek();
    switch (t.type) {
        case TokenType::Int: {
            advance();
            auto e = std::make_unique<Expr>();
            e->kind = ExprKind::IntLit; e->intVal = t.intValue; e->line = t.line; e->col = t.col;
            if (t.intTooLarge) { e->intTooLarge = true; e->strVal = t.bigDigits; e->bigRadix = t.bigRadix; }
            return e;
        }
        case TokenType::Float: {
            advance();
            auto e = std::make_unique<Expr>();
            e->kind = ExprKind::FloatLit; e->floatVal = t.floatValue; e->line = t.line; e->col = t.col;
            return e;
        }
        case TokenType::Imag: {
            advance();
            auto e = std::make_unique<Expr>();
            e->kind = ExprKind::ComplexLit; e->floatVal = t.floatValue; e->line = t.line; e->col = t.col;
            return e;
        }
        case TokenType::Str: case TokenType::BytesStr: case TokenType::FString:
            return parseConcatenatedString();
        case TokenType::KwTrue: case TokenType::KwFalse: {
            advance();
            auto e = std::make_unique<Expr>();
            e->kind = ExprKind::BoolLit; e->boolVal = (t.type == TokenType::KwTrue); e->line = t.line; e->col = t.col;
            return e;
        }
        case TokenType::Name: {
            if (t.text == "None") {
                advance();
                auto e = std::make_unique<Expr>();
                e->kind = ExprKind::NoneLit; e->line = t.line; e->col = t.col;
                return e;
            }
            advance();
            auto e = std::make_unique<Expr>();
            e->kind = ExprKind::Name; e->strVal = t.text; e->line = t.line; e->col = t.col;
            return e;
        }
        case TokenType::Ellipsis: {
            advance();
            auto e = std::make_unique<Expr>();
            e->kind = ExprKind::EllipsisLit; e->line = t.line; e->col = t.col;
            return e;
        }
        case TokenType::LParen:
            return parseParenExpr();
        case TokenType::LBracket:
            return parseListLiteral();
        case TokenType::LBrace:
            return parseBraceLiteral();
        default:
            diags_.error(t.line, t.col, std::format("unexpected {} in expression", tokenTypeName(t.type)));
            advance();
            auto e = std::make_unique<Expr>();
            e->kind = ExprKind::NoneLit; e->line = t.line; e->col = t.col;
            return e;
    }
}

} // namespace max
