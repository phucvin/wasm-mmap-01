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

---

## Appendix: Wasm Runtimes & `mmap` Linear Memory Notes

### 1. Ways to Run WebAssembly
* **Browser:** Native `WebAssembly` JS API (`wasm-bindgen`, Emscripten, TinyGo).
* **JS Runtimes (Server/CLI):** Node.js, Deno, Bun (with WASI support).
* **Standalone / Embeddable Runtimes:** Wasmtime (Rust/C), Wasmer (Rust/C), WasmEdge (C++), WAMR (C), wazero (Go), Wasm3 (C), Chicory (Java), Extism (plugin framework).
* **Edge / Serverless / Containers:** Cloudflare Workers, Fastly Compute, Fermyon Spin, wasmCloud, Docker/containerd (`runwasi`, `crun`).

### 2. Three Meanings of "`mmap` for Linear Memory"
1. **Internal `mmap` (guard pages):** Most 64-bit JIT/AOT runtimes (Wasmtime, Wasmer, WasmEdge, WAMR, V8) reserve a large virtual address space with `mmap` + unmapped guard pages so out-of-bounds accesses trap in hardware without explicit bounds checks.
2. **Custom `mmap` backing:** Supplying your own `mmap` region (file-backed, `memfd_create`/`shm_open`, hugepages) to back or overlay linear memory (e.g., Wasmtime's `MemoryCreator` / `MAP_FIXED`, Wasmer's `Tunables`, WAMR's custom allocators, wazero's `experimental.WithMemoryAllocator`).
3. **Guest POSIX `mmap()`:** Standard Wasm and WASI (Preview 1 & 2) do **not** expose raw OS `mmap()` to guest code. Environments like Wasmer (WASIX) or Emscripten emulate it inside linear memory rather than exposing OS page tables.

### 3. Two Patterns for Sharing a Memory Buffer Across Wasm Instances
* **Pattern A — `MAP_FIXED` overlay into Memory 0 (used in this repo):**
  * Reserve a 64 KiB-aligned region in the guest's linear memory (`SHARED_REGION`), create a shared `memfd_create` / `shm_open` fd on the host, and overlay it into each instance with `mmap(mem_base + offset, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, shm_fd, 0)`.
  * **Pros:** Guest uses normal C/Rust pointers in Memory 0; zero-copy across instances and even across OS processes.
  * **Requirements:** Linear memory must be `mmap`-backed (never `malloc`) and must not relocate on `memory.grow` (static reservation). Use volatile/atomic accesses and host or atomic synchronization for concurrent access.
* **Pattern B — Multi-Memory + `SharedMemory`:**
  * Keep Memory 0 private per instance and import Memory 1 as a `shared` memory (Multi-Memory + Threads proposals) shared across instances.
  * **Pros:** Pure Wasm without `MAP_FIXED`; safer in V8/browsers.
  * **Trade-off:** Standard C/Rust pointers target Memory 0, so accessing Memory 1 needs helper functions/intrinsics.

### 4. Engine Comparison for the `MAP_FIXED` Overlay Pattern
The Rust `no_std` guest (`wasm_mmap_guest.wasm`) is engine-agnostic and stays unchanged; only the host glue changes:

| Engine | Host Lang | `MAP_FIXED` Support | Notes |
| :--- | :--- | :--- | :--- |
| **Wasmtime** | Rust / C / C++ | **Yes (out of the box)** | Default 64-bit `mmap` + static reservation (`memory_reservation`). Get base via `wasmtime_memory_data`. Also offers `MemoryCreator` for custom allocators. |
| **WAMR** | C / C++ | **Yes (out of the box)** | Much smaller binary than Wasmtime. Uses `mmap` when 64-bit HW bounds checks are enabled; get target VA via `wasm_runtime_addr_app_to_native`. |
| **WasmEdge** | C / C++ | **Yes (out of the box)** | `mmap`-backed on 64-bit Linux; get pointer via `WasmEdge_MemoryInstanceGetPointer`. |
| **Wasmer** | Rust / C / C++ | **Yes (out of the box)** | Similar `wasm-c-api` (`wasm_memory_data`) with static `mmap` memory on 64-bit; custom `Tunables` also available. |
| **wazero** | Go | **Yes (via custom allocator)** | Default Go-heap `[]byte` is unsafe for `MAP_FIXED`, but `experimental.WithMemoryAllocator` lets you back `LinearMemory` with off-heap `syscall.Mmap` + `mprotect` on growth. |
| **Wasm3** | C / C++ | **Requires ~30-line patch** | Default allocator uses `malloc`/`realloc` and prepends `M3MemoryHeader` (unaligned). Patch `ResizeMemory()` in `m3_env.c` to reserve via `mmap`, place `M3MemoryHeader` at the end of a leading page, and commit via `mprotect`. Interpreter-only and largely unmaintained. |
| **V8** | C++ | **Fragile** | V8 Sandbox and GC backing-store lifecycle make `MAP_FIXED` risky; prefer `WebAssembly.Memory({ shared: true })` + Multi-Memory. |
