# A break/continue executed in finally replaces pending control flow.
override = []
for i in [0, 1, 2]:
    try:
        override.append(("body", i))
        if i == 0:
            break
    finally:
        override.append(("finally", i))
        if i == 0:
            continue
        if i == 1:
            break
else:
    override.append("loop else")
print("override:", override)

# The inner break only exits the inner loop. The finally-suite's continue
# targets the enclosing loop, because the try is outside the inner loop.
lexical = []
for outer in [0, 1]:
    try:
        for inner in [0, 1]:
            lexical.append(("inner", outer, inner))
            break
    finally:
        lexical.append(("finally", outer))
        if outer == 0:
            continue
    lexical.append(("after", outer))
else:
    lexical.append("outer else")
print("lexical:", lexical)

# The else-suite of an inner loop may transfer control to its outer loop.
inner_else = []
for outer in [0, 1]:
    inner_else.append(("outer", outer))
    for inner in []:
        pass
    else:
        if outer == 0:
            continue
        inner_else.append("breaking outer")
        break
else:
    inner_else.append("outer else")
print("inner loop else:", inner_else)

# Nested finally suites run from inner to outer before the outer-loop break.
nested = []
for i in [0, 1]:
    try:
        try:
            nested.append(("body", i))
            if i == 0:
                break
        finally:
            nested.append(("inner finally", i))
    finally:
        nested.append(("outer finally", i))
else:
    nested.append("loop else")
print("nested:", nested)

# Return expressions run before finally; a return inside finally replaces one
# already pending, while a normal finally leaves it unchanged.
return_trace = []
def return_value():
    return_trace.append("value")
    return "try-return"
def return_override():
    try:
        return return_value()
    finally:
        return_trace.append("finally")
        return "finally-return"
def return_after_finally():
    try:
        return return_value()
    finally:
        return_trace.append("finally-after")
print("returns:", return_override(), return_after_finally(), return_trace)

# The compiler's loop context must not leak from a definition site into the
# function body emitted for a nested function.
function_context = []
for definition_site in [0]:
    def function_loop_control():
        events = []
        for i in [0, 1]:
            try:
                events.append(i)
            finally:
                if i == 0:
                    continue
                break
        return events
    function_context.append(function_loop_control())
print("function context:", function_context)

# A finally transfer replaces a pending exception; without a transfer, the
# original exception continues after the cleanup suite completes.
exception_trace = []
for i in [0]:
    try:
        raise ValueError("suppressed by finally break")
    finally:
        exception_trace.append("finally before break")
        break
else:
    exception_trace.append("loop else")
print("exception break:", exception_trace)

def return_over_exception():
    try:
        raise ValueError("suppressed by finally return")
    finally:
        return "returned"
print("exception return:", return_over_exception())

def preserve_exception():
    try:
        raise ValueError("preserved")
    finally:
        exception_trace.append("finally preserves exception")
try:
    preserve_exception()
except ValueError as exc:
    print("preserved exception:", type(exc).__name__, str(exc))
print("exception trace:", exception_trace)
