// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_TYPED_H
#define WIND_TYPED_H
#include "ffi/cimports.h"
#include "wndpkg/ffi.h"

const WindCModule *wind_typed_module(const char *name, const WindSource *source, const WpkPackage *package,
                                      const WpkSelection *selection, WpkError *error);
#endif
