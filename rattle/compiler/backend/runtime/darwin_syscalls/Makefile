# Copyright 2026 Anthropic PBC
# SPDX-License-Identifier: Apache-2.0

CC := cc
CFLAGS := -arch arm64 -mmacosx-version-min=14.0 -O2 -Wall -Wextra -Werror

.PHONY: all check-x18 check-svc test clean

all: darwin_syscalls.o darwin_syscalls_stubs.o global_alloc_darwin.o darwin_syscalls_all.o libdarwin_syscalls.a

darwin_syscalls.o: darwin_syscalls.c darwin_syscalls.h
	$(CC) $(CFLAGS) -c darwin_syscalls.c -o darwin_syscalls.o

darwin_syscalls_stubs.o: darwin_syscalls_stubs.c
	$(CC) $(CFLAGS) -c darwin_syscalls_stubs.c -o darwin_syscalls_stubs.o

global_alloc_darwin.o: global_alloc_darwin.c
	$(CC) $(CFLAGS) -c global_alloc_darwin.c -o global_alloc_darwin.o

darwin_syscalls_all.o: darwin_syscalls.o darwin_syscalls_stubs.o global_alloc_darwin.o
	ld -r -arch arm64 darwin_syscalls.o darwin_syscalls_stubs.o global_alloc_darwin.o -o darwin_syscalls_all.o

libdarwin_syscalls.a: darwin_syscalls.o darwin_syscalls_stubs.o global_alloc_darwin.o
	rm -f libdarwin_syscalls.a
	ar rcs libdarwin_syscalls.a darwin_syscalls.o darwin_syscalls_stubs.o global_alloc_darwin.o

check-x18: darwin_syscalls_all.o
	@if otool -tv darwin_syscalls_all.o | grep -E '\b[xw]18\b'; then \
		echo "ERROR: found forbidden x18/w18 reference"; \
		exit 1; \
	else \
		echo "OK: zero x18/w18 references in darwin_syscalls_all.o"; \
	fi

check-svc: darwin_syscalls_all.o
	@if otool -tv darwin_syscalls_all.o | grep -E '\bsvc\b'; then \
		echo "ERROR: found forbidden svc instruction"; \
		exit 1; \
	else \
		echo "OK: zero svc instructions in darwin_syscalls_all.o"; \
	fi

test_darwin_syscalls: darwin_syscalls_all.o test_darwin_syscalls.c darwin_syscalls.h
	$(CC) $(CFLAGS) darwin_syscalls_all.o test_darwin_syscalls.c -o test_darwin_syscalls

test: check-x18 check-svc test_darwin_syscalls
	./test_darwin_syscalls

clean:
	rm -f darwin_syscalls.o darwin_syscalls_stubs.o global_alloc_darwin.o darwin_syscalls_all.o libdarwin_syscalls.a test_darwin_syscalls
