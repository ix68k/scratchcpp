# Makefile for s2ir, ir2s and ir2cpp
#
#   make          build all the tools into ./bin
#   make test     round-trip every project in tests/ (s2ir -> ir2s -> s2ir)
#   make clean    delete ./bin
#
# Needs g++ and the nlohmann/json header (Debian/Ubuntu: sudo apt install nlohmann-json3-dev).
# If the header lives somewhere unusual:   make CPPFLAGS=-I/path/containing/nlohmann

CXX      ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra
CPPFLAGS ?=

# every header either tool might include; touching one rebuilds the tools
HEADERS := $(wildcard common/*.h s2ir/*.h ir2s/*.h ir2cpp/*.h)

all: bin/s2ir bin/ir2s bin/ir2cpp

bin/s2ir: s2ir/main.cpp $(HEADERS) | bin
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< -o $@

bin/ir2s: ir2s/main.cpp $(HEADERS) | bin
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< -o $@

bin/ir2cpp: ir2cpp/main.cpp $(HEADERS) | bin
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< -o $@ -lz

bin:
	mkdir -p bin

test: all
	@for f in tests/*.json tests/*.sb3; do printf '%s: ' "$$f"; sh ./roundtrip.sh "$$f" || exit 1; done

# Generate, compile and briefly run a headless program for every test project.
# Generated programs need C++20 (coroutines), unlike the tools themselves.
CXX20 ?= $(CXX)
CXXFLAGS20 ?= -std=c++20 -O2 -pthread

test-ir2cpp: all
	@tmp=$$(mktemp -d); trap 'rm -rf "$$tmp"' EXIT; \
	for f in tests/*.json tests/*.sb3; do \
		printf '%s: ' "$$f"; \
		./bin/s2ir "$$f" "$$tmp/p.ir" >/dev/null 2>&1 || { echo "s2ir failed"; exit 1; }; \
		./bin/ir2cpp "$$tmp/p.ir" "$$tmp/p.cpp" >/dev/null 2>&1 || { echo "ir2cpp failed"; exit 1; }; \
		$(CXX20) $(CXXFLAGS20) "$$tmp/p.cpp" -o "$$tmp/p" || { echo "C++ compile failed"; exit 1; }; \
		"$$tmp/p" --frames 2 --no-input >/dev/null || { echo "program failed"; exit 1; }; \
		echo "ok"; \
	done

benchmark: bin/ir2cpp
	./benchmarks/run_scratchcpp.sh

clean:
	rm -rf bin

.PHONY: all test test-ir2cpp benchmark clean
