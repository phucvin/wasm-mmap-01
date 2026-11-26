CARGO ?= $(HOME)/.cargo/bin/cargo
CXX ?= g++
WASMTIME_DIR ?= third_party

GUEST_WASM := guest/target/wasm32-unknown-unknown/release/wasm_mmap_guest.wasm
HOST_BIN := host/wasm_mmap_host

WASMTIME_VERSION ?= v51.0.0
ARCH := $(shell uname -m)

.PHONY: all setup guest host run clean

all: guest host

setup:
	mkdir -p $(WASMTIME_DIR)
	curl -sSfL "https://github.com/bytecodealliance/wasmtime/releases/download/$(WASMTIME_VERSION)/wasmtime-$(WASMTIME_VERSION)-$(ARCH)-linux-c-api.tar.xz" \
		| tar -xJ -C $(WASMTIME_DIR) --strip-components=1

guest:
	cd guest && $(CARGO) build --release --target wasm32-unknown-unknown

host: host/main.cpp
	$(CXX) -std=c++20 -O2 -Wall -Wextra \
		-I$(WASMTIME_DIR)/include \
		host/main.cpp \
		-L$(WASMTIME_DIR)/lib \
		-Wl,-rpath,'$$ORIGIN/../$(WASMTIME_DIR)/lib' \
		-lwasmtime -lpthread -ldl -lm \
		-o $(HOST_BIN)

run: all
	./$(HOST_BIN) $(GUEST_WASM)

clean:
	rm -f $(HOST_BIN)
	cd guest && $(CARGO) clean
