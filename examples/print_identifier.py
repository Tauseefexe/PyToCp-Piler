# Python 3's `print` is an ordinary identifier, not a hard keyword.
import sys

saved_print = print

class PrintName:
    print = "class attribute"

def call_with_shadowed_print(print):
    return print("parameter")

assert call_with_shadowed_print(lambda text: text.upper()) == "PARAMETER"

def read_local_print_binding():
    print = "local variable"
    return print

assert read_local_print_binding() == "local variable"

def make_nested_print_function():
    def print(value):
        return value + "!"
    return print

assert make_nested_print_function()("nested function") == "nested function!"
saved_print("attribute:", PrintName().print)

def spread_print(*args, **kwargs):
    print(*args, **kwargs)

spread_print("spread", "works", sep="|", end="!\n")

legacy_prefix = u"legacy"
uppercase_prefix = U"unicode"
adjacent_prefix = u"adjacent " "strings"
saved_print(legacy_prefix, uppercase_prefix, adjacent_prefix)
print("to stderr", file=sys.stderr)
