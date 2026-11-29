#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"
profile=--target=x86_64-elf

cat > memory.wnd <<'EOF'
target freestanding
use memory_ops
global i32.shared = 2147483647 + 1
global u8.bytes[2 * 2]
global u32.calls
global u32.words[2]

func index() -> u32
    calls += 1
    return calls
end

func rhs() -> u8
    bytes[1] = 100
    return 10
end

func exercise() -> u8
    bytes[1] = 250
    bytes[index()] += rhs()
    return bytes[1]
end

func pass_local() -> u32
    u32.value = 40
    ptr[u32].slot = null
    slot = addr(value)
    increment(slot)
    deref(ptr[u32].slot) += 1
    return value
end

func element(u32.n) -> ptr[u32]
    var slot = addr(words[n])
    return slot
end

func get_null() -> ptr[u8]
    return null
end

func equal(ptr[u8].a, ptr[u8].b) -> bool
    return null == a && b == null
end

func order() -> u32
    calls = 0
    if false && index() > 0
        return 99
    end
    if true || index() > 0
        return join(index(), index())
    end
    return 0
end
EOF
cat > memory_ops.wnd <<'EOF'
func increment(ptr[u32].p)
    deref(p) += 1
end

func join(u32.a, u32.b) -> u32
    return a * 10 + b
end
EOF
PATH=/nonexistent "$wind" --check "$profile" memory.wnd
PATH=/nonexistent "$wind" --ast "$profile" memory.wnd > tree
grep -F -- '-> ptr[u32]' tree >/dev/null
PATH=/nonexistent "$wind" --emit-c "$profile" memory.wnd > memory.c
test ! -e app
test ! -e output_ast.c
if grep -E '(^#include|wind_gc|GC_INIT|[[:space:]]main\()' memory.c; then exit 1; fi

cat > harness.c <<'EOF'
#include <assert.h>
#include <stdint.h>
#include "memory.c"

int main(void) {
    assert(wind_g_1 == INT32_MIN);
    assert(wind_g_2[0] == 0 && wind_g_2[1] == 0 && wind_g_2[3] == 0);
    assert(wind_g_3 == 0 && wind_g_4[1] == 0);
    assert(wind_f_7() == 4 && wind_g_3 == 1);
    assert(wind_f_8() == 42);
    wind_u32 *slot = wind_f_9(1);
    assert(slot == &wind_g_4[1]);
    *slot = 24;
    assert(wind_g_4[1] == 24);
    assert(wind_f_10() == 0);
    assert(wind_f_11(0, 0) && !wind_f_11(&wind_g_2[0], 0));
    assert(wind_f_12() == 12 && wind_g_3 == 2);
}
EOF
cat > boundary.c <<'EOF'
#include "memory.c"

wind_u32 call_wind(wind_u32 n) {
    wind_g_3 = 0;
    wind_u32 value = wind_f_7();
    value += wind_f_8();
    value += *wind_f_9(n);
    return value + wind_f_12();
}
EOF
for mode in -O0 -O2; do
    gcc -std=gnu11 "$mode" -Wall -Wextra -Werror -ffreestanding -fno-stack-protector -c memory.c -o memory.o
    test -z "$(nm -u memory.o)"
    gcc -std=gnu11 "$mode" -Wall -Wextra -Werror -ffreestanding -fno-stack-protector -c boundary.c -o boundary.o
    test -z "$(nm -u boundary.o)"
    gcc -std=gnu11 "$mode" -Wall -Wextra -Werror harness.c -o harness
    ./harness
done
gcc -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -no-pie harness.c -o harness-sanitized
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 ./harness-sanitized

reject() {
    {
        printf '%s\n' 'target freestanding'
        cat
    } > bad.wnd
    status=0
    PATH=/nonexistent "$wind" --diag=compact "$profile" --emit-c bad.wnd > output 2> error || status=$?
    test "$status" -eq 1
    test ! -s output
    grep -F "$1" error
}

reject 'error[W6003]: array length must be a positive integer constant' <<'EOF'
global u8.buf[0]
EOF
reject 'error[W6003]: static data exceeds the target size limit' <<'EOF'
global u32.buf[536870912]
EOF
reject 'error[W6003]: static data exceeds the target size limit' <<'EOF'
global u8.buf[2147483647]
global u8.byte
EOF
reject 'error[W6003]: constant array index is out of bounds' <<'EOF'
global u8.buf[4]
func bad() -> ptr[u8]
    return addr(buf[1 + 3])
end
EOF
reject 'error[W6003]: global initializer must be a constant expression' <<'EOF'
global u8.byte = get()
func get() -> u8
    return 42
end
EOF
reject 'error[W6003]: `addr` requires an addressable' <<'EOF'
func bad() -> ptr[u8]
    return addr(u8(1))
end
EOF
reject 'error[W6003]: expected `ptr[u8]`, found `ptr[u32]`' <<'EOF'
func bad(ptr[u32].p) -> ptr[u8]
    return p
end
EOF
reject 'error[W6003]: cannot return the address of a local variable' <<'EOF'
func bad() -> ptr[u32]
    u32.value = 42
    return addr(value)
end
EOF
reject 'error[W6003]: pointer assignment would outlive a local variable' <<'EOF'
func bad()
    ptr[u32].out = null
    if true
        u32.value = 42
        out = addr(value)
    end
end
EOF
reject 'error[W6003]: cannot return the address of a local variable' <<'EOF'
func passthrough(ptr[u8].p) -> ptr[u8]
    return p
end
func bad() -> ptr[u8]
    u8.value = 1
    return passthrough(addr(value))
end
EOF
reject 'error[W6003]: cannot return the address of a local variable' <<'EOF'
func bad(bool.again) -> ptr[u32]
    u32.value = 1
    ptr[u32].out = null
    while again
        if out != null
            return out
        end
        out = addr(value)
    end
    return null
end
EOF
reject 'error[W6003]: `null` requires a pointer type in context' <<'EOF'
func bad() -> u8
    return deref(null)
end
EOF
reject 'error[W6002]: freestanding globals must be declared at the top level' <<'EOF'
func bad()
    global u8.byte
end
EOF

printf '%s\n' 'global u8.byte' > unwanted.wnd
reject 'unwanted.wnd:1:1: error[W6002]: freestanding modules may only declare functions' <<'EOF'
use unwanted
EOF

cat > hosted.wnd <<'EOF'
func addr(int.ptr) -> int
    return ptr + 1
end
func deref(int.null) -> int
    return addr(null)
end
terminal.paste -> deref(41)
EOF
"$wind" --diag=compact hosted.wnd
test "$(./app)" = 42

printf '%s\n' 'Freestanding pointers and static data: OK'
