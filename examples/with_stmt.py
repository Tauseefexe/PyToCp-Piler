class Resource:
    def __init__(self, name, fail_on_exit=False):
        self.name = name
        self.fail_on_exit = fail_on_exit

    def __enter__(self):
        print("enter", self.name)
        return self

    def __exit__(self, exc_type, exc_val, exc_tb):
        print("exit", self.name, exc_val is not None)
        return self.fail_on_exit


def basic():
    with Resource("a") as r:
        print("inside", r.name)
    print("after basic")


def multi_item():
    with Resource("x") as x, Resource("y") as y:
        print("inside multi", x.name, y.name)
    print("after multi")


def no_as():
    with Resource("noname"):
        print("inside no_as")


def suppress_exception():
    with Resource("suppressor", fail_on_exit=True):
        print("about to raise")
        raise ValueError("boom")
    print("suppressed, continued")


def propagate_exception():
    try:
        with Resource("propagator"):
            print("about to raise 2")
            raise RuntimeError("kaboom")
    except RuntimeError as e:
        print("caught", e)


def nested_exit_order():
    with Resource("outer") as o, Resource("inner") as i:
        print("body", o.name, i.name)


basic()
multi_item()
no_as()
suppress_exception()
propagate_exception()
nested_exit_order()
