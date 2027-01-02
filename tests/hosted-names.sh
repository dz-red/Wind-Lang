#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"

cat > names.wnd <<'EOF'
global str.label = "global"
global var initial = forward(2)
func.procedure(str.label, int.n) -> str {
    label = label + ":parameter"
    if true {
        str.label = label + ":block"
        console.print(str.label)
    }
    try {
        str.label = "try"
        throw -> label
    } catch label {
        label = label + ":catch"
        console.print(str.label)
    }
    n = n + 1
    return "${label}:${n}"
}
func.forward(int.n) -> int {
    return n + 1
}
console.print(procedure(label, initial))
console.print(str.label)
int.idx = 5
for idx in idx..int.idx + 1 {
    idx = idx + 1
    console.print(int.idx)
    break
}
console.print(idx)
u8.value = 7
console.print(u8.value)
if true {
    list[int].u8 = [1,2]
    console.print(u8.len)
}
console.print(u8.value)
EOF
printf 'global:parameter:block\ntry:catch\nglobal:parameter:4\nglobal\n6\n5\n7\n2\n7\n' > expected

reject() {
    cat > bad.wnd
    if "$wind" "$collector" --check --diag=compact bad.wnd > out 2> err; then exit 1; fi
    grep -qF "$1" err
}

for collector in --wgc --boehm; do
    "$wind" "$collector" --check names.wnd
    "$wind" --cc="${2:-gcc}" "$collector" names.wnd
    WGC_STRESS=1 ./app > actual
    sed "s/$(printf '\r')$//" actual > normalized
    diff -u expected normalized
    reject 'duplicate function name `one`' <<'EOF'
func.one() {}
func.one() {}
EOF
    reject "variable 'n' is already declared in this scope" <<'EOF'
func.wrong(int.n) {
    str.n = ""
}
EOF
    reject "typed reference 'int.hidden': variable 'hidden' is not declared" <<'EOF'
func.one(int.hidden) {}
func.two() -> int {
    return int.hidden
}
EOF
done

printf '%s\n' 'Wind Hosted name resolution: OK'
