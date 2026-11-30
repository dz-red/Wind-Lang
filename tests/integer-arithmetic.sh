#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"

cat > good.wnd <<'EOF'
global int.calls = 0
global int.data[1 + 1]
func next_index() -> int
    calls += 1
    return 0
end
data[0] = 8
data[next_index()] /= 2
terminal.paste -> "${data[0]} ${calls}"
int.local[4 / 2]
terminal.paste -> local[1]
terminal.paste -> "${-5 % 3} ${5 % -3} ${-5 / 3} ${3 + 8 % 3 * 2}"
terminal.paste -> "${-2147483648} ${2147483647}"
terminal.paste -> "${false && 1 / 0} ${true || 1 % 0}"
EOF
printf '4 1\n0\n-2 2 -1 7\n-2147483648 2147483647\nfalse true\n' > expected

for collector in --wgc --boehm; do
    "$wind" "$collector" -s good.wnd > actual
    diff -u expected actual
    for expr in '0 - 2147483647 - 2' '2147483647 + 1' '46341 * 46341' \
                '-n' '1 / 0' '1 % 0' 'n / -1' 'n % -1'; do
        printf 'int.n = -2147483648\nterminal.paste -> %s\n' "$expr" > bad.wnd
        "$wind" "$collector" bad.wnd > out 2> err
        if ./app > out 2> err; then exit 1; fi
        grep -Eq 'integer overflow|division by zero' err
    done
    for stmt in 'int.n = 2147483647
n += 1' 'int.n = -2147483648
n /= -1'; do
        printf '%s\n' "$stmt" > bad.wnd
        "$wind" "$collector" bad.wnd > out 2> err
        if ./app > out 2> err; then exit 1; fi
        grep -q 'integer overflow' err
    done
done

for expr in '5 /% 3' '1.5 % 1' '2147483648' '-2147483649'; do
    printf 'terminal.paste -> %s\n' "$expr" > bad.wnd
    if "$wind" --check bad.wnd > out 2> err; then exit 1; fi
done

cat > free.wnd <<'EOF'
target freestanding
export func wind_add(i32.overflow) -> i32
    int.a = 41
    if overflow != 0
        a = 2147483647
    end
    a += 1
    return i32(a)
end
EOF
"$wind" -o free.o free.wnd
cat > harness.c <<'EOF'
#include <stdint.h>
extern int32_t wind_add(int32_t);
int main(int argc, char **argv) {
    (void)argv;
    return wind_add(argc > 1) != 42;
}
EOF
gcc harness.c free.o -o harness
./harness
ulimit -c 0
status=0
(./harness overflow; exit "$?") > out 2> err || status=$?
test "$status" -eq 132

printf '%s\n' 'Wind integer arithmetic: OK'
