#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"

cat > boundary.wnd <<'EOF'
target freestanding
use platform
extern func board_idle() -> void

func internal(u8.n) -> u8
    return n + 1
end

export func wind_entry(ptr[u32].out, u8.seed, i32.delta) -> u32
    var result = board_mix(out, internal(seed), delta)
    board_idle()
    return result
end

export func untouched() -> ptr[u8]
    return null
end
EOF
cat > platform.wnd <<'EOF'
extern func board_mix(ptr[u32].out, u8.seed, i32.delta) -> u32
extern func unused_hook() -> void
EOF

PATH=/nonexistent "$wind" --check --target=x86_64-elf boundary.wnd
PATH=/nonexistent "$wind" --emit-c --target=x86_64-elf boundary.wnd > boundary.c
test ! -e output_ast.c
cat > harness.c <<'EOF'
#include <assert.h>
#include <stdint.h>

static int idle_count;
uint32_t wind_entry(uint32_t *, uint8_t, int32_t);
uint8_t *untouched(void);

uint32_t board_mix(uint32_t *out, uint8_t seed, int32_t delta) {
    assert(seed == 0 && delta == INT32_MIN);
    return *out += 10;
}

void board_idle(void) { ++idle_count; }

int main(void) {
    uint32_t state = 32;
    assert(wind_entry(&state, UINT8_MAX, INT32_MIN) == 42);
    assert(state == 42 && idle_count == 1 && untouched() == 0);
}
EOF
for opt in -O0 -O2; do
    gcc "$opt" -std=gnu11 -Wall -Wextra -Werror -ffreestanding -fno-stack-protector -c boundary.c -o boundary.o
    nm -g --defined-only boundary.o | awk '{print $3}' | LC_ALL=C sort > exports
    printf '%s\n' untouched wind_entry > expected
    diff -u expected exports
    nm -u boundary.o | awk '{print $2}' | LC_ALL=C sort > imports
    printf '%s\n' board_idle board_mix > expected
    diff -u expected imports
    gcc "$opt" harness.c boundary.o -o harness
    ./harness
done
gcc -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -no-pie \
    harness.c boundary.c -o harness-sanitized
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 ./harness-sanitized

reject() {
    cat > bad.wnd
    if PATH=/nonexistent "$wind" --freestanding --target=x86_64-elf --check --diag=compact bad.wnd > output 2> error; then
        exit 1
    fi
    test ! -s output
    grep -F "$1" error
}

reject 'error[W6003]: ABI parameters require' <<'EOF'
extern func bad(int.x) -> void
EOF
reject 'error[W6003]: ABI return types require' <<'EOF'
export func bad() -> bool
    return true
end
EOF
reject 'error[W6003]: name `memcpy` is reserved in the freestanding ABI' <<'EOF'
extern func memcpy() -> void
EOF
reject 'error[W6003]: name `__stack_chk_fail` is reserved in the freestanding ABI' <<'EOF'
extern func __stack_chk_fail() -> void
EOF
reject 'error[W6003]: duplicate function name' <<'EOF'
extern func duplicate() -> void
export func duplicate()
end
EOF
reject 'error[W6003]: expected `u8`, found `u32`' <<'EOF'
extern func small(u8.n) -> void
func caller(u32.n)
    small(n)
end
EOF
reject 'error[W6002]: functions must be declared at the top level' <<'EOF'
func caller()
    extern func nested() -> void
end
EOF
printf '%s\n' 'export func forbidden()' 'end' > unwanted.wnd
reject 'unwanted.wnd:1:1: error[W6002]: `export func` is only available in the entry file' <<'EOF'
use unwanted
EOF
reject 'expected an explicit result type for `extern func`' <<'EOF'
extern func missing(i32.n)
EOF
cat > hosted-ast.wnd <<'EOF'
func extern(int.x) -> int
    return x + 1
end
EOF
"$wind" --ast hosted-ast.wnd > tree
grep -F 'Func extern(int x) -> int' tree >/dev/null
cat > hosted.wnd <<'EOF'
func add_one(int.x) -> int
    return x + 1
end
var export = 41
terminal.paste -> add_one(export)
EOF
"$wind" --diag=compact hosted.wnd
test "$(./app)" = 42
printf '%s\n' 'Freestanding C ABI: OK'
