class MyError(Exception):
    pass

e1 = ValueError("hello")
print(repr(e1), e1.args)

errs = [ValueError("a"), TypeError("b"), MyError("c")]
for x in errs:
    print(repr(x))

print(isinstance(e1, ValueError))
print(isinstance(e1, (ValueError, TypeError)))
print(isinstance(e1, TypeError))

m = MyError("custom")
print(isinstance(m, MyError))
print(isinstance(m, Exception))

try:
    raise m
except MyError as caught:
    print("caught:", repr(caught))
