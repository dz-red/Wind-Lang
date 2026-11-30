#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"

cat > good.wnd <<'EOF'
global str.text
global int.n = 10
global list[int].numbers = [2,3]
global dict[str,str].labels = ["key": "root"]
int.n = n + 1
int.count
frac.amount
bool.ready
str.empty
terminal.paste -> "${n} ${count} ${amount} ${ready} <${empty}> <${text}>"
if true
    int.n = n + 1
    int.n = n + 1
    list[int].numbers = [numbers[0] + 1,9]
    dict[str,str].labels = ["key": labels["key"] + "!"]
    terminal.paste -> "${n} ${numbers[0]} ${labels[\"key\"]}"
end
terminal.paste -> "${n} ${numbers[0]} ${labels[\"key\"]}"
for n in n..12
    terminal.paste -> n
end
loop numbers in numbers
    terminal.paste -> numbers
end
try
    n += 1
    str.text = "before"
    throw "caught"
catch text
    terminal.paste -> "${text} ${n}"
end
terminal.paste -> "<${text}> ${n}"
EOF
printf '11 0 0 false <> <>\n13 3 root!\n11 2 root\n11\n2\n3\ncaught 12\n<> 12\n' > expected

reject() {
    cat > bad.wnd
    if "$wind" "$collector" --check --diag=compact bad.wnd > out 2> err; then exit 1; fi
    grep -qF "$1" err
}

for collector in --wgc --boehm; do
    reject "variable 'hidden' is not declared" <<'EOF'
if true
    int.hidden = 1
end
int.x = hidden
EOF
    reject "variable 'i' is not declared" <<'EOF'
for i in 1..2
end
i = 0
EOF
    reject "variable 'err' is not declared" <<'EOF'
try
    throw "error"
catch err
end
str.x = err
EOF
    reject 'global declarations must be at the top level' <<'EOF'
if true
    global int.n = 1
end
EOF
    reject "global variable 'n' is already declared" <<'EOF'
global int.n = 1
global int.n = 2
EOF
    WGC_STRESS=1 "$wind" "$collector" -s good.wnd > actual
    diff -u expected actual
done
printf '%s\n' 'Wind Hosted scopes: OK'
