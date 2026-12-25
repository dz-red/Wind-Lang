# SPDX-License-Identifier: GPL-3.0-only
import os
import re
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

wind = Path(sys.argv[1]).resolve()
cc = sys.argv[2]
source = '''class.Counter {
    public int.value
    constructor(int.value) { self.value = value }
    virtual func.read() -> int { return self.value }
}
func.stackValue() -> int {
    int.total = 0
    for i in 0..3 {
        Counter.local = Counter(i)
        local.value += 1
        total += local.value
    }
    return total
}
func.heapValue() -> Counter {
    Counter.local = Counter(9)
    return local
}
func.dispatchValue() -> int {
    Counter.local = Counter(10)
    return local.read()
}
func.say() {
    str.unused = "unused ${1}"
    str.text = "last ${2}"
    console.print(text)
    str.held = "catch ${3}"
    try {
        console.print(held)
        throw -> "raised ${4}"
    } catch e {
        console.print(held + "!")
        console.print(e)
    }
    str.captured = "defer ${5}"
    defer.func { console.print(captured) }
    console.print(captured)
    str.reassigned = "old ${6}"
    for i in 0..2 {
        console.print(reassigned)
        reassigned = "new ${i}"
    }
}
console.print(stackValue())
console.print(heapValue().value)
console.print(dispatchValue())
say()
'''
expected = ['6', '9', '10', 'last 2', 'catch 3', 'catch 3!', 'raised 4',
            'defer 5', 'old 6', 'new 0', 'defer 5']

with TemporaryDirectory(prefix='wind-cfg-') as name:
    work = Path(name)
    (work / 'lifetime.wnd').write_text(source, encoding='utf-8')

    def run(*args):
        result = subprocess.run([wind, *args], env=dict(os.environ, WGC_STRESS='1'),
                                cwd=work, capture_output=True, text=True, timeout=90)
        assert result.returncode == 0, (args, result.stderr)
        return result.stdout

    def generate(*args):
        run('build', '--cc=' + cc, *args, 'lifetime.wnd')
        return (work / 'output_ast.c').read_text(encoding='utf-8')

    code = generate('--wgc')
    assert len(re.findall(r'\bwind\$stack\d+;', code)) == 1, code
    unused = re.search(r'"unused [^"]*".*\n\s*char\s*\*\s*(?:volatile\s+)?(wind\$local\d+)\s*=', code).group(1)
    assert f'WIND_STR_ROOT({unused},' not in code
    assert re.search(r'_wc_output\([^\n]+\);\n\s*wind\$local\d+ = NULL;\n\s*WIND_CHECKPOINT', code)
    assert 'wind$stack' not in generate('--boehm')
    assert 'wind$stack' not in generate('--wgc', '--memcheck=full')
    for backend in ('--wgc', '--boehm'):
        assert run('run', backend, '--cc=' + cc, 'lifetime.wnd').splitlines() == expected

print('CFG stack placement and WGC slot liveness: OK')
