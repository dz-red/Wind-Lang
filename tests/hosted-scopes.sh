#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"

cat > good.wnd <<'EOF'
global str.text = ""
global int.n = 10
global list[int].numbers = [2,3]
global dict[str,str].labels = ["key": "root"]
n = n + 1
int.count
frac.amount
bool.ready
str.empty
count = 0
amount = 0.0
ready = false
empty = ""
console.print("${n} ${count} ${amount} ${ready} <${empty}> <${text}>")
if true {
    int.n = n + 1
    n = n + 1
    list[int].numbers = [numbers[0] + 1,9]
    dict[str,str].labels = ["key": labels["key"] + "!"]
    console.print("${n} ${numbers[0]} ${labels[\"key\"]}")
}
console.print("${n} ${numbers[0]} ${labels[\"key\"]}")
for n in n..12 {
    console.print(n)
}
loop numbers in numbers {
    console.print(numbers)
}
try {
    n += 1
    str.text = "before"
    throw -> "caught"
} catch text {
    console.print("${text} ${n}")
}
console.print("<${text}> ${n}")
EOF
printf '11 0 0 false <> <>\n13 3 root!\n11 2 root\n11\n2\n3\ncaught 12\n<> 12\n' > expected

reject() {
    cat > bad.wnd
    if "$wind" "$collector" --check --diag=compact bad.wnd > out 2> err; then exit 1; fi
    grep -qF "$1" err
}

for collector in --wgc --boehm; do
    reject "variable 'hidden' is not declared" <<'EOF'
if true {
    int.hidden = 1
}
int.x = hidden
EOF
    reject "variable 'i' is not declared" <<'EOF'
for i in 1..2 {}
i = 0
EOF
    reject "variable 'err' is not declared" <<'EOF'
try {
    throw -> "error"
} catch err {}
str.x = err
EOF
    reject 'global declarations must be at the top level' <<'EOF'
if true {
    global int.n = 1
}
EOF
    reject "global variable 'n' is already declared" <<'EOF'
global int.n = 1
global int.n = 2
EOF
    WGC_STRESS=1 "$wind" --cc="${2:-gcc}" "$collector" -s good.wnd > actual
    sed "s/$(printf '\r')$//" actual > normalized
    diff -u expected normalized
done
printf '%s\n' 'Wind Hosted scopes: OK'
