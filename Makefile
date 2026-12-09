CC      := gcc
CFLAGS  := -std=c11 -Wall -Wextra -Isrc
LDFLAGS := -lm
SRCS    := $(wildcard src/*.c)
TARGET  := nova
ASAN_BIN:= nova_asan

.PHONY: all asan clean

all: $(TARGET)

$(TARGET): $(SRCS)
	$(CC) $(CFLAGS) $(SRCS) $(LDFLAGS) -o $(TARGET)

asan: $(SRCS)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -g $(SRCS) $(LDFLAGS) -o $(ASAN_BIN)

clean:
	rm -f $(TARGET) $(ASAN_BIN)
