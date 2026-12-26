# CPython 3.15.2 identifier lexing, NFKC normalization, and generated bindings.
变量 = 7
Δ = 2
𐐀 = 17
print(变量, Δ, 𐐀)

# Python normalizes identifier spellings with NFKC for binding/resolution.
café = 10
café = 11
print(café, café)
K = "kelvin"
print(K)
K = "overwritten"
print(K)
ﬁ = 3
print(fi)

# Hard keywords are recognized by their source spelling before NAME NFKC.
ｉｆ = 12
ｃｌａｓｓ = 13
ｍａｔｃｈ = 14
ｃａｓｅ = 15
ｔｙｐｅ = 16
print(ｉｆ, ｃｌａｓｓ, ｍａｔｃｈ, ｃａｓｅ, ｔｙｐｅ)

def 加法(左, 右=2):
    return 左 + 右

print(加法(4, 右=5))
取整 = lambda 数: 数 + 1
print(取整(8))

match 23:
    case 捕获:
        print(捕获)

class Box:
    pass

box = Box()
box.值 = 19
print(box.值)

# Unicode code points in identifiers survive nested formatted expressions.
t = t"{变量 + Δ}"
print(t.interpolations[0].value)
