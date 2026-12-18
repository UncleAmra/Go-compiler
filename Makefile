# minigo - build with `make` (Linux) or `mingw32-make` (Windows, MSYS2 MinGW-w64)

ifeq ($(origin CXX),default)
CXX = g++
endif
CXXFLAGS ?= -std=c++17 -Wall -Wextra -pedantic -Wno-unused-parameter -O2
CXXFLAGS += -Iinclude
BUILD_DIR ?= build

ifeq ($(OS),Windows_NT)
    EXE = .exe
    # static C++ runtime: avoids picking up an incompatible libstdc++-6.dll from PATH
    LDFLAGS += -static -Wl,--stack,268435456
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

# front end (lectures 2-4 + typing)
FRONT_SRCS = src/common.cpp src/token.cpp src/lexer.cpp src/ast.cpp src/parser.cpp src/typecheck.cpp src/interp.cpp
# middle and back end (IR, optimizer, x86-64 code generation, lecture 1)
BACK_SRCS  = src/tac.cpp src/cfg.cpp src/ssa.cpp src/opt.cpp src/codegen_ssa.cpp

FRONT_OBJS = $(FRONT_SRCS:src/%.cpp=$(BUILD_DIR)/%.o)
BACK_OBJS  = $(BACK_SRCS:src/%.cpp=$(BUILD_DIR)/%.o)
HEADERS = $(wildcard include/minigo/*.h)

TARGET = $(BUILD_DIR)/minigo$(EXE)
TEST_LEXER = $(BUILD_DIR)/test_lexer$(EXE)

all: $(TARGET) $(TEST_LEXER)

$(BUILD_DIR):
	$(MKDIR)

$(BUILD_DIR)/%.o: src/%.cpp $(HEADERS) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(TARGET): $(FRONT_OBJS) $(BACK_OBJS) $(BUILD_DIR)/main.o
	$(CXX) $(CXXFLAGS) $^ $(LDFLAGS) -o $@

$(TEST_LEXER): $(FRONT_OBJS) tests/test_lexer.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(FRONT_OBJS) tests/test_lexer.cpp -o $@

test: all
	$(call RUN,$(TEST_LEXER))
	$(PYTHON) tests/test_runner.py

clean:
	$(RM)

.PHONY: all test clean
