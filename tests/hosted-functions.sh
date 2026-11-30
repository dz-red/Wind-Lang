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
func identity(int.n) -> int
    return n
end
identity()
EOF
    reject 'expects 1 argument(s), got 2' <<'EOF'
func identity(int.n) -> int
    return n
end
identity(2,3)
EOF
    reject 'expected `int`, found `str`' <<'EOF'
func identity(int.n) -> int
    return n
end
identity("x")
EOF
    reject 'expected `int`, found `frac`' <<'EOF'
func identity(int.n) -> int
    return n
end
identity(2.5)
EOF
    reject 'expected `int`, found `void`' <<'EOF'
func missing() -> int
    return
end
EOF
    reject 'a void function cannot return a value' <<'EOF'
func action()
end
func invalid()
    return action()
end
EOF
    reject 'not all paths return a value' <<'EOF'
func partial(int.n) -> int
    if n > 0
        return n
    end
end
EOF
    reject 'duplicate parameter name' <<'EOF'
func duplicate(int.n, frac.n)
end
EOF
    reject 'duplicate function name' <<'EOF'
func duplicate()
end
func duplicate()
end
EOF
done

cat > good.wnd <<'EOF'
terminal.paste -> even(4)
func even(int.n) -> bool
    if n == 0
        return true
    else
        return odd(n - 1)
    end
end
func odd(int.n) -> bool
    if n == 0
        return false
    end
    return even(n - 1)
end
func read_flag(bool.flag) -> bool
    try
        if flag
            return flag
        end
        throw "no"
    catch message
        return false
    end
end
func as_frac(frac.n) -> frac
    return n
end
var flag = false
var doc = json.decode("true")
terminal.paste -> "${flag} ${2 < 3} ${doc.bool()} ${read_flag(-1)} ${read_flag(0)}"
terminal.paste -> "${str(true)} ${int(true)} ${-true} ${as_frac(2)}"
EOF
printf 'true\nfalse true true true false\ntrue 1 -1 2\n' > expected
for collector in --wgc --boehm; do
    "$wind" "$collector" --check good.wnd
    WGC_STRESS=1 "$wind" "$collector" -s good.wnd > actual
    diff -u expected actual
done
printf '%s\n' 'Wind Hosted functions: OK'
