#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"

cat > numbers.wnd <<'EOF'
func add(int.a,int.b) -> int
    return a+b
end
func tenth(frac.n) -> frac
    return n / 10
end
list[int].compact = [1,2,3]
list[int].spaced = [1, 2, 3]
terminal.paste -> "${add(6,7)} ${add(6, 7)} ${tenth(6.7)}"
terminal.paste -> "${compact[2]} ${spaced[2]}"
terminal.paste -> "${-3.14} ${-1.25e+2}"
terminal.paste -> "${2E-1} ${1e0 / 2} ${1.0 / 2}"
for i in 1..3
    terminal.paste -> i
end
EOF
printf 'terminal.paste -> 0.%069d1e70\n' 0 >> numbers.wnd
cat > expected <<'EOF'
13 13 0.67
3 3
-3.14 -125
0.2 0.5 0.5
1
2
1
EOF
for collector in --wgc --boehm; do
    "$wind" "$collector" -s numbers.wnd > actual
    diff -u expected actual
done

reject() {
    printf 'frac.n = %s\n' "$1" > bad.wnd
    if "$wind" --check --diag=compact bad.wnd > output 2> error; then exit 1; fi
    grep -qF "$2" error
}
reject '3,14' 'expected end of line'
reject '1e+' 'expected digits in numeric exponent'
reject '1e309' 'fractional literal is out of range'
reject '1e-9999' 'fractional literal is out of range'
reject '.5' 'unexpected token in expression'
reject '1.' 'expected field name'
reject '1.2.3' 'expected field name'

printf '%s\n' 'Wind numeric literals: OK'
