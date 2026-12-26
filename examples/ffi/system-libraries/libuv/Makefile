# SPDX-License-Identifier: MIT
all: libqualification.a

adapter.o: adapter.c
	$(CC) -std=gnu11 -Wall -Wextra -Werror -I$(VPATH)/include -c $< -o $@

libqualification.a: adapter.o
	$(AR) rcs $@ $<
