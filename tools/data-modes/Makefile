# SPDX-License-Identifier: MIT
CC ?= cc
CFLAGS = -std=gnu99 -O2 -Wall -Wextra
LDLIBS = -lm

TARGET = test_qc_ldpc
SRCS = test_qc_ldpc.c qc_ldpc.c
HDRS = qc_ldpc.h qc_ldpc_matrices.h

all: $(TARGET)

$(TARGET): $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDLIBS)

test: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET) *.o

.PHONY: all test clean
