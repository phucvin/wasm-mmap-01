#include <wasmtime.h>

#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace {

void check_error(wasmtime_error_t* err, const char* context) {
    if (!err) return;
    wasm_name_t msg;
    wasmtime_error_message(err, &msg);
    std::string text(msg.data, msg.size);
    wasm_byte_vec_delete(&msg);
    wasmtime_error_delete(err);
    throw std::runtime_error(std::string(context) + ": " + text);
}

void check_trap(wasm_trap_t* trap, const char* context) {
    if (!trap) return;
    wasm_message_t msg;
    wasm_trap_message(trap, &msg);
    std::string text(msg.data, msg.size);
    wasm_byte_vec_delete(&msg);
    wasm_trap_delete(trap);
    throw std::runtime_error(std::string(context) + " (trap): " + text);
}

std::vector<uint8_t> read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        throw std::runtime_error("Failed to open Wasm file: " + path);
    }
    auto size = f.tellg();
    f.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(size));
    if (!f.read(reinterpret_cast<char*>(buf.data()), size)) {
        throw std::runtime_error("Failed to read Wasm file: " + path);
    }
    return buf;
}

class WasmInstance {
public:
    WasmInstance(wasm_engine_t* engine, wasmtime_module_t* module, std::string name)
        : name_(std::move(name)) {
        store_ = wasmtime_store_new(engine, nullptr, nullptr);
        if (!store_) throw std::runtime_error("wasmtime_store_new failed");
        ctx_ = wasmtime_store_context(store_);

        wasm_trap_t* trap = nullptr;
        wasmtime_error_t* err = wasmtime_instance_new(ctx_, module, nullptr, 0, &instance_, &trap);
        check_error(err, "wasmtime_instance_new");
        check_trap(trap, "wasmtime_instance_new");

        wasmtime_extern_t item;
        if (!wasmtime_instance_export_get(ctx_, &instance_, "memory", 6, &item) ||
            item.kind != WASMTIME_EXTERN_MEMORY) {
            throw std::runtime_error("Guest module does not export linear 'memory'");
        }
        memory_ = item.of.memory;
    }

    ~WasmInstance() {
        if (store_) wasmtime_store_delete(store_);
    }

    WasmInstance(const WasmInstance&) = delete;
    WasmInstance& operator=(const WasmInstance&) = delete;

    uint32_t call_u32(const char* func_name, const std::vector<uint32_t>& args = {}) {
        wasmtime_extern_t item;
        if (!wasmtime_instance_export_get(ctx_, &instance_, func_name, std::strlen(func_name), &item) ||
            item.kind != WASMTIME_EXTERN_FUNC) {
            throw std::runtime_error(std::string("Missing exported function: ") + func_name);
        }

        std::vector<wasmtime_val_t> params(args.size());
        for (size_t i = 0; i < args.size(); ++i) {
            params[i].kind = WASMTIME_I32;
            params[i].of.i32 = static_cast<int32_t>(args[i]);
        }

        wasmtime_val_t result{};
        wasm_trap_t* trap = nullptr;
        wasmtime_error_t* err = wasmtime_func_call(
            ctx_, &item.of.func,
            params.empty() ? nullptr : params.data(), params.size(),
            &result, 1, &trap);
        check_error(err, func_name);
        check_trap(trap, func_name);
        return static_cast<uint32_t>(result.of.i32);
    }

    void call_void(const char* func_name, const std::vector<uint32_t>& args = {}) {
        wasmtime_extern_t item;
        if (!wasmtime_instance_export_get(ctx_, &instance_, func_name, std::strlen(func_name), &item) ||
            item.kind != WASMTIME_EXTERN_FUNC) {
            throw std::runtime_error(std::string("Missing exported function: ") + func_name);
        }

        std::vector<wasmtime_val_t> params(args.size());
        for (size_t i = 0; i < args.size(); ++i) {
            params[i].kind = WASMTIME_I32;
            params[i].of.i32 = static_cast<int32_t>(args[i]);
        }

        wasm_trap_t* trap = nullptr;
        wasmtime_error_t* err = wasmtime_func_call(
            ctx_, &item.of.func,
            params.empty() ? nullptr : params.data(), params.size(),
            nullptr, 0, &trap);
        check_error(err, func_name);
        check_trap(trap, func_name);
    }

    /// Overlay `shm_fd` into this instance's linear memory at the guest-exported
    /// `shared_buf_ptr()` offset with `MAP_SHARED | MAP_FIXED`.
    void map_shared_region(int shm_fd, size_t expected_len) {
        uint32_t offset = call_u32("shared_buf_ptr");
        uint32_t len = call_u32("shared_buf_len");
        if (len != expected_len) {
            throw std::runtime_error("Shared buffer length mismatch");
        }

        uint8_t* mem_base = wasmtime_memory_data(ctx_, &memory_);
        size_t mem_size = wasmtime_memory_data_size(ctx_, &memory_);
        const size_t page_size = static_cast<size_t>(sysconf(_SC_PAGESIZE));

        if (static_cast<size_t>(offset) + len > mem_size) {
            throw std::runtime_error("Shared region exceeds linear memory size");
        }

        uintptr_t target_addr = reinterpret_cast<uintptr_t>(mem_base) + offset;
        if (target_addr % page_size != 0 || len % page_size != 0) {
            throw std::runtime_error("Shared region is not OS page-aligned");
        }

        void* mapped = mmap(
            reinterpret_cast<void*>(target_addr),
            len,
            PROT_READ | PROT_WRITE,
            MAP_SHARED | MAP_FIXED,
            shm_fd,
            0);
        if (mapped == MAP_FAILED) {
            throw std::runtime_error(std::string("mmap(MAP_FIXED) failed: ") + std::strerror(errno));
        }

        std::cout << "[" << name_ << "] mapped shared fd into linear memory: "
                  << "base=" << static_cast<void*>(mem_base)
                  << " offset=0x" << std::hex << offset << std::dec
                  << " host_va=" << mapped
                  << " len=" << len << " bytes\n";
    }

private:
    std::string name_;
    wasmtime_store_t* store_ = nullptr;
    wasmtime_context_t* ctx_ = nullptr;
    wasmtime_instance_t instance_{};
    wasmtime_memory_t memory_{};
};

} // namespace

int main(int argc, char** argv) {
    try {
        std::string wasm_path = (argc > 1)
            ? argv[1]
            : "guest/target/wasm32-unknown-unknown/release/wasm_mmap_guest.wasm";

        auto wasm_bytes = read_file(wasm_path);

        // Configure Wasmtime with a 4 GiB static linear memory reservation so
        // linear memory base pointers never relocate on memory.grow.
        wasm_config_t* config = wasm_config_new();
        wasmtime_config_memory_reservation_set(config, 1ULL << 32);
        wasm_engine_t* engine = wasm_engine_new_with_config(config);
        if (!engine) throw std::runtime_error("wasm_engine_new_with_config failed");

        wasmtime_module_t* module = nullptr;
        check_error(
            wasmtime_module_new(engine, wasm_bytes.data(), wasm_bytes.size(), &module),
            "wasmtime_module_new");

        // Instantiate two completely isolated Wasm instances (separate stores).
        WasmInstance inst_a(engine, module, "Instance-A");
        WasmInstance inst_b(engine, module, "Instance-B");

        const size_t shared_len = inst_a.call_u32("shared_buf_len");

        // Create an anonymous shared memory backing fd via memfd_create.
        int shm_fd = memfd_create("wasm_shared_buf", MFD_CLOEXEC);
        if (shm_fd < 0) {
            throw std::runtime_error(std::string("memfd_create failed: ") + std::strerror(errno));
        }
        if (ftruncate(shm_fd, static_cast<off_t>(shared_len)) != 0) {
            close(shm_fd);
            throw std::runtime_error(std::string("ftruncate failed: ") + std::strerror(errno));
        }

        // Also map the same backing fd into the C++ host's own address space.
        auto* host_shared = static_cast<volatile uint32_t*>(
            mmap(nullptr, shared_len, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0));
        if (host_shared == MAP_FAILED) {
            close(shm_fd);
            throw std::runtime_error(std::string("host mmap failed: ") + std::strerror(errno));
        }

        // Overlay the same memfd into both Wasm instances' linear memories.
        inst_a.map_shared_region(shm_fd, shared_len);
        inst_b.map_shared_region(shm_fd, shared_len);

        // 1. Verify private linear memory remains isolated between instances.
        inst_a.call_void("set_instance_id", {101});
        inst_b.call_void("set_instance_id", {202});
        assert(inst_a.call_u32("get_instance_id") == 101);
        assert(inst_b.call_u32("get_instance_id") == 202);
        assert(inst_a.call_u32("inc_private_counter") == 1);
        assert(inst_a.call_u32("inc_private_counter") == 2);
        assert(inst_b.call_u32("inc_private_counter") == 1);
        std::cout << "[PASS] Private linear memory is isolated (A id="
                  << inst_a.call_u32("get_instance_id")
                  << ", B id=" << inst_b.call_u32("get_instance_id") << ")\n";

        // 2. Instance A writes into the shared region; Instance B reads zero-copy.
        inst_a.call_u32("write_shared_u32", {0, 42});
        inst_a.call_u32("write_shared_u32", {1, 1000});
        inst_a.call_u32("write_shared_u32", {2, 2345});

        uint32_t b_val0 = inst_b.call_u32("read_shared_u32", {0});
        uint32_t b_sum = inst_b.call_u32("sum_shared_u32", {3});
        assert(b_val0 == 42);
        assert(b_sum == 42 + 1000 + 2345);
        std::cout << "[PASS] Instance-A -> Instance-B zero-copy read (slot[0]="
                  << b_val0 << ", sum[0..3]=" << b_sum << ")\n";

        // 3. Instance B mutates slot[0]; Instance A and C++ host observe immediately.
        uint32_t updated = inst_b.call_u32("add_shared_u32", {0, 58});
        assert(updated == 100);
        assert(inst_a.call_u32("read_shared_u32", {0}) == 100);
        assert(host_shared[0] == 100);
        std::cout << "[PASS] Instance-B -> Instance-A & C++ Host update (slot[0]="
                  << host_shared[0] << ")\n";

        // 4. C++ host writes directly into its mmap; both Wasm instances see it.
        host_shared[10] = 0xCAFEBABE;
        assert(inst_a.call_u32("read_shared_u32", {10}) == 0xCAFEBABE);
        assert(inst_b.call_u32("read_shared_u32", {10}) == 0xCAFEBABE);
        std::cout << "[PASS] C++ Host -> Instance-A & Instance-B write (slot[10]=0x"
                  << std::hex << inst_a.call_u32("read_shared_u32", {10}) << std::dec << ")\n";

        munmap(const_cast<uint32_t*>(host_shared), shared_len);
        close(shm_fd);
        wasmtime_module_delete(module);
        wasm_engine_delete(engine);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 1;
    }
}
