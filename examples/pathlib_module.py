from pathlib import Path

# Best-effort pre-clean so re-running this test (e.g. after an earlier
# aborted/crashed run left stale files behind) is idempotent either way.
for leftover in (
    Path("/tmp/max_pathlib_test/sub/hello.txt"),
    Path("/tmp/max_pathlib_test/data.json"),
):
    leftover.unlink(missing_ok=True)
for leftover_dir in (
    Path("/tmp/max_pathlib_test/sub"),
    Path("/tmp/max_pathlib_test"),
):
    if leftover_dir.is_dir():
        try:
            leftover_dir.rmdir()
        except OSError:
            pass

p = Path("/tmp/max_pathlib_test/sub/file.tar.gz")
print(p)
print(p.name)
print(p.stem)
print(p.suffix)
print(p.suffixes)
print(p.parent)
print(p.parts)
print(p.is_absolute())
print(p.anchor)

q = Path("a", "b", "c.txt")
print(q)
print(q.parts)
print((q.parent / "d.txt"))

r = Path("x/../y")
print(r.parts)

print(p.with_suffix(".zip"))
print(p.with_name("other.txt"))
print(q.with_stem("renamed"))

print(Path("a/b").parents)
print(Path("/a/b/c").parents)

print(Path("foo.txt").match("*.txt"))
print(Path("foo.py").match("*.txt"))

base = Path("/tmp/max_pathlib_test")
base.mkdir(parents=True, exist_ok=True)
sub = base / "sub"
sub.mkdir(exist_ok=True)
f = sub / "hello.txt"
f.write_text("hello pathlib world")
print(f.exists())
print(f.is_file())
print(f.read_text())
print(f.stat().st_size)

names = sorted([c.name for c in base.iterdir()])
print(names)

f2 = base / "data.json"
f2.write_text('{"a": 1}')
matches = sorted([str(c) for c in base.glob("*.json")])
print(matches)

f.unlink()
sub.rmdir()
f2.unlink()
print(base.exists())

try:
    Path("/tmp/max_pathlib_test/does_not_exist.txt").read_text()
except FileNotFoundError as e:
    print("caught FileNotFoundError")

base.rmdir()
print(base.exists())

print(Path("relative/path") == Path("relative", "path"))
print(hash(Path("a/b")) == hash(Path("a/b")))

paths = [Path("c"), Path("a"), Path("b")]
print(sorted(paths))
print([str(x) for x in sorted(paths)])
