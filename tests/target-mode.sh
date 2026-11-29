#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
profile=--target=x86_64-elf
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"

cat > hosted.wnd <<'EOF'

target hosted
func target() -> int
    return 42
end
terminal.paste -> target()
EOF
printf '%s\n' 'target freestanding' 'c.import <not_installed>' > freestanding.wnd
printf '%s\n' 'var target = 42' 'terminal.paste -> target' > implicit.wnd
"$wind" --check --hosted hosted.wnd
"$wind" --check implicit.wnd
"$wind" --ast hosted.wnd > tree
grep -Fx '  Target hosted' tree
PATH=/nonexistent "$wind" --ast --freestanding "$profile" freestanding.wnd > tree
grep -Fx 'Target profile: x86_64-elf (System V AMD64)' tree
grep -Fx '  Target freestanding' tree
grep -Fx '  C import <not_installed>' tree
grep 'W6001' <<EOF
$("$wind" --explain W6001)
EOF

reject() {
    expected=$1
    shift
    status=0
    PATH=/nonexistent "$wind" --diag=compact "$@" > output 2> error || status=$?
    test "$status" -eq 1
    test ! -s output
    grep -F "$expected" error
    test ! -e output_ast.c
    test ! -e app
}
reject 'error[W6002]: `c.import` requires the hosted target' "$profile" freestanding.wnd
reject 'error[W6002]: `c.import` requires the hosted target' --check "$profile" freestanding.wnd
reject 'error[W6002]: top-level code is not available for the freestanding target' --check --freestanding "$profile" implicit.wnd
reject 'error[W6002]: garbage collector flags require the hosted target' --boehm "$profile" freestanding.wnd
reject 'error[W6002]: `--start` is not available for the freestanding target' -s "$profile" freestanding.wnd
reject 'freestanding.wnd:1:1: error[W6001]: source target conflicts with the command-line target' --hosted freestanding.wnd
reject 'error[W6001]: `--hosted` and `--freestanding` cannot be used together' --hosted --freestanding implicit.wnd

printf '%s\n' 'target hosted' 'target freestanding' > duplicate.wnd
reject 'duplicate.wnd:2:1: error[W6001]: duplicate target directive' --check duplicate.wnd
printf '%s\n' 'var n = 0' 'target freestanding' > late.wnd
reject 'late.wnd:2:1: error[W6001]: target directive must be at the start' --check late.wnd
printf '%s\n' 'func hidden()' '    target hosted' 'end' > nested.wnd
reject 'nested.wnd:2:5: error[W6001]: target directive must be at the start' --check nested.wnd
printf '%s\n' 'target other' > unknown.wnd
reject 'unknown.wnd:1:8: error[W6001]: expected `hosted` or `freestanding`' --check unknown.wnd
printf '%s\n' 'use intermediate' > entry.wnd
printf '%s\n' 'use hosted' > intermediate.wnd
reject 'hosted.wnd:2:1: error[W6001]: imported modules cannot declare a target' --check entry.wnd

status=0
PATH=/nonexistent "$wind" --check --stdin --diag-json "$profile" implicit.wnd < freestanding.wnd > output 2> error || status=$?
test "$status" -eq 1
test ! -s output
test "$(wc -l < error)" -eq 1
grep -F '"code":"W6002","severity":"error","file":"implicit.wnd"' error
grep -F '"range":{"line":2,"column":11,"endLine":2,"endColumn":24}' error

cat > pure.wnd <<'EOF'
target freestanding
use math_only
func sum(int.a, int.b) -> int
    var value = product(a, b)
    while value > 42
        value -= 1
    end
    return value
end
EOF
cat > math_only.wnd <<'EOF'
func product(int.a, int.b) -> int
    return a * b
end
EOF
if test "$(uname -s):$(uname -m):$(getconf LONG_BIT)" = Linux:x86_64:64; then
    PATH=/nonexistent "$wind" --check pure.wnd
else
    reject 'error[W6004]: there is no default freestanding target profile for this host' --check pure.wnd
fi
PATH=/nonexistent "$wind" --check "$profile" pure.wnd
PATH=/nonexistent "$wind" --check "$profile" --freestanding math_only.wnd
"$wind" --check math_only.wnd
test ! -e output_ast.c
test ! -e app
"$wind" --explain W6004 > explain
grep -Fx 'W6004' explain
reject 'error[W6004]: `--target` requires the freestanding target' --check --target=x86_64-elf hosted.wnd
reject 'error[W6004]: `--target` requires the freestanding target' --check --target=x86_64-elf implicit.wnd
reject 'error[W6004]: `--target` requires a nonempty profile name' --check --target= pure.wnd
reject 'error[W6004]: conflicting `--target` profiles' --check --target=x86_64-elf --target=aarch64-elf pure.wnd
reject 'error[W6004]: unknown freestanding target profile `aarch64-elf`' --check --target=aarch64-elf pure.wnd
status=0
PATH=/nonexistent "$wind" --check --stdin --diag-json --target=aarch64-elf pure.wnd < pure.wnd > output 2> error || status=$?
test "$status" -eq 1
test ! -s output
test "$(wc -l < error)" -eq 1
grep -F '"code":"W6004","severity":"error","file":"pure.wnd"' error

printf '%s\n' 'target freestanding' 'terminal.paste -> "Wind"' > output.wnd
reject 'output.wnd:2:1: error[W6002]: terminal.paste requires the hosted target' --check "$profile" output.wnd
PATH=/nonexistent "$wind" --check --diag=learn "$profile" output.wnd > /dev/null 2> error && exit 1
grep -F 'Move terminal output to a hosted caller or use the hosted target.' error
printf '%s\n' 'target freestanding' 'func hidden()' '    int.list.nums = []' 'end' > values.wnd
reject 'values.wnd:3:5: error[W6002]: dynamic collections require the hosted target' --check "$profile" values.wnd
printf '%s\n' 'target freestanding' 'func hidden()' '    var value = time.now()' 'end' > builtin.wnd
reject 'builtin.wnd:3:17: error[W6002]: call to `time.now` is not available' --check "$profile" builtin.wnd
printf '%s\n' 'target freestanding' 'func hidden(int.a) -> int' '    return a / 2' 'end' > divide.wnd
reject 'error[W6002]: division and remainder are not available' --check "$profile" divide.wnd
printf '%s\n' 'target freestanding' 'use intermediate' > entry.wnd
printf '%s\n' 'use side_effect' > intermediate.wnd
printf '%s\n' 'link "nonexistent"' > side_effect.wnd
reject 'side_effect.wnd:1:1: error[W6002]: `link` requires the hosted target' --check "$profile" entry.wnd
printf '%s\n' 'terminal.paste -> "Wind"' > side_effect.wnd
reject 'side_effect.wnd:1:1: error[W6002]: terminal.paste requires the hosted target' --check "$profile" entry.wnd
printf '%s\n' 'func unused()' '    terminal.paste -> "Wind"' 'end' > side_effect.wnd
reject 'side_effect.wnd:2:5: error[W6002]: terminal.paste requires the hosted target' --check "$profile" entry.wnd

status=0
PATH=/nonexistent "$wind" --check --stdin --diag-json "$profile" pure.wnd < output.wnd > output 2> error || status=$?
test "$status" -eq 1
test ! -s output
test "$(wc -l < error)" -eq 1
grep -F '"code":"W6002","severity":"error","file":"pure.wnd","message":"terminal.paste requires the hosted target"' error
grep -F '"range":{"line":2,"column":1,"endLine":2,"endColumn":9}' error

"$wind" --hosted --diag=compact hosted.wnd
test "$(./app)" = 42
printf '%s\n' 'Target mode: OK'
