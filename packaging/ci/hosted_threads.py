# SPDX-License-Identifier: MIT
import os
import socket
import shlex
import threading
import subprocess
import sys
import tempfile
from pathlib import Path

wind = Path(sys.argv[1]).resolve()
cc = sys.argv[2]
launcher = shlex.split(os.environ.get("WIND_TEST_LAUNCHER", ""))
valid = """
worker func.calc(int.x, str.s) -> str {
    str.r = s
    for i in 0..100 {
        r = "${s} ${i}"
    }
    return r
}
worker func.fail() -> int {
    defer { console.print("inner") }
    throw -> "worker failed"
}
var first = thread.spawn(calc, 1, "A")
var second = thread.spawn(calc, 2, "B")
console.print(first.join())
console.print(second.join())
try {
    defer { console.print("before") }
    var child = thread.spawn(fail)
    defer { console.print("after") }
} catch e {
    console.print(e)
}
"""
ownership = """class.Box {
    public int.value
    constructor(int.n) { self.value = n }
}
worker func.consume(unique<Box>.item) -> int {
    item.value += 1
    return item.value
}
worker func.read(frozen<Box>.item) -> int {
    return item.value
}
unique<Box>.box = Box(41)
var snapshot = freeze(box)
var t = thread.spawn(consume, move(box))
var u = thread.spawn(read, snapshot)
console.print(t.join())
console.print(u.join())
"""
channel = """worker func.produce(Channel<int>.q, Atomic<int>.count) -> int {
    for i in 0..500 {
        q.send(i)
        count.store(i)
    }
    q.close()
    return count.load()
}
var q = thread.channel(4)
var count = thread.atomic(0)
var t = thread.spawn(produce, q, count)
int.sum = 0
for i in 0..500 {
    sum += q.recv()
}
console.print(sum)
console.print(t.join())
console.print(count.compare_exchange(499, 500))
"""
monitor = """worker func.add(Mutex<int>.m, Condvar.signal) -> int {
    for i in 0..1000 {
        with lock m as n {
            n += 1
            if n == 2000 { signal.notify_all() }
        }
    }
    return 1
}
var m = thread.mutex(0)
var signal = thread.condvar()
var a = thread.spawn(add, m, signal)
var b = thread.spawn(add, m, signal)
int.result = 0
with lock m as n {
    while n < 2000 { signal.wait() }
    result = n
}
console.print(result)
try {
    with lock m as value {
        value = 5
        throw -> "failure"
    }
} catch err {
    console.print(m.recover(42))
}
with lock m as value {
    result = value
}
console.print(result)
"""
graph = """class.Node {
    public int.value
    public Node.next
    constructor(int.n) {
        self.value = n
        self.next = null
    }
    func.get() -> int { return self.value }
}
worker func.read(frozen<Node>.head) -> int {
    return head.next.next.get()
}
worker func.change(unique<Node>.head) -> unique<Node> {
    head.next.next.value += 1
    return move(head)
}
unique<Node>.root = Node(41)
root.next = Node(2)
root.next.next = root
var snap = freeze(root)
var a = thread.spawn(read, snap)
var b = thread.spawn(change, move(root))
var result = b.join()
console.print(a.join())
console.print(result.get())
"""
typed = """class.Node {
    public int.value
    public Node.next
    constructor(int.n) {
        self.value = n
        self.next = null
    }
    func.get() -> int { return self.value }
}
worker func.send(Channel<unique<Node>>.q, Mutex<unique<Node>>.m, Atomic<bool>.ready) -> int {
    unique<Node>.node = Node(41)
    node.next = node
    with lock m as box { box.value += 1 }
    ready.store(true)
    q.send(move(node))
    return 7
}
Channel<unique<Node>>.q = thread.channel(2)
Mutex<unique<Node>>.m = thread.mutex(Node(8))
Atomic<bool>.ready = thread.atomic(false)
var t = thread.spawn(send, q, m, ready)
var head = q.recv()
console.print(head.next.value)
int.n = 0
with lock m as box { n = box.value }
console.print(n)
console.print(ready.load())
console.print(t.join())
Channel<str>.messages = thread.channel(1)
messages.send("hello")
str.s = ""
console.print(messages.try_recv(s))
console.print(s)
"""
stopping = """worker func.waiter(Channel<int>.q) -> int {
    return q.recv()
}
var q = thread.channel(1)
try {
    var a = thread.spawn(waiter, q)
    var b = thread.spawn(waiter, q)
    throw -> "parent"
} catch err {
    console.print(err)
}
var t = thread.spawn(waiter, q)
t.request_stop()
try { t.join() } catch e { console.print(e) }
q.send(1)
int.one = 0
console.print(q.try_recv(one))
q.send(one)
q.close()
console.print(q.recv())
try { q.recv() } catch e { console.print(e) }
"""
virtual = """global int.x = 1
interface.Read {
    worker func.get() -> int
}
class.Bad : Read {
    constructor() {}
    override func.get() -> int { return x }
}
"""
record = """struct.Info {
    str.title
    int.count
}
worker func.echo(Info.data) -> Info {
    return data
}
Info.entry = { title: "Wind", count: 42 }
var t = thread.spawn(echo, entry)
var result = t.join()
console.print(result.title)
console.print(result.count)
"""
suppressed = """
worker func.fail() -> int { throw -> "secondary" }
var a = thread.spawn(fail)
defer { console.print("cleanup") }
throw -> "primary"
"""
nested = """
class.Index {
    public int.value
    constructor(int.n) { self.value = n }
}
class.Box {
    public frozen<Index>.snapshot
    public Atomic<int>.count
    constructor(int.n) {
        self.snapshot = freeze(Index(n))
        self.count = thread.atomic(0)
    }
}
worker func.read(frozen<Box>.box) -> int {
    var count = box.count
    count.store(1)
    return box.snapshot.value
}
unique<Box>.box = Box(42)
var snap = freeze(move(box))
var t = thread.spawn(read, snap)
console.print(t.join())
var count = snap.count
console.print(count.load())
"""
cond_mismatch = """
worker func.await_signal(Mutex<int>.first, Condvar.signal, Atomic<bool>.ready) -> int {
    with lock first as n {
        ready.store(true)
        while n == 0 { signal.wait() }
    }
    return 42
}
var first = thread.mutex(0)
var second = thread.mutex(0)
var signal = thread.condvar()
Atomic<bool>.ready = thread.atomic(false)
var t = thread.spawn(await_signal, first, signal, ready)
while ready.load() == false { thread.yield() }
with lock first as n { n = 0 }
try {
    with lock second as n { signal.wait() }
} catch err {
    console.print(err)
}
with lock first as n {
    n = 1
    signal.notify_all()
}
console.print(t.join())
"""
poly = """interface.View {
    worker func.get() -> int
}
class.Base : View {
    public Base.list.links
    constructor() { self.links = [] }
    override func.get() -> int { return 1 }
}
class.Child : Base {
    public int.value
    constructor(int.value) {
        super.constructor()
        self.value = value
    }
    override func.get() -> int { return self.value }
}
worker func.read(frozen<View>.view) -> int {
    return view.get()
}
worker func.change(unique<Base>.root) -> int {
    root.links.add(Child(7))
    return root.links[0].get() + root.links[1].get()
}
unique<Base>.root = Child(42)
root.links.add(root)
frozen<View>.snapshot = freeze(root)
var a = thread.spawn(read, snapshot)
var b = thread.spawn(change, move(root))
console.print(a.join())
console.print(b.join())
unique<int.list>.values = [1, 2]
values.add(3)
var copy = freeze(values)
values[0] = 9
console.print(copy[0])
console.print(values[0])
"""
dictionary = """
unique<dict[int,int]>.d = [1: 9, 20: 17]
var original = freeze(d)
d[1] = 8
console.print(original[1])
console.print(d[1])
loop key in original { console.print(key) }
"""
input_stop = """
worker func.read() -> str { return console.input() }
var t = thread.spawn(read)
time.sleep(0.20)
t.request_stop()
try { console.print(t.join()) } catch error { console.print(error) }
"""
http_stop = """
worker func.fetch(str.url) -> str { return http.get(url) }
var t = thread.spawn(fetch, "http://localhost:PORT/")
console.input()
t.request_stop()
try { console.print(t.join()) } catch error { console.print(error) }
"""
struct_owner = """
struct.Pair {
    int.left
    int.right
}
worker func.read(unique<Pair>.x) -> int { return x.left + x.right }
unique<Pair>.original = { left: 20, right: 22 }
var t = thread.spawn(read, move(original))
console.print(t.join())
"""
nested_collections = """
class.Box {
    public frozen<int.list>.sample
    public Channel<unique<int.list>>.queue
    constructor(Channel<unique<int.list>>.out) {
        unique<int.list>.input = [42]
        self.sample = freeze(move(input))
        self.queue = out
    }
}
Channel<unique<int.list>>.queue = thread.channel(2)
unique<Box>.original = Box(queue)
var copy = freeze(move(original))
var sample = copy.sample
console.print(sample[0])
var out = copy.queue
unique<int.list>.owned = [7]
out.send(move(owned))
var received = out.recv()
console.print(received[0])
"""
expected = ["A 99", "B 99", "after", "before", "worker failed"]
prefix = """worker func.calc(int.x) -> int { return x * 2 }
var t = thread.spawn(calc, 21)
"""
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    executable = root / ("app.exe" if os.name == "nt" else "app")
    settings = dict(os.environ, WGC_STRESS="1")

    def run(program, *args):
        (root / "main.wnd").write_text(program, encoding="utf-8")
        command = ("build", *args[1:]) if launcher and args[0] == "run" else args
        result = subprocess.run([wind, *command, f"--cc={cc}", "main.wnd"], cwd=root,
                                capture_output=True, timeout=60, encoding="utf-8", env=settings)
        if launcher and args[0] == "run" and not result.returncode:
            return subprocess.run([*launcher, executable], cwd=root,
                                  capture_output=True, timeout=30, encoding="utf-8", env=settings)
        return result

    for case in [virtual,
                 struct_owner + "console.print(original.right)",
                 poly.replace("values[0] = 9", "copy[0] = 9"),
                 poly.replace("root.links.add(root)", "Base.alias = Child(1)\nroot.links.add(alias)"),
                 poly.replace("root.links.add(root)", "root.links.add(root)\nloop item in root.links { var leaked = item }"),
                 nested.replace("return box.snapshot.value", "box.snapshot.value = 0\n    return 0"),
                 nested.replace("var snap = freeze(move(box))", "box.snapshot.value = 0\nvar snap = freeze(move(box))"),
                 """class.Box {
    public int.value
    constructor(int.n) { self.value = n }
}
func.bound() {
    unique<Box>.owner = Box(1)
    if thread.cpu_count() > 0 {
        defer.func { console.print(owner.value) }
    }
    var moved = move(owner)
}
""",
                 "func.block(Channel<int>.q) -> int { return q.recv() }\nvar q = thread.channel(1)\nvar m = thread.mutex(1)\nwith lock m as x { x = block(q) }",
                 ownership.replace("var snapshot", "defer { console.print(box.value) }\nvar snapshot"),
                 prefix + "while t.join() > 0 { thread.yield() }",
                 ownership.replace("var snapshot", "try { var other = move(box)\nthrow -> \"failed\" } catch err { console.print(box.value) }\nvar snapshot"),
                 ownership.replace("var snapshot", "if thread.cpu_count() > 0 { var other = move(box) }\nvar snapshot"),
                 typed.replace("box.value += 1", "var leaked = box"),
                 typed.replace("q.send(move(node))", "q.send(node)"),
                 graph.replace("root.next = Node(2)", "var alias = Node(2)\nroot.next = alias"),
                 graph.replace("return self.value", "self.value += 1\n        return self.value"),
                 graph + "var alias = result.next",
                 graph + "var alias = result",
                 ownership + "console.print(box.value)",
                 ownership.replace("unique<Box>.box = Box(41)", "unique<Box>.box"),
                 ownership.replace("var snapshot", "var copy = box\nvar snapshot"),
                 "var m = thread.mutex(1)\nwith lock m as n { with lock m as x { x += 1 } }",
                 prefix + "var m = thread.mutex(1)\nwith lock m as n { n = t.join() }",
                 prefix + "t.join()\nt.join()",
                 prefix + "if thread.cpu_count() > 0 { t.join() }\nt.join()",
                 prefix + "repeat 2 { t.join() }",
                 prefix + "var alias = t",
                 "global int.x = 1\nfunc.get() -> int { return x }\nworker func.bad() -> int { return get() }"]:
        result = run(case, "check")
        assert result.returncode == 1, (case, result)
    for flags in [("--wgc",), ("--boehm",), ("--wgc", "--memcheck=full")]:
        result = run(valid, "run", *flags)
        assert not result.returncode, result
        lines = result.stdout.splitlines()
        assert lines.count("inner") == 1 and [line for line in lines if line != "inner"] == expected, lines
        for source, output in [(nested_collections, ["42", "7"]), (struct_owner, ["42"]), (poly, ["42", "49", "1", "9"]), (dictionary, ["9", "8", "20", "1"]), (cond_mismatch, ["condition wait requires the same mutex", "42"]), (nested, ["42", "1"]), (record, ["Wind", "42"]), (ownership, ["42", "41"]),
                               (ownership.replace("unique<Box>.box = Box(41)", "unique<Box>.box\nbox = Box(41)"), ["42", "41"]),
                               (channel, ["124750", "499", "true"]),
                               (graph, ["41", "42"]), (typed, ["41", "9", "true", "7", "true", "hello"]),
                               (stopping, ["parent", "thread stop requested", "true", "1", "receive on closed channel"]), (monitor, ["2000", "true", "42"])]:
            result = run(source, "run", *flags)
            assert not result.returncode and result.stdout.splitlines() == output, result
        raised = run(suppressed, "run", *flags)
        assert raised.returncode == 1 and raised.stdout.splitlines() == ["cleanup"], raised
        assert "uncaught: primary" in raised.stderr and "suppressed: secondary" in raised.stderr, raised
        child = input_stop
        built = run(child, "build", *flags)
        assert not built.returncode, built
        with subprocess.Popen([*launcher, executable], cwd=root, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True, env=settings) as process:
            try:
                assert process.wait(timeout=10) == 0, process.stderr.read()
                assert process.stdout.read().strip() == "thread stop requested"
            except BaseException:
                process.kill()
                raise

        with socket.socket() as server:
            server.bind(("127.0.0.1", 0))
            server.listen()
            server.settimeout(20)
            built = run(http_stop.replace("PORT", str(server.getsockname()[1])), "build", *flags)
            assert not built.returncode, built
            request_received = threading.Event()
            ended = []

            def hold_response():
                try:
                    with server.accept()[0] as connection:
                        connection.settimeout(20)
                        received = bytearray()
                        while data := connection.recv(4096):
                            received.extend(data)
                            if b"\r\n\r\n" in received:
                                request_received.set()
                        ended.append(bytes(received).startswith(b"GET / "))
                except OSError:
                    ended.append(False)

            thread = threading.Thread(target=hold_response)
            thread.start()
            try:
                with subprocess.Popen([*launcher, executable], cwd=root, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE, text=True, env=settings) as process:
                    try:
                        assert request_received.wait(15), "HTTP request did not reach test server"
                        stdout, stderr = process.communicate("\n", timeout=10)
                        assert process.returncode == 0 and stdout.strip() == "thread stop requested", (stdout, stderr)
                    except BaseException:
                        process.kill()
                        raise
            finally:
                thread.join(timeout=22)
            assert ended == [True], ended
        print(cc, flags, "OK", flush=True)
