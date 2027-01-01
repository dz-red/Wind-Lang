#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"

reject() {
    cat > bad.wnd
    if "$wind" "$collector" --check --diag=compact bad.wnd > out 2> err; then exit 1; fi
    grep -qF "$1" err
    test ! -e output_ast.c
}

for collector in --wgc --boehm; do
    reject 'expects 1 argument(s), got 0' <<'EOF'
func.identity(int.n) -> int {
    return n
}
identity()
EOF
    reject 'expects 1 argument(s), got 2' <<'EOF'
func.identity(int.n) -> int {
    return n
}
identity(2,3)
EOF
    reject 'expected `int`, found `str`' <<'EOF'
func.identity(int.n) -> int {
    return n
}
identity("x")
EOF
    reject 'expected `int`, found `frac`' <<'EOF'
func.identity(int.n) -> int {
    return n
}
identity(2.5)
EOF
    reject 'argument 1 of `identity`: expected `int`, found `str`' <<'EOF'
func.identity(int.n) -> int {
    return n
}
func.text() -> str {
    return "x"
}
console.print("${identity(text())}")
EOF
    reject '`identity` expects 1 argument(s), got 0' <<'EOF'
func.identity(int.n) -> int {
    return n
}
func.sum(int.a, int.b) -> int {
    return a + b
}
sum(identity(), "second is also invalid")
EOF
    reject 'expected `int`, found `str` in function `wrong`' <<'EOF'
func.text() -> str {
    return "x"
}
func.wrong() -> int {
    return text()
}
EOF
    reject 'expected `u8`, found `u32` in function `wrong`' <<'EOF'
func.wrong() -> u8 {
    return u32(1)
}
EOF
    reject 'expected `int`, found `void`' <<'EOF'
func.missing() -> int {
    return
}
EOF
    reject 'a void function cannot return a value' <<'EOF'
func.action() {}
func.invalid() {
    return action()
}
EOF
    reject 'not all paths return a value' <<'EOF'
func.partial(int.n) -> int {
    if n > 0 {
        return n
    }
}
EOF
    reject 'duplicate parameter name' <<'EOF'
func.duplicate(int.n, frac.n) {}
EOF
    reject 'duplicate function name' <<'EOF'
func.duplicate() {}
func.duplicate() {}
EOF
done

cat > good.wnd <<'EOF'
console.print(even(4))
func.even(int.n) -> bool {
    if n == 0 {
        return true
    } else {
        return odd(n - 1)
    }
}
func.odd(int.n) -> bool {
    if n == 0 {
        return false
    }
    return even(n - 1)
}
func.read_flag(bool.flag) -> bool {
    try {
        if flag {
            return flag
        }
        throw -> "no"
    } catch message {
        return false
    }
}
func.as_frac(frac.n) -> frac {
    return n
}
func.sum_down(int.n) -> int {
    if n == 0 {
        return 0
    }
    return n + sum_down(n - 1)
}
func.next(u8.n) -> u8 {
    return n + 1
}
func.truth(frac.n) -> bool {
    return n
}
var flag = false
var doc = json.decode("true")
console.print("${flag} ${2 < 3} ${doc.bool()} ${read_flag(-1)} ${read_flag(0)}")
console.print("${str(true)} ${int(true)} ${-true} ${as_frac(2)}")
console.print("${as_frac(sum_down(4))} ${next(255)} ${read_flag(truth(0.5))}")
EOF
printf 'true\nfalse true true true false\ntrue 1 -1 2\n10 0 true\n' > expected
for collector in --wgc --boehm; do
    "$wind" "$collector" --check good.wnd
    "$wind" --cc="${2:-gcc}" "$collector" good.wnd
    WGC_STRESS=1 ./app > actual
    sed "s/$(printf '\r')$//" actual > normalized
    diff -u expected normalized
done
printf '%s\n' 'Wind Hosted functions: OK'
