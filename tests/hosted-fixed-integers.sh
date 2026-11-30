#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
runtime=$(realpath "$(dirname "$0")/../runtime")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"

cat > common.wnd <<'EOF'
func next(i32.value) -> i32
    return value + 1
end

func byte(u8.value) -> u8
    value *= 2
    return value
end
EOF
cat > hosted.wnd <<'EOF'
use common
global u32.big = 4294967295
terminal.paste -> next(2147483647)
terminal.paste -> byte(255)
u8.small = 255
small += 2
terminal.paste -> "byte: ${u8.small}"
u8.context = [255 + 1] + small
terminal.paste -> context
terminal.paste -> big
terminal.paste -> i32(big)
terminal.paste -> u32(-1)
terminal.paste -> str(big)
i32.values[2]
values[0] = -2147483648
values[0] -= 1
terminal.paste -> values[0]
terminal.paste -> 4294967295 == big
func guarded(i32.n) -> i32
    try
        n += 1
        return n
    catch
        return 0
    end
end
terminal.paste -> guarded(2147483647)
EOF
cat > expected <<'EOF'
-2147483648
254
byte: 1
1
4294967295
-1
4294967295
4294967295
2147483647
true
-2147483648
EOF
for gc in --wgc --boehm; do
    "$wind" "$gc" --check --diag=compact hosted.wnd
    "$wind" "$gc" --diag=compact hosted.wnd
    WGC_STRESS=1 ./app > actual
    diff -u expected actual
    if [ "$gc" = --wgc ]; then
        gcc -O0 -g -fsanitize=address,undefined -fno-omit-frame-pointer -no-pie -I"$runtime" \
            output_ast.c "$runtime/gc.c" "$runtime/strings_gc.c" "$runtime/collections_gc.c" \
            -lm -o sanitized
        ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 WGC_STRESS=1 ./sanitized > actual
        diff -u expected actual
    fi
done
PATH=/nonexistent "$wind" --freestanding --target=x86_64-elf --check common.wnd
cat > names.wnd <<'EOF'
list[int].u8 = [1, 2]
u8.add(3)
func i32(int.u32) -> int
    return u32 + 1
end
terminal.paste -> i32(u8.len)
EOF
"$wind" --diag=compact names.wnd
test "$(./app)" = 4

reject() {
    cat > bad.wnd
    if "$wind" --check --diag=compact bad.wnd > output 2> error; then exit 1; fi
    grep -F "$1" error
}
reject 'integer literal does not fit in `u8`' <<'EOF'
u8.byte = 256
EOF
reject 'integer literal does not fit in `i32`' <<'EOF'
i32.value = -2147483649
EOF
reject 'integer literal does not fit in `u32`' <<'EOF'
u32.value = 18446744073709551616
EOF
reject 'expected `u32`, found `u8`' <<'EOF'
func accept(u32.value)
end
accept(u8(1))
EOF
reject 'expected `u8`, found `u32`' <<'EOF'
func wrong() -> u8
    return u32(1)
end
EOF
reject 'expected `int`, found `u32`' <<'EOF'
int.value = u32(1)
EOF
reject 'expected `u8`, found `u32`' <<'EOF'
u8.byte = 0
byte += u32(1)
EOF
reject 'division and remainder are not available for fixed-width integers' <<'EOF'
u8.byte = 1
terminal.paste -> byte / 1
EOF
reject 'expects 1 argument(s), got 0' <<'EOF'
func accept(u8.value)
end
accept()
EOF
reject 'not all paths return a value' <<'EOF'
func partial(bool.ok) -> u8
    if ok
        return 1
    end
end
EOF

printf '%s\n' 'Hosted fixed-width integers: OK'
