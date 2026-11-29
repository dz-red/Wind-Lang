#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"
profile=--target=x86_64-elf

cat > scalar.wnd <<'EOF'
target freestanding
use arithmetic

func signed_wrap(i32.n) -> i32
    return n + 1
end

func unsigned_wrap(u32.n) -> u32
    return 1 + n
end

func byte_wrap(u8.n) -> u8
    n += 1
    return n
end

func narrow() -> u8
    return u8(u32(4294967295))
end

func minimum() -> i32
    return -2147483648
end

func negate(i32.n) -> i32
    return -n
end

func signed_conversion(u32.n) -> i32
    return i32(n)
end

func scoped(u32.n) -> u32
    var result = twice(n)
    if result > 10
        u32.n = 1
        result -= u32.n
    end
    while n > 0
        n -= 1
        if n == 2
            continue
        end
        result += 1
    end
    return result
end

func ordered(i32.n) -> bool
    if n < 0
        return true
    else
        return false
    end
end

func widen_negative() -> u32
    return u32(-1)
end
EOF
cat > arithmetic.wnd <<'EOF'
func twice(u32.n) -> u32
    return n * 2
end
EOF

PATH=/nonexistent "$wind" --check "$profile" scalar.wnd
PATH=/nonexistent "$wind" --check --freestanding "$profile" arithmetic.wnd
PATH=/nonexistent "$wind" --emit-c "$profile" scalar.wnd > scalar.c
test ! -e app
test ! -e output_ast.c
if grep -E '(^#include|wind_gc|GC_INIT|[[:space:]]main\()' scalar.c; then exit 1; fi
gcc -std=gnu11 -Wall -Wextra -Werror -ffreestanding -O0 -fno-stack-protector -c scalar.c -o scalar.o
test -z "$(nm -u scalar.o)"

cat > harness.c <<'EOF'
#include <assert.h>
#include <stdint.h>
#include "scalar.c"

int main(void) {
    assert(wind_f_1(INT32_MAX) == INT32_MIN);
    assert(wind_f_2(UINT32_MAX) == 0);
    assert(wind_f_3(UINT8_MAX) == 0);
    assert(wind_f_4() == UINT8_MAX);
    assert(wind_f_5() == INT32_MIN);
    assert(wind_f_6(INT32_MIN) == INT32_MIN);
    assert(wind_f_7(UINT32_MAX) == -1);
    assert(wind_f_8(6) == 16);
    assert(wind_f_9(-1) == 1 && wind_f_9(0) == 0);
    assert(wind_f_10() == UINT32_MAX);
}
EOF
for mode in -O0 -O2; do
    gcc -std=gnu11 "$mode" -Wall -Wextra -Werror harness.c -o harness
    ./harness
done
gcc -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -no-pie harness.c -o harness-sanitized
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 ./harness-sanitized

reject() {
    status=0
    PATH=/nonexistent "$wind" --diag=compact "$profile" --emit-c bad.wnd > output 2> error || status=$?
    test "$status" -eq 1
    test ! -s output
    grep -F "$1" error
}

printf '%s\n' 'target freestanding' 'func bad() -> u8' '    return 256' 'end' > bad.wnd
reject 'error[W6003]: integer literal does not fit in `u8`'
printf '%s\n' 'target freestanding' 'func bad() -> i32' '    return -2147483649' 'end' > bad.wnd
reject 'error[W6003]: integer literal does not fit in `i32`'
printf '%s\n' 'target freestanding' 'func bad() -> u32' '    return 184467440737095516160' 'end' > bad.wnd
reject 'error[W6003]: integer literal does not fit in `u32`'
printf '%s\n' 'target freestanding' 'func bad(u32.n) -> u8' '    return n' 'end' > bad.wnd
reject 'error[W6003]: expected `u8`, found `u32`'
printf '%s\n' 'target freestanding' 'use arithmetic' 'func bad(u8.n) -> u32' '    return twice(n)' 'end' > bad.wnd
reject 'error[W6003]: expected `u32`, found `u8`'
printf '%s\n' 'target freestanding' 'func bad(u8.n) -> i32' '    return i32.n' 'end' > bad.wnd
reject 'error[W6003]: type prefix does not match'
printf '%s\n' 'target freestanding' 'func bad() -> u8' '    u8.n' '    return n' 'end' > bad.wnd
reject 'error[W6003]: a freestanding local declaration requires an initializer'
printf '%s\n' 'target freestanding' 'func bad() -> u8' '    return missing' 'end' > bad.wnd
reject 'error[W6003]: unknown local variable `missing`'
printf '%s\n' 'target freestanding' 'func bad() -> u8' '    if false' '        return 1' '    end' 'end' > bad.wnd
reject 'error[W6003]: not all paths return a value'

printf '%s\n' 'var u32 = 7' 'func i32(int.x) -> int' '    return x' 'end' 'terminal.paste -> i32(u32)' > hosted.wnd
"$wind" --diag=compact hosted.wnd
test "$(./app)" = 7

printf '%s\n' 'Freestanding scalars and C emission: OK'
