// SPDX-License-Identifier: GPL-3.0-only
#ifndef WNDPKG_MANAGER_H
#define WNDPKG_MANAGER_H

#include "wndpkg/package.h"

WpkStatus wpk_install_local(const WpkEnvironment *env, const char *path, WpkPackage *package, WpkError *error);
typedef enum {
    WPK_INSTALL_PATH, WPK_INSTALL_SPEC, WPK_INSTALL_FILE, WPK_INSTALL_GIT, WPK_UPGRADE, WPK_DOWNGRADE,
    WPK_UNINSTALL, WPK_LIST, WPK_DOCTOR, WPK_RECOVER, WPK_STORE_INIT, WPK_STORE_REGISTER,
    WPK_STORE_UNREGISTER, WPK_GC, WPK_CLEAN
} WpkCommand;

WpkStatus wpk_manage(const WpkEnvironment *env, WpkCommand command, const char *argument,
                     const char *registry, int offline, int dry_run, WpkError *error);

#endif
