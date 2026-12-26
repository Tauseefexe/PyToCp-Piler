# Focused Python 3.14+ t-string / TemplateStr differential fixture.
name = "Python"
value = 7
width = 4

t = t"Hello, {name}! {value!r:0>{width}}"
print(type(t).__name__)
print(t.strings)
print(t.interpolations)
print(t.interpolations[0].value)
print(t.interpolations[0].expression)
print(t.interpolations[0].conversion)
print(t.interpolations[0].format_spec)
print(t)
print(f"{value:0>{width}}")

debug = t"{name=}; {value = }"
print(debug.strings)
print(debug.interpolations)

raw = rt"{name}\\n"
print(raw.strings)
print(raw.interpolations[0].expression)

joined = t"left " t"{name}" + t" right"
print(joined.strings)
print(joined.interpolations[0].value)

escaped = t"line\nend"
print(escaped.strings)
