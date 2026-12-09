kwargs = {"a": 1, "b": 2}
d = dict(**kwargs)
print(d)
def f(**kw):
    return dict(**kw)
print(f(x=1, y=2))
