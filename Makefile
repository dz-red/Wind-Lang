
CC = gcc
CFLAGS = -O2 -Wall -Isrc -MMD -MP
LDFLAGS =
PREFIX ?= /usr/local
DESTDIR ?=
UPDATE_DESKTOP_CACHES ?= yes

WIND_MACHINE := $(shell $(CC) -dumpmachine)
WIND_WINDOWS := $(strip $(findstring mingw,$(WIND_MACHINE)) $(findstring windows-gnu,$(WIND_MACHINE)))
TARGET = wind$(if $(WIND_WINDOWS),.exe)
WIND_PLATFORM_LIBS := $(if $(WIND_WINDOWS),-municode)
WIND_VERSION := $(strip $(shell cat VERSION))
RUNTIME_FILES := $(wildcard runtime/*.c runtime/*.h runtime/*.wnd) runtime/README.md runtime/STDLIB.md
LICENSE_FILES := LICENSE $(wildcard LICENSES/*.txt)
DOC_FILES := README.md README.ru.md LANGUAGE.md MIGRATION.md INSTALL.md INSTALL.ru.md

SRCS = $(wildcard src/*.c src/*/*.c)
OBJS = $(SRCS:.c=.o)
DEPS = $(OBJS:.o=.d)

.PHONY: all clean debug install uninstall

all: $(TARGET)

include src/packager/build.mk

ifneq ($(WIND_WINDOWS),)
UCRT_OVERRIDES := GCC_EXEC_PREFIX COMPILER_PATH LIBRARY_PATH CPATH C_INCLUDE_PATH INCLUDE \
	CCC_OVERRIDE_OPTIONS CLANG_NO_DEFAULT_CONFIG
UCRT_CUSTOM := $(strip $(foreach var,$(UCRT_OVERRIDES),$(filter-out undefined,$(origin $(var)))))
ifeq ($(UCRT_CUSTOM),)
UCRT_DRIVER := $(shell command -v $(CC) 2>/dev/null)
UCRT_DRIVERS := %/ucrt64/bin/gcc %/ucrt64/bin/gcc.exe %/ucrt64/bin/clang %/ucrt64/bin/clang.exe
ifneq ($(and $(filter 1,$(words $(CC))),$(filter $(UCRT_DRIVERS),$(UCRT_DRIVER))),)
UCRT_STOCK := $(shell LC_ALL=C $(CC) -v 2>&1 | awk \
	'/^gcc version .*Built by MSYS2 project|^clang version .*msys2\/MINGW-packages/ { stock=1 } \
	 /^Reading specs from |^Configuration file:/ { custom=1 } \
	 END { if (stock && !custom) print "yes" }')
ifeq ($(UCRT_STOCK),yes)
UCRT_CAPS := $(shell printf '%s\n' '#include <corecrt.h>' \
	'#if defined(_WIN64) && defined(__x86_64__) && defined(_UCRT)' 'wind_ucrt' \
	'#if __has_include(<gc.h>)' 'wind_boehm' '#endif' '#endif' | \
	$(CC) -E -P -x c - 2>/dev/null | sed -n '/^wind_/p')
endif
endif
endif
endif
ifneq ($(filter wind_ucrt,$(UCRT_CAPS)),)
UCRT_DIR := runtime/.ucrt
UCRT_HOSTED := hosted hosted_clock collections_gc hosted_control hosted_http hosted_json hosted_stdlib
UCRT_WGC := $(UCRT_HOSTED) gc strings_gc
UCRT_INPUTS := $(sort $(wildcard runtime/*.h) $(addprefix runtime/,$(addsuffix .c,$(UCRT_WGC) memcheck hosted_thread)))
UCRT_RES := $(UCRT_DIR)/runtime.o
UCRT_AR := $(shell $(CC) -print-prog-name=ar)
UCRT_WINDRES := $(shell $(CC) -print-prog-name=windres)
UCRT_ARCHIVES := $(addprefix $(UCRT_DIR)/,wgc0.a wgc1.a wgc2.a wgc3.a twgc0.a twgc1.a twgc2.a twgc3.a)
UCRT_BOEHM := $(if $(filter wind_boehm,$(UCRT_CAPS)),$(UCRT_DIR)/boehm.a $(UCRT_DIR)/tboehm.a)
UCRT_WGC_FLAGS := -Werror=int-conversion -Werror=incompatible-pointer-types -Werror=return-type

define wind_ucrt_profile
$(UCRT_DIR)/$(1).a: $(addprefix $(UCRT_DIR)/$(1)/,$(addsuffix .o,$(2))) Makefile
	rm -f $$@.tmp
	"$(UCRT_AR)" rcs $$@.tmp $$(filter %.o,$$^)
	mv -f $$@.tmp $$@

$(UCRT_DIR)/$(1)/%.o: runtime/%.c Makefile
	mkdir -p "$$(@D)"
	$(CC) -O2 $(3) -MD -MP -MF $$@.d -c $$< -o $$@
endef

$(eval $(call wind_ucrt_profile,boehm,$(UCRT_HOSTED),-DWIND_USE_BOEHM))
$(foreach level,0 1 2 3, \
	$(eval $(call wind_ucrt_profile,wgc$(level),$(UCRT_WGC) $(if $(filter-out 0,$(level)),memcheck), \
		$(UCRT_WGC_FLAGS) -DWIND_MEMCHECK=$(level))))

$(eval $(call wind_ucrt_profile,tboehm,$(UCRT_HOSTED) hosted_thread,-DWIND_USE_BOEHM -DWIND_THREADS))
$(foreach level,0 1 2 3, \
	$(eval $(call wind_ucrt_profile,twgc$(level),$(UCRT_WGC) hosted_thread $(if $(filter-out 0,$(level)),memcheck), \
		$(UCRT_WGC_FLAGS) -DWIND_THREADS -DWIND_MEMCHECK=$(level))))

-include $(wildcard $(UCRT_DIR)/*/*.d)

$(UCRT_DIR)/inputs: $(UCRT_INPUTS) Makefile
	mkdir -p "$(@D)"
	cd runtime && sha256sum -b $(notdir $(UCRT_INPUTS)) > .ucrt/inputs

$(UCRT_RES): $(UCRT_ARCHIVES) $(UCRT_BOEHM) $(UCRT_DIR)/inputs Makefile
	{ printf '%s\n' '100 RCDATA "wgc0.a"' '101 RCDATA "wgc1.a"' '102 RCDATA "wgc2.a"' '103 RCDATA "wgc3.a"' '105 RCDATA "inputs"'; \
	  printf '%s\n' '110 RCDATA "twgc0.a"' '111 RCDATA "twgc1.a"' '112 RCDATA "twgc2.a"' '113 RCDATA "twgc3.a"'; \
	  $(if $(UCRT_BOEHM),printf '%s\n' '104 RCDATA "boehm.a"' '114 RCDATA "tboehm.a"',:); } > $(UCRT_DIR)/runtime.rc
	cd $(UCRT_DIR) && "$(UCRT_WINDRES)" -O coff runtime.rc runtime.o
endif

$(TARGET): $(OBJS) $(UCRT_RES) $(WPK_CORE)
	$(CC) $(OBJS) $(UCRT_RES) $(WPK_CORE) -o $(TARGET) $(LDFLAGS) $(WIND_PLATFORM_LIBS)

%.o: %.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -iquote runtime -c $< -o $@

src/build/cli.o: VERSION
src/build/cli.o: CPPFLAGS += -DWIND_VERSION='"$(WIND_VERSION)"'
src/modules/modules.o: VERSION
src/modules/modules.o: CPPFLAGS += -I$(WPK_DIR)/include -DWIND_VERSION='"$(WIND_VERSION)"'
src/main.o src/build/bundle.o src/build/runtime.o: CPPFLAGS += -I$(WPK_DIR)/include
src/ffi/cimports.o: CPPFLAGS += -I$(WPK_DIR)/include

debug: CFLAGS = -g -O0 -Wall -Isrc -MMD -MP
debug: $(TARGET)

.PHONY: install-wind uninstall-wind
install: $(WPK_BIN) $(WPK_READER) install-wind
	install -m 755 $(WPK_BIN) $(WPK_READER) "$(DESTDIR)$(PREFIX)/bin/"

install-wind: $(TARGET)
	sh packaging/upgrade.sh "$(DESTDIR)$(PREFIX)" "$(WIND_MACHINE)"
	install -d "$(DESTDIR)$(PREFIX)/bin" "$(DESTDIR)$(PREFIX)/share/wind/runtime" \
		"$(DESTDIR)$(PREFIX)/share/wind/examples/ffi" \
		"$(DESTDIR)$(PREFIX)/share/doc/wind" "$(DESTDIR)$(PREFIX)/share/licenses/wind"
	install -m 755 $(TARGET) "$(DESTDIR)$(PREFIX)/bin/$(TARGET)"
	install -m 644 $(RUNTIME_FILES) "$(DESTDIR)$(PREFIX)/share/wind/runtime/"
	install -m 644 examples/ffi/main.wnd "$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/"
	install -m 644 examples/ffi/prepare.py "$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/"
	set -e; for pkg in cmath zlib zlib-manual; do \
		install -d "$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/$$pkg"; \
		install -m 644 examples/ffi/$$pkg/wind.toml "$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/$$pkg/wind.toml"; \
	done
	install -m 644 $(DOC_FILES) "$(DESTDIR)$(PREFIX)/share/doc/wind/"
	install -m 644 src/packager/README.md "$(DESTDIR)$(PREFIX)/share/doc/wind/wndpkg.md"
	install -m 644 $(LICENSE_FILES) "$(DESTDIR)$(PREFIX)/share/licenses/wind/"
	install -m 644 src/packager/vendor/tomlc99/LICENSE "$(DESTDIR)$(PREFIX)/share/licenses/wind/tomlc99.txt"
ifneq ($(findstring linux,$(WIND_MACHINE)),)
	$(MAKE) -C packaging/file-types/linux install PREFIX="$(PREFIX)" DESTDIR="$(DESTDIR)" \
		UPDATE_DESKTOP_CACHES="$(UPDATE_DESKTOP_CACHES)"
endif

uninstall: uninstall-wind
	rm -f "$(DESTDIR)$(PREFIX)/bin/$(WPK_BIN)" $(if $(WPK_READER),"$(DESTDIR)$(PREFIX)/bin/$(WPK_READER)")

uninstall-wind:
ifneq ($(findstring linux,$(WIND_MACHINE)),)
	$(MAKE) -C packaging/file-types/linux uninstall PREFIX="$(PREFIX)" DESTDIR="$(DESTDIR)" \
		UPDATE_DESKTOP_CACHES="$(UPDATE_DESKTOP_CACHES)"
endif
	rm -f "$(DESTDIR)$(PREFIX)/bin/$(TARGET)"
	rm -f "$(DESTDIR)$(PREFIX)/share/doc/wind/wndpkg.md" "$(DESTDIR)$(PREFIX)/share/licenses/wind/tomlc99.txt"
	$(foreach f,$(notdir $(RUNTIME_FILES)),rm -f "$(DESTDIR)$(PREFIX)/share/wind/runtime/$(f)";)
	rm -f "$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/main.wnd" \
		"$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/prepare.py"
	for pkg in cmath zlib zlib-manual; do \
		rm -f "$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/$$pkg/wind.toml"; \
		rmdir "$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/$$pkg" || :; \
	done
	$(foreach f,$(DOC_FILES),rm -f "$(DESTDIR)$(PREFIX)/share/doc/wind/$(f)";)
	$(foreach f,$(notdir $(LICENSE_FILES)),rm -f "$(DESTDIR)$(PREFIX)/share/licenses/wind/$(f)";)
	rmdir \
		"$(DESTDIR)$(PREFIX)/share/wind/examples/ffi" "$(DESTDIR)$(PREFIX)/share/wind/examples" \
		"$(DESTDIR)$(PREFIX)/share/wind/runtime" "$(DESTDIR)$(PREFIX)/share/wind" \
		"$(DESTDIR)$(PREFIX)/share/doc/wind" "$(DESTDIR)$(PREFIX)/share/licenses/wind" 2>/dev/null || :

-include $(DEPS)

clean:
	rm -f runtime/.ucrt/*.o runtime/.ucrt/*.a runtime/.ucrt/*.a.tmp runtime/.ucrt/*.rc runtime/.ucrt/inputs
	rm -f runtime/.ucrt/*/*.o runtime/.ucrt/*/*.d
	rm -f wndpkg-clang $(WPK_READER_OBJ) $(WPK_READER_OBJ:.o=.d)
	rm -f wind wind.exe
	rm -f src/*.o src/*.d src/*/*.o src/*/*.d
	rm -f output_ast.c app app.exe
	rm -f $(WPK_CORE_OBJECTS) $(WPK_MANAGER_OBJECTS) $(WPK_CLI_OBJECT)
	rm -f $(WPK_CORE_OBJECTS:.o=.d) $(WPK_MANAGER_OBJECTS:.o=.d) $(WPK_CLI_OBJECT:.o=.d) $(WPK_CORE) $(WPK_MANAGER) wndpkg wndpkg.exe
