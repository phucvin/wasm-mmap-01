#![no_std]

use core::panic::PanicInfo;
use core::ptr::{addr_of, addr_of_mut, read_volatile, write_volatile};

/// Size of the shared memory region (64 KiB = 1 Wasm page).
/// 64 KiB alignment satisfies both Wasm page alignment and all OS page sizes
/// (4 KiB on x86_64, 4 KiB / 16 KiB / 64 KiB on aarch64).
pub const SHARED_SIZE: usize = 65536;
const SHARED_U32_LEN: usize = SHARED_SIZE / core::mem::size_of::<u32>();

#[repr(C, align(65536))]
struct SharedRegion {
    data: [u8; SHARED_SIZE],
}

/// Reserved region inside this module's linear memory (memory 0).
/// The host overlays this exact range with `mmap(..., MAP_SHARED | MAP_FIXED, shm_fd, 0)`
/// so multiple Wasm instances share the same underlying physical pages.
static mut SHARED_REGION: SharedRegion = SharedRegion {
    data: [0; SHARED_SIZE],
};

/// Private per-instance state (lives outside SHARED_REGION in private linear memory).
static mut INSTANCE_ID: u32 = 0;
static mut PRIVATE_COUNTER: u32 = 0;

#[panic_handler]
fn panic(_info: &PanicInfo) -> ! {
    core::arch::wasm32::unreachable()
}

/// Offset of the shared region inside linear memory.
#[no_mangle]
pub extern "C" fn shared_buf_ptr() -> u32 {
    addr_of!(SHARED_REGION) as u32
}

/// Byte length of the shared region.
#[no_mangle]
pub extern "C" fn shared_buf_len() -> u32 {
    SHARED_SIZE as u32
}

#[no_mangle]
pub extern "C" fn set_instance_id(id: u32) {
    unsafe {
        addr_of_mut!(INSTANCE_ID).write(id);
    }
}

#[no_mangle]
pub extern "C" fn get_instance_id() -> u32 {
    unsafe { addr_of!(INSTANCE_ID).read() }
}

#[no_mangle]
pub extern "C" fn inc_private_counter() -> u32 {
    unsafe {
        let p = addr_of_mut!(PRIVATE_COUNTER);
        let next = p.read().wrapping_add(1);
        p.write(next);
        next
    }
}

#[inline]
fn shared_u32_ptr(index: u32) -> Option<*mut u32> {
    let idx = index as usize;
    if idx >= SHARED_U32_LEN {
        return None;
    }
    let base = addr_of_mut!(SHARED_REGION) as *mut u32;
    Some(unsafe { base.add(idx) })
}

/// Write a u32 to the shared buffer using a volatile store so the compiler
/// never optimizes away writes visible to other instances or the host.
#[no_mangle]
pub extern "C" fn write_shared_u32(index: u32, value: u32) -> u32 {
    match shared_u32_ptr(index) {
        Some(ptr) => {
            unsafe { write_volatile(ptr, value) };
            1
        }
        None => 0,
    }
}

/// Read a u32 from the shared buffer using a volatile load so the compiler
/// always observes updates made by other instances or the host.
#[no_mangle]
pub extern "C" fn read_shared_u32(index: u32) -> u32 {
    match shared_u32_ptr(index) {
        Some(ptr) => unsafe { read_volatile(ptr) },
        None => 0,
    }
}

/// Read-modify-write a u32 slot in the shared buffer and return the new value.
#[no_mangle]
pub extern "C" fn add_shared_u32(index: u32, delta: u32) -> u32 {
    match shared_u32_ptr(index) {
        Some(ptr) => unsafe {
            let next = read_volatile(ptr).wrapping_add(delta);
            write_volatile(ptr, next);
            next
        },
        None => 0,
    }
}

/// Sum the first `count` u32 values in the shared buffer.
#[no_mangle]
pub extern "C" fn sum_shared_u32(count: u32) -> u32 {
    let n = (count as usize).min(SHARED_U32_LEN);
    let base = addr_of!(SHARED_REGION) as *const u32;
    let mut sum: u32 = 0;
    let mut i = 0;
    while i < n {
        sum = sum.wrapping_add(unsafe { read_volatile(base.add(i)) });
        i += 1;
    }
    sum
}
