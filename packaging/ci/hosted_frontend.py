# SPDX-License-Identifier: MIT
import subprocess
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory


BOX = """class.Box {
    public int.value
    constructor(int.n) { self.value = n }
    func.spawn() -> int { return self.value }
}
"""


class HostedFrontend(unittest.TestCase):
    def invoke(self, command, source, error=None):
        with TemporaryDirectory(prefix="wind-frontend-") as directory:
            path = Path(directory) / "case.wnd"
            path.write_text(source, encoding="utf-8")
            result = subprocess.run([wind, command, path.name], cwd=directory,
                                    capture_output=True, encoding="utf-8", timeout=15)
        self.assertEqual(result.returncode, 1 if error else 0, result.stderr)
        if error:
            self.assertIn(error, result.stderr)
        return result.stdout

    def test_builtin_results(self):
        self.invoke("check", r'''int.seconds = time.now()
frac.elapsed = time.clock()
bool.present = file.exists("data")
str.content = file.read("data")
str.page = http.get("url")
str.response = http.post("url", "body")
var doc = json.decode("{\"items\":[1]}")
bool.found = doc.has("items")
int.count = doc.get("items").len()
int.value = doc.get("items").at(0).int()
str.encoded = json.encode(doc)
''')

    def test_builtin_diagnostics(self):
        for source, error in (
            ("time.now(1)", "time.now and time.clock expect no arguments"),
            ('file.write("a")', "file.write expects 2 argument(s)"),
            ("http.get()", "module http: bad call .get"),
            ("json.encode(42)", "json.encode expects a json value"),
            ('json.parse("{}").get()', "json .get expects exactly 1 argument"),
        ):
            with self.subTest(source=source):
                self.invoke("check", source + "\n", error)

    def test_json_method_arity(self):
        for name in ("str", "int", "frac", "bool", "len", "type"):
            with self.subTest(method=name):
                call = f'json.parse("1").{name}'
                self.invoke("check", f"console.print({call}())\n")
                self.invoke("check", f"console.print({call}(42))\n", f"json .{name} expects no arguments")
        for name in ("get", "at", "has"):
            with self.subTest(method=name):
                self.invoke("check", f'json.parse("[]").{name}(1, 2)\n', f"json .{name} expects exactly 1 argument")

    def test_spawn(self):
        for receiver in ("object", "thread"):
            for locked in (False, True):
                with self.subTest(receiver=receiver, locked=locked):
                    if receiver == "object":
                        source = BOX + "var object = Box(42)\n"
                        call = "var result = object.spawn()"
                    else:
                        source = "worker func.answer() -> int { return 42 }\n"
                        call = "var result = thread.spawn(answer)"
                    if locked:
                        source += "var m = thread.mutex(0)\nwith lock m as n { " + call + " }\n"
                    else:
                        source += call + "\n"
                    error = "cannot spawn while holding a lock" if locked and receiver == "thread" else None
                    self.invoke("check", source, error)

    def test_shadowed_thread(self):
        self.invoke("check", BOX + """var m = thread.mutex(0)
var thread = Box(42)
with lock m as n { var result = thread.spawn() }
""")

    def test_blocking_method(self):
        source = BOX.replace("spawn() -> int { return self.value }",
                             "spawn(Channel<int>.q) -> int { return q.recv() }")
        self.invoke("check", source + """var m = thread.mutex(0)
var q = thread.channel(1)
var object = Box(42)
with lock m as n { var result = object.spawn(q) }
""", "call may block under a mutex in 'spawn'")

    def test_ast(self):
        source = BOX + """class.State {
    public frozen<Box>.snapshot
    public Atomic<int>.count
    constructor(int.n) {
        self.snapshot = freeze(Box(n))
        self.count = thread.atomic(0)
    }
}
worker func.echo(unique<Box>.item) -> unique<Box> { return move(item) }
func.view(borrow<Box>.a, borrow_mut<Box>.b, frozen<Box>.c) -> int { return a.value }
worker func.send(Channel<unique<Box>>.q, Mutex<frozen<Box>>.m, Atomic<bool>.flag) -> int { return 1 }
unique<int.list.list>.matrix = [[1]]
unique<dict[str,int]>.counts = ["a": 1]
Channel<unique<Box>>.queue = thread.channel(2)
Channel<unique<int.list>>.numbers = thread.channel(2)
Channel<unique<dict[str,int]>>.data = thread.channel(2)
Atomic<bool>.ready = thread.atomic(false)
int.list.plain = [1]
dict[str,int].labels = ["b": 2]
"""
        self.invoke("check", source)
        tree = self.invoke("ast", source)
        self.assertEqual(tree, self.invoke("--ast", source))
        lines = [line.strip() for line in tree.splitlines()]
        for expected in (
            "Field snapshot : frozen<Box>",
            "Field count : Atomic<int>",
            "Worker Func echo(unique<Box> item) -> unique<Box>",
            "Func view(borrow<Box> a, borrow_mut<Box> b, frozen<Box> c) -> int",
            "Worker Func send(Channel<unique<Box>> q, Mutex<frozen<Box>> m, Atomic<bool> flag) -> int",
            "VarDecl matrix : unique<int.list.list>",
            "VarDecl counts : unique<dict[str,int]>",
            "VarDecl queue : Channel<unique<Box>>",
            "VarDecl numbers : Channel<unique<int.list>>",
            "VarDecl data : Channel<unique<dict[str,int]>>",
            "VarDecl ready : Atomic<bool>",
            "VarDecl plain : int.list",
            "VarDecl labels : dict[str,int]",
        ):
            with self.subTest(expected=expected):
                self.assertIn(expected, lines)


if __name__ == "__main__":
    wind = Path(sys.argv.pop(1)).resolve()
    unittest.main()
