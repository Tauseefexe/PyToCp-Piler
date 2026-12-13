import re

# basic match/search
m = re.match(r"\d+", "123abc")
print(m.group())
print(m.span())

m2 = re.search(r"[a-z]+", "123abc456")
print(m2.group(), m2.start(), m2.end())

print(re.match(r"\d+", "abc123"))

# fullmatch
print(re.fullmatch(r"\d+", "12345") is not None)
print(re.fullmatch(r"\d+", "12345a") is None)

# findall
print(re.findall(r"\d+", "a1 b22 c333"))
print(re.findall(r"(\w)(\d+)", "a1 b22 c333"))

# finditer
for m in re.finditer(r"\d+", "a1 b22 c333"):
    print(m.group(), m.span())

# groups / named groups
m3 = re.match(r"(?P<year>\d{4})-(?P<month>\d{2})-(?P<day>\d{2})", "2024-06-15")
print(m3.group("year"), m3.group("month"), m3.group("day"))
print(m3.groupdict())
print(m3.groups())

# sub / subn
print(re.sub(r"\d+", "#", "a1 b22 c333"))
print(re.subn(r"\d+", "#", "a1 b22 c333"))
print(re.sub(r"(\w)(\d+)", r"\2\1", "a1 b22 c333"))
print(re.sub(r"\d+", lambda m: str(int(m.group()) * 2), "a1 b22 c333"))

# split
print(re.split(r"\s+", "a  b   c"))
print(re.split(r"(\s+)", "a  b   c"))

# compile + flags
p = re.compile(r"hello", re.IGNORECASE)
print(p.match("HELLO WORLD") is not None)
print(p.findall("Hello hello HELLO"))

p2 = re.compile(r"^abc", re.MULTILINE)
print(p2.findall("abc\nxabc\nabc"))

# escape
print(re.escape("a.b*c+d"))

# dotall
print(re.match(r"a.b", "a\nb") is None)
print(re.match(r"a.b", "a\nb", re.DOTALL) is not None)
