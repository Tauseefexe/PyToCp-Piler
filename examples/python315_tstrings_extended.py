# Broader t-string syntax/runtime differential fixture for the pinned 3.15 oracle.
name = "Zoë"
value = 12
width = 5
mapping = {"key": "quoted"}

# PEP 701 same-quote nesting, dictionary/tuple expressions, and metadata.
same_quote = t"{mapping["key"]}"
print(same_quote.strings)
print(same_quote.interpolations)
print(same_quote.interpolations[0].value)

exprs = t"{value, width} | {mapping["key"]!r}"
print(exprs.strings)
print(exprs.interpolations)
print(f"{value, width}")

# annotated_rhs includes walrus, starred tuple and generator expressions;
# parenthesized lambdas and nested f/t-strings are also valid field values.
walrus = t"{(bound := value + 1)}"
lambda_value = t"{(lambda n: n + 1)(value)}"
generated = t"{sum(n for n in (1, 2, 3))}"
starred = t"{* (1, 2), 4}"
nested_f = t"{f'inner {value}'}"
nested_t = t"{t'{name}'}"
nested_t_same_quote = t"{t"{name}"}"
nested_triple = t"{"""line one
line two"""}"
print(bound, walrus.interpolations)
print(lambda_value.interpolations)
print(generated.interpolations)
print(starred.interpolations)
print(nested_f.interpolations)
print(nested_t.interpolations)
print(nested_t_same_quote.interpolations)
print(nested_triple.interpolations)

# Conversion is metadata on a t-string interpolation; it does not stringify
# or otherwise replace the captured value.
conversions = t"{name!s}|{name!r}|{name!a}"
print(conversions.strings)
print(conversions.interpolations)
print(conversions.interpolations[0].value)

# Debug text, whitespace, and dynamic format-spec evaluation.
debug = t"{  value = :0>{width}}"
print(debug.strings)
print(debug.interpolations)
print(debug.interpolations[0].expression)
print(debug.interpolations[0].format_spec)

# Literal escaping and raw/triple-quoted t-strings.
escaped = t"{{brace}} \\{value}"
print(escaped.strings)
print(escaped.interpolations)
escapes = t"hex:\x41 greek:\u03a9 emoji:\U0001f642 octal:\101"
print(escapes.strings)
raw = rt"raw\\n {name}"
print(raw.strings)
print(raw.interpolations)
uppercase = T"upper {name}"
raw_uppercase = TR"upper\\n {name}"
print(uppercase.strings, uppercase.interpolations)
print(raw_uppercase.strings, raw_uppercase.interpolations)
triple = t"""first line
{mapping["key"]!r}
last line"""
print(triple.strings)
print(triple.interpolations)
commented = t"""{(
value # braces } and quotes " are comment text
)}"""
print(commented.strings)
print(commented.interpolations)
multiline_spec = t"""{value:>
{width}}"""
commented_spec = t"""{value:>{width # comment contains } and !r
}}"""
debug_commented = t"""{value # comment contains } and =
=}"""
print(multiline_spec.interpolations)
print(commented_spec.interpolations)
print(debug_commented.strings)
print(debug_commented.interpolations)

# Adjacent literal concatenation and runtime Template concatenation.
adjacent = t"left" t" + {value}" t""
combined = t"A {name}" + t" / {value} Z"
print(adjacent.strings)
print(adjacent.interpolations)
print(combined.strings)
print(combined.interpolations)

# Each field and nested format expression should be evaluated once, in order.
trace = []
def get_value():
    trace.append("value")
    return value

def get_width():
    trace.append("width")
    return width

ordered = t"{get_value():>{get_width()}}"
print(trace)
print(ordered.interpolations)

# Empty and literal-only templates retain the alternating-segment invariant.
empty = t""
literal = t"plain text"
print(empty.strings, empty.interpolations)
print(literal.strings, literal.interpolations)
