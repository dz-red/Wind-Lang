#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
share=$1/share
test -d "$share" || exit 0
test ! -L "$share" || exit 0

# Старые установки без манифеста: удаляем только неизменённые копии.
remove_copy() {
    file=$share/$1
    test -f "$file" && test ! -L "$file" || return 0
    parent=${file%/*}
    while test "$parent" != "$share"; do
        test ! -L "$parent" || return 0
        parent=${parent%/*}
    done
    if command -v sha256sum >/dev/null; then
        digest=$(sha256sum < "$file")
    else
        digest=$(shasum -a 256 < "$file")
    fi
    if test "${digest%% *}" = "$2"; then
        rm -f "$file"
        if test "${1%/*}" = "$old"; then rmdir "$parent" 2>/dev/null || :; fi
    fi
}

old=wind/examples/ffi/bindings
remove_copy doc/wind/RELEASE_NOTES.md c9f15bd7be679a978e3e407d30369da5ceb01d1b8b86b50aeec692bcf207597c
remove_copy doc/wind/RELEASE_NOTES.ru.md a8eec95ccc9482d648e370188ab64fa0de2b4fb680bd40fb856209bbfb268ab2
remove_copy doc/wind/RELEASE_NOTES.md 2da36f395e4e04f085f6138fc298420713ac5d2c2ce7637c7b49f8813c35009e
remove_copy doc/wind/RELEASE_NOTES.ru.md 90e720fe68154d0ac3bc584bc724173885cbabe70dc775c85bc13dfe16bfca15
remove_copy doc/wind/RELEASE_NOTES.md 41971c6c9c54c8d30618aa3958918758888d49c2bc2e9aca19c57d5e001153bc
remove_copy doc/wind/RELEASE_NOTES.ru.md 70d6134b8b94d71110d8098a13af5a21959eb3e95adadce1f5cd8503efa9d4ee
remove_copy "$old/math.windbind" 6b5e56861b81a70fa4388886b796e614b6683219b9ae48438bee152495ec573f
remove_copy "$old/zlib.windbind" 5383dc849be87670119ffe604e4483f1180297254cce9bd65bd1633a511b4297
case "$2" in
    *linux*) ;;
    *) exit 0 ;;
esac
while read -r size digest; do
    remove_copy "icons/hicolor/${size}x${size}/mimetypes/text-x-windbind.png" "$digest"
done <<EOF
32 564c972c367c0e556c2ba8d088abcb65f5b29f879cf2ff064311702cd94247cc
48 97d5f8dcc9015c5a218fca5abc6a85847420985d956b29076f00eba7ed00059c
64 9e3f0b04af08c4685d519fe8f9f5d424a35a3aae1f5b8d7406eb0c83aaa7abd9
128 561212a80e91751970b992d3cae1ed8e30ed4a91566e85caa311bf155b65aa60
256 68ed05a46f398afda3fbcde11db3a909a9b284ead6e996f205b1fc5e6ce6128e
EOF
