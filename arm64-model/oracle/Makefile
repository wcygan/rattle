CC      := clang
CFLAGS  := -arch arm64 -mmacosx-version-min=14.0 -O2 -Wall -Wextra -Werror
TARGET  := jit_runner

.PHONY: all test clean

all: $(TARGET)

$(TARGET): jit_runner.c
	$(CC) $(CFLAGS) -o $@ $<

test: $(TARGET)
	python3 diff_test.py

clean:
	rm -f $(TARGET) *.o
