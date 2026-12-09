# Arbitrary-precision integer ("bignum") coverage - a real CPython
# differential test (unlike examples/known_limitations/*), since this
# engine now represents an out-of-int64-range `int` as a real
# arbitrary-precision pyrt::BigInt, exactly like CPython's own `int`.
# Every value here is expected to be BYTE-IDENTICAL to real Python's
# output - see DOCUMENTATION.md's bignum section for the implementation
# notes and the one remaining disclosed narrowing (a purely native-typed
# local variable's own `+`/`-` accumulation, which still raises
# OverflowError rather than promoting - covered separately in
# examples/known_limitations/integer_overflow_fastpath_sanity.py).

# --- compile-time-constant literal expressions (folded exactly, no
#     runtime cost either way) ---
print(2 ** 100)
print(2 ** 63)
print(2 ** 64)
print(2 ** 128)
print(10 ** 20)
print(10 ** 50)
print(1 << 100)
print(-(1 << 100))
print(9223372036854775807 + 1)
print(-9223372036854775808 - 1)
print(5000000000 * 5000000000)
print(-(-9223372036854775807 - 1))
print(123456789012345678901234567890)
print(-123456789012345678901234567890)
print(0xFFFFFFFFFFFFFFFF)
print(0xFFFFFFFFFFFFFFFFFFFF)

# --- runtime-computed bignums (via the dynamic/boxed path - ordinary
#     function parameters/returns, which this engine always represents
#     as pyrt::Val, so they get full, correct, transparent promotion) ---
def two_pow(n):
    x = 1
    for _ in range(n):
        x = x * 2
    return x

def factorial(n):
    result = 1
    for i in range(1, n + 1):
        result = result * i
    return result

print(two_pow(100))
print(two_pow(64))
print(factorial(25))
print(factorial(30))

big = 2 ** 100
print(big + 1)
print(big - 1)
print(big * 2)
print(big * big)
print(big // 3)
print(big % 7)
print(-big)
print(abs(-big))
print(big == 2 ** 100)
print(big != 2 ** 100 + 1)
print(big > 2 ** 99)
print(big < 2 ** 101)
print(big >= 2 ** 100)
print(big <= 2 ** 100)
print(str(big))
print(repr(big))
print(float(big))
print(big + 1.5)
print(1.5 + big)
print(bool(big))
print(bool(0 * big))

# --- formatting ---
print(f"{big}")
print(f"{big:,}")
print("%d" % big)
print(format(big, "d"))
print(bin(2 ** 70))
print(hex(2 ** 70))
print(oct(2 ** 70))
print(f"{255:x}", f"{2**70:x}")
print(f"{255:o}", f"{2**70:o}")
print(f"{255:b}", f"{2**70:b}")

# --- containers / hashing ---
d = {2 ** 100: "big", 1: "small"}
print(d[2 ** 100])
s = {2 ** 100, 2 ** 100, 5}
print(len(s))
print(hash(2 ** 100) == hash(2 ** 100))
print(sorted([2 ** 100, 1, 2 ** 99, -(2 ** 100)]))

# --- bitwise ops on bignums ---
print((2 ** 100) << 3)
print((2 ** 100) >> 3)
print((2 ** 100) & (2 ** 99))
print((2 ** 100) | 1)
print((2 ** 100) ^ 1)
print(~(2 ** 100))
print((-(2 ** 100)) & 0xFF)

# --- conversions ---
print(int("123456789012345678901234567890"))
print(int("-123456789012345678901234567890"))
print(type(2 ** 100) is int)
print(isinstance(2 ** 100, int))

# --- min/max/sum over a bignum-containing list ---
nums = [2 ** 100, 2 ** 99, 2 ** 101, 5]
print(min(nums))
print(max(nums))
print(sum(nums))

# --- recursive function naturally producing a bignum result ---
def fact_rec(n):
    if n <= 1:
        return 1
    return n * fact_rec(n - 1)

print(fact_rec(25))
print(fact_rec(50))
