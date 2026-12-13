# Real custom exception subclasses: constructor methods, instance state,
# custom string/repr methods, inherited behavior, and raised/caught values.

class RequestError(Exception):
    category = "request"
    __match_args__ = ("code", "message")

    def __init__(self, code, message, prefix="REQ"):
        self.code = code
        self.message = message
        self.prefix = prefix
        super().__init__(message)

    def __str__(self):
        return f"{self.prefix}-{self.code}: {self.message}"

    def __repr__(self):
        return f"RequestError({self.code!r}, {self.message!r}, prefix={self.prefix!r})"

    def label(self):
        return f"{self.category}:{self.code}"

    @property
    def status(self):
        return self.code

    @status.setter
    def status(self, value):
        self.code = value


class MissingError(RequestError):
    def label(self):
        return "missing:" + super().label()


class NetworkError(Exception):
    def __init__(self, host):
        self.host = host

    def __str__(self):
        return "network down at " + self.host


class LeftError(Exception):
    pass


class RightError(Exception):
    pass


class BothError(LeftError, RightError):
    pass


class FatalError(BaseException):
    pass


class InvalidValue(ValueError):
    pass


class WrappedError(Exception):
    def __str__(self):
        return "wrapped<" + super().__str__() + ">"


class LazyStringError(Exception):
    def __str__(self):
        print("__str__ called")
        return "lazy"


obj = RequestError(404, "not found", prefix="HTTP")
print(obj.args)
print(str(obj))
print(repr(obj))
print(obj.code, obj.message, obj.prefix, obj.category, obj.label())
print(type(obj).__name__, type(obj) is RequestError, RequestError.__name__)
print(isinstance(obj, RequestError), isinstance(obj, Exception), isinstance(obj, ValueError))
print(vars(obj), obj.__dict__)
print(obj.status)
RequestErrorType = RequestError
alias_obj = RequestErrorType(401, "unauthorized", prefix="ALIAS")
ValueErrorType = ValueError
print(str(alias_obj), ValueErrorType("alias-built-in").args)
match obj:
    case RequestError(404, "not found"):
        print("matched class pattern", obj.label())
    case _:
        print("missed class pattern")
obj.status = 405
print("property setter", obj.code, obj.status)

try:
    raise MissingError(410, "gone", prefix="HTTP")
except MissingError as caught:
    print(str(caught), caught.args, caught.code, caught.label())
    print(isinstance(caught, RequestError), isinstance(caught, Exception))
    saved = caught

try:
    raise saved
except RequestError as reraised:
    print("reraised", str(reraised), reraised.code, reraised.label())

net = NetworkError(host="example.test")
print(str(net), net.host, net.args)

try:
    raise BothError("both")
except RightError as either:
    print("multiple", isinstance(either, LeftError), isinstance(either, RightError), str(either))

try:
    raise FatalError("fatal")
except Exception:
    print("wrongly caught by Exception")
except BaseException as fatal:
    print("base only", isinstance(fatal, Exception), isinstance(fatal, BaseException), str(fatal))

try:
    raise InvalidValue("not a number")
except ValueError as value_error:
    print("builtin ancestor", type(value_error).__name__, isinstance(value_error, ValueError), value_error.args)

print(str(WrappedError("hello")))

try:
    raise ValueError("inner")
except ValueError:
    try:
        raise RequestError(503, "unavailable", prefix="HTTP") from None
    except RequestError as suppressed:
        print("from-none", suppressed.__cause__, type(suppressed.__context__).__name__, suppressed.__suppress_context__)
        saved_suppressed = suppressed

try:
    raise saved_suppressed
except RequestError as preserved:
    print("preserved", preserved.__cause__, type(preserved.__context__).__name__, preserved.__suppress_context__, str(preserved))

try:
    raise LazyStringError()
except LazyStringError:
    print("caught without stringifying")

try:
    raise RequestError(409, "stale", prefix="MUT")
except RequestError as mutable:
    mutable.args = ("updated",)
    try:
        1 / 0
    except ZeroDivisionError as nested:
        print("mutated context args", nested.__context__.args, nested.__context__.code)
