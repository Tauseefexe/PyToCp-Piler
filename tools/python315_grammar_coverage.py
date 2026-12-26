#!/usr/bin/env python3
"""Build an auditable production/alternative inventory for CPython 3.15.2.

The grammar is parsed by the PEG grammar parser shipped in the pinned CPython
source tree itself.  This intentionally avoids a hand-maintained list of Python
syntax and avoids depending on the host interpreter's grammar version.

Usage:
  python3 tools/python315_grammar_coverage.py --cpython-source /path/to/Python-3.15.2
  python3 tools/python315_grammar_coverage.py --cpython-source ... --require-complete

The normal mode regenerates a Markdown summary and a row-per-production/
row-per-PEG-alternative CSV.  --require-complete is a deliberately failing
coverage gate until every applicable stage has been evidenced in the status
map.  Syntax coverage is not a claim of runtime or standard-library parity.
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import importlib
import io
import json
import os
import re
import sys
import tokenize
from collections import Counter
from pathlib import Path
from typing import Any, Iterable

EXPECTED_VERSION = "3.15.2"
PINNED_HASHES = {
    "Grammar/python.gram": "36722c947a268326f585c12c1be2b7be62cb8034ad0ccebc85807b41795a30e6",
    "Grammar/Tokens": "df3d2cdd8228a17594316b6feda01e3ea5c3fc2c679778cd7864398540bb3423",
    "Parser/Python.asdl": "9c267c7fdbd0523bf99b8817e8eeccaeaaa2cf4a1828511820ff0aada0a775cc",
}
STAGES = (
    "lexer",
    "parser",
    "ast",
    "semantics",
    "codegen",
    "tests",
    "cpython_verification",
)
STATUSES = {
    "not_assessed",
    "verified",
    "partial",
    "unsupported",
    "not_applicable",
    "regression",
}
FEATURE_STATUSES = {
    "NOT_IMPLEMENTED",
    "LEXER_IMPLEMENTED",
    "PARSER_IMPLEMENTED",
    "AST_IMPLEMENTED",
    "SEMANTICS_IMPLEMENTED",
    "CODEGEN_IMPLEMENTED",
    "TESTED",
    "VERIFIED",
}
RULE_HEAD = re.compile(
    r"^([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[[^\]]*\])?\s*(?:\([^)]*\))?\s*:"
)
CSV_FIELDS = (
    "record_type",
    "id",
    "parent_id",
    "rule",
    "source_line",
    "rule_kind",
    "grammar_text",
    "action_text",
    *STAGES,
    "evidence",
    "notes",
)


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def locate_source(explicit: str | None) -> Path:
    value = explicit or os.environ.get("CPYTHON_SOURCE")
    if not value:
        value = f"/tmp/pytocppiler-cpython-{EXPECTED_VERSION}/Python-{EXPECTED_VERSION}"
    root = Path(value).expanduser().resolve()
    if not (root / "Grammar/python.gram").is_file():
        raise ValueError(
            f"{root} is not a CPython source root (Grammar/python.gram is missing); "
            "pass --cpython-source or set CPYTHON_SOURCE"
        )
    version_header = root / "Include/patchlevel.h"
    if not version_header.is_file():
        raise ValueError(f"{version_header} is missing; cannot verify the CPython pin")
    header = version_header.read_text(encoding="utf-8")
    version_match = re.search(r'^#define\s+PY_VERSION\s+"([^"]+)"', header, re.MULTILINE)
    if not version_match or version_match.group(1) != EXPECTED_VERSION:
        actual = version_match.group(1) if version_match else "unknown"
        raise ValueError(f"expected CPython {EXPECTED_VERSION} source, found {actual}")
    for relative, expected in PINNED_HASHES.items():
        path = root / relative
        if not path.is_file():
            raise ValueError(f"pinned source file is missing: {path}")
        actual = sha256(path)
        if actual != expected:
            raise ValueError(
                f"SHA-256 mismatch for {relative}: expected {expected}, found {actual}; "
                "do not silently audit a different grammar revision"
            )
    return root


def parse_official_grammar(source_root: Path):
    """Parse python.gram using that source tree's own generated pegen parser."""
    pegen_root = source_root / "Tools/peg_generator"
    if not (pegen_root / "pegen/grammar_parser.py").is_file():
        raise ValueError(f"CPython's pegen grammar parser is missing under {pegen_root}")
    # Avoid accidentally using an unrelated installed/generated pegen module.
    sys.path.insert(0, str(pegen_root))
    for name in list(sys.modules):
        if name == "pegen" or name.startswith("pegen."):
            del sys.modules[name]
    try:
        from pegen.grammar import Group, Lookahead, Opt, Repeat, Rhs, Forced, Gather
        from pegen.grammar_parser import GeneratedParser
        from pegen.tokenizer import Tokenizer

        grammar_path = source_root / "Grammar/python.gram"
        source = grammar_path.read_text(encoding="utf-8")
        tokenizer = Tokenizer(tokenize.generate_tokens(io.StringIO(source).readline))
        grammar = GeneratedParser(tokenizer).start()
        if grammar is None:
            raise ValueError("CPython's generated pegen parser failed to parse its own grammar")
        # Include named PEG items and semantic actions in the canonical text.
        grammar_module = importlib.import_module("pegen.grammar")
        grammar_module.SIMPLE_STR = False
        return grammar, source, (Group, Lookahead, Opt, Repeat, Rhs, Forced, Gather)
    except Exception as exc:
        if isinstance(exc, ValueError):
            raise
        raise ValueError(f"failed to load/parse grammar with CPython's pegen parser: {exc}") from exc


def grammar_rule_lines(source: str) -> dict[str, int]:
    lines: dict[str, int] = {}
    duplicates: set[str] = set()
    for line_number, line in enumerate(source.splitlines(), 1):
        match = RULE_HEAD.match(line)
        if not match:
            continue
        name = match.group(1)
        if name in lines:
            duplicates.add(name)
        lines[name] = line_number
    if duplicates:
        raise ValueError(f"duplicate rule headers found while indexing source: {sorted(duplicates)}")
    return lines


def rule_kind(name: str) -> str:
    if name.startswith("invalid_"):
        return "invalid-diagnostic"
    if name.startswith("_loop") or name.startswith("_gather"):
        return "generated-helper"
    return "grammar-production"


def grammar_rows(grammar: Any, source: str, node_types: tuple[type, ...]) -> list[dict[str, Any]]:
    Group, Lookahead, Opt, Repeat, Rhs, Forced, Gather = node_types
    lines = grammar_rule_lines(source)
    if set(grammar.rules) != set(lines):
        missing_lines = sorted(set(grammar.rules) - set(lines))
        missing_rules = sorted(set(lines) - set(grammar.rules))
        raise ValueError(
            "source/rule indexing mismatch: "
            f"rules_without_source_headers={missing_lines}, headers_without_rules={missing_rules}"
        )

    rows: list[dict[str, Any]] = []

    def base_row(record_type: str, ident: str, parent_id: str, rule: str,
                 source_line: int, kind: str, grammar_text: str,
                 action_text: str = "") -> dict[str, Any]:
        row: dict[str, Any] = {
            "record_type": record_type,
            "id": ident,
            "parent_id": parent_id,
            "rule": rule,
            "source_line": source_line,
            "rule_kind": kind,
            "grammar_text": grammar_text,
            "action_text": action_text,
            "evidence": "",
            "notes": "",
        }
        row.update({stage: "not_assessed" for stage in STAGES})
        return row

    def walk_nested(node: Any, path: str, rule: str, source_line: int,
                    kind: str, parent_id: str) -> None:
        # An alternative can be nested under a parenthesized group, optional,
        # repetition, lookahead, forced parse, or a gather expression. Record
        # every PEG Alt node; the path names each wrapper and item position.
        if isinstance(node, Group):
            walk_rhs(node.rhs, path + "/group", rule, source_line, kind, parent_id)
        elif isinstance(node, Opt):
            walk_nested(node.node, path + "/optional", rule, source_line, kind, parent_id)
        elif isinstance(node, Gather):
            walk_nested(node.separator, path + "/gather-separator", rule, source_line, kind, parent_id)
            walk_nested(node.node, path + "/gather-item", rule, source_line, kind, parent_id)
        elif isinstance(node, Repeat):
            label = "repeat1" if node.__class__.__name__ == "Repeat1" else "repeat0"
            walk_nested(node.node, path + "/" + label, rule, source_line, kind, parent_id)
        elif isinstance(node, Forced):
            walk_nested(node.node, path + "/forced", rule, source_line, kind, parent_id)
        elif isinstance(node, Lookahead):
            label = "positive-lookahead" if node.sign == "&" else "negative-lookahead"
            walk_nested(node.node, path + "/" + label, rule, source_line, kind, parent_id)
        elif isinstance(node, Rhs):
            walk_rhs(node, path + "/rhs", rule, source_line, kind, parent_id)

    def walk_rhs(rhs: Any, path: str, rule: str, source_line: int,
                 kind: str, parent_id: str) -> None:
        for index, alt in enumerate(rhs.alts, 1):
            ident = f"{path}/a{index}"
            rows.append(base_row(
                "alternative", ident, parent_id, rule, source_line, kind,
                str(alt), alt.action or "",
            ))
            for item_index, named_item in enumerate(alt.items, 1):
                walk_nested(
                    named_item.item,
                    f"{ident}/item{item_index}",
                    rule,
                    source_line,
                    kind,
                    ident,
                )

    for name, rule in grammar.rules.items():
        source_line = lines[name]
        kind = rule_kind(name)
        rows.append(base_row(
            "production", name, "", name, source_line, kind,
            str(rule.rhs), "",
        ))
        walk_rhs(rule.rhs, name, name, source_line, kind, name)
    return rows


def load_status(path: Path, source_root: Path, inventory_rows: list[dict[str, Any]]) -> dict[str, Any]:
    if not path.is_file():
        raise ValueError(f"status map is missing: {path}")
    status = json.loads(path.read_text(encoding="utf-8"))
    if status.get("schema_version") != 1:
        raise ValueError("unsupported grammar status-map schema_version (expected 1)")
    expected_source = {
        "cpython_version": EXPECTED_VERSION,
        "grammar_sha256": PINNED_HASHES["Grammar/python.gram"],
        "tokens_sha256": PINNED_HASHES["Grammar/Tokens"],
        "asdl_sha256": PINNED_HASHES["Parser/Python.asdl"],
    }
    if status.get("source") != expected_source:
        raise ValueError(
            "status map is not pinned to the verified CPython 3.15.2 grammar/tokens/ASDL hashes; "
            "update it only after checking the official source change"
        )
    for section_name in ("rules", "alternatives"):
        section = status.get(section_name, {})
        if not isinstance(section, dict):
            raise ValueError(f"status map {section_name!r} must be an object")
    known_rules = {row["id"] for row in inventory_rows if row["record_type"] == "production"}
    known_alts = {row["id"] for row in inventory_rows if row["record_type"] == "alternative"}
    for section_name, known in (("rules", known_rules), ("alternatives", known_alts)):
        unknown = sorted(set(status.get(section_name, {})) - known)
        if unknown:
            raise ValueError(f"status map has stale/unknown {section_name} ids: {unknown[:12]}")
        for ident, entry in status.get(section_name, {}).items():
            if not isinstance(entry, dict):
                raise ValueError(f"status entry {section_name}.{ident} must be an object")
            stages = entry.get("stages", {})
            if not isinstance(stages, dict):
                raise ValueError(f"status entry {section_name}.{ident}.stages must be an object")
            for stage, value in stages.items():
                if stage not in STAGES:
                    raise ValueError(f"unknown stage {stage!r} in {section_name}.{ident}")
                if value not in STATUSES:
                    raise ValueError(f"unknown status {value!r} in {section_name}.{ident}.{stage}")
                if value == "verified" and not entry.get("evidence"):
                    raise ValueError(f"verified status requires evidence in {section_name}.{ident}.{stage}")
                if value == "not_applicable" and not entry.get("notes"):
                    raise ValueError(f"not_applicable status requires a justification in {section_name}.{ident}.{stage}")
    features = status.get("features", {})
    if not isinstance(features, dict):
        raise ValueError("status map 'features' must be an object")
    for name, feature in features.items():
        if not isinstance(feature, dict):
            raise ValueError(f"feature status entry {name!r} must be an object")
        milestone = feature.get("status")
        if milestone not in FEATURE_STATUSES:
            raise ValueError(f"unknown milestone status {milestone!r} for feature {name!r}")
        if milestone != "NOT_IMPLEMENTED" and not feature.get("evidence"):
            raise ValueError(f"feature status {name!r} at {milestone} requires evidence")
        mapped_rules = feature.get("grammar_rules", [])
        if not isinstance(mapped_rules, list) or any(rule not in known_rules for rule in mapped_rules):
            raise ValueError(f"feature {name!r} has unknown/non-list grammar_rules mapping")
    return status


def apply_status(rows: list[dict[str, Any]], status: dict[str, Any]) -> None:
    for row in rows:
        # Production summaries and PEG alternatives are independent evidence
        # units. A production-level note may describe a tested subset, so it
        # must never make every alternative look assessed by inheritance.
        section = "rules" if row["record_type"] == "production" else "alternatives"
        entry = status.get(section, {}).get(row["id"], {})
        row.update({stage: entry.get("stages", {}).get(stage, "not_assessed") for stage in STAGES})
        row["evidence"] = entry.get("evidence", "")
        row["notes"] = entry.get("notes", "")


def status_counts(rows: Iterable[dict[str, Any]], stage: str) -> Counter[str]:
    return Counter(row[stage] for row in rows)


def csv_text(rows: list[dict[str, Any]]) -> str:
    out = io.StringIO(newline="")
    writer = csv.DictWriter(out, fieldnames=CSV_FIELDS, lineterminator="\n")
    writer.writeheader()
    for row in rows:
        writer.writerow({field: row.get(field, "") for field in CSV_FIELDS})
    return out.getvalue()


def markdown_report(rows: list[dict[str, Any]], status: dict[str, Any]) -> str:
    productions = [row for row in rows if row["record_type"] == "production"]
    alternatives = [row for row in rows if row["record_type"] == "alternative"]
    combined = productions + alternatives
    out = [
        "# Python 3.15.2 grammar coverage inventory",
        "",
        "This is an auditable baseline inventory, not a claim that the compiler has complete Python syntax or runtime compatibility.",
        "",
        "## Specification pin",
        "",
        "- Target: CPython **3.15.2**.",
        "- Grammar: `Grammar/python.gram` (SHA-256 `36722c947a268326f585c12c1be2b7be62cb8034ad0ccebc85807b41795a30e6`).",
        "- Token definitions: `Grammar/Tokens` (SHA-256 `df3d2cdd8228a17594316b6feda01e3ea5c3fc2c679778cd7864398540bb3423`).",
        "- AST schema: `Parser/Python.asdl` (SHA-256 `9c267c7fdbd0523bf99b8817e8eeccaeaaa2cf4a1828511820ff0aada0a775cc`).",
        "- Inventory is parsed by the PEG grammar parser generated and shipped in that same CPython source tree. The documentation URL for 3.15 previously resolved to 3.15.3 and is not used as the specification here.",
        "",
        "## What is counted",
        "",
        f"- **{len(productions)} productions** (rule headers, including CPython's `invalid_*` diagnostic rules and PEG helper rules).",
        f"- **{len(alternatives)} PEG alternatives** (all parsed `Alt` nodes, including alternatives nested inside groups, optional/repeated expressions, lookaheads, and gather expressions).",
        "- Production records are summaries; alternative records are the auditable implementation units. Nested alternative IDs include the parent production, parent alternative, item index, and PEG wrapper path.",
        "- `grammar_text` is the PEG parser's canonical rendering; `action_text` preserves the associated CPython action where present. `source_line` points to the CPython rule header; nested alternatives inherit that rule line because pegen's AST does not retain per-alternative source spans.",
        "- The CSV is the complete row-level mapping: [`python315_grammar_coverage.csv`](python315_grammar_coverage.csv). The override/evidence map is [`python315_grammar_status.json`](python315_grammar_status.json).",
        "",
        "## Stage status semantics",
        "",
        "Each production and alternative has independent statuses for **lexer**, **parser**, **AST**, **semantics**, **codegen**, **tests**, and **CPython verification**. A production summary never propagates its status to its PEG alternatives; an alternative stays `not_assessed` until it has its own evidence-map entry.",
        "",
        "| Status | Meaning |",
        "|---|---|",
        "| `not_assessed` | No production/alternative-specific evidence has been recorded; never count as supported. |",
        "| `verified` | The named stage is evidenced for the stated alternative(s); this is not by itself a claim of full-runtime or standard-library parity. |",
        "| `partial` | Only an identified subset is implemented/tested; notes must delimit it. |",
        "| `unsupported` | Known not to be supported by this compiler stage. |",
        "| `not_applicable` | Stage genuinely has no responsibility for that record (for example, code generation for a CPython invalid-syntax diagnostic branch). |",
        "| `regression` | A previously evidenced behavior currently fails. |",
        "",
        "The strict gate (`--require-complete`) fails if any production or alternative has an applicable stage other than `verified`. A `not_applicable` status is allowed only when justified in the row's notes. The gate requires evidence in the status map; accepting a source file in the parser is not enough to mark later stages verified.",
        "",
        "## Implementation milestone statuses",
        "",
        "Cross-cutting features also use the requested end-to-end milestone labels. Their `grammar_rules` mapping ties each feature to affected productions; these labels do not replace the independent stage columns above.",
        "",
        "| Milestone | Meaning |",
        "|---|---|",
        "| `NOT_IMPLEMENTED` | No implementation evidence for the stated feature scope. |",
        "| `LEXER_IMPLEMENTED` | Tokenization is implemented for the stated scope. |",
        "| `PARSER_IMPLEMENTED` | The stated scope is also parsed into a deliberate representation. |",
        "| `AST_IMPLEMENTED` | The stated scope is represented in the AST/IR. |",
        "| `SEMANTICS_IMPLEMENTED` | Required contextual/runtime semantics for the stated scope are implemented. |",
        "| `CODEGEN_IMPLEMENTED` | C++23 generation exists for the stated scope. |",
        "| `TESTED` | Differential or focused tests pass for the stated scope; broader coverage may remain incomplete. |",
        "| `VERIFIED` | The full declared scope is implemented and verified; not a claim of all Python runtime/library compatibility. |",
        "",
        "## Current audit totals",
        "",
        "Counts below combine production summaries and alternative rows; use the CSV to inspect each source construct and evidence entry.",
        "",
        "| Stage | Verified | Partial | Unsupported | Not assessed | Not applicable | Regression |",
        "|---|---:|---:|---:|---:|---:|---:|",
    ]
    columns = ("verified", "partial", "unsupported", "not_assessed", "not_applicable", "regression")
    for stage in STAGES:
        counts = status_counts(combined, stage)
        out.append("| " + stage + " | " + " | ".join(str(counts.get(k, 0)) for k in columns) + " |")
    features = status.get("features", {})
    out.extend(["", "### Cross-cutting feature statuses", ""])
    if features:
        out.extend([
            "| Feature | Milestone | Mapped productions | Evidence | Remaining boundary |",
            "|---|---|---|---|---|",
        ])
        for name, feature in sorted(features.items()):
            rules_text = ", ".join(f"`{rule}`" for rule in feature.get("grammar_rules", [])) or "—"
            evidence = str(feature.get("evidence", "")).replace("|", "\\\\|")
            notes = str(feature.get("notes", "")).replace("|", "\\\\|")
            scope = str(feature.get("scope", "")).replace("|", "\\\\|")
            detail = " ".join(part for part in (scope, notes) if part)
            out.append(f"| `{name}` | {feature['status']} | {rules_text} | {evidence} | {detail} |")
    else:
        out.append("No cross-cutting feature milestones are recorded.")
    out.extend([
        "",
        "### Known audit frontiers",
        "",
    ])
    known = [row for row in combined if any(row[stage] in {"unsupported", "partial", "regression"} for stage in STAGES)]
    if not known:
        out.append("No production- or alternative-specific overrides are recorded yet. All rows remain `not_assessed`; this is an honest audit baseline, not evidence of zero compiler functionality.")
    else:
        shown = known[:50]
        out.append("The following records have explicit non-green status overrides (first 50; the CSV contains the complete set):")
        out.append("")
        out.append("| Record | Production | Line | Stage statuses | Evidence/notes |")
        out.append("|---|---|---:|---|---|")
        for row in shown:
            stage_text = ", ".join(f"{stage}={row[stage]}" for stage in STAGES if row[stage] in {"unsupported", "partial", "regression"})
            detail = " ".join(part for part in (row["evidence"], row["notes"]) if part).replace("|", "\\|")
            out.append(f"| `{row['id']}` | `{row['rule']}` | {row['source_line']} | {stage_text} | {detail} |")
    out.extend([
        "",
        "## Scope boundary",
        "",
        "This inventory covers the syntax productions and their PEG alternatives. It does not equate syntax acceptance with runtime semantics, native C++23 code generation, performance, or standard-library coverage. Those are recorded separately in the stage columns and must be verified by tests. The overall compiler remains ahead-of-time C++23 with a pure C++ runtime; CPython is only the pinned parser/behavioral oracle.",
        "",
        "## Rebuild and gate",
        "",
        "```sh",
        "python3 tools/python315_grammar_coverage.py --cpython-source /tmp/pytocppiler-cpython-3.15.2/Python-3.15.2",
        "python3 tools/python315_grammar_coverage.py --cpython-source /tmp/pytocppiler-cpython-3.15.2/Python-3.15.2 --require-complete",
        "```",
        "",
        "The second command is expected to fail while any applicable row is incomplete. It is a completion gate, not a substitute for the native build, differential tests, or regression suite.",
        "",
    ])
    return "\n".join(out)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cpython-source", help="CPython 3.15.2 source root (defaults to CPYTHON_SOURCE or the pinned /tmp path)")
    parser.add_argument("--status", default="docs/python315_grammar_status.json", help="status/evidence overlay JSON")
    parser.add_argument("--markdown", default="docs/PYTHON_3_15_2_GRAMMAR_COVERAGE.md", help="generated summary Markdown path")
    parser.add_argument("--csv", default="docs/python315_grammar_coverage.csv", help="generated full inventory CSV path")
    parser.add_argument("--check-only", action="store_true", help="validate the source pin and status IDs without writing reports")
    parser.add_argument("--require-complete", action="store_true", help="fail unless every applicable stage on every record is verified")
    args = parser.parse_args()

    try:
        source_root = locate_source(args.cpython_source)
        grammar, grammar_source, node_types = parse_official_grammar(source_root)
        rows = grammar_rows(grammar, grammar_source, node_types)
        status = load_status(Path(args.status), source_root, rows)
        apply_status(rows, status)
    except (OSError, ValueError, json.JSONDecodeError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2

    if not args.check_only:
        markdown_path, csv_path = Path(args.markdown), Path(args.csv)
        markdown_path.parent.mkdir(parents=True, exist_ok=True)
        csv_path.parent.mkdir(parents=True, exist_ok=True)
        markdown_path.write_text(markdown_report(rows, status), encoding="utf-8")
        csv_path.write_text(csv_text(rows), encoding="utf-8", newline="")
        print(f"Wrote {markdown_path} and {csv_path}")

    productions = sum(row["record_type"] == "production" for row in rows)
    alternatives = sum(row["record_type"] == "alternative" for row in rows)
    print(f"CPython {EXPECTED_VERSION}: {productions} productions, {alternatives} PEG alternatives; source hashes verified.")

    if args.require_complete:
        incomplete = []
        for row in rows:
            for stage in STAGES:
                if row[stage] not in {"verified", "not_applicable"}:
                    incomplete.append((row["id"], stage, row[stage]))
        feature_incomplete = [
            (name, feature.get("status", "NOT_IMPLEMENTED"))
            for name, feature in status.get("features", {}).items()
            if feature.get("status") != "VERIFIED"
        ]
        if incomplete or feature_incomplete:
            print(
                f"INCOMPLETE: {len(incomplete)} production/alternative stage entries are not verified/not-applicable; "
                f"{len(feature_incomplete)} cross-cutting feature milestones are not VERIFIED.",
                file=sys.stderr,
            )
            for ident, stage, value in incomplete[:25]:
                print(f"  {ident}: {stage}={value}", file=sys.stderr)
            if len(incomplete) > 25:
                print(f"  ... and {len(incomplete) - 25} more stage entries; see the CSV report.", file=sys.stderr)
            for name, value in feature_incomplete:
                print(f"  feature/{name}: {value}", file=sys.stderr)
            return 1
        print("COMPLETE: every applicable production/alternative stage and cross-cutting feature is verified.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
