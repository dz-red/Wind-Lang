
CC = gcc
CFLAGS = -O2 -Wall -Isrc -MMD -MP
LDFLAGS =
PREFIX ?= /usr/local
DESTDIR ?=
UPDATE_DESKTOP_CACHES ?= yes

WIND_MACHINE := $(shell $(CC) -dumpmachine)
WIND_WINDOWS := $(findstring mingw,$(WIND_MACHINE))
TARGET = wind$(if $(WIND_WINDOWS),.exe)
WIND_PLATFORM_LIBS := $(if $(findstring linux,$(WIND_MACHINE)),-ldl) $(if $(WIND_WINDOWS),-municode)
WIND_CLANG_INCLUDE ?= $(patsubst %/clang-c/Index.h,%,$(lastword $(wildcard /usr/lib/llvm-*/include/clang-c/Index.h)))
WIND_VERSION := $(strip $(shell cat VERSION))
RUNTIME_FILES := $(wildcard runtime/*.c runtime/*.h) runtime/README.md
LICENSE_FILES := LICENSE $(wildcard LICENSES/*.txt)
DOC_FILES := README.md README.ru.md LANGUAGE.md MIGRATION.md INSTALL.md INSTALL.ru.md RELEASE_NOTES.md RELEASE_NOTES.ru.md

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
src/main.o: CPPFLAGS += -I$(WPK_DIR)/include

ifneq ($(strip $(WIND_CLANG_INCLUDE)),)
src/ffi/cheader.o: CPPFLAGS += -I"$(WIND_CLANG_INCLUDE)"
endif
WIND_CLANG_MAJOR := $(patsubst /usr/lib/llvm-%/include,%,$(filter /usr/lib/llvm-%/include,$(WIND_CLANG_INCLUDE)))
ifneq ($(strip $(WIND_CLANG_MAJOR)),)
src/ffi/cheader.o: CPPFLAGS += -DWIND_CLANG_MAJOR=$(WIND_CLANG_MAJOR)
endif
src/ffi/cheader.o: Makefile

debug: CFLAGS = -g -O0 -Wall -Isrc -MMD -MP
debug: $(TARGET)

install: $(TARGET)
	install -d "$(DESTDIR)$(PREFIX)/bin" "$(DESTDIR)$(PREFIX)/share/wind/runtime" \
		"$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/bindings" \
		"$(DESTDIR)$(PREFIX)/share/doc/wind" "$(DESTDIR)$(PREFIX)/share/licenses/wind"
	install -m 755 $(TARGET) "$(DESTDIR)$(PREFIX)/bin/$(TARGET)"
	install -m 644 $(RUNTIME_FILES) "$(DESTDIR)$(PREFIX)/share/wind/runtime/"
	install -m 644 examples/ffi/main.wnd "$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/"
	install -m 644 examples/ffi/bindings/math.windbind examples/ffi/bindings/zlib.windbind \
		"$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/bindings/"
	install -m 644 $(DOC_FILES) "$(DESTDIR)$(PREFIX)/share/doc/wind/"
	install -m 644 $(LICENSE_FILES) "$(DESTDIR)$(PREFIX)/share/licenses/wind/"
ifneq ($(findstring linux,$(WIND_MACHINE)),)
	$(MAKE) -C packaging/file-types/linux install PREFIX="$(PREFIX)" DESTDIR="$(DESTDIR)" \
		UPDATE_DESKTOP_CACHES="$(UPDATE_DESKTOP_CACHES)"
endif

uninstall:
ifneq ($(findstring linux,$(WIND_MACHINE)),)
	$(MAKE) -C packaging/file-types/linux uninstall PREFIX="$(PREFIX)" DESTDIR="$(DESTDIR)" \
		UPDATE_DESKTOP_CACHES="$(UPDATE_DESKTOP_CACHES)"
endif
	rm -f "$(DESTDIR)$(PREFIX)/bin/$(TARGET)"
	$(foreach f,$(notdir $(RUNTIME_FILES)),rm -f "$(DESTDIR)$(PREFIX)/share/wind/runtime/$(f)";)
	rm -f "$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/main.wnd" \
		"$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/bindings/math.windbind" \
		"$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/bindings/zlib.windbind"
	$(foreach f,$(DOC_FILES),rm -f "$(DESTDIR)$(PREFIX)/share/doc/wind/$(f)";)
	$(foreach f,$(notdir $(LICENSE_FILES)),rm -f "$(DESTDIR)$(PREFIX)/share/licenses/wind/$(f)";)
	-rmdir "$(DESTDIR)$(PREFIX)/share/wind/examples/ffi/bindings" \
		"$(DESTDIR)$(PREFIX)/share/wind/examples/ffi" "$(DESTDIR)$(PREFIX)/share/wind/examples" \
		"$(DESTDIR)$(PREFIX)/share/wind/runtime" "$(DESTDIR)$(PREFIX)/share/wind" \
		"$(DESTDIR)$(PREFIX)/share/doc/wind" "$(DESTDIR)$(PREFIX)/share/licenses/wind" 2>/dev/null

-include $(DEPS)

clean:
	rm -f wind wind.exe
	rm -f src/*.o src/*.d src/*/*.o src/*/*.d
	rm -f output_ast.c app app.exe
	rm -f $(WPK_CORE_OBJECTS) $(WPK_MANAGER_OBJECTS) $(WPK_CLI_OBJECT)
	rm -f $(WPK_CORE_OBJECTS:.o=.d) $(WPK_MANAGER_OBJECTS:.o=.d) $(WPK_CLI_OBJECT:.o=.d) $(WPK_CORE) $(WPK_MANAGER) wndpkg wndpkg.exe
