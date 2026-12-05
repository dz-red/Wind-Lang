#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail

previous_url=
export WIND_VERSION=${TAG#v}
if [[ $1 == candidate ]]; then
    base=http://127.0.0.1:8080
    python3 -m http.server 8080 --bind 127.0.0.1 --directory site > "$RUNNER_TEMP/wind-http.log" 2>&1 &
    pid=$!
    trap 'kill "$pid"' EXIT
    for attempt in {1..10}; do
        if curl -fs "$base/RELEASE.txt" > /dev/null; then break; fi
        sleep 1
    done
    if [[ -n ${PREVIOUS:-} ]]; then
        test "$(curl -fsS --retry 3 "$PAGES_URL/RELEASE.txt")" = "$PREVIOUS"
        previous_url=$PAGES_URL
        export WIND_PREVIOUS_VERSION=${PREVIOUS#v}
    fi
else
    base=$PAGES_URL
    curl --proto '=https' -fsS --retry 5 "$base/SHA256SUMS" | cmp - site/SHA256SUMS
    if [[ -n ${PREVIOUS:-} ]]; then
        previous_url=$PAGES_URL/archive/$PREVIOUS
        test "$(curl --proto '=https' -fsS --retry 5 "$previous_url/RELEASE.txt")" = "$PREVIOUS"
        export WIND_PREVIOUS_VERSION=${PREVIOUS#v}
    fi
fi
test "$(curl -fsS --retry 3 "$base/RELEASE.txt")" = "$TAG"
docker run --rm --network host -v "$PWD/site:/pins:ro" -v "$PWD/packaging:/recipes:ro" \
    -e WIND_VERSION -e WIND_PREVIOUS_VERSION "$IMAGE" \
    sh /recipes/pages/test.sh "$TARGET" "$FAMILY" "$SUITE" "$base" "$previous_url"
