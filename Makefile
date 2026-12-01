
CC = gcc
CFLAGS = -O2 -Wall -Isrc -MMD -MP
LDFLAGS =
TARGET = wind

WIND_DLOPEN_LIB := $(if $(findstring linux,$(shell $(CC) -dumpmachine)),-ldl)
WIND_CLANG_INCLUDE ?= $(patsubst %/clang-c/Index.h,%,$(lastword $(wildcard /usr/lib/llvm-*/include/clang-c/Index.h)))

SRCS = $(wildcard src/*.c src/*/*.c)
OBJS = $(SRCS:.c=.o)
DEPS = $(OBJS:.o=.d)

.PHONY: all clean debug

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $(TARGET) $(LDFLAGS) $(WIND_DLOPEN_LIB)

%.o: %.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

src/main.o: CPPFLAGS += -DWIND_RUNTIME_DIR='"$(abspath runtime)"'

ifneq ($(strip $(WIND_CLANG_INCLUDE)),)
src/ffi/cheader.o: CPPFLAGS += -I"$(WIND_CLANG_INCLUDE)"
endif

debug: CFLAGS = -g -O0 -Wall -Isrc -MMD -MP
debug: $(TARGET)

-include $(DEPS)

clean:
	rm -f $(TARGET) $(TARGET).exe
	rm -f src/*.o src/*.d src/*/*.o src/*/*.d
	rm -f output_ast.c app app.exe
