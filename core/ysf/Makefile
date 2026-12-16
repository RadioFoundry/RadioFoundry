# SPDX-License-Identifier: MIT
# Host tests for the clean-room YSF/C4FM protocol engine.

CC ?= cc
CFLAGS ?= -std=gnu99 -O2 -Wall -Wextra
TARGET = test_ysf
OBJS = test_ysf.o ysf.o

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS)

ysf.o: ysf.c ysf.h
	$(CC) $(CFLAGS) -c -o $@ ysf.c

test_ysf.o: test_ysf.c ysf.h
	$(CC) $(CFLAGS) -c -o $@ test_ysf.c

test: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET) $(OBJS)
