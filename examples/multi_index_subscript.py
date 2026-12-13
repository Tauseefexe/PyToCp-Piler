class Foo:
    def __getitem__(self, idx):
        return idx

f = Foo()
print(f[1,2])
print(f[1,2,3])
