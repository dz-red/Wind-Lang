# SPDX-License-Identifier: MIT
SUCCESS = {
    "codec": ("console.print(api.decode(20))", "42"),
    "scalar": ("console.print(api.scale(21))\nconsole.print(api.half(5.0))", "42\n2.5"),
    "textapi": ('''str.saved = api.echo_text("first")
str.next = api.echo_text("second")
console.print("${saved}:${next}")''', "first:second"),
    "arrays": ('''int.a[3]
int.b[3]
frac.values[2]
values[0] = 1.5
values[1] = 2.5
console.print(api.fill(a))
console.print(a[2])
console.print(api.sum_values(values))
console.print(api.byte_count(a, b))''', "3\n12\n4\n12"),
    "points": ('''var p = api.point_make(4, 2.5)
var q = p
q.x = 40
console.print(p.x)
console.print(api.point_sum(q))''', "4\n42.5"),
    "streams": ('''var s = api.stream_open(42)
var alias = s
console.print(api.stream_read(alias))
console.print(api.stream_close(s))''', "42\n7"),
    "events": ('''func.inc(int.x) -> int {
    str.tmp = api.echo_text("callback")
    return x + 1
}
console.print(api.apply(inc, 40))
api.events_on(inc)
console.print(api.fire(41))
api.events_off()
console.print(api.fire(41))''', "41\n42\n-1"),
    "nested": ('''func.inc(int.x) -> int { return x + 1 }
func.outer(int.x) -> int { return api.apply(inc, x) + 1 }
console.print(api.apply(outer, 40))''', "42"),
}

CHECK_ERRORS = {
    "arity": ("api.scale()", "expects 1 argument"),
    "type": ('api.scale("x")', "expects `int`"),
    "callback": ("api.apply(42, 1)", "exact signature"),
    "buffer element": ("frac.a[2]\napi.fill(a)", "matching element type"),
    "record identity": ("var p = api.point_make(1, 2.0)\napi.other_read(p)", "expects"),
    "varargs": ("api.variadic(1)", "cannot import automatically"),
}

RUNTIME_ERRORS = {
    "null text": ("console.print(api.null_text())", "NULL"),
    "shared length": ("int.a[2]\nint.b[3]\napi.byte_count(a, b)", "equal lengths"),
    "null handle": ("var s = api.stream_open(-1)", "constructor returned NULL"),
    "double owner": ("var s = api.stream_open(1)\nvar t = api.stream_open(2)", "already owned"),
    "double close": ("var s = api.stream_open(1)\napi.stream_close(s)\napi.stream_close(s)", "closed or invalid"),
    "stale alias": ('''var s = api.stream_open(1)
var copy = s
api.stream_close(s)
var t = api.stream_open(2)
api.stream_read(copy)''', "closed or invalid"),
    "inactive": ("api.events_off()", "inactive"),
    "borrowed close": ('''global var s = api.stream_open(1)
func.close_now(int.x) -> int { return api.stream_close(s) }
api.stream_visit(s, close_now)''', "while it is borrowed"),
    "foreign thread": ('''func.inc(int.x) -> int { return x + 1 }
api.events_on(inc)
api.fire_thread()''', "another thread"),
    "callback exception": ('''func.fail(int.x) -> int {
    if x == 1 { throw "stop" }
    return x
}
api.apply(fail, 1)''', "exception cannot escape a C callback"),
    "double registration": ('''func.inc(int.x) -> int { return x + 1 }
api.events_on(inc)
api.events_on(inc)''', "already active"),
    "unsubscribe during callback": ('''func.stop(int.x) -> int {
    api.events_off()
    return x
}
api.events_on(stop)
api.fire(1)''', "executing"),
}
