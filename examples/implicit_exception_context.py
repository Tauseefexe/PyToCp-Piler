"""Implicit __context__ chaining (PEP 3134's implicit half): raising a new
exception while another is being handled auto-sets __context__, with no
explicit `from` needed."""

# 1. Basic implicit chaining
try:
    try:
        raise ValueError("inner")
    except ValueError:
        raise RuntimeError("outer")
except RuntimeError as e:
    print(type(e.__context__).__name__, str(e.__context__))

# 2. Internal runtime errors (not just explicit `raise`) chain too
try:
    try:
        raise ValueError("v")
    except ValueError:
        d = {}
        x = d["missing"]
except KeyError as e:
    print(type(e.__context__).__name__, str(e.__context__))

# 3. No context when raised outside any except block
try:
    raise TypeError("standalone")
except TypeError as e:
    print(e.__context__)

# 4. Explicit `from` cause coexists with implicit context
try:
    try:
        raise ValueError("v2")
    except ValueError as ve:
        raise RuntimeError("r2") from ve
except RuntimeError as e:
    print(type(e.__cause__).__name__, type(e.__context__).__name__)

# 5. Re-raise by name preserves its own cause across another handler
try:
    try:
        try:
            raise ValueError("inner3")
        except ValueError as ve3:
            raise RuntimeError("middle3") from ve3
    except RuntimeError as e2:
        raise e2
except RuntimeError as e3:
    print(e3.__cause__)
    print(type(e3.__cause__).__name__)

# 6. Chained contexts across nested try/except (context has its own context)
def f():
    try:
        raise ValueError("a")
    except ValueError:
        try:
            raise KeyError("b")
        except KeyError:
            raise TypeError("c")

try:
    f()
except TypeError as e:
    print(type(e.__context__).__name__, str(e.__context__))
    print(type(e.__context__.__context__).__name__, str(e.__context__.__context__))

# 7. Bare re-raise inside a nested handler doesn't disturb outer context tracking
try:
    try:
        raise ValueError("x1")
    except ValueError:
        try:
            raise RuntimeError("y1")
        except RuntimeError:
            raise
except RuntimeError as e:
    print(type(e.__context__).__name__, str(e.__context__))

# 8. Context resets once the earlier except block has exited
try:
    raise ValueError("done")
except ValueError:
    pass
try:
    raise TypeError("fresh")
except TypeError as e:
    print(e.__context__)

# 9. Implicit chaining still works for a raise deep inside a loop body
def g():
    for i in range(3):
        try:
            if i == 1:
                raise ValueError(f"loop{i}")
        except ValueError:
            raise RuntimeError("wrapped")

try:
    g()
except RuntimeError as e:
    print(type(e.__context__).__name__, str(e.__context__))

# 10. bare except: clause also chains
try:
    try:
        raise ValueError("bare1")
    except:
        raise RuntimeError("bare2")
except RuntimeError as e:
    print(type(e.__context__).__name__, str(e.__context__))
