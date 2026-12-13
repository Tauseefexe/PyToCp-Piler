# A binding may shadow the Python 3 builtin name `print` just like any
# other identifier; this fixture intentionally emits no output afterwards.
print = "ordinary variable"
assert print == "ordinary variable"

def echo(print):
    return print

assert echo(print) == "ordinary variable"

def nested_print_name():
    def print(value):
        return value + 1
    return print(41)

assert nested_print_name() == 42
