#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"

cat > good.wnd <<'EOF'
list[frac].fractions = [1,2.5]
fractions.add(3)
fractions[0] = 4
dict[str,frac].scores = ["first": 1]
scores["second"] = 2
dict[bool,str].labels = [2: "yes",0: "no"]
bool.flags[2]
flags[0] = 0.5
u8.bytes[2]
u8.pos = 1
bytes[pos] = 255
terminal.paste -> "${fractions[0]} ${fractions[2]} ${scores[\"second\"]}"
terminal.paste -> "${scores.has(\"second\")} ${labels[true]} ${flags[0]} ${bytes[pos]}"
EOF
printf '4 3 2\ntrue yes true 255\n' > expected

reject() {
    printf '%s\n' "$@" > bad.wnd
    if "$wind" "$collector" --check --diag=compact bad.wnd > out 2> err; then exit 1; fi
    grep -qF "$problem" err
    test ! -e output_ast.c
}

for collector in --wgc --boehm; do
    problem='list element: expected `int`, found `str`'
    reject 'list[int].nums = [1,"oops"]'
    reject 'list[int].nums' 'nums.add("oops")'
    reject 'list[int].nums' 'nums[0] = "oops"'
    problem='collection index: expected an integer'
    reject 'list[int].nums' 'terminal.paste -> nums[0.5]'
    reject 'list[int].nums' 'nums["zero"] = 1'
    reject 'int.nums[2]' 'nums[0.5] = 1'
    problem='array element: expected `int`, found `frac`'
    reject 'int.nums[2]' 'nums[0] = 1.5'
    problem='compound assignment requires a numeric array element'
    reject 'str.words[2]' 'words[0] += "oops"'
    problem="collection assignment requires '=' and matching list or dictionary types"
    reject 'list[int].nums' 'list[str].words' 'nums = words'
    problem='dictionary key: expected `str`, found `int`'
    reject 'dict[str,frac].scores = [1: 2]'
    reject 'dict[str,frac].scores' 'scores[1] = 2'
    reject 'dict[str,frac].scores' 'terminal.paste -> scores[1]'
    reject 'dict[str,frac].scores' 'terminal.paste -> scores.has(1)'
    problem='dictionary value: expected `frac`, found `str`'
    reject 'dict[str,frac].scores = ["key": "oops"]'
    reject 'dict[str,frac].scores' 'scores["key"] = "oops"'
    "$wind" "$collector" --check good.wnd
done

for collector in --wgc --boehm; do
    WGC_STRESS=1 "$wind" "$collector" -s good.wnd > actual
    diff -u expected actual
done
printf '%s\n' 'Wind Hosted collection types: OK'
