# SPDX-License-Identifier: GPL-3.0-only
WPK_DIR = src/packager
WPK_BUILD = $(WPK_DIR)/build
WPK_CORE = $(WPK_BUILD)/libwndpkg-core.a
WPK_MANAGER = $(WPK_BUILD)/libwndpkg-manager.a
WPK_BIN = wndpkg$(if $(WIND_WINDOWS),.exe)
WPK_CORE_SOURCES = src/core/package.c src/core/semver.c src/core/lockfile.c src/core/managed.c src/core/resolve.c src/core/origin.c \
	src/core/native.c src/core/elf.c src/core/desktop.c src/core/sdk.c src/core/ffi.c src/core/digest.c src/core/snapshot.c \
	src/platform/platform.c vendor/tomlc99/toml.c
WPK_MANAGER_SOURCES = src/manager/install.c src/manager/environment.c src/manager/gc.c \
	src/manager/registry.c src/manager/delivery.c src/manager/git.c src/manager/buildenv.c src/manager/manual.c
WPK_CORE_OBJECTS = $(addprefix $(WPK_BUILD)/,$(WPK_CORE_SOURCES:.c=.o))
WPK_MANAGER_OBJECTS = $(addprefix $(WPK_BUILD)/,$(WPK_MANAGER_SOURCES:.c=.o))
WPK_CLI_OBJECT = $(WPK_BUILD)/src/main.o
WPK_READER_OBJ = $(WPK_BUILD)/src/manager/clang_reader.o
WPK_READER = $(if $(findstring linux,$(WIND_MACHINE)),wndpkg-clang)
WIND_CLANG_INCLUDE ?= $(patsubst %/clang-c/Index.h,%,$(lastword $(wildcard /usr/lib/llvm[0-9]*/include/clang-c/Index.h /usr/lib/llvm-*/include/clang-c/Index.h)))
WIND_CLANG_MAJOR = $(patsubst /usr/lib/llvm-%/include,%,$(filter /usr/lib/llvm-%/include,$(WIND_CLANG_INCLUDE)))
$(WPK_READER_OBJ): CPPFLAGS += $(if $(WIND_CLANG_INCLUDE),-I"$(WIND_CLANG_INCLUDE)") \
	$(if $(WIND_CLANG_MAJOR),-DWIND_CLANG_MAJOR=$(WIND_CLANG_MAJOR))
wndpkg-clang$(if $(WIND_WINDOWS),.exe): $(WPK_READER_OBJ)
	$(CC) $^ -o $@ $(LDFLAGS) $(if $(findstring linux,$(WIND_MACHINE)),-ldl)
-include $(WPK_READER_OBJ:.o=.d)
WPK_CRYPTO_CPPFLAGS ?=
WPK_CRYPTO_LIBS ?= -lcrypto
WPK_DELIVERY_CPPFLAGS ?=
WPK_DELIVERY_LIBS ?= -lcurl -larchive -lcjson

ifneq ($(findstring musl,$(WIND_MACHINE)),)
$(WPK_BUILD)/src/core/native.o: WPK_CPPFLAGS += -DWPK_TARGET_MUSL
endif

.PHONY: wndpkg-core wndpkg-manager
wndpkg-core: $(WPK_CORE)
wndpkg-manager: $(WPK_MANAGER)

ifneq ($(strip $(WIND_WINDOWS)),)
.PHONY: wndpkg
wndpkg: $(WPK_BIN)
endif

$(WPK_BIN): $(WPK_CLI_OBJECT) $(WPK_MANAGER) $(WPK_CORE) | $(TARGET) $(WPK_READER)
	$(CC) $^ -o $@ $(LDFLAGS) $(WIND_PLATFORM_LIBS) $(WPK_DELIVERY_LIBS) $(WPK_CRYPTO_LIBS)

$(WPK_CORE): $(WPK_CORE_OBJECTS)
	$(AR) rcs $@ $^

$(WPK_MANAGER): $(WPK_MANAGER_OBJECTS) src/build/platform.o
	$(AR) rcs $@ $^

$(WPK_MANAGER_OBJECTS): WPK_CPPFLAGS += $(WPK_CRYPTO_CPPFLAGS) $(WPK_DELIVERY_CPPFLAGS) -DWIND_VERSION='"$(WIND_VERSION)"'
$(WPK_MANAGER_OBJECTS): VERSION
$(WPK_CLI_OBJECT): VERSION
$(WPK_CLI_OBJECT): WPK_CPPFLAGS += -DWIND_VERSION='"$(WIND_VERSION)"'

$(WPK_BUILD)/%.o: $(WPK_DIR)/%.c $(WPK_DIR)/build.mk
	mkdir -p "$(@D)"
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WPK_CPPFLAGS) -I$(WPK_DIR)/include -I$(WPK_DIR)/src \
		-I$(WPK_DIR)/vendor/tomlc99 -iquote runtime -c $< -o $@

-include $(WPK_CORE_OBJECTS:.o=.d) $(WPK_MANAGER_OBJECTS:.o=.d) $(WPK_CLI_OBJECT:.o=.d)
