CC := gcc
CFLAGS := -std=c11 -Wall -Wextra -Wpedantic -O2 -Iinclude -pthread
TARGET := minios_tm
SOURCES := $(wildcard src/*.c)

all: $(TARGET)

$(TARGET): $(SOURCES) $(wildcard include/*.h)
	$(CC) $(CFLAGS) $(SOURCES) -o $@

test: $(TARGET)
	python3 tests/run.py

demo: $(TARGET)
	./$(TARGET) --demo

clean:
	rm -f $(TARGET) *.o

.PHONY: all test demo clean
