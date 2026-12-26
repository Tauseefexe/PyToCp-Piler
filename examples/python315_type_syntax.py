def identity[T](value: T) -> T:
    return value


def fallback[T = int](value: T = 7) -> T:
    return value


class Box[T]:
    def __init__(self, value: T) -> None:
        self.value = value

    def get(self) -> T:
        return self.value


def accepts_nested(value: dict[str, list[int]], flag: bool | None = None) -> int | None:
    if flag is None:
        return None
    return len(value.get("items", []))


def variadic[*Ts, **P](value: int) -> int:
    return value


def defaulted_variadic[*Ts = *tuple[int, ...]](value: int) -> int:
    return value


type Alias[T] = tuple[T, ...]

print(identity(13))
print(fallback())
print(Box("generic").get())
print(accepts_nested({"items": [1, 2, 3]}, True))
print(variadic(29))
print(defaulted_variadic(31))
print(Alias)
