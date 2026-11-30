#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp/bindings" "$tmp"' EXIT
cd "$tmp"
mkdir bindings

printf '%s\n' 'terminal.paste -> 42' > plain.wnd
PATH=/nonexistent "$wind" --check plain.wnd
printf '%s\n' 'c.import <wind_optional_fixture>' > bad.wnd
if PATH=/nonexistent "$wind" --check --diag=compact bad.wnd > out 2> err; then exit 1; fi
grep -qF 'binding `wind_optional_fixture` not found' err

cat > bindings/wind_optional_fixture.windbind <<'EOF'
header <math.h>
link "m"
func root(frac.x) -> frac = sqrt
EOF
cat > helper.wnd <<'EOF'
c.import <wind_optional_fixture>
func root_of(frac.n) -> frac
    return wind_optional_fixture.root(n)
end
EOF
cat > smoke.wnd <<'EOF'
take root_of from helper
c.import <wind_optional_fixture>
terminal.paste -> root_of(81.0)
EOF
PATH=/nonexistent "$wind" --check smoke.wnd
test ! -e output_ast.c
test "$("$wind" --ast smoke.wnd | grep -c 'C import <wind_optional_fixture>')" -eq 1
for mode in --wgc --boehm; do
    test "$("$wind" "$mode" -s smoke.wnd)" = 9
done
printf '%s\n' 'Optional WindBind: OK'
