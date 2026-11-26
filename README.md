# wasm-mmap-01

Minimal demonstration of sharing a memory buffer across multiple WebAssembly instances by `mmap`-ing a single `memfd_create` backing buffer directly into a reserved region of each instance's linear memory.

- **Guest (`guest/`)**: Rust `#![no_std]` compiled to `wasm32-unknown-unknown`. Reserves a 64 KiB-aligned `SHARED_REGION` static in linear memory and exports its offset/length along with volatile read/write helpers.
- **Host (`host/`)**: C++20 using the Wasmtime C API (`libwasmtime`). Creates an anonymous shared memory fd via `memfd_create`, instantiates two isolated Wasm instances, and overlays `SHARED_REGION` in each instance's linear memory with `mmap(..., MAP_SHARED | MAP_FIXED, shm_fd, 0)`.

## Build & Run

```bash
# Download Wasmtime C API into third_party/ (first time only)
make setup

# Build Rust no_std guest + C++20 host and run verification
make run
```
