#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse
import json
import os
import statistics
import subprocess
import time
from pathlib import Path
from tempfile import TemporaryDirectory

parser = argparse.ArgumentParser()
parser.add_argument('wind', type=lambda p: Path(p).resolve())
parser.add_argument('--base', type=lambda p: Path(p).resolve())
parser.add_argument('--cc', default='gcc')
args = parser.parse_args()
env = dict(os.environ)
env.pop('WGC_STRESS', None)


def run(*cmd, stress=False):
    settings = dict(env, WGC_STRESS='1') if stress else env
    result = subprocess.run(cmd, cwd=work, capture_output=True, text=True, env=settings, timeout=90)
    assert result.returncode == 0, (cmd, result.stderr)
    return result.stdout.strip()


def measure(commands, expected):
    samples = [[], []]
    for i in range(8):
        for j in (i % 2, 1 - i % 2):
            start = time.perf_counter_ns()
            assert run(*commands[j]) == expected
            if i:
                samples[j].append((time.perf_counter_ns() - start) / 1e6)
    return {'ms': samples, 'median_ms': list(map(statistics.median, samples))}


with TemporaryDirectory() as tmp:
    work = Path(tmp)
    dictionary = work / 'dictionary.wnd'
    dictionary.write_text('''dict[int,int].d = [0: 0]
dict[str,str].s = ["k0": "old"]
for i in 1..129 {
    d[i * 16] = i
    s["k${i}"] = "v${i}"
}
loop k in d {
    d[k] = d[k] + 1
    console.print(k)
}
console.print(d[2048])
console.print(s["k128"])
console.print(s["k0"])
''', encoding='utf-8')
    expected = [str(i * 16) for i in range(128, -1, -1)] + ['129', 'v128', 'old']
    for backend in ('--wgc', '--boehm'):
        assert run(args.wind, 'run', backend, '--cc=' + args.cc, dictionary, stress=True).splitlines() == expected

    if args.base:
        results = {}
        for n, stride in ((16, 16), (1024, 16), (16384, 16), (16384, 1)):
            dictionary.write_text(f'''dict[int,int].d = [0: 0]
for i in 1..{n} {{ d[i * {stride}] = i }}
int.total = 0
repeat {max(1, 16384 // n)} {{
    for i in 0..{n} {{ total += d[i * {stride}] % 19 }}
}}
console.print(total)
''', encoding='utf-8')
            binaries = []
            for wind, label in ((args.base, 'base'), (args.wind, 'new')):
                run(wind, 'build', '--wgc', '--cc=' + args.cc, dictionary)
                binary = work / label
                (work / 'app').replace(binary)
                binaries.append([binary])
            results[f'dict-{n}-stride-{stride}'] = measure(binaries, str(sum(i % 19 for i in range(n)) * max(1, 16384 // n)))
        source = work / 'types.wnd'
        for kind in ('overloads', 'nominals'):
            for n in (64, 768):
                text = 'target freestanding\n'
                if kind == 'overloads':
                    for i in range(n):
                        text += f'func.f{i}(u32.x) -> u32 {{ return x }}\nfunc.f{i}(u8.x) -> u8 {{ return x }}\n'
                    text += 'export func.entry() -> u32 {\nu32.x = 0\n'
                    text += ''.join(f'x = f{i}(x)\n' for i in range(n)) + 'return x\n}\n'
                else:
                    text += ''.join(f'struct.T{i} {{ u32.x }}\n' for i in range(n))
                    text += ''.join(f'func.f{i}(T{i}.v) -> u32 {{ return v.x }}\n' for i in range(n))
                source.write_text(text, encoding='utf-8')
                results[f'{kind}-{n}'] = measure([[wind, 'check', source] for wind in (args.base, args.wind)], '')
        print(json.dumps(results, indent=2))
    else:
        print('Dictionary growth and iteration: OK (WGC stress, Boehm)')
