#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"

cat > good.wnd <<'EOF'
func.add_one(u8.n) -> u8 {
    return (n + (1))
}
func.signed_step(i32.n) -> i32 {
    return (1 + n)
}
func.show(str.s, bool.flag, frac.n) -> str {
    return "${s}:${flag}:${n}"
}
u8.byte = (250)
u8.wrapped = (byte + (7))
i32.largest = (2147483647)
u32.bits = (4294967295)
u32.zero = (1 + bits)
int.minimum = -(2147483648)
console.print("${wrapped} ${add_one((255))} ${signed_step(i32.largest)} ${zero} ${minimum}")
console.print(show(("value" + "!"), (false || (true)), (1 + 2.5)))
console.print("${(7 + 1) % 3} ${-(true)} ${(254 < u8.byte)}")
EOF
printf '1 0 -2147483648 0 -2147483648\nvalue!:true:3.5\n2 -1 false\n' > expected

reject() {
    printf '%s\n' "$@" > bad.wnd
    if "$wind" "$mode" --check --diag=compact bad.wnd > out 2> err; then exit 1; fi
    grep -qF "$problem" err
}

for mode in --wgc --boehm; do
    problem='integer literal does not fit in `u8`'
    reject 'u8.byte = (256)'
    reject 'u8.byte = 1' 'console.print("${(256 + byte)}")'
    reject 'func.take_byte(u8.n) -> u8 {' 'return n' '}' 'take_byte((256))'
    reject 'func.bad() -> u8 {' 'return (256)' '}'
    problem='integer literal does not fit in `int`'
    reject 'int.n = (2147483648)'
    problem='division and remainder are not available for fixed-width integers'
    reject 'i32.n = 10' 'console.print((n / 2))'
    problem='logical operators require `bool` operands'
    reject 'u8.byte = 1' 'console.print((byte && 0.5))'
    problem='remainder requires integer operands'
    reject 'console.print((2.5 % 2))'
    problem="typed reference 'u32.byte': 'byte' has type 'u8'"
    reject 'u8.byte = 1' 'console.print("${(u32.byte)}")'
    "$wind" "$mode" --check good.wnd
    "$wind" --cc="${2:-gcc}" "$mode" good.wnd
    WGC_STRESS=1 ./app > actual
    sed "s/$(printf '\r')$//" actual > normalized
    diff -u expected normalized
done

printf '%s\n' 'Wind Hosted expression types: OK'
