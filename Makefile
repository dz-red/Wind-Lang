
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

$(TARGET): $(OBJS) $(WPK_CORE)
	$(CC) $(OBJS) $(WPK_CORE) -o $(TARGET) $(LDFLAGS) $(WIND_PLATFORM_LIBS)

%.o: %.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -iquote runtime -c $< -o $@

src/build/cli.o: VERSION
src/build/cli.o: CPPFLAGS += -DWIND_VERSION='"$(WIND_VERSION)"'
src/modules/modules.o: VERSION
src/modules/modules.o: CPPFLAGS += -I$(WPK_DIR)/include -DWIND_VERSION='"$(WIND_VERSION)"'
src/main.o src/build/bundle.o: CPPFLAGS += -I$(WPK_DIR)/include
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
	install -m 755 examples/ffi/prepare.py "$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/"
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
	rm -f wndpkg-clang $(WPK_READER_OBJ) $(WPK_READER_OBJ:.o=.d)
	rm -f wind wind.exe
	rm -f src/*.o src/*.d src/*/*.o src/*/*.d
	rm -f output_ast.c app app.exe
	rm -f $(WPK_CORE_OBJECTS) $(WPK_MANAGER_OBJECTS) $(WPK_CLI_OBJECT)
	rm -f $(WPK_CORE_OBJECTS:.o=.d) $(WPK_MANAGER_OBJECTS:.o=.d) $(WPK_CLI_OBJECT:.o=.d) $(WPK_CORE) $(WPK_MANAGER) wndpkg wndpkg.exe
