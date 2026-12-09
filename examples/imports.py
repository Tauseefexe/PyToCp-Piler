import import_helper
import import_helper as ih
from import_helper import square, greet as say_hello
from import_helper import PI

print(import_helper.square(4))
print(ih.greet("Max"))
print(square(5))
print(say_hello("World"))
print(PI)

c = import_helper.Counter(10)
print(c.increment())
print(c.increment())
