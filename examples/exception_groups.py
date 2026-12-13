def risky(n):
    if n < 0:
        raise ValueError(f"negative: {n}")
    if n == 0:
        raise ZeroDivisionError("zero")
    return 100 / n


try:
    risky(-5)
except* ValueError as eg:
    print("value error group:", eg)
    print("message:", eg.message)
    print("count:", len(eg.exceptions))
    for e in eg.exceptions:
        print(" -", repr(e))
except* ZeroDivisionError as eg:
    print("should not reach here")

try:
    risky(0)
except* ValueError as eg:
    print("should not reach here either")
except* ZeroDivisionError as eg:
    print("zero div group:", eg)

print(risky(10))
