CC      := gcc
CFLAGS  := -Wall -Wextra -Wpedantic -std=c11 -D_POSIX_C_SOURCE=200809L -Iinclude -g
LDFLAGS := -pthread

BIN_DIR := bin

.PHONY: all clean test asan tsan

all: $(BIN_DIR)/server $(BIN_DIR)/client

$(BIN_DIR):
	mkdir -p $(BIN_DIR)

$(BIN_DIR)/server: src/server.c src/maze.c src/protocol.c src/logger.c include/maze.h include/protocol.h include/logger.h | $(BIN_DIR)
	$(CC) $(CFLAGS) src/server.c src/maze.c src/protocol.c src/logger.c -o $@ $(LDFLAGS)

$(BIN_DIR)/client: src/client.c src/protocol.c include/protocol.h | $(BIN_DIR)
	$(CC) $(CFLAGS) src/client.c src/protocol.c -o $@ $(LDFLAGS)

$(BIN_DIR)/test_maze: tests/test_maze.c src/maze.c include/maze.h | $(BIN_DIR)
	$(CC) $(CFLAGS) tests/test_maze.c src/maze.c -o $@ $(LDFLAGS)

test: $(BIN_DIR)/test_maze
	./$(BIN_DIR)/test_maze

asan: | $(BIN_DIR)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-omit-frame-pointer \
		src/server.c src/maze.c src/protocol.c src/logger.c -o $(BIN_DIR)/server_asan $(LDFLAGS)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-omit-frame-pointer \
		src/client.c src/protocol.c -o $(BIN_DIR)/client_asan $(LDFLAGS)

tsan: | $(BIN_DIR)
	$(CC) $(CFLAGS) -fsanitize=thread -fno-omit-frame-pointer \
		src/server.c src/maze.c src/protocol.c src/logger.c -o $(BIN_DIR)/server_tsan $(LDFLAGS)
	$(CC) $(CFLAGS) -fsanitize=thread -fno-omit-frame-pointer \
		src/client.c src/protocol.c -o $(BIN_DIR)/client_tsan $(LDFLAGS)

clean:
	rm -rf $(BIN_DIR)