# Clean-room M17 engine host build and tests
# SPDX-License-Identifier: MIT

CC ?= cc
CFLAGS ?= -std=gnu99 -O2 -Wall -Wextra

.PHONY: all test clean

all: test

m17.o: m17.c m17.h
	$(CC) $(CFLAGS) -c -o $@ m17.c

test_m17.o: test_m17.c m17.h
	$(CC) $(CFLAGS) -c -o $@ test_m17.c

test_m17: m17.o test_m17.o
	$(CC) $(CFLAGS) -o $@ m17.o test_m17.o

test: test_m17
	./test_m17

clean:
	rm -f m17.o test_m17.o test_m17
