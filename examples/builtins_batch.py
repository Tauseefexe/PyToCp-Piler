print(any(x > 10 for x in [1, 5, 20]))
print(all(x > 0 for x in [1, 2, 3]))
print(any([]), all([]))

print(list(enumerate(["a", "b", "c"])))
print(list(enumerate(["a", "b", "c"], start=5)))

print(list(zip([1, 2, 3], [4, 5, 6])))
print(list(zip([1, 2], [3, 4, 5], [6, 7])))

print(list(reversed([1, 2, 3])))
print(list(reversed("hello")))

print(round(3.14159))
print(round(2.5), round(3.5), round(-2.5))
print(round(2.675, 2))
print(round(1234.5678, -2))

print(divmod(17, 5))
print(divmod(-17, 5))

print(pow(2, 10))
print(pow(2, 10, 1000))
print(pow(2, -1, 5))

print(chr(65), chr(97), chr(0x1F600))
print(ord('A'), ord('a'))

print(repr("hi"), repr([1, 2]), repr(3.14))
print(bin(10), bin(-10))
print(hex(255), hex(-255))
print(oct(8), oct(-8))

print(hash(5) == hash(5))
print(hash("abc") == hash("abc"))
