#!/usr/bin/env bash
# Targeted CPython 3.15 grammar/compile-time checks for PEP 798/810 and
# Python 3.14+ t-strings. The differential runner covers execution; this
# script also checks compile-time SyntaxErrors and context restrictions.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PILER="$ROOT/build/pytocppiler"
PYTHON="${PYTHON:-python3}"

if ! command -v "$PYTHON" > /dev/null 2>&1; then
    echo "ERROR: CPython executable '$PYTHON' was not found; set PYTHON to the target interpreter." >&2
    exit 2
fi
PY_VERSION="$("$PYTHON" -c 'import sys; print("{}.{}.{}".format(*sys.version_info[:3]))')"
PY_MAJOR="${PY_VERSION%%.*}"
PY_MINOR="${PY_VERSION#*.}"
PY_MINOR="${PY_MINOR%%.*}"
if (( PY_MAJOR < 3 || (PY_MAJOR == 3 && PY_MINOR < 15) )); then
    echo "SKIP: targeted Python 3.15 grammar checks require CPython 3.15+ (running $PY_VERSION)"
    exit 0
fi
if [ ! -x "$PILER" ]; then
    echo "ERROR: $PILER is missing; run 'make native' first." >&2
    exit 2
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

for fixture in python315_unpack_comprehensions.py python315_lazy_imports.py python315_tstrings.py python315_tstrings_extended.py python315_tstrings_docstring.py python315_unicode_identifiers.py python315_source_encoding_utf8_bom.py python315_source_encoding_latin1.py python315_source_encoding_cp1252.py python315_source_encoding_import.py python315_type_syntax.py python315_starred_subscripts.py; do
    path="$ROOT/examples/$fixture"
    if ! "$PYTHON" - "$path" >/dev/null 2>&1 <<'PY'
import pathlib, sys
compile(pathlib.Path(sys.argv[1]).read_bytes(), sys.argv[1], "exec")
PY
    then
        echo "FAIL: CPython $PY_VERSION rejected valid versioned-syntax fixture $fixture" >&2
        exit 1
    fi
    if ! "$PILER" check "$path" > "$WORK/$fixture.piler.log" 2>&1; then
        echo "FAIL: PyToCp-Piler rejected valid 3.15 fixture $fixture" >&2
        cat "$WORK/$fixture.piler.log" >&2
        exit 1
    fi
    echo "PASS: $fixture parses in CPython $PY_VERSION and PyToCp-Piler"
done
if ! "$PILER" inspect "$ROOT/examples/python315_source_encoding_utf8_bom.py" > "$WORK/source_encoding_inspect.log" 2>&1; then
    echo "FAIL: inspect did not decode a UTF-8 BOM source file" >&2
    cat "$WORK/source_encoding_inspect.log" >&2
    exit 1
fi
echo "PASS: inspect decodes source-encoding preambles before lexing"

check_rejected() {
    local name="$1" expected="$2" source="$3"
    local file="$WORK/$name.py"
    printf '%b' "$source" > "$file"

    if "$PYTHON" - "$file" >/dev/null 2>&1 <<'PY'
import pathlib, sys
compile(pathlib.Path(sys.argv[1]).read_text(), sys.argv[1], "exec")
PY
    then
        echo "FAIL: CPython $PY_VERSION unexpectedly accepted $name" >&2
        exit 1
    fi
    if "$PILER" check "$file" > "$WORK/$name.piler.log" 2>&1; then
        echo "FAIL: PyToCp-Piler unexpectedly accepted $name" >&2
        cat "$WORK/$name.piler.log" >&2
        exit 1
    fi
    if ! grep -F "$expected" "$WORK/$name.piler.log" >/dev/null; then
        echo "FAIL: PyToCp-Piler rejected $name for an unexpected reason" >&2
        cat "$WORK/$name.piler.log" >&2
        exit 1
    fi
    echo "PASS: $name rejected by CPython $PY_VERSION and PyToCp-Piler"
}

check_file_rejected() {
    local name="$1" expected="$2" file="$3"
    if "$PYTHON" - "$file" >/dev/null 2>&1 <<'PY'
import pathlib, sys
compile(pathlib.Path(sys.argv[1]).read_bytes(), sys.argv[1], "exec")
PY
    then
        echo "FAIL: CPython $PY_VERSION unexpectedly accepted $name" >&2
        exit 1
    fi
    if "$PILER" check "$file" > "$WORK/$name.piler.log" 2>&1; then
        echo "FAIL: PyToCp-Piler unexpectedly accepted $name" >&2
        cat "$WORK/$name.piler.log" >&2
        exit 1
    fi
    if ! grep -F "$expected" "$WORK/$name.piler.log" >/dev/null; then
        echo "FAIL: PyToCp-Piler rejected $name for an unexpected reason" >&2
        cat "$WORK/$name.piler.log" >&2
        exit 1
    fi
    echo "PASS: $name rejected by CPython $PY_VERSION and PyToCp-Piler"
}

check_accepted() {
    local name="$1" source="$2"
    local file="$WORK/$name.py"
    printf '%b' "$source" > "$file"
    if ! "$PYTHON" - "$file" >/dev/null 2>&1 <<'PY'
import pathlib, sys
compile(pathlib.Path(sys.argv[1]).read_text(), sys.argv[1], "exec")
PY
    then
        echo "FAIL: CPython $PY_VERSION unexpectedly rejected $name" >&2
        exit 1
    fi
    if ! "$PILER" check "$file" > "$WORK/$name.piler.log" 2>&1; then
        echo "FAIL: PyToCp-Piler rejected valid $name" >&2
        cat "$WORK/$name.piler.log" >&2
        exit 1
    fi
    echo "PASS: $name accepted by CPython $PY_VERSION and PyToCp-Piler"
}

check_parsed_but_unsupported() {
    local name="$1" expected="$2" source="$3"
    local file="$WORK/$name.py"
    printf '%b' "$source" > "$file"
    if ! "$PYTHON" - "$file" >/dev/null 2>&1 <<'PY'
import pathlib, sys
compile(pathlib.Path(sys.argv[1]).read_text(), sys.argv[1], "exec")
PY
    then
        echo "FAIL: CPython $PY_VERSION rejected valid syntax in $name" >&2
        exit 1
    fi
    if "$PILER" check "$file" > "$WORK/$name.piler.log" 2>&1; then
        echo "FAIL: PyToCp-Piler unexpectedly accepted unsupported $name" >&2
        exit 1
    fi
    if ! grep -F "$expected" "$WORK/$name.piler.log" >/dev/null; then
        echo "FAIL: PyToCp-Piler rejected $name for an unexpected reason" >&2
        cat "$WORK/$name.piler.log" >&2
        exit 1
    fi
    echo "PASS: $name parses in CPython $PY_VERSION and receives the documented PyToCp-Piler limitation diagnostic"
}

# `global`/`nonlocal` are whole-code-block declarations. These cases pin
# compile-time binding, declaration order, nested-suite handling, and the
# class-suite `global` exception against the pinned CPython parser/compiler.
check_accepted global_module_read_after_declaration \
    $'global module_name\nprint(module_name)\n'
check_accepted global_declaration_in_nested_suite \
    $'def f():\n    if True:\n        global module_name\n    module_name = 2\n'
check_accepted global_after_from_import \
    $'def f():\n    from math import sin\n    global sin\n'
check_accepted nested_function_read_does_not_precede_global \
    $'def outer():\n    def inner():\n        return module_name\n    global module_name\n'
check_accepted lambda_body_read_does_not_precede_global \
    $'def f():\n    callback = lambda: module_name\n    global module_name\n'
check_accepted class_suite_global \
    $'module_name = 1\nclass C:\n    global module_name\n    attr = 2\n    module_name = attr + 3\n    after = module_name + 1\n'
check_accepted return_in_function_and_method \
    $'def f():\n    if True:\n        return 1\nclass C:\n    def method(self):\n        return 2\n'
check_accepted return_in_async_function \
    $'async def f():\n    return 1\n'
check_accepted generator_return_value \
    $'def gen():\n    yield 1\n    return 42\n'
check_accepted async_contexts_inside_async_function \
    $'async def f():\n    await 1\n    async for item in []:\n        pass\n    async with 1:\n        pass\n    callback = lambda value=await 2: value\n'
check_accepted await_in_nested_function_default_inside_async_function \
    $'async def f():\n    def inner(value=await 1):\n        return value\n'
check_accepted await_in_nested_async_function_default_inside_async_function \
    $'async def f():\n    async def inner(value=await 1):\n        return value\n'
check_accepted async_comprehension_inside_async_function \
    $'values = []\nasync def f():\n    return [value async for value in values]\n'
check_accepted async_comprehension_in_lambda_default_inside_async_function \
    $'values = []\nasync def f():\n    callback = lambda items=[value async for value in values]: items\n    return callback\n'
check_accepted async_comprehension_in_nested_function_default_inside_async_function \
    $'values = []\nasync def f():\n    def inner(items=[value async for value in values]):\n        return items\n    return inner\n'
check_accepted async_comprehension_in_decorator_inside_async_function \
    $'values = []\ndef decorator(items):\n    return items\nasync def f():\n    @decorator([value async for value in values])\n    def inner():\n        return 1\n    return inner\n'
check_accepted nested_generator_walrus_to_non_target_name \
    $'g = ((x := 1) for y in (x for x in [0]))\n'
check_accepted generator_expression_lambda_body_walrus_is_local \
    $'g = ((lambda: (x := 1)) for x in [0])\n'
check_accepted synchronous_generator_expression_awaited_outer_iterable \
    $'async def source():\n    return [1]\nasync def f():\n    return (value for value in await source())\n'
check_accepted eager_comprehension_target_shadows_global \
    $'module_name = "global"\ndef f():\n    global module_name\n    return [module_name for module_name in [1, 2]]\n'
check_accepted eager_comprehension_target_shadows_nonlocal \
    $'def outer():\n    value = "outer"\n    def inner():\n        nonlocal value\n        result = [value for value in [1, 2]]\n        return result, value\n    return inner()\n'
check_rejected walrus_rebinds_generator_expression_target \
    "assignment expression cannot rebind comprehension iteration variable 'x'" \
    $'g = (x := x for x in [1])\n'
check_rejected walrus_in_generator_expression_lambda_default \
    "assignment expression cannot rebind comprehension iteration variable 'x'" \
    $'g = (lambda value=(x := 1): value for x in [1])\n'
check_rejected walrus_in_generator_expression_iterable \
    "assignment expression cannot be used in a comprehension iterable expression" \
    $'g = (x for x in (value := [1]))\n'
check_rejected outer_comprehension_target_rebound_in_nested_generator \
    "assignment expression cannot rebind comprehension iteration variable 'x'" \
    $'g = ((x := y for y in [1]) for x in [2])\n'
check_parsed_but_unsupported async_generator_expression \
    "asynchronous generator expressions are not supported" \
    $'async def f(values):\n    return (*items async for items in values)\n'
check_parsed_but_unsupported async_generator_expression_with_deferred_await \
    "asynchronous generator expressions are not supported" \
    $'async def f(values):\n    return (await value for value in values)\n'
check_rejected await_at_module_scope \
    "'await' outside function" \
    $'await 1\n'
check_rejected await_in_synchronous_function \
    "'await' outside async function" \
    $'def f():\n    await 1\n'
check_rejected await_in_lambda_body \
    "'await' outside async function" \
    $'async def f():\n    callback = lambda: await 1\n'
check_rejected await_in_class_suite_inside_async_function \
    "'await' outside function" \
    $'async def f():\n    class C:\n        value = await 1\n'
check_rejected await_in_class_method_default_inside_async_function \
    "'await' outside function" \
    $'async def f():\n    class C:\n        def method(self, value=await 1):\n            pass\n'
check_rejected async_for_in_class_suite_inside_async_function \
    "'async for' outside async function" \
    $'async def f():\n    class C:\n        async for value in []:\n            pass\n'
check_rejected async_with_in_class_suite_inside_async_function \
    "'async with' outside async function" \
    $'async def f():\n    class C:\n        async with 1:\n            pass\n'
check_rejected async_comprehension_in_synchronous_function \
    "'async for' outside async function" \
    $'def f():\n    values = [item async for item in []]\n'
check_rejected async_comprehension_in_lambda_body_inside_async_function \
    "'async for' outside async function" \
    $'async def f():\n    callback = lambda: [item async for item in []]\n'
check_rejected async_for_at_module_scope \
    "'async for' outside async function" \
    $'async for item in []:\n    pass\n'
check_rejected async_for_in_synchronous_function \
    "'async for' outside async function" \
    $'def f():\n    async for item in []:\n        pass\n'
check_rejected async_with_at_module_scope \
    "'async with' outside async function" \
    $'async with 1:\n    pass\n'
check_rejected async_with_in_synchronous_function \
    "'async with' outside async function" \
    $'def f():\n    async with 1:\n        pass\n'
check_file_accepted_global_nonlocal() {
    local file="$ROOT/examples/global_nonlocal.py"
    if ! "$PYTHON" - "$file" >/dev/null 2>&1 <<'PY'
import pathlib, sys
compile(pathlib.Path(sys.argv[1]).read_text(), sys.argv[1], "exec")
PY
    then
        echo "FAIL: CPython $PY_VERSION rejected examples/global_nonlocal.py" >&2
        exit 1
    fi
    if ! "$PILER" check "$file" > "$WORK/global_nonlocal.piler.log" 2>&1; then
        echo "FAIL: PyToCp-Piler rejected examples/global_nonlocal.py" >&2
        cat "$WORK/global_nonlocal.piler.log" >&2
        exit 1
    fi
    echo "PASS: nested nonlocal and class-suite global runtime fixture parses in CPython $PY_VERSION and PyToCp-Piler"
}
check_file_accepted_global_nonlocal

check_rejected global_use_in_nested_suite_before_declaration \
    "used prior to global declaration" \
    $'def f():\n    if True:\n        print(module_name)\n    global module_name\n'
check_rejected global_assignment_in_nested_suite_before_declaration \
    "assigned to before global declaration" \
    $'def f():\n    if True:\n        module_name = 1\n    global module_name\n'
check_rejected global_parameter_conflict \
    "parameter and global" \
    $'def f(module_name):\n    global module_name\n'
check_rejected nonlocal_parameter_conflict \
    "parameter and nonlocal" \
    $'def outer():\n    module_name = 1\n    def inner(module_name):\n        nonlocal module_name\n'
check_rejected global_nonlocal_conflict \
    "nonlocal and global" \
    $'def outer():\n    module_name = 1\n    def inner():\n        nonlocal module_name\n        global module_name\n'
check_rejected nonlocal_at_module_scope \
    "'nonlocal' declaration not allowed at module level" \
    $'nonlocal module_name\n'
check_rejected nonlocal_without_enclosing_function_binding \
    "no binding for nonlocal 'module_name' found" \
    $'def f():\n    nonlocal module_name\n'
check_rejected nonlocal_does_not_bind_to_class_namespace \
    "no binding for nonlocal 'module_name' found" \
    $'class C:\n    module_name = 1\n    def f():\n        nonlocal module_name\n'
check_rejected global_annotated_name \
    "annotated name 'module_name' can't be global" \
    $'def f():\n    module_name: int = 1\n    global module_name\n'
check_rejected nonlocal_annotated_name \
    "annotated name 'module_name' can't be nonlocal" \
    $'def outer():\n    module_name = 1\n    def inner():\n        module_name: int = 2\n        nonlocal module_name\n'
check_rejected lambda_default_read_precedes_global \
    "used prior to global declaration" \
    $'def f():\n    callback = lambda arg=module_name: 1\n    global module_name\n'
check_rejected class_global_use_precedes_declaration \
    "used prior to global declaration" \
    $'class C:\n    attr = module_name\n    global module_name\n'
check_rejected class_global_assignment_precedes_declaration \
    "assigned to before global declaration" \
    $'class C:\n    module_name = 1\n    global module_name\n'
check_rejected return_at_module_scope \
    "'return' outside function" \
    $'return 1\n'
check_rejected return_in_module_control_suite \
    "'return' outside function" \
    $'if True:\n    return None\n'
check_rejected return_in_class_suite \
    "'return' outside function" \
    $'class C:\n    return 1\n'
check_rejected valued_return_in_async_generator \
    "'return' with value in async generator" \
    $'async def gen():\n    yield 1\n    return 2\n'

printf '\357\273\277# coding: latin-1\nx = 1\n' > "$WORK/utf8_bom_conflicting_cookie.py"
check_file_rejected utf8_bom_conflicting_cookie "encoding problem" "$WORK/utf8_bom_conflicting_cookie.py"
printf '# coding: ascii\nvalue = "\351"\n' > "$WORK/ascii_cookie_non_ascii.py"
check_file_rejected ascii_cookie_non_ascii "declared ASCII encoding" "$WORK/ascii_cookie_non_ascii.py"

check_rejected type_annotation_missing_expression \
    "expected a type expression after annotation marker" \
    $'value: = 1\n'
check_rejected parameter_annotation_missing_expression \
    "expected a type expression after annotation marker" \
    $'def f(value: ): pass\n'
check_rejected await_in_annotation_even_inside_async_function \
    "await expression cannot be used within an annotation" \
    $'async def f(value: await 1): pass\n'
check_rejected await_in_type_alias_even_inside_async_function \
    "await expression cannot be used within a type alias" \
    $'async def f():\n    type Alias = await 1\n'
check_rejected await_in_typevar_bound_even_inside_async_function \
    "await expression cannot be used within a TypeVar bound" \
    $'async def f[T: await 1](): pass\n'
check_rejected await_in_typevar_default_even_inside_async_function \
    "await expression cannot be used within a TypeVar default" \
    $'async def f[T=await 1](): pass\n'
check_rejected yield_in_annotation \
    "yield expression cannot be used within an annotation" \
    $'def f(value: (yield 1)): pass\n'
check_rejected yield_in_type_alias \
    "yield expression cannot be used within a type alias" \
    $'type Alias = (yield 1)\n'
check_rejected async_comprehension_in_type_alias \
    "asynchronous comprehension outside of an asynchronous function" \
    $'async def f():\n    type Alias = [value async for value in values]\n'
check_rejected async_comprehension_in_annotation_even_inside_async_function \
    "asynchronous comprehension outside of an asynchronous function" \
    $'async def f():\n    value: [item async for item in values]\n'
check_rejected async_comprehension_in_typevar_bound \
    "asynchronous comprehension outside of an asynchronous function" \
    $'async def f[T: [item async for item in values]]():\n    pass\n'
check_rejected async_comprehension_in_typevar_default \
    "asynchronous comprehension outside of an asynchronous function" \
    $'async def f[T = [item async for item in values]]():\n    pass\n'
check_rejected async_comprehension_in_typesvartuple_default \
    "asynchronous comprehension outside of an asynchronous function" \
    $'async def f[*Ts = [item async for item in values]]():\n    pass\n'
check_rejected async_comprehension_in_paramspec_default \
    "asynchronous comprehension outside of an asynchronous function" \
    $'async def f[**P = [item async for item in values]]():\n    pass\n'
check_rejected yield_in_typevar_bound \
    "yield expression cannot be used within a TypeVar bound" \
    $'def f[T: (yield 1)](): pass\n'
check_rejected yield_in_typevar_default \
    "yield expression cannot be used within a TypeVar default" \
    $'def f[T=(yield 1)](): pass\n'
check_rejected await_in_typesvartuple_default \
    "await expression cannot be used within a TypeVarTuple default" \
    $'def f[*Ts=await 1](): pass\n'
check_rejected yield_in_typesvartuple_default \
    "yield expression cannot be used within a TypeVarTuple default" \
    $'def f[*Ts=(yield 1)](): pass\n'
check_rejected await_in_paramspec_default \
    "await expression cannot be used within a ParamSpec default" \
    $'def f[**P=await 1](): pass\n'
check_rejected yield_in_paramspec_default \
    "yield expression cannot be used within a ParamSpec default" \
    $'def f[**P=(yield 1)](): pass\n'
check_rejected generic_type_parameter_list_empty \
    "type parameter list cannot be empty" \
    $'def f[](): pass\n'
check_rejected generic_type_parameter_duplicate \
    "duplicate type parameter 'T'" \
    $'def f[T, T](): pass\n'
check_rejected generic_type_parameter_bad_bound \
    "cannot use bound with TypeVarTuple" \
    $'def f[*Ts: int](): pass\n'
check_rejected generic_type_parameter_default_order \
    "non-default type parameter 'U' follows default type parameter" \
    $'def f[T = int, U](): pass\n'
check_rejected starred_subscript_double_star \
    "double-starred expression is not allowed in a subscript" \
    $'value = container[**indices]\n'
check_rejected starred_subscript_slice_bound \
    "starred expression cannot be used as a slice bound" \
    $'value = container[*indices:3]\n'
check_rejected subscript_empty_index \
    "empty subscript is not allowed" \
    $'value = container[]\n'
check_rejected subscript_missing_index_item \
    "expected a subscript index or slice" \
    $'value = container[1,,2]\n'
check_rejected nested_call_assignment_target \
    "unexpected '=' at end of statement" \
    $'value, factory() = [1, 2]\n'
check_rejected break_outside_loop \
    "'break' outside loop" \
    $'break\n'
check_rejected continue_outside_loop \
    "'continue' not properly in loop" \
    $'continue\n'
check_rejected break_in_loop_else \
    "'break' outside loop" \
    $'for value in []:\n    pass\nelse:\n    break\n'
check_rejected continue_in_loop_else \
    "'continue' not properly in loop" \
    $'for value in []:\n    pass\nelse:\n    continue\n'
check_rejected break_in_finally_outside_loop \
    "'break' outside loop" \
    $'try:\n    pass\nfinally:\n    break\n'
check_rejected continue_in_finally_outside_loop \
    "'continue' not properly in loop" \
    $'try:\n    pass\nfinally:\n    continue\n'
check_rejected break_in_nested_function \
    "'break' outside loop" \
    $'for value in []:\n    def nested():\n        break\n'
check_rejected continue_in_nested_class \
    "'continue' not properly in loop" \
    $'for value in []:\n    class Nested:\n        continue\n'

check_rejected lazy_in_function \
    "lazy import not allowed inside functions" \
    $'def f():\n    lazy import builtins\n'
check_rejected lazy_in_class \
    "lazy import not allowed inside classes" \
    $'class C:\n    lazy import builtins\n'
check_rejected lazy_in_try \
    "lazy import not allowed inside try/except blocks" \
    $'try:\n    lazy import builtins\nexcept Exception:\n    pass\n'
check_rejected lazy_star_import \
    "lazy from ... import * is not allowed" \
    $'lazy from builtins import *\n'
check_rejected lazy_future_import \
    "lazy from __future__ import is not allowed" \
    $'lazy from __future__ import annotations\n'
check_rejected double_star_generator_expression \
    "cannot use dict unpacking in a generator expression" \
    $'sum(**mapping for mapping in mappings)\n'
check_rejected tstring_unterminated \
    "unterminated t-string literal" \
    $'value = t"unterminated\n'
check_rejected tstring_unmatched_open_brace \
    "t-string: unmatched '{'" \
    $'value = t"{"\n'
check_rejected tstring_unmatched_close_brace \
    "t-string: single '}' is not allowed" \
    $'value = t"}"\n'
check_rejected tstring_empty_interpolation \
    "valid expression required before '}'" \
    $'value = t"{}"\n'
check_rejected tstring_empty_before_equals \
    "valid expression required before '='" \
    $'value = t"{=}"\n'
check_rejected tstring_empty_before_bang \
    "valid expression required before '!'" \
    $'value = t"{!}"\n'
check_rejected tstring_empty_before_colon \
    "valid expression required before ':'" \
    $'value = t"{:}"\n'
check_rejected tstring_missing_conversion \
    "missing conversion character" \
    $'value = t"{name!}"\n'
check_rejected tstring_bad_conversion \
    "invalid conversion character 'z'" \
    $'value = t"{name!z}"\n'
check_rejected tstring_conversion_trailing_text \
    "invalid conversion character" \
    $'value = t"{name!r extra}"\n'
check_rejected tstring_missing_format_close \
    "t-string:" \
    $'value = t"{name:>4"\n'
check_rejected tstring_mixed_literal_concatenation \
    "cannot mix t-string literals with string or bytes literals" \
    $'value = t"{name}" "plain"\n'
check_rejected tstring_mixed_literal_concatenation_reverse \
    "cannot mix t-string literals with string or bytes literals" \
    $'value = "plain" t"{name}"\n'
check_rejected tstring_mixed_fstring_concatenation \
    "cannot mix t-string literals with string or bytes literals" \
    $'value = f"{name}" t"{name}"\n'
check_rejected tstring_unparenthesized_lambda \
    "lambda expressions are not allowed without parentheses" \
    $'value = t"{lambda: 1}"\n'
check_rejected tstring_semicolon_in_expression \
    "invalid expression" \
    $'value = t"{name; other}"\n'
check_rejected unicode_emoji_not_identifier_start \
    "unexpected character U+1F600" \
    $'value = 😀\n'
check_rejected unicode_combining_mark_not_identifier_start \
    "unexpected character U+0301" \
    $'value = ́\n'
check_rejected unicode_identifier_nfkc_reserved_constant \
    "identifier normalizes to reserved constant 'True'" \
    $'Ｔｒｕｅ = 1\n'
check_rejected unicode_identifier_error_column \
    "unexpected character U+1F600" \
    $'变量 = 1 + 😀\n'
if ! grep -F ":1:10: error:" "$WORK/unicode_identifier_error_column.piler.log" >/dev/null; then
    echo "FAIL: Unicode diagnostic column is not measured in code points" >&2
    cat "$WORK/unicode_identifier_error_column.piler.log" >&2
    exit 1
fi
if ! "$PYTHON" - "$WORK/unicode_identifier_error_column.py" >/dev/null 2>&1 <<'PY'
import pathlib, sys
try:
    compile(pathlib.Path(sys.argv[1]).read_text(), sys.argv[1], "exec")
except SyntaxError as error:
    if (error.lineno, error.offset) != (1, 10):
        raise SystemExit(f"unexpected CPython location {(error.lineno, error.offset)}")
else:
    raise SystemExit("CPython unexpectedly accepted malformed Unicode source")
PY
then
    echo "FAIL: CPython Unicode diagnostic column did not match the pinned code-point offset" >&2
    exit 1
fi
echo "PASS: Unicode syntax diagnostic locations match CPython code-point columns"

# Relative imports are valid CPython syntax (including with PEP 810's lazy
# prefix), but this compiler's flat module model cannot resolve packages.
# Confirm the Piler reaches that explicit module-layout diagnostic rather
# than rejecting the valid form in its parser.
relative_file="$WORK/lazy_relative_import.py"
printf '%s\n' 'lazy from ..subpackage import name' > "$relative_file"
if ! "$PYTHON" - "$relative_file" >/dev/null 2>&1 <<'PY'
import pathlib, sys
compile(pathlib.Path(sys.argv[1]).read_text(), sys.argv[1], "exec")
PY
then
    echo "FAIL: CPython $PY_VERSION rejected a valid relative lazy import" >&2
    exit 1
fi
if "$PILER" check "$relative_file" > "$WORK/lazy_relative_import.piler.log" 2>&1; then
    echo "FAIL: PyToCp-Piler unexpectedly resolved an unsupported package import" >&2
    exit 1
fi
if ! grep -F "dotted/package imports are not supported" "$WORK/lazy_relative_import.piler.log" >/dev/null; then
    echo "FAIL: valid relative import did not pass parsing before the module-layout diagnostic" >&2
    cat "$WORK/lazy_relative_import.piler.log" >&2
    exit 1
fi
echo "PASS: relative lazy import parses; package resolution is rejected explicitly"

echo "CPython 3.15 grammar checks passed."
