// SPDX-License-Identifier: GPL-3.0-only
#include "wndpkg/package.h"
#include <assert.h>

int main(void) {
    const char *valid[] = {
        "0.0.0", "0.1.0", "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta",
        "1.0.0-beta", "1.0.0-beta.2", "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0",
        "1.2.3+build.002", "2.0.0-0+02", "999999999999999999999999.0.0"
    };
    const char *invalid[] = {
        "", "01.2.3", "1.02.3", "1.2.03", "1.2", "1.2.3.4", "v1.2.3", "latest",
        "1.2.3-", "1.2.3+", "1.2.3-01", "1.2.3-abc..1", "1.2.3+foo.", "1.2.3+foo_bar", " 1.2.3"
    };
    for (size_t i = 0; i < sizeof valid / sizeof *valid; ++i) {
        assert(wpk_semver_valid(valid[i]));
        if (i) {
            assert(wpk_semver_compare(valid[i - 1], valid[i]) < 0);
            assert(wpk_semver_compare(valid[i], valid[i - 1]) > 0);
        }
    }
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i)
        assert(!wpk_semver_valid(invalid[i]));
    assert(wpk_semver_compare("1.2.3+01", "1.2.3+99") == 0);
    assert(wpk_semver_compare("1.2.3-99999999999999", "1.2.3-100000000000000") < 0);
    assert(wpk_package_name("a1_helper"));
    assert(!wpk_package_name("aux"));
    assert(!wpk_package_name("class"));
    assert(!wpk_package_name("A"));
    assert(!wpk_package_name("../a"));
    assert(wpk_entry_path("src/entry.wnd"));
    assert(!wpk_entry_path("src/../entry.wnd"));
    assert(!wpk_entry_path("src\\entry.wnd"));
    assert(!wpk_entry_path("aux/file.wnd"));
    assert(wpk_requirement_matches("^0.2.3", "0.2.12", ""));
    assert(!wpk_requirement_matches("^0.2.3", "0.3.0", ""));
    assert(!wpk_requirement_matches("^0.0.3", "0.0.4", ""));
    assert(wpk_requirement_matches("~2.1.1", "2.1.10", ""));
    assert(!wpk_requirement_matches("~2.1.1", "2.2.0", ""));
    assert(wpk_requirement_matches(">=2.0.0 <4.0.0", "3.0.0", ""));
    assert(!wpk_requirement_matches(">=2.0.0 <4.0.0", "4.0.0", ""));
    assert(wpk_requirement_matches("=1.2.3-rc.1", "1.2.3-rc.1", ""));
    assert(!wpk_requirement_matches("latest", "1.2.3-rc.1", ""));
    assert(!wpk_requirement_matches("latest", "", ""));
    assert(!wpk_requirement_matches("1.2.3+one", "1.2.3+two", ""));
    assert(!wpk_requirement_valid(">=1.0.0 <2.0"));
    assert(!wpk_requirement_valid("^1.0.0-rc.1"));
    assert(!wpk_requirement_valid(">=1.0.0 || <2.0.0"));
    assert(!wpk_requirement_valid("*"));
    WpkPackage remote = {.version = "1.2.3",
        .source = "registry:trusted:sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};
    assert(wpk_requirement_valid("registry:trusted:^1.0.0"));
    assert(wpk_package_matches("registry:trusted:^1.0.0", &remote));
    assert(!wpk_package_matches("registry:other:^1.0.0", &remote));
    assert(!wpk_package_matches("^1.0.0", &remote));
    return 0;
}
