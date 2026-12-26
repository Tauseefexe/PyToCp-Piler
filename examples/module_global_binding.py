# Module storage is hoisted in generated C++, but Python binds each global
# only when its assignment or definition statement executes. Reads before
# that point (and after `del`) must raise NameError rather than seeing the
# generated storage's default value.

def read_late_value():
    return late_value


try:
    print(late_value)
except NameError as error:
    print("module read:", type(error).__name__, str(error))

try:
    del late_value
except NameError as error:
    print("early delete:", type(error).__name__, str(error))

try:
    read_late_value()
except NameError as error:
    print("function read:", type(error).__name__, str(error))

late_value = 41
print("bound:", late_value, read_late_value())


def read_created_global():
    global created_global
    return created_global


try:
    read_created_global()
except NameError as error:
    print("declared global read:", type(error).__name__, str(error))


def bind_created_global():
    global created_global
    created_global = 52


bind_created_global()
print("global write:", created_global)

def delete_late_value():
    global late_value
    del late_value


delete_late_value()
try:
    print(late_value)
except NameError as error:
    print("after global del:", type(error).__name__, str(error))

late_value = 63
print("rebound:", late_value)

module_deleted = "temporary"
del module_deleted
try:
    print(module_deleted)
except NameError as error:
    print("after module del:", type(error).__name__, str(error))
