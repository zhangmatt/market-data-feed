CXX ?= c++
BUILD_DIR := build
INCLUDES := -Iinclude -I.
WARNINGS := -Wall -Wextra -Wpedantic
OPTFLAGS ?= -O3 -march=native -DNDEBUG
CXXFLAGS ?= -std=c++20 $(OPTFLAGS) $(WARNINGS) $(INCLUDES)
LDFLAGS ?= -pthread

METRICS_MESSAGES ?= 1000000
METRICS_SYMBOLS ?= 32
METRICS_REPEATS ?= 3
METRICS_WARMUP ?= 1
METRICS_FEED := $(BUILD_DIR)/synthetic_$(METRICS_MESSAGES).itch

HEADERS := $(shell find include -type f -name '*.hpp')

.PHONY: all test metrics clean

all: $(BUILD_DIR)/feedgen $(BUILD_DIR)/bench $(BUILD_DIR)/test_parser $(BUILD_DIR)/test_book

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/feedgen: src/feedgen.cpp $(HEADERS) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

$(BUILD_DIR)/bench: src/bench.cpp $(HEADERS) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

$(BUILD_DIR)/test_parser: tests/test_parser.cpp tests/test_common.hpp $(HEADERS) | $(BUILD_DIR)
	$(CXX) -std=c++20 -O2 -g $(WARNINGS) $(INCLUDES) $< -o $@ $(LDFLAGS)

$(BUILD_DIR)/test_book: tests/test_book.cpp tests/test_common.hpp $(HEADERS) | $(BUILD_DIR)
	$(CXX) -std=c++20 -O2 -g $(WARNINGS) $(INCLUDES) $< -o $@ $(LDFLAGS)

test: $(BUILD_DIR)/test_parser $(BUILD_DIR)/test_book
	$(BUILD_DIR)/test_parser
	$(BUILD_DIR)/test_book

metrics: $(BUILD_DIR)/feedgen $(BUILD_DIR)/bench
	$(BUILD_DIR)/feedgen --output $(METRICS_FEED) --messages $(METRICS_MESSAGES) --symbols $(METRICS_SYMBOLS)
	$(BUILD_DIR)/bench --file $(METRICS_FEED) --repeats $(METRICS_REPEATS) --warmup $(METRICS_WARMUP) --metrics-md metrics.md

clean:
	rm -rf $(BUILD_DIR) metrics.md
