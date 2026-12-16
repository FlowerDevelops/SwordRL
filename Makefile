CC = gcc

CFLAGS = -Wall -Wextra -Wpedantic -std=c17 -O2

INCLUDES = \
	-Isimulator/include \
	-Itraining/src/include

LDFLAGS =
LDLIBS = -lm

BUILD_DIR = build

# Simulator sources
SIMULATOR_SRC = \
	simulator/src/main.c \
	simulator/src/bots.c \
	simulator/src/swordsim.c

# Training sources
TRAINING_SRC = \
	training/src/main.c \
	training/src/training.c \
	training/src/util/combo.c

.PHONY: all simulator training clean rebuild

all: simulator training

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

simulator: $(BUILD_DIR)/swordsim

training: $(BUILD_DIR)/training

$(BUILD_DIR)/swordsim: $(SIMULATOR_SRC) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(INCLUDES) $(LDFLAGS) $^ -o $@ $(LDLIBS)

$(BUILD_DIR)/training: $(TRAINING_SRC) $(SIMULATOR_SRC:simulator/src/main.c=) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(INCLUDES) $(LDFLAGS) $^ -o $@ $(LDLIBS)

clean:
	rm -rf $(BUILD_DIR)

bear:
	bear -- make clean all

rebuild: clean all