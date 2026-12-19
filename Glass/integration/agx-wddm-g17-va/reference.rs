// SPDX-License-Identifier: GPL-2.0-only OR MIT
//! Linux e50ba38 M5 (T8142, G17G) client address rules, for the J813 VA
//! differential (run.py). Blocks between `BEGIN EXCERPT <file> <first>-<last>`
//! and `END EXCERPT` are lines of `drivers/gpu/drm/asahi/<file>` at
//! e50ba38b24140fc0751b811ea093c8f843bcec76, verbatim (run.py compares them
//! line by line); everything else is the minimal shim that lets them run on
//! the host. The kernel reservation is the J813 first job's VM_CREATE range
//! (agxw_g17_job.c KERNEL_START/KERNEL_END), which `vmcreate` cases prove
//! Linux accepts. That makes Linux's refusal of the KMD-owned ranges hold by
//! construction: the shim gives it the KMD's own range, an empty driver-mapping
//! list and a `covers_range` that always passes. What is independent of the
//! KMD is the user window, DRIVER_BASE, USER_END, alignment and the USC rules.
#![allow(dead_code, non_camel_case_types, unused_imports, clippy::all)]

use core::ops::{Range, Sub};
use std::io::{BufRead, BufReader, Write};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Error(&'static str);
const EINVAL: Error = Error("EINVAL");
type Result<T = ()> = core::result::Result<T, Error>;
macro_rules! cls_pr_debug {
    ($($t:tt)*) => {};
}

mod pgtable {
    // BEGIN EXCERPT pgtable.rs 31-35
    pub(crate) const UAT_PGBIT: usize = 14;
    /// UAT page size.
    pub(crate) const UAT_PGSZ: usize = 1 << UAT_PGBIT;
    /// UAT page offset mask.
    pub(crate) const UAT_PGMSK: usize = UAT_PGSZ - 1;
    // END EXCERPT
}

mod util {
    use core::ops::Sub;
    // BEGIN EXCERPT util.rs 55-80
    pub(crate) trait RangeExt<T> {
        fn overlaps(&self, other: Self) -> bool;
        fn is_superset(&self, other: Self) -> bool;
        // fn len(&self) -> usize;
        fn range(&self) -> T;
    }

    impl<T: PartialOrd<T> + Default + Copy + Sub<Output = T>> RangeExt<T> for core::ops::Range<T>
    where
        usize: core::convert::TryFrom<T>,
        <usize as core::convert::TryFrom<T>>::Error: core::fmt::Debug,
    {
        fn overlaps(&self, other: Self) -> bool {
            !(self.is_empty() || other.is_empty() || self.end <= other.start || other.end <= self.start)
        }
        fn is_superset(&self, other: Self) -> bool {
            !self.is_empty()
                && (other.is_empty() || (other.start >= self.start && other.end <= self.end))
        }
        fn range(&self) -> T {
            if self.is_empty() {
                Default::default()
            } else {
                self.end - self.start
            }
        }
    // END EXCERPT
    }
}
use util::RangeExt;

/// The parts of mmu::Vm the excerpts call. The client VM maps everything the
/// differential asks about (covers_range), so only the address rules decide.
mod mmu {
    pub(crate) use super::pgtable::*;
    use core::ops::Range;
    pub(crate) struct Vm {
        pub(crate) kernel: Range<u64>,
        pub(crate) driver: Vec<Range<u64>>,
    }
    impl Vm {
        pub(crate) fn kernel_range(&self) -> Range<u64> {
            self.kernel.clone()
        }
        pub(crate) fn covers_range(&self, _a: u64, _s: u64, _r: bool, _w: bool) -> bool {
            true
        }
        /// lifetime.rs driver_range_overlaps over the driver's own mappings.
        pub(crate) fn driver_range_overlaps(&self, range: Range<u64>) -> bool {
            self.driver.iter().any(|reserved| range.start < reserved.end && reserved.start < range.end)
        }
    }
}

pub mod m5 {
    pub mod vm_layout {
        use core::ops::Range;
        // BEGIN EXCERPT m5/vm_layout.rs 6-37
        pub(crate) const DRIVER_BASE: u64 = 0x10_0000_0000;
        pub(crate) const COMPACT_END: u64 = DRIVER_BASE + (1u64 << 32);
        pub(crate) const DATA_START: u64 = 0x40_0000_0000;

        /// TA deflake fields encode an unsigned 32-bit offset from DRIVER_BASE.
        /// Keep the private render arena inside that aperture and the USC backing
        /// after it, within the same VM_CREATE reservation. A client may leave a
        /// prefix of the compact aperture for its own command data. Mesa's default
        /// reservation still begins at DRIVER_BASE and data begins at DATA_START.
        pub(crate) fn compact_range(reserved: &Range<u64>) -> Option<Range<u64>> {
            if reserved.start < DRIVER_BASE || reserved.start >= COMPACT_END
                || reserved.start & 0x3fff != 0 || reserved.end <= COMPACT_END
                || reserved.end > DATA_START || reserved.end & 0x3fff != 0 {
                return None;
            }
            Some(reserved.start..COMPACT_END)
        }

        pub(crate) fn auxiliary_range(reserved: &Range<u64>) -> Option<Range<u64>> {
            compact_range(reserved)?;
            Some(COMPACT_END..reserved.end)
        }

        /// Command pointers must not reach driver-owned mappings, including when
        /// the client leaves application data below its private arena reservation.
        pub(crate) fn user_range_contains(
            reserved: &Range<u64>, address: u64, size: u64, user_end: u64,
        ) -> bool {
            let Some(end) = address.checked_add(size) else { return false; };
            size != 0 && address >= DRIVER_BASE && end <= user_end
                && (end <= reserved.start || address >= reserved.end)
        }
        // END EXCERPT
    }
}
use m5::vm_layout;

mod command {
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    pub(crate) enum UapiTranslateError {
        QueueUscAlignment,
        QueueUscRange,
    }
    pub(crate) enum GpuAccess {
        Read,
        Write,
        ReadWrite,
    }
    pub(crate) trait GpuAddressSpace {
        fn covers(&self, address: u64, size: u64, access: GpuAccess) -> bool;
    }
    // BEGIN EXCERPT m5/command.rs 36-36
    pub(crate) const USC_WINDOW_SIZE: u64 = 1 << 32;
    // END EXCERPT
    #[derive(Debug, Copy, Clone, PartialEq, Eq)]
    // BEGIN EXCERPT m5/command.rs 593-612
    pub(crate) struct QueueUscWindow {
        pub(crate) base: u64,
        pub(crate) user_start: u64,
        pub(crate) user_end: u64,
    }

    impl QueueUscWindow {
        pub(crate) fn validate(self) -> Result<(), UapiTranslateError> {
            if self.base & (USC_WINDOW_SIZE - 1) != 0 {
                return Err(UapiTranslateError::QueueUscAlignment);
            }
            let end = self
                .base
                .checked_add(USC_WINDOW_SIZE)
                .ok_or(UapiTranslateError::QueueUscRange)?;
            if self.base < self.user_start || end > self.user_end || end <= self.base {
                return Err(UapiTranslateError::QueueUscRange);
            }
            Ok(())
        }
    // END EXCERPT
    }
}

// BEGIN EXCERPT m5/drm.rs 13-13
const USER_END: u64 = (1 << 42) - 2 * mmu::UAT_PGSZ as u64;
// END EXCERPT

struct M5DrmGpu;
impl M5DrmGpu {
    // BEGIN EXCERPT m5/drm.rs 161-161
    fn user_range(&self) -> Range<u64> { mmu::UAT_PGSZ as u64..USER_END }
    // END EXCERPT

    /// new_queue up to its window check.
    fn new_queue_window(&self, priority: u32, usc_exec_base: u64) -> Result<command::QueueUscWindow> {
        // BEGIN EXCERPT m5/drm.rs 172-176
        if priority > 3 { return Err(EINVAL); }
        let window = command::QueueUscWindow {
            base: usc_exec_base, user_start: vm_layout::DRIVER_BASE, user_end: USER_END,
        };
        window.validate().map_err(|_| EINVAL)?;
        // END EXCERPT
        Ok(window)
    }
}

// BEGIN EXCERPT m5/drm.rs 217-228
struct UserAddressSpace<'a> { vm: &'a mmu::Vm }
impl command::GpuAddressSpace for UserAddressSpace<'_> {
    fn covers(&self, address: u64, size: u64, access: command::GpuAccess) -> bool {
        let (read, write) = match access {
            command::GpuAccess::Read => (true, false),
            command::GpuAccess::Write => (false, true),
            command::GpuAccess::ReadWrite => (true, true),
        };
        vm_layout::user_range_contains(&self.vm.kernel_range(), address, size, USER_END)
            && self.vm.covers_range(address, size, read, write)
    }
}
// END EXCERPT
use command::GpuAddressSpace;

// BEGIN EXCERPT file.rs 287-288
/// Minimum reserved AS for kernel mappings
const VM_KERNEL_MIN_SIZE: u64 = 0x20000000;
// END EXCERPT

struct FileInner {
    user_range: Range<u64>,
}
struct File(FileInner);
impl File {
    fn inner(&self) -> &FileInner {
        &self.0
    }
}
struct drm_asahi_vm_create {
    kernel_start: u64,
    kernel_end: u64,
}
struct drm_asahi_gem_bind_op {
    addr: u64,
    range: u64,
    offset: u64,
}
#[derive(Debug, Default)]
struct drm_asahi_params_global {
    vm_start: u64,
    vm_end: u64,
    vm_kernel_min_size: u64,
}

/// file.rs get_params, the three VA fields.
fn get_params(file: &File) -> drm_asahi_params_global {
    drm_asahi_params_global {
        // BEGIN EXCERPT file.rs 450-452
            vm_start: file.inner().user_range.start,
            vm_end: file.inner().user_range.end,
            vm_kernel_min_size: VM_KERNEL_MIN_SIZE,
        // END EXCERPT
    }
}

/// file.rs vm_create's range check, then m5/live_boot.rs new_user_vm's.
fn vm_create(file: &File, data: &drm_asahi_vm_create) -> Result {
    // BEGIN EXCERPT file.rs 549-560
        let kernel_range = data.kernel_start..data.kernel_end;
        let user_range = file.inner().user_range.clone();

        // Validate requested kernel range
        if !user_range.is_superset(kernel_range.clone())
            || kernel_range.range() < VM_KERNEL_MIN_SIZE
            || kernel_range.start & (mmu::UAT_PGMSK as u64) != 0
            || kernel_range.end & (mmu::UAT_PGMSK as u64) != 0
        {
            cls_pr_debug!(Errors, "vm_create: Invalid kernel range\n");
            return Err(EINVAL);
        }
    // END EXCERPT
    // BEGIN EXCERPT m5/live_boot.rs 360-360
        crate::m5::vm_layout::compact_range(&kernel_range).ok_or(EINVAL)?;
    // END EXCERPT
    Ok(())
}

/// file.rs vm_bind_g17, one op's range check (the M5 backend binds through it:
/// tracked_submission).
fn vm_bind_op(op: &drm_asahi_gem_bind_op, user_range: &Range<u64>, kernel_range: &Range<u64>,
              vm: &mmu::Vm) -> Result {
    // BEGIN EXCERPT file.rs 903-912
            if op.range == 0 || (op.addr | op.range | op.offset) & mmu::UAT_PGMSK as u64 != 0 {
                return Err(EINVAL);
            }
            let range = op.addr..op.addr.checked_add(op.range).ok_or(EINVAL)?;
            if !user_range.is_superset(range.clone())
                || kernel_range.overlaps(range.clone())
                || vm.driver_range_overlaps(range.clone())
            {
                return Err(EINVAL);
            }
    // END EXCERPT
    Ok(())
}

/// The J813 first job's VM_CREATE reservation (agxw_g17_job.c KERNEL_START,
/// KERNEL_END): the driver objects' compact and auxiliary ranges.
const KERNEL_RANGE: Range<u64> = 0x10_0040_0000..0x18_0000_0000;

fn verdict(r: Result) -> &'static str {
    match r {
        Ok(()) => "OK",
        Err(e) => e.0,
    }
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let gpu = M5DrmGpu;
    let file = File(FileInner { user_range: gpu.user_range() });
    if args.len() == 3 && args[1] == "--params" {
        let p = get_params(&file);
        std::fs::write(&args[2], format!("vm_start={:x} vm_end={:x} vm_kernel_min_size={:x}\n",
                                         p.vm_start, p.vm_end, p.vm_kernel_min_size))
            .expect("write params");
        return;
    }
    assert!(args.len() == 3, "usage: reference --params OUT | reference CASES OUT");
    let vm = mmu::Vm { kernel: KERNEL_RANGE, driver: Vec::new() };
    let user_range = gpu.user_range();
    let input = BufReader::new(std::fs::File::open(&args[1]).expect("cases"));
    let mut out = std::io::BufWriter::new(std::fs::File::create(&args[2]).expect("results"));
    for line in input.lines() {
        let line = line.expect("line");
        let f: Vec<&str> = line.split(' ').collect();
        let (addr, size) = (u64::from_str_radix(f[2], 16).unwrap(), u64::from_str_radix(f[3], 16).unwrap());
        let v = match f[1] {
            // A bind op as Mesa sends it (offset 0).
            "bind" => verdict(vm_bind_op(&drm_asahi_gem_bind_op { addr, range: size, offset: 0 },
                                         &user_range, &KERNEL_RANGE, &vm)),
            // Every page a byte range touches must be a page the client may bind. A DMA
            // buffer is a byte range: Linux has no equivalent, so its verdict is this one.
            "pages" | "dma" => {
                let first = addr & !(mmu::UAT_PGMSK as u64);
                match addr.checked_add(size).and_then(|e| e.checked_add(mmu::UAT_PGMSK as u64)) {
                    Some(e) if size != 0 => {
                        let last = e & !(mmu::UAT_PGMSK as u64);
                        verdict(vm_bind_op(&drm_asahi_gem_bind_op { addr: first, range: last - first,
                                                                    offset: 0 },
                                           &user_range, &KERNEL_RANGE, &vm))
                    }
                    _ => "EINVAL",
                }
            }
            "cmd" => {
                if (UserAddressSpace { vm: &vm }).covers(addr, size, command::GpuAccess::Read) {
                    "OK"
                } else {
                    "EINVAL"
                }
            }
            "usc" => verdict(gpu.new_queue_window(0, addr).map(|_| ())),
            "vmcreate" => match addr.checked_add(size) {
                Some(end) => verdict(vm_create(&file, &drm_asahi_vm_create { kernel_start: addr,
                                                                              kernel_end: end })),
                None => "EINVAL",
            },
            other => panic!("unknown case kind {}", other),
        };
        writeln!(out, "{} {}", f[0], v).expect("write");
    }
}
