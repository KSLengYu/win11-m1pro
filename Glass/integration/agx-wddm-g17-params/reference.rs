// SPDX-License-Identifier: MIT
//! Reference engine for the J813 G17G GET_PARAMS bytes: what Linux
//! e50ba38b24140fc0751b811ea093c8f843bcec76 returns from
//! DRM_IOCTL_ASAHI_GET_PARAMS on M5 for a given set of SGX identity registers
//! and amount of RAM. The Linux code between `BEGIN EXCERPT` / `END EXCERPT`
//! is copied verbatim; run.py compares every block line-for-line with the
//! SHA-256-pinned `git show` of its file. The rest is the shim a host build
//! needs (errno, KVec, the register window, the module parameter defaults,
//! the RAM size and the DRM file). Paths are relative to
//! drivers/gpu/drm/asahi.
#![allow(dead_code, unused_imports, unused_variables, unused_mut, unused_macros,
         non_camel_case_types, non_upper_case_globals, non_snake_case, unexpected_cfgs)]

use core::ops::Range;
use std::cell::Cell;
use std::io::Write;

// ---- kernel crate shim ----------------------------------------------------------------------

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub struct Error(pub i32);
pub const ENODEV: Error = Error(19);
pub const EIO: Error = Error(5);
pub type Result<T = ()> = core::result::Result<T, Error>;
pub struct GfpFlags;
pub const GFP_KERNEL: GfpFlags = GfpFlags;

pub struct KVec<T>(Vec<T>);
impl<T> KVec<T> {
    pub fn new() -> Self {
        KVec(Vec::new())
    }
    pub fn push(&mut self, value: T, _flags: GfpFlags) -> Result {
        self.0.push(value);
        Ok(())
    }
}
impl<T> core::ops::Deref for KVec<T> {
    type Target = [T];
    fn deref(&self) -> &[T] {
        &self.0
    }
}

macro_rules! dev_info {
    ($dev:expr, $($arg:tt)*) => { drop(format!($($arg)*)) };
}
macro_rules! dev_err {
    ($dev:expr, $($arg:tt)*) => { drop(format!($($arg)*)) };
}

pub mod platform {
    pub struct Device;
}

pub mod pin_init {
    /// Every field of the UAPI struct is an integer, so all-zero is valid.
    pub fn zeroed<T: Copy>() -> T {
        unsafe { core::mem::zeroed() }
    }
}

/// bindgen's `kernel::uapi` for the two types used here, transcribed from
/// include/uapi/drm/asahi_drm.h at e50ba38 (run.py checks the struct body
/// against that header and Mesa cd05d39's, and every offset against the C).
pub mod uapi {
    #[repr(C)]
    #[derive(Copy, Clone)]
    pub struct drm_asahi_params_global {
        pub features: u64,
        pub gpu_generation: u32,
        pub gpu_variant: u32,
        pub gpu_revision: u32,
        pub chip_id: u32,
        pub num_dies: u32,
        pub num_clusters_total: u32,
        pub num_cores_per_cluster: u32,
        pub max_frequency_khz: u32,
        pub core_masks: [u64; 64],
        pub vm_start: u64,
        pub vm_end: u64,
        pub vm_kernel_min_size: u64,
        pub max_commands_per_submission: u32,
        pub max_attachments: u32,
        pub command_timestamp_frequency_hz: u64,
        pub usc_generation: u32,
        pub gpu_hal_generation: u32,
        pub memory_limit: u64,
        pub client_memory_limit: u64,
    }
    #[repr(C)]
    #[derive(Copy, Clone, Default)]
    pub struct drm_asahi_queue_limits {
        pub max_queues: u32,
        pub max_in_flight_per_queue: u32,
        pub pad: [u32; 2],
    }
    pub type drm_asahi_feature = core::ffi::c_uint;
    // enum drm_asahi_feature (run.py checks each value in the pinned header).
    pub const drm_asahi_feature_DRM_ASAHI_FEATURE_SOFT_FAULTS: drm_asahi_feature = 1 << 0;
    pub const drm_asahi_feature_DRM_ASAHI_FEATURE_VM_STATUS: drm_asahi_feature = 1 << 1;
    pub const drm_asahi_feature_DRM_ASAHI_FEATURE_INDEPENDENT_QUEUES: drm_asahi_feature = 1 << 2;
    pub const drm_asahi_feature_DRM_ASAHI_FEATURE_VM_STATUS_MIRROR: drm_asahi_feature = 1 << 11;
}

/// asahi_core.rs module parameters at their defaults (run.py checks each
/// default in the pinned asahi_core.rs).
pub mod module_parameters {
    pub struct Param(pub u32);
    impl Param {
        pub fn value(&self) -> u32 {
            self.0
        }
    }
    pub static fault_control: Param = Param(0xb);
    pub static mem_limit_pct: Param = Param(67);
    pub static client_mem_limit_pct: Param = Param(50);
}

thread_local! {
    /// si_meminfo()'s totalram * mem_unit for this case.
    static TOTAL_RAM: Cell<u64> = Cell::new(0);
    /// ID_VERSION, ID_COUNTS_1, CORE_MASKS_G14X[0..3] for this case.
    static ID_REGS: Cell<[u32; 5]> = Cell::new([0; 5]);
}

// ---- hw/mod.rs, pgtable.rs, fw/microseq.rs ----------------------------------------------------

pub mod hw {
// BEGIN EXCERPT hw/mod.rs 25-56
/// GPU generation enumeration. Note: Part of the UABI.
#[derive(Debug, PartialEq, Copy, Clone)]
#[repr(u32)]
pub(crate) enum GpuGen {
    G13 = 13,
    G14 = 14,
    G16 = 16,
    G17 = 17,
}

/// GPU variant enumeration. Note: Part of the UABI.
#[derive(Debug, PartialEq, Copy, Clone)]
#[repr(u32)]
pub(crate) enum GpuVariant {
    P = 'P' as u32,
    G = 'G' as u32,
    S = 'S' as u32,
    C = 'C' as u32,
    D = 'D' as u32,
}

/// GPU revision enumeration. Note: Part of the UABI.
#[derive(Debug, PartialEq, Copy, Clone)]
#[repr(u32)]
pub(crate) enum GpuRevision {
    A0 = 0x00,
    A1 = 0x01,
    B0 = 0x10,
    B1 = 0x11,
    C0 = 0x20,
    C1 = 0x21,
}
// END EXCERPT

// BEGIN EXCERPT hw/mod.rs 83-94
/// GPU revision ID. Note: Part of the firmware ABI.
#[derive(Debug, PartialEq, Copy, Clone)]
#[repr(u32)]
pub(crate) enum GpuRevisionID {
    // Unknown = 0,
    A0 = 1,
    A1 = 2,
    B0 = 3,
    B1 = 4,
    C0 = 5,
    C1 = 6,
}
// END EXCERPT
}

pub mod pgtable {
// BEGIN EXCERPT pgtable.rs 30-33
/// Number of bits in a page offset.
pub(crate) const UAT_PGBIT: usize = 14;
/// UAT page size.
pub(crate) const UAT_PGSZ: usize = 1 << UAT_PGBIT;
// END EXCERPT
}

pub mod mmu {
    pub(crate) use crate::pgtable::UAT_PGSZ;
}

pub mod microseq {
// BEGIN EXCERPT fw/microseq.rs 43-43
pub(crate) const MAX_ATTACHMENTS: usize = 16;
// END EXCERPT
}

// ---- memacct.rs -------------------------------------------------------------------------------

pub mod memacct {
    use crate::module_parameters;

// BEGIN EXCERPT memacct.rs 81-110
/// The limits that follow from the amount of RAM and two percentages.
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub(crate) struct Limits {
    /// Device-wide limit in bytes (0: none).
    pub(crate) device: u64,
    /// Per-client limit in bytes (0: none).
    pub(crate) client: u64,
}

fn pct_of(total: u64, pct: u32) -> u64 {
    match pct {
        0 => 0,
        // Above 100% cannot be held anyway; treat it as "no limit".
        p if p >= 100 => 0,
        p => total / 100 * u64::from(p) + total % 100 * u64::from(p) / 100,
    }
}

/// Computes the limits for `total_ram` bytes of RAM.
///
/// A percentage of 0 or 100 and above disables that limit. A per-client limit
/// is never larger than the device limit.
pub(crate) fn limits_for(total_ram: u64, device_pct: u32, client_pct: u32) -> Limits {
    let device = pct_of(total_ram, device_pct);
    let mut client = pct_of(total_ram, client_pct);
    if device != 0 && (client == 0 || client > device) {
        client = device;
    }
    Limits { device, client }
}
// END EXCERPT

    /// The ledger after `Ledger::configure()` (memacct.rs 151-170): the limits
    /// for the case's RAM and the default percentages.
    pub struct Ledger;
    pub static LEDGER: Ledger = Ledger;
    impl Ledger {
        pub(crate) fn limits(&self) -> Limits {
            limits_for(
                crate::TOTAL_RAM.with(|r| r.get()),
                module_parameters::mem_limit_pct.value(),
                module_parameters::client_mem_limit_pct.value(),
            )
        }
    }
}

// ---- regs.rs ----------------------------------------------------------------------------------

pub mod regs {
    use crate::*;

// BEGIN EXCERPT regs.rs 59-69
const ID_VERSION: usize = 0xd04000;
const ID_UNK08: usize = 0xd04008;
const ID_COUNTS_1: usize = 0xd04010;
const ID_COUNTS_2: usize = 0xd04014;
const ID_UNK18: usize = 0xd04018;
const ID_CLUSTERS: usize = 0xd0401c;

const CORE_MASK_0: usize = 0xd01500;
const CORE_MASK_1: usize = 0xd01514;

const CORE_MASKS_G14X: usize = 0xe01500;
// END EXCERPT

// BEGIN EXCERPT regs.rs 82-83
const G17_PERF_CONTROL: usize = 0xe0141c;
const G17_PERF_MAP: usize = 0xe01480;
// END EXCERPT

// BEGIN EXCERPT regs.rs 191-211
/// Identification of a G17 GPU.
pub(crate) struct G17Id {
    /// GPU family field of the ID register.
    pub(crate) family: u8,
    /// GPU variant field of the ID register.
    pub(crate) variant: u8,
    /// Silicon revision.
    pub(crate) gpu_rev: hw::GpuRevision,
    /// Number of dies.
    pub(crate) num_dies: u32,
    /// Number of clusters, over all dies.
    pub(crate) num_clusters: u32,
    /// Number of cores per cluster.
    pub(crate) num_cores: u32,
    /// Enabled cores of each cluster.
    pub(crate) core_masks: KVec<u32>,
    /// Performance selector control, sampled before core power gating starts.
    pub(crate) perf_control: u32,
    /// Performance selector table indices, low and high nibbles.
    pub(crate) perf_map: [u32; 2],
}
// END EXCERPT

    /// The SGX window: the case's identity words, zero elsewhere.
    pub struct Resources {
        pub(crate) dev: platform::Device,
    }

    impl Resources {
        fn sgx_read32<const OFF: usize>(&self) -> u32 {
            let regs = crate::ID_REGS.with(|r| r.get());
            match OFF {
                ID_VERSION => regs[0],
                ID_COUNTS_1 => regs[1],
                CORE_MASKS_G14X => regs[2],
                o if o == CORE_MASKS_G14X + 4 => regs[3],
                o if o == CORE_MASKS_G14X + 8 => regs[4],
                _ => 0,
            }
        }

// BEGIN EXCERPT regs.rs 669-727
    /// Get the identification of a G17 GPU from its registers.
    pub(crate) fn get_g17_id(&self) -> Result<G17Id> {
        let id_version = self.sgx_read32::<ID_VERSION>();
        let id_unk08 = self.sgx_read32::<ID_UNK08>();
        let id_counts_1 = self.sgx_read32::<ID_COUNTS_1>();
        let id_counts_2 = self.sgx_read32::<ID_COUNTS_2>();
        let id_unk18 = self.sgx_read32::<ID_UNK18>();
        let id_clusters = self.sgx_read32::<ID_CLUSTERS>();

        dev_info!(
            self.dev.as_ref(),
            "GPU ID registers: {:#x} {:#x} {:#x} {:#x} {:#x} {:#x}\n",
            id_version,
            id_unk08,
            id_counts_1,
            id_counts_2,
            id_unk18,
            id_clusters
        );

        // Later reads can fault while the firmware has gated the cores. Submission uses only
        // these saved values and never re-reads the registers.
        let perf_control = self.sgx_read32::<G17_PERF_CONTROL>() & 1;
        let perf_map = self.sgx_read32::<G17_PERF_MAP>();
        let mut core_mask_regs = [
            self.sgx_read32::<CORE_MASKS_G14X>(),
            self.sgx_read32::<{ CORE_MASKS_G14X + 4 }>(),
            self.sgx_read32::<{ CORE_MASKS_G14X + 8 }>(),
        ];
        dev_info!(self.dev.as_ref(), "Core masks: {:#x?}\n", core_mask_regs);

        let num_dies = (id_counts_1 >> 16) & 0xf;
        let num_clusters = ((id_counts_1 >> 8) & 0xff) * num_dies;
        let num_cores = id_counts_1 & 0xff;
        if num_cores == 0 || num_cores > 32 || num_cores * num_clusters > 3 * 32 {
            dev_err!(
                self.dev.as_ref(),
                "Invalid core counts ({} x {})\n",
                num_clusters,
                num_cores
            );
            return Err(ENODEV);
        }
        let (core_masks, _) =
            split_core_masks(&self.dev, &mut core_mask_regs, num_clusters, num_cores)?;
        let (gpu_rev, _) = gpu_revision(&self.dev, id_version)?;

        Ok(G17Id {
            family: ((id_version >> 24) & 0xff) as u8,
            variant: ((id_version >> 16) & 0xff) as u8,
            gpu_rev,
            num_dies,
            num_clusters,
            num_cores,
            core_masks,
            perf_control,
            perf_map: [perf_map & 0xf, (perf_map >> 16) & 0xf],
        })
    }
// END EXCERPT
    }

// BEGIN EXCERPT regs.rs 803-855
/// Split the packed per-cluster core masks into one mask per cluster.
///
/// Returns the masks and the total number of enabled cores.
fn split_core_masks(
    dev: &platform::Device,
    core_mask_regs: &mut [u32],
    num_clusters: u32,
    num_cores: u32,
) -> Result<(KVec<u32>, u32)> {
    let mut core_masks = KVec::new();
    let mut total_active_cores: u32 = 0;

    let max_core_mask = ((1u64 << num_cores) - 1) as u32;
    for _ in 0..num_clusters {
        let mask = core_mask_regs[0] & max_core_mask;
        core_masks.push(mask, GFP_KERNEL)?;
        for i in 0..core_mask_regs.len() {
            core_mask_regs[i] = core_mask_regs[i].checked_shr(num_cores).unwrap_or(0);
            if i < (core_mask_regs.len() - 1) {
                core_mask_regs[i] |= core_mask_regs[i + 1]
                    .checked_shl(32 - num_cores)
                    .unwrap_or(0);
            }
        }
        total_active_cores += mask.count_ones();
    }

    if core_mask_regs.iter().any(|a| *a != 0) {
        dev_err!(dev.as_ref(), "Leftover core mask: {:#x?}\n", core_mask_regs);
        return Err(EIO);
    }

    Ok((core_masks, total_active_cores))
}

/// Decode the silicon revision from the ID version register.
fn gpu_revision(
    dev: &platform::Device,
    id_version: u32,
) -> Result<(hw::GpuRevision, hw::GpuRevisionID)> {
    Ok(match (id_version >> 8) & 0xff {
        0x00 => (hw::GpuRevision::A0, hw::GpuRevisionID::A0),
        0x01 => (hw::GpuRevision::A1, hw::GpuRevisionID::A1),
        0x10 => (hw::GpuRevision::B0, hw::GpuRevisionID::B0),
        0x11 => (hw::GpuRevision::B1, hw::GpuRevisionID::B1),
        0x20 => (hw::GpuRevision::C0, hw::GpuRevisionID::C0),
        0x21 => (hw::GpuRevision::C1, hw::GpuRevisionID::C1),
        a => {
            dev_err!(dev.as_ref(), "Unknown GPU revision {}\n", a);
            return Err(ENODEV);
        }
    })
}
// END EXCERPT
}

// ---- gpu.rs: the trait's defaults -------------------------------------------------------------

pub trait Gpu {
// BEGIN EXCERPT gpu.rs 300-328
    /// Fill in the hardware description reported to userspace.
    fn get_params(&self, params: &mut uapi::drm_asahi_params_global) -> Result;
    /// Whether unmapped GPU reads return zero (fault_control programmed into the firmware).
    fn supports_soft_faults(&self) -> bool {
        crate::module_parameters::fault_control.value() == 0xb
    }
    /// Whether user VMs retain a sticky error and support a userspace mirror.
    fn supports_vm_status(&self) -> bool {
        false
    }
    /// Limits for independently executing queues, if supported by this GPU.
    fn queue_limits(&self) -> Option<uapi::drm_asahi_queue_limits> {
        None
    }
    /// Shared GET_PARAMS additions, using this backend's feature-number assignments.
    fn feature_flags(&self) -> u64 {
        let mut flags = 0;
        if self.supports_vm_status() {
            flags |= u64::from(uapi::drm_asahi_feature_DRM_ASAHI_FEATURE_VM_STATUS)
                | u64::from(uapi::drm_asahi_feature_DRM_ASAHI_FEATURE_VM_STATUS_MIRROR);
        }
        if self.queue_limits().is_some() {
            flags |= u64::from(uapi::drm_asahi_feature_DRM_ASAHI_FEATURE_INDEPENDENT_QUEUES);
        }
        if self.soft_faults() && self.supports_soft_faults() {
            flags |= u64::from(uapi::drm_asahi_feature_DRM_ASAHI_FEATURE_SOFT_FAULTS);
        }
        flags
    }
// END EXCERPT
    fn user_range(&self) -> Range<u64>;
// BEGIN EXCERPT gpu.rs 344-347
    /// Whether SOFT_FAULTS may be advertised when `fault_control` selects soft faults.
    fn soft_faults(&self) -> bool {
        true
    }
// END EXCERPT
}

// ---- m5/drm.rs, m5/mod.rs ---------------------------------------------------------------------

// BEGIN EXCERPT m5/drm.rs 13-13
const USER_END: u64 = (1 << 42) - 2 * mmu::UAT_PGSZ as u64;
// END EXCERPT

pub struct M5DrmGpu {
    id: regs::G17Id,
}

impl Gpu for M5DrmGpu {
// BEGIN EXCERPT m5/drm.rs 138-157
    fn get_params(&self, params: &mut uapi::drm_asahi_params_global) -> Result {
        params.gpu_generation = hw::GpuGen::G17 as u32;
        params.gpu_variant = hw::GpuVariant::G as u32;
        params.gpu_revision = self.id.gpu_rev as u32;
        params.chip_id = 0x8142;
        params.num_dies = self.id.num_dies;
        params.num_clusters_total = self.id.num_clusters;
        params.num_cores_per_cluster = self.id.num_cores;
        for (i, mask) in self.id.core_masks.iter().enumerate() {
            *params.core_masks.get_mut(i).ok_or(EIO)? = (*mask).into();
        }
        // Dynamic M5 clock policy is not implemented.
        params.max_frequency_khz = 0;
        params.usc_generation = 3;
        params.gpu_hal_generation = 300;
        // One hardware command per submission.
        params.max_commands_per_submission = 1;
        Ok(())
    }
    fn supports_vm_status(&self) -> bool { true }
// END EXCERPT
// BEGIN EXCERPT m5/drm.rs 161-161
    fn user_range(&self) -> Range<u64> { mmu::UAT_PGSZ as u64..USER_END }
// END EXCERPT
}

/// m5/mod.rs probe: the identity and the M5 gate.
fn m5_probe(res: &regs::Resources) -> Result<regs::G17Id> {
// BEGIN EXCERPT m5/mod.rs 78-85
    let id = res.get_g17_id()?;
    let cores: u32 = id.core_masks.iter().map(|mask| mask.count_ones()).sum();
    // M5 GPUs have 10 cores, or 8 with two fused off (MacBook Air).
    if id.family != 0xb || id.num_dies != 1 || !matches!(cores, 8 | 10) {
        dev_err!(pdev.as_ref(), "M5: unexpected GPU family {:#x}, {} dies, {} cores\n",
            id.family, id.num_dies, cores);
        return Err(ENODEV);
    }
// END EXCERPT
    Ok(id)
}

// ---- file.rs ----------------------------------------------------------------------------------

// BEGIN EXCERPT file.rs 63-63
pub(crate) const MAX_COMMANDS_PER_SUBMISSION: u32 = 64;
// END EXCERPT
// BEGIN EXCERPT file.rs 288-288
const VM_KERNEL_MIN_SIZE: u64 = 0x20000000;
// END EXCERPT

/// A DRM file: file.rs open() takes its user range from gpu.user_range().
struct FileInner {
    user_range: Range<u64>,
}
struct DrmFile(FileInner);
impl DrmFile {
    fn inner(&self) -> &FileInner {
        &self.0
    }
}

/// file.rs get_params for param_group 0 on a GPU that is not crashed.
fn get_params(gpu: &dyn Gpu, file: &DrmFile) -> Result<uapi::drm_asahi_params_global> {
// BEGIN EXCERPT file.rs 444-464
        let memory_limits = memacct::LEDGER.limits();
        let mut params = uapi::drm_asahi_params_global {
            features: 0,
            memory_limit: memory_limits.device,
            client_memory_limit: memory_limits.client,

            vm_start: file.inner().user_range.start,
            vm_end: file.inner().user_range.end,
            vm_kernel_min_size: VM_KERNEL_MIN_SIZE,

            max_commands_per_submission: MAX_COMMANDS_PER_SUBMISSION,
            max_attachments: crate::microseq::MAX_ATTACHMENTS as u32,

            command_timestamp_frequency_hz: 1_000_000_000, // User timestamps always in nanoseconds

            ..pin_init::zeroed()
        };

        gpu.get_params(&mut params)?;

        params.features |= gpu.feature_flags();
// END EXCERPT
    Ok(params)
}

// ---- engine -----------------------------------------------------------------------------------

fn bytes_of(p: &uapi::drm_asahi_params_global) -> Vec<u8> {
    let size = core::mem::size_of::<uapi::drm_asahi_params_global>();
    // SAFETY: a repr(C) struct of integers with no padding (offsets checked by run.py).
    unsafe { core::slice::from_raw_parts((p as *const uapi::drm_asahi_params_global).cast::<u8>(), size) }
        .to_vec()
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

fn run_case(regs: [u32; 5], ram: u64) -> Result<Vec<u8>> {
    ID_REGS.with(|r| r.set(regs));
    TOTAL_RAM.with(|r| r.set(ram));
    let res = regs::Resources { dev: platform::Device };
    let id = m5_probe(&res)?;
    let gpu = M5DrmGpu { id };
    let file = DrmFile(FileInner { user_range: gpu.user_range() });
    let params = get_params(&gpu, &file)?;
    Ok(bytes_of(&params))
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() == 3 && args[1] == "--layout" {
        use core::mem::offset_of;
        type P = uapi::drm_asahi_params_global;
        let rows = [
            ("features", offset_of!(P, features)), ("gpu_generation", offset_of!(P, gpu_generation)),
            ("gpu_variant", offset_of!(P, gpu_variant)), ("gpu_revision", offset_of!(P, gpu_revision)),
            ("chip_id", offset_of!(P, chip_id)), ("num_dies", offset_of!(P, num_dies)),
            ("num_clusters_total", offset_of!(P, num_clusters_total)),
            ("num_cores_per_cluster", offset_of!(P, num_cores_per_cluster)),
            ("max_frequency_khz", offset_of!(P, max_frequency_khz)),
            ("core_masks", offset_of!(P, core_masks)), ("vm_start", offset_of!(P, vm_start)),
            ("vm_end", offset_of!(P, vm_end)), ("vm_kernel_min_size", offset_of!(P, vm_kernel_min_size)),
            ("max_commands_per_submission", offset_of!(P, max_commands_per_submission)),
            ("max_attachments", offset_of!(P, max_attachments)),
            ("command_timestamp_frequency_hz", offset_of!(P, command_timestamp_frequency_hz)),
            ("usc_generation", offset_of!(P, usc_generation)),
            ("gpu_hal_generation", offset_of!(P, gpu_hal_generation)),
            ("memory_limit", offset_of!(P, memory_limit)),
            ("client_memory_limit", offset_of!(P, client_memory_limit)),
            ("sizeof", core::mem::size_of::<P>()),
        ];
        let text: String = rows.iter().map(|(n, o)| format!("{n} {o}\n")).collect();
        std::fs::write(&args[2], text).expect("layout output");
        return;
    }
    let text = std::fs::read_to_string(&args[1]).expect("case file");
    let mut out = std::io::BufWriter::new(std::fs::File::create(&args[2]).expect("output"));
    for line in text.lines() {
        let mut parts = line.split(' ');
        let id = parts.next().expect("id");
        let mut regs = [0u32; 5];
        let mut ram = 0u64;
        let mut seen = 0;
        for kv in parts {
            let (k, v) = kv.split_once('=').expect("key=value");
            let v = u64::from_str_radix(v, 16).expect("hex");
            let slot = ["version", "counts", "mask0", "mask1", "mask2"].iter().position(|n| *n == k);
            match (slot, k) {
                (Some(i), _) => regs[i] = u32::try_from(v).expect("u32"),
                (None, "ram") => ram = v,
                _ => panic!("unknown key {k}"),
            }
            seen += 1;
        }
        assert_eq!(seen, 6, "{id}: every key once");
        match run_case(regs, ram) {
            Ok(b) => writeln!(out, "{id} OK {}", hex(&b)).unwrap(),
            Err(e) => writeln!(out, "{id} ERR:{} -", e.0).unwrap(),
        }
    }
}
