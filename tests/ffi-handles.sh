#!/bin/sh
set -eu
wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; find "$tmp" -depth -type d -exec rmdir {} +' EXIT
cd "$tmp"
mkdir bindings
export CPATH="$tmp"

cat > bindings/files.windbind <<'EOF'
header <stdio.h>
link "c"
resource file fopen fclose
borrow_cstr fopen 1
borrow_cstr fopen 2
borrow_handle fgetc 1 file
EOF
cat > wind_handle_fixture.h <<'EOF'
#include <stdlib.h>
struct box { int value; };
struct another { int value; };
static inline struct box *box_new(int value) {
    struct box *box = malloc(sizeof *box);
    if (box) box->value = value;
    return box;
}
static inline void box_close(struct box *box) { free(box); }
static inline void another_close(struct another *box) { free(box); }
static inline int box_read(const struct box *box) { return box->value; }
static inline int box_run(struct box *box, int (*fn)(int)) { return fn(box->value); }
static inline struct box *box_missing(void) { return NULL; }
static inline void box_missing_close(struct box *box) { free(box); }
static inline struct box *box_single(void) { static struct box box; return &box; }
static inline void box_single_close(struct box *box) { (void)box; }
EOF
cat > bindings/boxes.windbind <<'EOF'
header <wind_handle_fixture.h>
link "c"
resource box box_new box_close
resource missing box_missing box_missing_close
resource singleton box_single box_single_close
borrow_handle box_read 1 box
borrow_handle box_run 1 box
borrow_callback box_run 2
EOF
cat > works.wnd <<'EOF'
c.import <files>
c.import <boxes>
func grow(int.depth) -> int
    var spare = boxes.box_new(depth)
    int.extra = 5
    if depth > 0
        extra = grow(depth - 1)
    end
    boxes.box_close(spare)
    return extra
end
func nested(int.n) -> int
    return n + grow(20)
end
var file = files.fopen("input", "r")
var alias = file
var box = boxes.box_new(42)
terminal.paste -> "${files.fgetc(alias)} ${boxes.box_read(box)}"
terminal.paste -> boxes.box_run(box, nested)
boxes.box_close(box)
terminal.paste -> files.fclose(file)
EOF
printf 'A' > input
if ! "$wind" --check --diag=compact works.wnd > /dev/null 2> error; then
    if grep -Fq 'automatic bindings require libclang' error; then
        printf '%s\n' 'External handles: skipped (libclang unavailable)'
        exit 0
    fi
    cat error >&2
    exit 1
fi

cat > stale.wnd <<'EOF'
c.import <boxes>
var box = boxes.box_new(42)
var alias = box
boxes.box_close(box)
box = boxes.box_new(20)
boxes.box_read(alias)
EOF
cat > double_close.wnd <<'EOF'
c.import <boxes>
var box = boxes.box_new(42)
boxes.box_close(box)
boxes.box_close(box)
EOF
cat > pinned.wnd <<'EOF'
c.import <boxes>
global var box = boxes.box_new(42)
func close_box(int.n) -> int
    boxes.box_close(box)
    return n
end
boxes.box_run(box, close_box)
EOF
printf '%s\n' 'c.import <boxes>' 'boxes.box_missing()' > null.wnd
printf '%s\n' 'c.import <boxes>' 'boxes.box_single()' 'boxes.box_single()' > duplicate.wnd
reject_run() {
    "$wind" "$1" --diag=compact "$2"
    status=0
    ./app > output 2> error || status=$?
    test "$status" -eq 1
    grep -F "$3" error
}
for mode in --wgc --boehm; do
    "$wind" "$mode" --diag=compact works.wnd
    test "$(WGC_STRESS=1 ./app)" = '65 42
47
0'
    reject_run "$mode" stale.wnd 'C resource is closed or invalid'
    reject_run "$mode" double_close.wnd 'C resource is closed or invalid'
    reject_run "$mode" pinned.wnd 'cannot close a C resource while it is borrowed'
    reject_run "$mode" null.wnd 'C resource constructor returned NULL'
    reject_run "$mode" duplicate.wnd 'C resource constructor returned an already owned pointer'
done

reject_check() {
    status=0
    "$wind" --check --diag=compact bad.wnd > /dev/null 2> error || status=$?
    test "$status" -eq 1
    grep -F "$1" error
}
printf '%s\n' 'c.import <files>' 'c.import <boxes>' 'var box = boxes.box_new(42)' \
    'files.fclose(box)' > bad.wnd
reject_check 'expects `files.file`, found `boxes.box`'
printf '%s\n' 'c.import <boxes>' 'var box = boxes.box_new(42)' 'int.list.nums = [1, box]' > bad.wnd
reject_check 'C handles cannot be used as list elements'
sed '/^borrow_handle box_read/d' bindings/boxes.windbind > bindings/unbound.windbind
printf '%s\n' 'c.import <unbound>' 'unbound.box_read(unbound.box_new(1))' > bad.wnd
reject_check 'needs a matching `borrow_handle` rule'
sed 's/resource box box_new box_close/resource box box_new another_close/' \
    bindings/boxes.windbind > bindings/wrong.windbind
printf '%s\n' 'c.import <wrong>' 'wrong.box_new(1)' > bad.wnd
reject_check 'needs a constructor and a matching int or void destructor'
printf '%s\n' 'External handles: OK'
