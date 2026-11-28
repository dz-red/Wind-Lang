#!/bin/sh
set -eu
wind=$(realpath "${1:-./wind}")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; find "$tmp" -depth -type d -exec rmdir {} +' EXIT
cd "$tmp"
mkdir bindings
export CPATH="$tmp"

cat > wind_retained_fixture.h <<'EOF'
#include <pthread.h>
#include <stdlib.h>

typedef int (*Handler)(int);
static Handler active, stale, secondary;
static inline void events_on(Handler cb) { active = cb; }
static inline void events_off(void) { stale = active; active = NULL; }
static inline void second_on(Handler cb) { secondary = cb; }
static inline void second_off(void) { secondary = NULL; }
static inline int events_fire(int value) { return active(value); }
static inline int second_fire(int value) { return secondary(value); }
static inline int events_stale(void) { return stale(1); }
static inline int events_direct(Handler cb, int value) { return cb(value); }
static inline void *event_worker(void *unused) { (void)unused; active(1); return NULL; }
static inline int events_other_thread(void) {
    pthread_t thread;
    if (pthread_create(&thread, NULL, event_worker, NULL)) return -1;
    return pthread_join(thread, NULL);
}
static inline void call_on(Handler cb) { active = cb; (void)active(1); }
static inline void call_off(void) { (void)active(2); active = NULL; }
static inline void bad_stop(int ignored) { (void)ignored; }
EOF
cat > bindings/events.windbind <<'EOF'
header <wind_retained_fixture.h>
link "pthread"
retain_callback events_on events_off
retain_callback second_on second_off
retain_callback call_on call_off
borrow_callback events_direct 1
EOF
cat > works.wnd <<'EOF'
c.import <events>
global int.last = 0
func add(int.n) -> int
    last = n
    return n + 1
end
func twice(int.n) -> int
    try
        throw "handled" + " inside"
    catch
        return n * 2
    end
end
events.events_on(add)
events.second_on(twice)
terminal.paste -> events.events_fire(41)
terminal.paste -> events.second_fire(21)
terminal.paste -> events.events_direct(add, 40)
events.events_off()
events.second_off()
events.events_on(twice)
terminal.paste -> events.events_fire(22)
events.events_off()
events.call_on(add)
terminal.paste -> last
events.call_off()
terminal.paste -> last
EOF
if ! "$wind" --check --diag=compact works.wnd > /dev/null 2> error; then
    if grep -Fq 'automatic bindings require libclang' error; then
        printf '%s\n' 'Retained callbacks: skipped (libclang unavailable)'
        exit 0
    fi
    cat error >&2
    exit 1
fi
cat > prefix.wnd <<'EOF'
c.import <events>
func answer(int.n) -> int
    return n
end
events.events_on(answer)
EOF
cp prefix.wnd stale.wnd
printf '%s\n' 'events.events_off()' 'events.events_stale()' >> stale.wnd
cp prefix.wnd cross_thread.wnd
printf '%s\n' 'events.events_other_thread()' >> cross_thread.wnd
cp prefix.wnd duplicate.wnd
printf '%s\n' 'events.events_on(answer)' >> duplicate.wnd
cp prefix.wnd shared.wnd
printf '%s\n' 'events.second_on(answer)' >> shared.wnd
cat > reentrant.wnd <<'EOF'
c.import <events>
func stop(int.n) -> int
    events.events_off()
    return n
end
events.events_on(stop)
events.events_fire(1)
EOF
cat > escape.wnd <<'EOF'
c.import <events>
func fail(int.n) -> int
    throw "outside"
end
events.events_on(fail)
try
    events.events_fire(1)
catch
    terminal.paste -> "must not catch"
end
EOF
reject_run() {
    "$wind" "$1" --diag=compact "$2"
    status=0
    ./app > output 2> error || status=$?
    test "$status" -eq 1
    test ! -s output
    grep -F "$3" error
}
for mode in --wgc --boehm; do
    "$wind" "$mode" --diag=compact works.wnd
    test "$(WGC_STRESS=1 ./app)" = '42
42
41
44
1
2'
    reject_run "$mode" stale.wnd 'retained C callback called while inactive or on another thread'
    reject_run "$mode" cross_thread.wnd 'retained C callback called while inactive or on another thread'
    reject_run "$mode" duplicate.wnd 'C callback registration is already active or changing'
    reject_run "$mode" shared.wnd 'Wind function already has a retained C callback registration'
    reject_run "$mode" reentrant.wnd 'C callback registration is inactive, changing, or executing'
    reject_run "$mode" escape.wnd 'exception cannot escape a C callback'
done

reject_check() {
    status=0
    "$wind" --check --diag=compact bad.wnd > /dev/null 2> error || status=$?
    test "$status" -eq 1
    grep -F "$1" error
}
printf '%s\n' 'c.import <events>' 'events.events_on(1)' > bad.wnd
reject_check 'requires a named Wind function with the exact signature'
sed 's/retain_callback events_on events_off/retain_callback events_on bad_stop/' \
    bindings/events.windbind > bindings/wrong.windbind
printf '%s\n' 'c.import <wrong>' 'wrong.events_on(1)' > bad.wnd
reject_check 'requires a void registration taking one callback'
printf '%s\n' 'Retained callbacks: OK'
