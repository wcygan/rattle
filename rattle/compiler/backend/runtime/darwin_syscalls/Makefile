# Copyright 2026 Anthropic PBC
# SPDX-License-Identifier: Apache-2.0

CC := cc
CFLAGS := -arch arm64 -O2 -Wall -Wextra -Werror

.PHONY: all check-x18 test clean

all: darwin_syscalls.o

darwin_syscalls.o: darwin_syscalls.c darwin_syscalls.h
	$(CC) $(CFLAGS) -c darwin_syscalls.c -o darwin_syscalls.o

check-x18: darwin_syscalls.o
	@if otool -tv darwin_syscalls.o | grep -E '\b[xw]18\b'; then \
		echo "ERROR: found forbidden x18/w18 reference"; \
		exit 1; \
	else \
		echo "OK: zero x18/w18 references in darwin_syscalls.o"; \
	fi

test_darwin_syscalls: darwin_syscalls.o test_darwin_syscalls.c darwin_syscalls.h
	$(CC) $(CFLAGS) darwin_syscalls.o test_darwin_syscalls.c -o test_darwin_syscalls

test: check-x18 test_darwin_syscalls
	./test_darwin_syscalls

clean:
	rm -f darwin_syscalls.o test_darwin_syscalls
