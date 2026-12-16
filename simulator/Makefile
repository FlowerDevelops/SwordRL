
CC ?= cc
CFLAGS ?= -O2 -std=c11 -Wall -Wextra -Wpedantic -Iinclude
LDLIBS ?= -lm

SRC := src/swordsim.c src/bots.c src/main.c
HDR := include/swordsim.h include/bots.h

TARGET := ../build/swordsim
TEST_TARGET := tests/test_sim

.PHONY: all clean run test

all: $(TARGET)

$(TARGET): $(SRC) $(HDR)
	mkdir -p ../build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(LDLIBS)

$(TEST_TARGET): tests/test_sim.c src/swordsim.c include/swordsim.h
	$(CC) $(CFLAGS) -UNDEBUG -o $@ tests/test_sim.c src/swordsim.c $(LDLIBS)

test: $(TEST_TARGET)
	./$(TEST_TARGET)

run: $(TARGET)
	$(TARGET)

clean:
	rm -f $(TARGET) $(TEST_TARGET) match-*.txt