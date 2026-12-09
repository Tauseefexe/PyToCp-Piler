"""Module-level docstring - a bare string-literal statement, evaluated and
discarded just like CPython does at runtime (no __doc__ attribute support
yet, but it's otherwise a complete no-op, matching real behavior)."""

s1 = '''hello
world'''
print(s1)

s2 = """a "quoted" word
and more"""
print(s2)

s3 = '''it's a triple-quoted string, so the embedded apostrophe is fine'''
print(s3)


def greet(name):
    """Docstring for a function - also just a discarded expression
    statement at the top of the function body."""
    return f"Hello, {name}!"


print(greet("World"))

multiline = """line1
line2
line3"""
print(multiline)
print(len(multiline))

empty = ''''''
print(repr(empty))

x = 5
interpolated = f"""value is {x}
on another line"""
print(interpolated)
