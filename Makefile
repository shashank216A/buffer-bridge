# buffer-bridge Makefile
# Dual build system partner to CMakeLists.txt (POSIX / Linux / WSL / Docker).

CXX      ?= g++
CPPFLAGS := -Iinclude
CXXFLAGS ?= -std=c++17 -pthread -Wall -Wextra -Wpedantic -O2
LDFLAGS  ?= -pthread

DEPFLAGS := -MMD -MP

LIB_SRCS := \
	src/logger.cpp \
	src/metrics.cpp \
	src/cli_parser.cpp \
	src/thread_pool.cpp

MAIN_SRC        := src/main.cpp
UNIT_TEST_SRC   := tests/test_bounded_buffer.cpp
STRESS_TEST_SRC := tests/test_stress.cpp

# Release layout
BUILD_DIR := build/release
BIN_DIR   := bin
APP_BIN   := $(BIN_DIR)/buffer-bridge
UNIT_BIN  := $(BIN_DIR)/test_bounded_buffer
STRESS_BIN := $(BIN_DIR)/test_stress

LIB_OBJS    := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(LIB_SRCS))
MAIN_OBJ    := $(BUILD_DIR)/main.o
UNIT_OBJ    := $(BUILD_DIR)/test_bounded_buffer.o
STRESS_OBJ  := $(BUILD_DIR)/test_stress.o
DEPS        := $(LIB_OBJS:.o=.d) $(MAIN_OBJ:.o=.d) $(UNIT_OBJ:.o=.d) $(STRESS_OBJ:.o=.d)

# ThreadSanitizer layout
TSAN_DIR      := build/tsan
TSAN_FLAGS    := -std=c++17 -pthread -Wall -Wextra -Wpedantic -O1 -g -fno-omit-frame-pointer -fsanitize=thread
TSAN_LDFLAGS  := -pthread -fsanitize=thread
TSAN_APP      := $(TSAN_DIR)/buffer-bridge
TSAN_UNIT     := $(TSAN_DIR)/test_bounded_buffer
TSAN_STRESS   := $(TSAN_DIR)/test_stress
TSAN_LIB_OBJS := $(patsubst src/%.cpp,$(TSAN_DIR)/%.o,$(LIB_SRCS))

# AddressSanitizer + UBSan layout
ASAN_DIR      := build/asan
ASAN_FLAGS    := -std=c++17 -pthread -Wall -Wextra -Wpedantic -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined
ASAN_LDFLAGS  := -pthread -fsanitize=address,undefined
ASAN_APP      := $(ASAN_DIR)/buffer-bridge
ASAN_UNIT     := $(ASAN_DIR)/test_bounded_buffer
ASAN_STRESS   := $(ASAN_DIR)/test_stress
ASAN_LIB_OBJS := $(patsubst src/%.cpp,$(ASAN_DIR)/%.o,$(LIB_SRCS))

.PHONY: all build run test tsan asan benchmark clean help

all: build

build: $(APP_BIN) $(UNIT_BIN) $(STRESS_BIN)

$(BUILD_DIR) $(BIN_DIR) $(TSAN_DIR) $(ASAN_DIR):
	@mkdir -p $@

# Release compilation rules
$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

$(BUILD_DIR)/test_bounded_buffer.o: $(UNIT_TEST_SRC) | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

$(BUILD_DIR)/test_stress.o: $(STRESS_TEST_SRC) | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

$(APP_BIN): $(MAIN_OBJ) $(LIB_OBJS) | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDFLAGS)

$(UNIT_BIN): $(UNIT_OBJ) $(LIB_OBJS) | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDFLAGS)

$(STRESS_BIN): $(STRESS_OBJ) $(LIB_OBJS) | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDFLAGS)

# ThreadSanitizer rules
$(TSAN_DIR)/%.o: src/%.cpp | $(TSAN_DIR)
	$(CXX) $(CPPFLAGS) $(TSAN_FLAGS) -c $< -o $@

$(TSAN_DIR)/test_bounded_buffer.o: $(UNIT_TEST_SRC) | $(TSAN_DIR)
	$(CXX) $(CPPFLAGS) $(TSAN_FLAGS) -c $< -o $@

$(TSAN_DIR)/test_stress.o: $(STRESS_TEST_SRC) | $(TSAN_DIR)
	$(CXX) $(CPPFLAGS) $(TSAN_FLAGS) -c $< -o $@

$(TSAN_APP): $(TSAN_DIR)/main.o $(TSAN_LIB_OBJS) | $(TSAN_DIR)
	$(CXX) $(TSAN_FLAGS) $^ -o $@ $(TSAN_LDFLAGS)

$(TSAN_UNIT): $(TSAN_DIR)/test_bounded_buffer.o $(TSAN_LIB_OBJS) | $(TSAN_DIR)
	$(CXX) $(TSAN_FLAGS) $^ -o $@ $(TSAN_LDFLAGS)

$(TSAN_STRESS): $(TSAN_DIR)/test_stress.o $(TSAN_LIB_OBJS) | $(TSAN_DIR)
	$(CXX) $(TSAN_FLAGS) $^ -o $@ $(TSAN_LDFLAGS)

# AddressSanitizer + UBSan rules
$(ASAN_DIR)/%.o: src/%.cpp | $(ASAN_DIR)
	$(CXX) $(CPPFLAGS) $(ASAN_FLAGS) -c $< -o $@

$(ASAN_DIR)/test_bounded_buffer.o: $(UNIT_TEST_SRC) | $(ASAN_DIR)
	$(CXX) $(CPPFLAGS) $(ASAN_FLAGS) -c $< -o $@

$(ASAN_DIR)/test_stress.o: $(STRESS_TEST_SRC) | $(ASAN_DIR)
	$(CXX) $(CPPFLAGS) $(ASAN_FLAGS) -c $< -o $@

$(ASAN_APP): $(ASAN_DIR)/main.o $(ASAN_LIB_OBJS) | $(ASAN_DIR)
	$(CXX) $(ASAN_FLAGS) $^ -o $@ $(ASAN_LDFLAGS)

$(ASAN_UNIT): $(ASAN_DIR)/test_bounded_buffer.o $(ASAN_LIB_OBJS) | $(ASAN_DIR)
	$(CXX) $(ASAN_FLAGS) $^ -o $@ $(ASAN_LDFLAGS)

$(ASAN_STRESS): $(ASAN_DIR)/test_stress.o $(ASAN_LIB_OBJS) | $(ASAN_DIR)
	$(CXX) $(ASAN_FLAGS) $^ -o $@ $(ASAN_LDFLAGS)

run: $(APP_BIN)
	./$(APP_BIN) --producers 4 --consumers 4 --capacity 16 --items 10000

test: $(UNIT_BIN) $(STRESS_BIN)
	./$(UNIT_BIN)
	./$(STRESS_BIN)

tsan: $(TSAN_APP) $(TSAN_UNIT) $(TSAN_STRESS)
	TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1" ./$(TSAN_UNIT)
	TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1" ./$(TSAN_STRESS)
	TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1" ./$(TSAN_APP) --producers 4 --consumers 4 --capacity 16 --items 10000 --log-level quiet

asan: $(ASAN_APP) $(ASAN_UNIT) $(ASAN_STRESS)
	ASAN_OPTIONS="detect_leaks=1:halt_on_error=1" UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1" ./$(ASAN_UNIT)
	ASAN_OPTIONS="detect_leaks=1:halt_on_error=1" UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1" ./$(ASAN_STRESS)
	ASAN_OPTIONS="detect_leaks=1:halt_on_error=1" UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1" ./$(ASAN_APP) --producers 4 --consumers 4 --capacity 16 --items 10000 --log-level quiet

benchmark: $(APP_BIN)
	./$(APP_BIN) --benchmark --items 50000

clean:
	rm -rf build bin

help:
	@echo "Targets:"
	@echo "  make build      - Build release engine and test binaries"
	@echo "  make run        - Run default 4P x 4C engine demo"
	@echo "  make test       - Run unit and concurrency stress tests"
	@echo "  make tsan       - Build and run tests under ThreadSanitizer"
	@echo "  make asan       - Build and run tests under ASan + UBSan"
	@echo "  make benchmark  - Run built-in capacity/thread benchmark matrix"
	@echo "  make clean      - Remove build/ and bin/ directories"

-include $(DEPS)
