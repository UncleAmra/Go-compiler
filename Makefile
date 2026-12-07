# minigo - build with `make` (Linux) or `mingw32-make` (Windows, MSYS2 MinGW-w64)

ifeq ($(origin CC),default)
CC = gcc
endif
CXX ?= g++
CFLAGS   ?= -std=c11 -Wall -Wextra -pedantic -Wno-unused-parameter -O2
CXXFLAGS ?= -std=c++17 -Wall -Wextra -pedantic -Wno-unused-parameter -O2
CFLAGS   += -Iinclude
CXXFLAGS += -Iinclude
BUILD_DIR ?= build

ifeq ($(OS),Windows_NT)
    EXE = .exe
    MKDIR = if not exist $(BUILD_DIR) mkdir $(BUILD_DIR)
    RM = -rmdir /s /q $(BUILD_DIR) 2>nul || exit 0
    RUN = $(subst /,\,$(1))
    PYTHON ?= python
else
    EXE =
    MKDIR = mkdir -p $(BUILD_DIR)
    RM = rm -rf $(BUILD_DIR)
    RUN = ./$(1)
    PYTHON ?= python3
endif

C_SRCS = src/common.c src/token.c src/lexer.c src/ast.c src/parser.c src/typecheck.c
CXX_SRCS = src/tac.cpp src/cfg.cpp src/ssa.cpp src/opt.cpp src/codegen_ssa.cpp

C_OBJS = $(C_SRCS:src/%.c=$(BUILD_DIR)/%.o)
CXX_OBJS = $(CXX_SRCS:src/%.cpp=$(BUILD_DIR)/%.o)
HEADERS = $(wildcard include/minigo/*.h)

TARGET = $(BUILD_DIR)/minigo$(EXE)
TEST_LEXER = $(BUILD_DIR)/test_lexer$(EXE)

all: $(TARGET) $(TEST_LEXER)

$(BUILD_DIR):
	$(MKDIR)

$(BUILD_DIR)/%.o: src/%.c $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: src/%.cpp $(HEADERS) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(TARGET): $(C_OBJS) $(CXX_OBJS) $(BUILD_DIR)/main.o
	$(CXX) $(CXXFLAGS) $^ -o $@

$(TEST_LEXER): $(C_OBJS) tests/test_lexer.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(C_OBJS) tests/test_lexer.c -o $@

test: all
	$(call RUN,$(TEST_LEXER))
	$(PYTHON) tests/test_runner.py

clean:
	$(RM)

.PHONY: all test clean
