#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; find "$tmp" -depth -type d -exec rmdir {} +' EXIT
cd "$tmp"
export LC_ALL=C
profile=--target=x86_64-elf

cat > pure.wnd <<'EOF'
target freestanding

global u32.cells[4]
export func accumulate(u32.index, u32.value) -> u32
    cells[index] += value
    return cells[index]
end
EOF
PATH=/nonexistent "$wind" "$profile" --check pure.wnd
"$wind" "$profile" pure.wnd
test -z "$(nm -u pure.o)"
test "$(nm -g --defined-only pure.o | awk '{print $2,$3}')" = 'T accumulate'
printf 'target freestanding\n' > empty.wnd
"$wind" "$profile" empty.wnd
test -z "$(nm -g empty.o 2>/dev/null)"
test ! -e output_ast.c
test ! -e app

cat > bridge.wnd <<'EOF'
target freestanding
extern func board_add(u32.x, ptr[u32].p) -> u32
extern func never_used() -> void

export func dispatch(ptr[u32].p) -> u32
    return board_add(10, p)
end
EOF
mkdir 'build output'
"$wind" --cc="$(command -v gcc)" "$profile" -o 'build output/-bridge.o' bridge.wnd
test "$(nm -u 'build output/-bridge.o' | awk '{print $1,$2}')" = 'U board_add'
cat > hosted.c <<'EOF'
#include <assert.h>
#include <stdint.h>
uint32_t accumulate(uint32_t, uint32_t);
uint32_t dispatch(uint32_t *);
uint32_t board_add(uint32_t x, uint32_t *p) { return *p += x; }
int main(void) {
    uint32_t value = 32;
    assert(dispatch(&value) == 42 && value == 42);
    assert(accumulate(3, 20) == 20 && accumulate(3, 22) == 42);
}
EOF
gcc -no-pie hosted.c pure.o 'build output/-bridge.o' -o hosted
./hosted
mkdir './@quotes "and spaces"'
cp pure.wnd './@quotes "and spaces"/source.wnd'
"$wind" "$profile" -o '@quotes "and spaces"/pure.o' './@quotes "and spaces"/source.wnd'

cat > shim <<'EOF'
#!/bin/sh
if [ "$1" = -dumpmachine ]; then
    printf '%s\n' "${WIND_TEST_TRIPLET:-x86_64-elf}"
    exit
fi
if [ "${WIND_TEST_FAIL:-0}" = 1 ]; then
    printf 'controlled compiler failure\n' >&2
    exit 1
fi
while [ "$#" -gt 0 ]; do
    if [ "$1" = -o ]; then
        cp "$WIND_TEST_OBJECT" "$2"
        exit
    fi
    shift
done
exit 2
EOF
chmod +x shim
printf 'previous artifact\n' > keep.o
cp keep.o original
reject() {
    expected=$1
    shift
    if "$wind" --diag=compact "$@" > output 2> error; then
        printf 'Expected failure: %s\n' "$expected" >&2
        exit 1
    fi
    grep -F "$expected" error
    test ! -s output
    cmp keep.o original
    test -z "$(find . -type d -name '.wind-*' -print)"
}
fixture() {
    gcc -c -x assembler -o fixture.o -
}
audit_reject() {
    WIND_TEST_OBJECT="$PWD/fixture.o" reject "$1" "$profile" --cc=./shim -o keep.o pure.wnd
}
fixture <<'EOF'
.globl accumulate
.type accumulate,@function
accumulate:
    call memcpy
    ret
.size accumulate, .-accumulate
EOF
audit_reject 'unexpected undefined symbol `memcpy`'
fixture <<'EOF'
.globl accumulate
.type accumulate,@function
accumulate:
    call __stack_chk_fail
    ret
.size accumulate, .-accumulate
EOF
audit_reject 'unexpected undefined symbol `__stack_chk_fail`'
fixture <<'EOF'
.section .tbss,"awT",@nobits
.space 4
.text
.globl accumulate
.type accumulate,@function
accumulate:
    ret
.size accumulate, .-accumulate
EOF
audit_reject 'unexpected section `.tbss`'
fixture <<'EOF'
.section .init_array,"aw",@init_array
.quad 0
.text
.globl accumulate
.type accumulate,@function
accumulate:
    ret
.size accumulate, .-accumulate
EOF
audit_reject 'unexpected section `.init_array`'
fixture <<'EOF'
.text
.globl accumulate
.type accumulate,@function
accumulate:
    .reloc ., R_X86_64_GOTPCREL, accumulate
    .long 0
    ret
.size accumulate, .-accumulate
EOF
audit_reject 'unsupported relocation type'
fixture <<'EOF'
.text
.globl accumulate
.type accumulate,@function
accumulate:
    .reloc ., R_X86_64_32, accumulate
    .long 0
    ret
.size accumulate, .-accumulate
EOF
offset=$(readelf -SW fixture.o | awk '$3 == ".rela.text" {print $6}')
printf '\040' | dd of=fixture.o bs=1 seek="$((0x$offset))" conv=notrunc status=none
audit_reject 'malformed or unsupported ELF metadata'
fixture <<'EOF'
.text
.weak board_add
.globl dispatch
.type dispatch,@function
dispatch:
    call board_add
    ret
.size dispatch, .-dispatch
EOF
WIND_TEST_OBJECT="$PWD/fixture.o" reject 'unsupported binding or visibility for symbol `board_add`' \
    "$profile" --cc=./shim -o keep.o bridge.wnd
fixture <<'EOF'
.text
.globl not_accumulate
.type not_accumulate,@function
not_accumulate:
    ret
.size not_accumulate, .-not_accumulate
EOF
audit_reject 'unexpected exported symbol `not_accumulate`'
fixture <<'EOF'
.text
.local accumulate
.type accumulate,@function
accumulate:
    ret
.size accumulate, .-accumulate
EOF
audit_reject 'missing exported function `accumulate`'
cp pure.o fixture.o
printf '\267\000' | dd of=fixture.o bs=1 seek=18 conv=notrunc status=none
audit_reject 'not an ELF64 relocatable object for x86_64-elf'
head -c 63 pure.o > fixture.o
audit_reject 'not an ELF64 relocatable object for x86_64-elf'
cp pure.o fixture.o
printf '\377\377\377\377\377\377\377\377' | dd of=fixture.o bs=1 seek=40 conv=notrunc status=none
audit_reject 'malformed or unsupported ELF metadata'
WIND_TEST_TRIPLET=aarch64-elf reject 'incompatible GCC target' --cc=./shim "$profile" -o keep.o pure.wnd
WIND_TEST_FAIL=1 reject 'GCC could not compile the freestanding C' --cc=./shim "$profile" -o keep.o pure.wnd
reject 'cannot find GCC executable' --cc=./does-not-exist "$profile" -o keep.o pure.wnd
reject 'output would overwrite a source file' "$profile" -o pure.wnd pure.wnd
reject 'only available when building a freestanding object' "$profile" --check -o keep.o pure.wnd
printf 'Freestanding object: OK\n'
