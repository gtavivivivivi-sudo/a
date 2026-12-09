//! Core of the QEMU `virt-power` driver: every register access of the device.
//! The IOKit shim (patch 0072) calls it through the C ABI in `qemuvm_vpower.h`.
//!
//! Kernel code: no std, no allocation, no panics, no floating point or vector
//! registers. `0072-stage-vpower-rust.sh` turns this file into assembly.
#![no_std]

use core::ptr::{read_volatile, write_volatile};

const REG_ID: usize = 0x00;
const REG_PERCENT: usize = 0x04;
const REG_STATUS: usize = 0x08;
const REG_HEALTH: usize = 0x0c;
const REG_DESIGN_MAH: usize = 0x10;
const REG_FULL_MAH: usize = 0x14;
const REG_NOW_MAH: usize = 0x18;
const REG_BRIGHTNESS: usize = 0x1c;
const REG_IRQ_STATUS: usize = 0x20;
const REG_IRQ_ENABLE: usize = 0x24;

const ID: u32 = 0x5650_5752; // "VPWR"
const IRQ_CHANGED: u32 = 1;

/// `struct qemuvm_vpower_state`
#[repr(C)]
pub struct State {
    pub percent: u32,
    pub status: u32,
    pub health: u32,
    pub design_mah: u32,
    pub full_mah: u32,
    pub now_mah: u32,
    pub brightness: u32,
}

/// # Safety
/// `regs` is the mapped 4 KiB register page and `offset` is a register in it.
#[inline(always)]
unsafe fn read(regs: usize, offset: usize) -> u32 {
    read_volatile(regs.wrapping_add(offset) as *const u32)
}

/// # Safety
/// As for [`read`].
#[inline(always)]
unsafe fn write(regs: usize, offset: usize, value: u32) {
    write_volatile(regs.wrapping_add(offset) as *mut u32, value)
}

/// 0 when the ID register matches, -1 otherwise.
///
/// # Safety
/// `regs` is the mapped register page.
#[no_mangle]
pub unsafe extern "C" fn qemuvm_vpower_probe(regs: usize) -> i32 {
    if read(regs, REG_ID) == ID {
        0
    } else {
        -1
    }
}

/// # Safety
/// `regs` is the mapped register page; `state` points to a writable `State`.
#[no_mangle]
pub unsafe extern "C" fn qemuvm_vpower_read(regs: usize, state: *mut State) {
    // one store per field: a whole-struct copy could use vector registers
    macro_rules! copy {
        ($field:ident, $offset:expr) => {
            write_volatile(core::ptr::addr_of_mut!((*state).$field), read(regs, $offset))
        };
    }
    copy!(percent, REG_PERCENT);
    copy!(status, REG_STATUS);
    copy!(health, REG_HEALTH);
    copy!(design_mah, REG_DESIGN_MAH);
    copy!(full_mah, REG_FULL_MAH);
    copy!(now_mah, REG_NOW_MAH);
    copy!(brightness, REG_BRIGHTNESS);
}

/// # Safety
/// `regs` is the mapped register page.
#[no_mangle]
pub unsafe extern "C" fn qemuvm_vpower_set_brightness(regs: usize, percent: u32) {
    write(regs, REG_BRIGHTNESS, if percent > 100 { 100 } else { percent });
}

/// Enables the interrupt. -1 when the device has none (older QEMU builds read
/// the missing register as 0).
///
/// # Safety
/// `regs` is the mapped register page.
#[no_mangle]
pub unsafe extern "C" fn qemuvm_vpower_irq_enable(regs: usize) -> i32 {
    write(regs, REG_IRQ_ENABLE, IRQ_CHANGED);
    if read(regs, REG_IRQ_ENABLE) & IRQ_CHANGED != 0 {
        0
    } else {
        -1
    }
}

/// Clears the pending bits and returns them. Called at interrupt level.
///
/// # Safety
/// `regs` is the mapped register page.
#[no_mangle]
pub unsafe extern "C" fn qemuvm_vpower_irq_ack(regs: usize) -> u32 {
    let pending = read(regs, REG_IRQ_STATUS);
    if pending != 0 {
        write(regs, REG_IRQ_STATUS, pending);
    }
    pending
}
