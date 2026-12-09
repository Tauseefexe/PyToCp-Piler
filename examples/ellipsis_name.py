# Bare `Ellipsis` name resolution - real Python treats a direct name
# reference and the `...` literal token as two completely interchangeable
# spellings of the exact same singleton value.
print(Ellipsis)
x = Ellipsis
print(x is ...)
print(type(Ellipsis).__name__)
print(Ellipsis == ...)


def stub():
    ...


print(stub())


class Proto:
    def method(self) -> int: ...


print(Proto().method())
