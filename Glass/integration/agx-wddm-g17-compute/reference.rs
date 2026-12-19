// SPDX-License-Identifier: MIT
//! Differential reference engine for the G17 compute port. run.py extracts
//! the unchanged public Linux files (hash-pinned, `git show
//! e50ba38b:drivers/gpu/drm/asahi/m5/*`) into ./m5/ next to this file and
//! compiles them as `crate::m5::*`: command.rs (`include!`d so harness
//! accessors reach its private parsers), compute.rs, channel.rs, sksm.rs,
//! submission.rs, completion.rs, render_desc.rs, render.rs and
//! resources/application_compute.rs. The shims are only what those files
//! import from the kernel and from objects a host cannot build: `kernel::
//! prelude` (Result, errno, KVec), `kernel::uapi`'s ADD3 flag, the device,
//! `mmu` (VMs, protections, page size), `MappedObject` (a zeroed byte object at
//! its GPU address, with the real accessor checks), `M5GraphicsJob`'s three
//! accessors and `FirmwareDataView::queue_registration`'s value.
//!
//! drm.rs, live_boot.rs, resources.rs and graphics_usc.rs cannot be compiled on
//! a host, so the lines between `BEGIN EXCERPT` / `END EXCERPT` are copied
//! verbatim and run.py compares them line-for-line with the pinned files.
//!
//! run.py builds this twice. `linux` includes m5/command.rs exactly as
//! pinned. `uapi` (`--cfg uapi_layout`) includes a copy whose compute-payload
//! constants and `UapiComputeCommand::parse` are the verbatim e50ba38
//! g18/uapi/command.rs ones (the asahi_drm.h layout Mesa sends), plus the one
//! G17 rule the KMD keeps on top: a nonzero prior_vdm/prior_cdm is refused
//! (ENOTSUPP) before the drm.rs admission. The C must equal `uapi`.
#![allow(dead_code, unused_imports, unused_variables, unused_mut, unused_parens, unexpected_cfgs,
         non_upper_case_globals, non_snake_case)]

extern crate self as kernel;

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::io::{BufRead, Write};

thread_local! {
    /// Messages pr_err! printed for the current case (the drm.rs excerpt
    /// distinguishes its two ENOTSUPP refusals only by its message).
    static PRERR: RefCell<Vec<String>> = RefCell::new(Vec::new());
    /// The UapiTranslateError the excerpt's map_err(|_| EINVAL) discarded.
    static TERR: RefCell<Option<String>> = RefCell::new(None);
    /// What the excerpt handed to submit_application_compute.
    static SUBMITTED: RefCell<Option<m5::command::TranslatedComputeCommand>> = RefCell::new(None);
    /// Address-space model: regions (base, size, perm bit0 read / bit1 write)
    /// and the log of every covers() call.
    static SPACE: RefCell<(Vec<(u64, u64, u8)>, Vec<(u64, u64, u8)>)> =
        RefCell::new((Vec::new(), Vec::new()));
    /// MappedObject storage by GPU address; kernel/lower page tables.
    static OBJECTS: RefCell<BTreeMap<u64, Vec<u8>>> = RefCell::new(BTreeMap::new());
    static PAGES: RefCell<BTreeMap<(bool, u64), u64>> = RefCell::new(BTreeMap::new());
    static NEXT_PHYS: RefCell<u64> = RefCell::new(1 << 40);
    /// FirmwareDataView::queue_registration(12).
    static REGISTRATION: RefCell<([u64; 5], u64)> = RefCell::new(([0; 5], 0));
}

macro_rules! pr_err {
    ($($t:tt)*) => { PRERR.with(|p| p.borrow_mut().push(format!($($t)*))) };
}

/// Shim for bindgen's `kernel::uapi` (asahi_drm.h e50ba38: `(1L << 0)`).
pub mod uapi {
    pub const drm_asahi_compute_flags_DRM_ASAHI_COMPUTE_G17P_ADD3_PROOF: u32 = 1 << 0;
}

/// Shim for `kernel::prelude`: the names application_compute.rs uses.
pub mod prelude {
    #[derive(Debug, Copy, Clone, PartialEq, Eq)]
    pub struct Error(pub &'static str);
    pub type Result<T = (), E = Error> = core::result::Result<T, E>;
    pub const EINVAL: Error = Error("EINVAL");
    pub const EBUSY: Error = Error("EBUSY");
    pub const ENOTSUPP: Error = Error("ENOTSUPP");
    pub const EFAULT: Error = Error("EFAULT");
    pub const EIO: Error = Error("EIO");
    pub const EOVERFLOW: Error = Error("EOVERFLOW");
    pub struct Flags;
    pub const GFP_KERNEL: Flags = Flags;
    pub struct KVec<T>(pub Vec<T>);
    impl<T> KVec<T> {
        pub fn new() -> Self { KVec(Vec::new()) }
        pub fn push(&mut self, value: T, _flags: Flags) -> Result { self.0.push(value); Ok(()) }
    }
}

pub(crate) mod driver {
    pub(crate) struct AsahiDrmDevice;
}

/// Shim for the UAT: two page tables (kernel and kernel-lower) mapping GPU
/// pages to fake physical pages, so the alias checks compare real values.
pub(crate) mod mmu {
    use crate::prelude::*;
    use crate::PAGES;
    pub(crate) const UAT_PGSZ: usize = 0x4000;
    #[derive(Copy, Clone, Debug)]
    pub(crate) struct Prot(pub u32);
    pub(crate) const PROT_FW_PRIV_RW: Prot = Prot(1);
    pub(crate) const PROT_FW_SHARED_RW: Prot = Prot(2);
    pub(crate) const PROT_GPU_SHARED_RW: Prot = Prot(3);
    pub(crate) struct KernelMapping(pub u64);
    pub(crate) struct Vm { pub(crate) lower: bool }
    impl Vm {
        pub(crate) fn translate_iova(&self, iova: u64) -> Result<u64> {
            let page = iova & !(UAT_PGSZ as u64 - 1);
            PAGES.with(|p| p.borrow().get(&(self.lower, page)).copied())
                .map(|phys| phys + (iova - page)).ok_or(EFAULT)
        }
    }
    pub(crate) struct Uat { kernel: Vm, lower: Vm }
    impl Uat {
        pub(crate) fn new() -> Self { Uat { kernel: Vm { lower: false }, lower: Vm { lower: true } } }
        pub(crate) fn kernel_vm(&self) -> &Vm { &self.kernel }
        pub(crate) fn kernel_lower_vm(&self) -> &Vm { &self.lower }
    }
}

pub(crate) mod m5 {
    pub(crate) mod channel;
    pub(crate) mod completion;
    pub(crate) mod compute;
    pub(crate) mod render;
    pub(crate) mod render_desc;
    pub(crate) mod sksm;
    pub(crate) mod submission;
    pub(crate) mod command {
        include!("m5/command.rs");

        // Harness accessors (not part of the pinned file).
        pub(crate) fn harness_parse_compute(raw: &[u8]) -> Result<UapiComputeCommand, UapiTranslateError> {
            UapiComputeCommand::parse(raw)
        }
        pub(crate) fn harness_parse_attachments(
            raw: &[u8],
        ) -> Result<UapiAttachmentList, UapiTranslateError> {
            UapiAttachmentList::parse(raw)
        }
    }

    /// Shim of m5/resources.rs: the submodules application_compute.rs imports
    /// and the harness entry points (which may call its pub(super) items).
    pub(crate) mod resources {
        pub(crate) mod application_compute;

        pub(crate) mod graphics_job {
            pub(crate) struct M5GraphicsJob { pub(crate) storage: u64, pub(crate) context: u8, pub(crate) usc: u64 }
            impl M5GraphicsJob {
                pub(crate) fn context_id(&self) -> u8 { self.context }
                pub(crate) fn compute_storage(&self) -> u64 { self.storage }
                pub(crate) fn usc_control(&self) -> u64 { self.usc }
            }
        }

        pub(crate) mod graphics_usc {
// BEGIN EXCERPT resources/graphics_usc.rs 12-12
pub(super) const HARDWARE_ID: u32 = 1;
// END EXCERPT
        }

        pub(crate) mod firmware_view {
            use crate::driver::AsahiDrmDevice;
            use crate::prelude::*;
            pub(crate) struct FirmwareDataView;
            impl FirmwareDataView {
                pub(crate) fn new(_dev: &AsahiDrmDevice) -> Result<Self> { Ok(Self) }
                pub(crate) fn queue_registration(&self, queue_id: u8) -> Result<([u64; 5], u64)> {
                    if !(10..=12).contains(&queue_id) { return Err(EINVAL); }
                    Ok(crate::REGISTRATION.with(|r| *r.borrow()))
                }
            }
        }

        /// mapped.rs MappedObject: a zeroed object at one GPU address, with the
        /// real offset, width and (for write_u32) alignment checks.
        pub(crate) struct MappedObject { iova: u64, size: usize }

        use crate::driver::AsahiDrmDevice;
        use crate::mmu;
        use crate::prelude::*;
        use crate::{NEXT_PHYS, OBJECTS, PAGES};

        fn map_pages(lower: bool, address: u64, phys: u64, size: usize) {
            PAGES.with(|p| {
                let mut p = p.borrow_mut();
                for off in (0..size).step_by(mmu::UAT_PGSZ) {
                    p.insert((lower, address + off as u64), phys + off as u64);
                }
            });
        }

        impl MappedObject {
            pub(crate) fn new_wc_at(_dev: &AsahiDrmDevice, vm: &mmu::Vm, address: u64, size: usize,
                _prot: mmu::Prot) -> Result<Self> {
                let phys = NEXT_PHYS.with(|n| { let v = *n.borrow(); *n.borrow_mut() += 1 << 24; v });
                OBJECTS.with(|o| o.borrow_mut().insert(address, vec![0u8; size]));
                map_pages(vm.lower, address, phys, size);
                Ok(Self { iova: address, size })
            }
            pub(crate) fn map_alias_at(&mut self, vm: &mmu::Vm, address: u64, _prot: mmu::Prot)
                -> Result<mmu::KernelMapping> {
                let phys = mmu::Vm { lower: false }.translate_iova(self.iova)?;
                map_pages(vm.lower, address, phys, self.size);
                Ok(mmu::KernelMapping(address))
            }
            pub(crate) fn iova(&self) -> u64 { self.iova }
            pub(crate) fn with_bytes_mut<R>(&mut self, f: impl FnOnce(&mut [u8]) -> Result<R>) -> Result<R> {
                let mut bytes = OBJECTS.with(|o| o.borrow_mut().remove(&self.iova)).ok_or(EINVAL)?;
                let r = f(&mut bytes[..]);
                OBJECTS.with(|o| o.borrow_mut().insert(self.iova, bytes));
                r
            }
            fn offset(&self, address: u64, width: usize) -> Result<usize> {
                let offset: usize = address.checked_sub(self.iova).ok_or(EINVAL)?.try_into()
                    .map_err(|_| EINVAL)?;
                let end = offset.checked_add(width).ok_or(EINVAL)?;
                if end > self.size { return Err(EINVAL); }
                Ok(offset)
            }
            pub(crate) fn read_u32(&mut self, address: u64) -> Result<u32> {
                let offset = self.offset(address, 4)?;
                self.with_bytes_mut(|b| Ok(u32::from_le_bytes(b[offset..offset + 4].try_into().unwrap())))
            }
            pub(crate) fn read_u64(&mut self, address: u64) -> Result<u64> {
                let offset = self.offset(address, 8)?;
                self.with_bytes_mut(|b| Ok(u64::from_le_bytes(b[offset..offset + 8].try_into().unwrap())))
            }
            pub(crate) fn write_u32(&mut self, address: u64, value: u32) -> Result {
                let offset = self.offset(address, 4)?;
                if offset % 4 != 0 { return Err(EINVAL); }
                self.with_bytes_mut(|b| { b[offset..offset + 4].copy_from_slice(&value.to_le_bytes()); Ok(()) })
            }
        }
        impl Drop for MappedObject {
            fn drop(&mut self) {
                OBJECTS.with(|o| o.borrow_mut().remove(&self.iova));
            }
        }

        mod init {
            pub(crate) const WORK_RING_BUNDLE_OFFSETS: [usize; 9] = [0; 9];
        }

        use super::command;
        use crate::m5::completion::MAX_GRAPHICS_GENERATION;
        use application_compute::M5ApplicationCompute;
        use graphics_job::M5GraphicsJob;

        /// The resources.rs fields the excerpts read through `self`.
        pub(crate) struct Memory {
            pub(crate) application_compute: Option<M5ApplicationCompute>,
            pub(crate) application_outer_head: u32,
            pub(crate) graphics_stamp_flags: u128,
            pub(crate) shared: Option<MappedObject>,
        }

        impl Memory {
            /// initialize_application_compute's first gate.
            pub(crate) fn compute_gate(&mut self) -> Result {
// BEGIN EXCERPT resources.rs 501-503
        if self.application_compute.is_some() || self.application_outer_head + 2 > 256 {
            return Err(ENOTSUPP);
        }
// END EXCERPT
                Ok(())
            }
        }

        /// publish_application_compute after its outer-ring gate (527-530): the
        /// record lands at offset 0 of a 24-byte `shared` view (outer index 0).
        pub(crate) struct PublishView {
            pub(crate) application_compute: Option<M5ApplicationCompute>,
            pub(crate) graphics_stamp_flags: u128,
            pub(crate) shared: MappedObject,
        }

        impl PublishView {
            pub(crate) fn run(&mut self, dispatch: bool, generation: u32, outer_index: usize) -> Result {
// BEGIN EXCERPT resources.rs 531-554
        let inner_head = u16::try_from(application_compute::compute_pointer_head(
            if dispatch { generation } else { 0 })).map_err(|_| EINVAL)?;
        let compute = self.application_compute.as_mut().ok_or(EINVAL)?;
        if dispatch {
            // Preserve the retired graphics notifications for later render reuse.
            self.graphics_stamp_flags &= !(1u128 << application_compute::QUEUE_ID);
            compute.publish_dispatch(generation)?;
        } else if compute.counters()? != [0, 0, 1] { return Err(EBUSY); }
        let offset = init::WORK_RING_BUNDLE_OFFSETS[8] + outer_index * 24;
        self.shared.with_bytes_mut(|out| {
            let record = &mut out[offset..offset + 24];
            // Every outer consumer reached this slot (checked above), so its
            // prior user, graphics or compute, has retired. Graphics records
            // wrap this ring after 128 renders, so even the first compute
            // record can land on a used slot.
            record.fill(0);
            record[8..16].copy_from_slice(
                &application_compute::M5ApplicationCompute::queue_address().to_le_bytes());
            record[16..20].copy_from_slice(&2u32.to_le_bytes());
            record[20..22].copy_from_slice(&inner_head.to_le_bytes());
            record[22] = application_compute::QUEUE_ID;
            record[23] = 1;
            Ok(())
        })?;
// END EXCERPT
                Ok(())
            }
        }

        // ---- Owner sequences -----------------------------------------------------------

        pub(crate) const OBJECT_VAS: [u64; 5] = [
            0xffff_fc20_c040_0000, // descriptor
            0xffff_fc20_c008_0000, // graph
            0xffff_fc20_003d_0000, // entry
            0xffff_fc20_c009_0000, // list
            0xffff_fc20_c041_0000, // signals
        ];

        pub(crate) fn owner_new(job: &M5GraphicsJob, command: &command::TranslatedComputeCommand)
            -> Result<M5ApplicationCompute> {
            M5ApplicationCompute::new(&AsahiDrmDevice, &mmu::Uat::new(), job, command)
        }
        pub(crate) fn owner_next(o: &mut M5ApplicationCompute, job: &M5GraphicsJob,
            command: &command::TranslatedComputeCommand, generation: u32) -> Result {
            o.prepare_next_dispatch(job, command, generation)
        }
        pub(crate) fn owner_publish(o: &mut M5ApplicationCompute, generation: u32) -> Result {
            o.publish_dispatch(generation)
        }
        pub(crate) fn owner_counters(o: &mut M5ApplicationCompute) -> Result<[u32; 3]> { o.counters() }
        pub(crate) fn owner_installed(o: &mut M5ApplicationCompute) -> Result<bool> { o.installed() }
        pub(crate) fn owner_complete(o: &mut M5ApplicationCompute, signalled: u128, generation: u32)
            -> Result<bool> { o.complete(signalled, generation) }
        pub(crate) fn owner_completion(o: &mut M5ApplicationCompute, signalled: u128)
            -> Result<crate::m5::completion::M5ComputeCompletion> { o.completion(signalled) }

        /// publish_application_compute's excerpt on the owner `memory` holds.
        pub(crate) fn memory_publish(memory: &mut Memory, dispatch: bool, generation: u32)
            -> Result<([u8; 24], u128)> {
            let mut shared = MappedObject::new_wc_at(&AsahiDrmDevice, &mmu::Vm { lower: false },
                0x1_0000, 24, mmu::PROT_FW_SHARED_RW)?;
            shared.with_bytes_mut(|b| { b.fill(0xa5); Ok(()) })?;
            let mut view = PublishView {
                application_compute: memory.application_compute.take(),
                graphics_stamp_flags: memory.graphics_stamp_flags,
                shared,
            };
            let result = view.run(dispatch, generation, 0);
            memory.application_compute = view.application_compute.take();
            memory.graphics_stamp_flags = view.graphics_stamp_flags;
            let mut record = [0u8; 24];
            view.shared.with_bytes_mut(|b| { record.copy_from_slice(&b[..24]); Ok(()) })?;
            result.map(|_| (record, memory.graphics_stamp_flags))
        }
        /// initialize_application_compute's first gate with or without an owner.
        pub(crate) fn session_gate(owner_exists: bool, outer_head: u32) -> Result {
            let mut memory = Memory { application_compute: None,
                application_outer_head: outer_head, graphics_stamp_flags: 0, shared: None };
            if owner_exists {
                let job = M5GraphicsJob { storage: 0x10_0040_0000, context: 5, usc: 0xffff_fc20_c101_c000 };
                crate::REGISTRATION.with(|g| *g.borrow_mut() = ([0; 5], 0));
                memory.application_compute = Some(owner_new(&job, &crate::read_owner_default())?);
            }
            memory.compute_gate()
        }

        pub(crate) fn run_owner(r: &mut crate::Rd, w: &mut crate::Wr) -> String {
            crate::OBJECTS.with(|o| o.borrow_mut().clear());
            crate::PAGES.with(|p| p.borrow_mut().clear());
            let job = M5GraphicsJob { storage: r.u64(), context: r.u8(), usc: r.u64() };
            let command = crate::read_owner_command(r);
            let registration = ([r.u64(), r.u64(), r.u64(), r.u64(), r.u64()], r.u64());
            crate::REGISTRATION.with(|g| *g.borrow_mut() = registration);
            let mut memory = Memory { application_compute: None, application_outer_head: 0,
                graphics_stamp_flags: 0, shared: None };
            let mut tokens = Vec::new();
            let steps = r.u32();
            for _ in 0..steps {
                let kind = r.u8();
                let token = match kind {
                    1 => match owner_new(&job, &command) {
                        Ok(o) => { memory.application_compute = Some(o); "NEW:OK".to_string() }
                        Err(e) => format!("NEW:{}", e.0),
                    },
                    2 => {
                        let reg = ([r.u64(), r.u64(), r.u64(), r.u64(), r.u64()], r.u64());
                        crate::REGISTRATION.with(|g| *g.borrow_mut() = reg);
                        "REG".to_string()
                    }
                    3 => {
                        let object = r.u8() as usize;
                        let offset = r.u32() as usize;
                        let bytes = r.blob();
                        let va = OBJECT_VAS[object];
                        let present = crate::OBJECTS.with(|o| {
                            let mut o = o.borrow_mut();
                            match o.get_mut(&va) {
                                Some(v) => { v[offset..offset + bytes.len()].copy_from_slice(bytes); true }
                                None => false,
                            }
                        });
                        if present { "POKE".to_string() } else { "POKE:NOOWNER".to_string() }
                    }
                    4 => {
                        let generation = r.u32();
                        let next_job = M5GraphicsJob { storage: r.u64(), context: r.u8(), usc: r.u64() };
                        let next = crate::read_owner_command(r);
                        match memory.application_compute.as_mut() {
                            None => "NEXT:NOOWNER".to_string(),
                            Some(o) => match owner_next(o, &next_job, &next, generation) {
                                Ok(()) => "NEXT:OK".to_string(), Err(e) => format!("NEXT:{}", e.0) },
                        }
                    }
                    5 => {
                        let generation = r.u32();
                        match memory.application_compute.as_mut() {
                            None => "PUB:NOOWNER".to_string(),
                            Some(o) => match owner_publish(o, generation) {
                                Ok(()) => "PUB:OK".to_string(), Err(e) => format!("PUB:{}", e.0) },
                        }
                    }
                    6 => {
                        let signalled = r.u64() as u128 | (r.u64() as u128) << 64;
                        let generation = r.u32();
                        match memory.application_compute.as_mut() {
                            None => "DONE:NOOWNER".to_string(),
                            Some(o) => match owner_complete(o, signalled, generation) {
                                Ok(b) => format!("DONE:{}", b as u8), Err(e) => format!("DONE:{}", e.0) },
                        }
                    }
                    7 => match memory.application_compute.as_mut() {
                        None => "CNT:NOOWNER".to_string(),
                        Some(o) => match owner_counters(o) {
                            Ok(c) => format!("CNT:{:x}.{:x}.{:x}", c[0], c[1], c[2]), Err(e) => format!("CNT:{}", e.0) },
                    },
                    8 => match memory.application_compute.as_mut() {
                        None => "INST:NOOWNER".to_string(),
                        Some(o) => match owner_installed(o) {
                            Ok(b) => format!("INST:{}", b as u8), Err(e) => format!("INST:{}", e.0) },
                    },
                    9 => {
                        let signalled = r.u64() as u128 | (r.u64() as u128) << 64;
                        match memory.application_compute.as_mut() {
                            None => "CPL:NOOWNER".to_string(),
                            Some(o) => match owner_completion(o, signalled) {
                                Ok(c) => format!("CPL:{:x}.{:x}.{:x}.{:x}.{:x}.{:x}.{:x}", c.submitted, c.completed,
                                    c.linked, c.list[0], c.list[1], c.stamp, c.signalled),
                                Err(e) => format!("CPL:{}", e.0) },
                        }
                    }
                    10 => {
                        let dispatch = r.u8() != 0;
                        let generation = r.u32();
                        let flags = r.u64() as u128 | (r.u64() as u128) << 64;
                        memory.graphics_stamp_flags = flags;
                        match memory_publish(&mut memory, dispatch, generation) {
                            Ok((record, flags)) => {
                                let hex: String = record.iter().map(|b| format!("{b:02x}")).collect();
                                format!("APP:OK:{hex}:{flags:x}")
                            }
                            Err(e) => format!("APP:{}:{:x}", e.0, memory.graphics_stamp_flags),
                        }
                    }
                    _ => panic!("BADSTEP {kind}"),
                };
                tokens.push(token);
            }
            crate::dump_objects(w);
            memory.application_compute = None;
            tokens.join(",")
        }
    }
}

use m5::command::{
    self, GpuAccess, GpuAddressSpace, ParsedHardwareCommand, QueueUscWindow, TranslatedComputeCommand,
    UapiAttachment, UapiAttachmentList, UapiCommandHeader, UapiComputeCommand, UapiHelperProgram,
    UapiTimestamp, UapiTimestamps, UapiTranslateError,
};
use m5::completion::MAX_GRAPHICS_GENERATION;
use m5::compute::{self, M5ComputeDescriptor, M5ComputeParameters};
use m5::resources::{self as resources, graphics_job::M5GraphicsJob};
use prelude::*;

// ---- Address space ------------------------------------------------------------------------

struct Space;
impl GpuAddressSpace for Space {
    fn covers(&self, address: u64, size: u64, access: GpuAccess) -> bool {
        let need: u8 = match access { GpuAccess::Read => 1, GpuAccess::Write => 2, GpuAccess::ReadWrite => 3 };
        SPACE.with(|s| {
            let mut s = s.borrow_mut();
            s.1.push((address, size, need - 1));
            let end = address as u128 + size as u128;
            s.0.iter().any(|&(b, n, p)| address >= b && end <= b as u128 + n as u128 && p & need == need)
        })
    }
}

/// The drm.rs `command::translate_compute_command` call, recording the error
/// variant its `map_err(|_| EINVAL)` discards.
mod cmdwrap {
    pub(crate) use crate::m5::command::*;
    pub(crate) fn translate_compute_command<A: GpuAddressSpace>(
        command: UapiComputeCommand, attachments: UapiAttachmentList, queue: QueueUscWindow,
        address_space: &A,
    ) -> Result<TranslatedComputeCommand, UapiTranslateError> {
        let r = crate::m5::command::translate_compute_command(command, attachments, queue, address_space);
        if let Err(e) = r { crate::TERR.with(|t| *t.borrow_mut() = Some(format!("{e:?}"))); }
        r
    }
}

struct Clpc;
impl Clpc { fn busy(&self) {} }
struct RuntimeGuard;
impl RuntimeGuard {
    fn submit_application_compute(&mut self, _vm: &(), translated: &TranslatedComputeCommand) -> Result {
        SUBMITTED.with(|s| *s.borrow_mut() = Some(*translated));
        Ok(())
    }
}
struct Runtime;
impl Runtime { fn lock(&self) -> RuntimeGuard { RuntimeGuard } }

/// The M5Queue fields the drm.rs excerpt reads.
struct Queue { window: QueueUscWindow, clpc: Clpc, runtime: Runtime, vm: () }

// BEGIN EXCERPT drm.rs 19-19
const M5_COMPUTE_STREAM_BYTES: u64 = 48;
// END EXCERPT

impl Queue {
    fn submit_compute(&mut self, command: ParsedHardwareCommand) -> Result {
        use cmdwrap as command;
        let address_space = Space;
        (|| {
// BEGIN EXCERPT drm.rs 272-303
            if let command::ParsedHardwareCommand::Compute { payload, attachments, .. } = command {
                let timestamps = [payload.timestamps.start, payload.timestamps.end];
                if payload.flags != 0 || payload.sampler_heap != 0 || payload.sampler_count != 0
                    || timestamps.iter().any(|t| t.handle != 0 || t.offset != 0) {
                    pr_err!("M5 compute admission rejected flags={:#x} sampler_heap={:#x} samplers={} timestamps={}\n",
                        payload.flags, payload.sampler_heap, payload.sampler_count,
                        timestamps.iter().any(|t| t.handle != 0 || t.offset != 0));
                    return Err(ENOTSUPP);
                }
                // The witnessed M5 compute profile is one dispatch: the
                // captured control stream is twelve words, a single dispatch
                // followed by the terminator at +44, and the descriptor
                // carries exactly one dispatch identity, one submission index
                // and one pair of dispatch stamps. A longer stream -- every
                // geometry-shader and transform-feedback prepass emits four or
                // five dispatches -- is accepted by firmware, linked into the
                // job list and never retired, so the submitting ioctl times
                // out after forty seconds and quarantines the VM. Refuse it
                // here instead: the client drops the batch and the session
                // survives, exactly as it does for an out-of-profile render.
                let stream_bytes = payload.control_stream_end
                    .saturating_sub(payload.control_stream_base);
                if stream_bytes > M5_COMPUTE_STREAM_BYTES {
                    pr_err!("M5 compute admission rejected stream_bytes={} (profile admits one dispatch, {})\n",
                        stream_bytes, M5_COMPUTE_STREAM_BYTES);
                    return Err(ENOTSUPP);
                }
                let translated = command::translate_compute_command(payload, attachments,
                    self.window, &address_space).map_err(|_| EINVAL)?;
                let _busy = self.clpc.busy();
                return self.runtime.lock().submit_application_compute(&self.vm, &translated);
            }
// END EXCERPT
            Err(EIO)
        })()
    }
}

/// The M5Runtime fields live_boot.rs's gate reads.
struct RuntimeState { application: bool, crashed: bool, application_generation: u32,
    application_compute_generation: u32 }
impl RuntimeState {
    fn is_crashed(&self) -> bool { self.crashed }
    fn gate(&mut self) -> Result<u32> {
// BEGIN EXCERPT live_boot.rs 449-455
        if !self.application || self.is_crashed() || self.application_generation == 0 {
            return Err(ENOTSUPP);
        }
        if self.application_compute_generation >= MAX_GRAPHICS_GENERATION {
            return Err(EBUSY);
        }
        let generation = self.application_compute_generation + 1;
// END EXCERPT
        Ok(generation)
    }
}

// ---- Case encoding ------------------------------------------------------------------------

pub(crate) struct Rd<'a> { b: &'a [u8], p: usize }
impl<'a> Rd<'a> {
    pub(crate) fn take(&mut self, n: usize) -> &'a [u8] {
        let s = &self.b[self.p..self.p + n];
        self.p += n;
        s
    }
    pub(crate) fn u8(&mut self) -> u8 { self.take(1)[0] }
    pub(crate) fn u16(&mut self) -> u16 { u16::from_le_bytes(self.take(2).try_into().unwrap()) }
    pub(crate) fn u32(&mut self) -> u32 { u32::from_le_bytes(self.take(4).try_into().unwrap()) }
    pub(crate) fn u64(&mut self) -> u64 { u64::from_le_bytes(self.take(8).try_into().unwrap()) }
    pub(crate) fn blob(&mut self) -> &'a [u8] { let n = self.u32() as usize; self.take(n) }
}

#[derive(Default)]
pub(crate) struct Wr(Vec<u8>);
impl Wr {
    fn u8(&mut self, v: u8) { self.0.push(v) }
    fn u16(&mut self, v: u16) { self.0.extend_from_slice(&v.to_le_bytes()) }
    fn u32(&mut self, v: u32) { self.0.extend_from_slice(&v.to_le_bytes()) }
    fn u64(&mut self, v: u64) { self.0.extend_from_slice(&v.to_le_bytes()) }
    fn bytes(&mut self, v: &[u8]) { self.0.extend_from_slice(v) }
    fn opt64(&mut self, v: Option<u64>) { self.u8(v.is_some() as u8); self.u64(v.unwrap_or(0)) }
    fn stamps(&mut self, t: &UapiTimestamps) {
        self.u32(t.start.handle); self.u32(t.start.offset); self.u32(t.end.handle); self.u32(t.end.offset);
    }
    fn command(&mut self, c: &UapiComputeCommand) {
        self.u32(c.flags); self.u32(c.sampler_count); self.u64(c.control_stream_base);
        self.u64(c.control_stream_end); self.u64(c.sampler_heap);
        self.u32(c.helper.binary); self.u32(c.helper.config); self.u64(c.helper.data);
        self.stamps(&c.timestamps); self.u64(c.scs_layout);
        for w in c.g18_resources { self.u32(w) }
        self.u64(c.prior_vdm); self.u64(c.prior_cdm);
    }
    fn translated(&mut self, t: &TranslatedComputeCommand) {
        self.u64(t.compute_sequence); self.opt64(t.compute_wait_through);
        self.opt64(t.render_wait_through); self.opt64(t.render_wait_last);
        self.u64(t.usc_exec_base); self.u64(t.control_stream_base); self.u64(t.control_stream_end);
        self.u64(t.control_stream_terminator); self.u64(t.sampler_heap); self.u32(t.sampler_count);
        self.u8(t.attachments.count);
        for a in t.attachments.entries { self.u64(a.address); self.u64(a.size) }
        self.u8(t.g17p_add3_buffers.is_some() as u8);
        for a in t.g17p_add3_buffers.unwrap_or([0; 3]) { self.u64(a) }
        self.stamps(&t.timestamps); self.u64(t.scs_layout); self.u8(t.g18_texture_state as u8);
        self.u8(t.g18_resource_descriptor.is_some() as u8);
        for w in t.g18_resource_descriptor.unwrap_or([0; 23]) { self.u32(w) }
    }
    fn log(&mut self) {
        let log = SPACE.with(|s| std::mem::take(&mut s.borrow_mut().1));
        self.u32(log.len() as u32);
        for (a, n, k) in log { self.u64(a); self.u64(n); self.u8(k) }
    }
}

fn read_space(r: &mut Rd) -> QueueUscWindow {
    let window = QueueUscWindow { base: r.u64(), user_start: r.u64(), user_end: r.u64() };
    let n = r.u32();
    let regions = (0..n).map(|_| (r.u64(), r.u64(), r.u8())).collect();
    SPACE.with(|s| *s.borrow_mut() = (regions, Vec::new()));
    window
}

fn read_params(r: &mut Rd) -> M5ComputeParameters {
    M5ComputeParameters {
        preempt_base: r.u64(), cdm_base: r.u64(), dispatch_identity: r.u64(), context_id: r.u8(),
        work_ordinal: r.u8(), robustness: r.u64(), operand_state_base: r.u64(),
        private_pool_hw_id: r.u64(), descriptor_control_530: r.u64(), descriptor_control_538: r.u64(),
        descriptor_flag_60a: r.u8() != 0, descriptor_flag_60b: r.u8() != 0,
    }
}

pub(crate) fn read_owner_command(r: &mut Rd) -> TranslatedComputeCommand {
    let base = r.u64();
    let end = r.u64();
    let heap = r.u64();
    let count = r.u32();
    let add3 = r.u8() != 0;
    let buffers = [r.u64(), r.u64(), r.u64()];
    TranslatedComputeCommand {
        compute_sequence: 0, compute_wait_through: None, render_wait_through: None,
        render_wait_last: None, usc_exec_base: 0x100_0000_0000, control_stream_base: base,
        control_stream_end: end, control_stream_terminator: end.wrapping_sub(4),
        sampler_heap: heap, sampler_count: count, attachments: UapiAttachmentList::EMPTY,
        g17p_add3_buffers: if add3 { Some(buffers) } else { None },
        timestamps: UapiTimestamps { start: UapiTimestamp { handle: 0, offset: 0 },
            end: UapiTimestamp { handle: 0, offset: 0 } },
        scs_layout: 0, g18_texture_state: false, g18_resource_descriptor: None,
    }
}

fn err(e: &UapiTranslateError) -> String { format!("{e:?}") }

pub(crate) fn dump_objects(w: &mut Wr) {
    OBJECTS.with(|o| {
        let o = o.borrow();
        for (i, va) in resources::OBJECT_VAS.iter().enumerate() {
            let Some(bytes) = o.get(va) else { w.u8(0xff); continue };
            w.u8(i as u8);
            let mut runs = Vec::new();
            let mut at = 0;
            while at < bytes.len() {
                if bytes[at] == 0 { at += 1; continue; }
                let start = at;
                while at < bytes.len() && bytes[at] != 0 { at += 1; }
                runs.push((start, at));
            }
            w.u32(runs.len() as u32);
            for (s, e) in runs { w.u32(s as u32); w.u32((e - s) as u32); w.bytes(&bytes[s..e]); }
        }
    });
}

fn run_case(op: &str, input: &[u8]) -> (String, Vec<u8>) {
    let mut r = Rd { b: input, p: 0 };
    let mut w = Wr::default();
    PRERR.with(|p| p.borrow_mut().clear());
    TERR.with(|t| *t.borrow_mut() = None);
    SUBMITTED.with(|s| *s.borrow_mut() = None);
    let status = match op {
        "parse" => match command::harness_parse_compute(r.blob()) {
            Ok(c) => { w.command(&c); "OK".to_string() }
            Err(e) => err(&e),
        },
        "translate" | "submit" => {
            let window = read_space(&mut r);
            let attach_raw = r.blob();
            let payload = r.blob();
            let attachments = match command::harness_parse_attachments(attach_raw) {
                Ok(a) => a,
                Err(e) => return (format!("Attach({})", err(&e)), w.0),
            };
            let parsed = match command::harness_parse_compute(payload) {
                Ok(c) => c,
                Err(e) => return (format!("Parse({})", err(&e)), w.0),
            };
            if op == "translate" {
                match command::translate_compute_command(parsed, attachments, window, &Space) {
                    Ok(t) => { w.translated(&t); w.log(); "OK".to_string() }
                    Err(e) => { w.log(); err(&e) }
                }
            } else {
                if cfg!(uapi_layout) && (parsed.prior_vdm != 0 || parsed.prior_cdm != 0) {
                    return ("Prior".to_string(), w.0);
                }
                let header = UapiCommandHeader { command_type: 1, size: payload.len() as u16,
                    render_barrier: 0xffff, compute_barrier: 0xffff };
                let mut queue = Queue { window, clpc: Clpc, runtime: Runtime, vm: () };
                let result = queue.submit_compute(ParsedHardwareCommand::Compute {
                    index: 1, header, payload: parsed, attachments });
                match result {
                    Ok(()) => {
                        let t = SUBMITTED.with(|s| *s.borrow()).expect("submitted");
                        w.translated(&t); w.log(); "OK".to_string()
                    }
                    Err(e) if e == ENOTSUPP => {
                        let msg = PRERR.with(|p| p.borrow().join(""));
                        w.log();
                        if msg.contains("stream_bytes=") { "Stream".to_string() } else { "Profile".to_string() }
                    }
                    Err(e) if e == EINVAL => {
                        w.log();
                        format!("Translate({})", TERR.with(|t| t.borrow().clone()).expect("variant"))
                    }
                    Err(e) => format!("Errno({})", e.0),
                }
            }
        }
        "registers" => {
            let p = read_params(&mut r);
            let len = r.u32() as usize;
            let fill = r.u8();
            let mut buf = vec![fill; len];
            let s = match compute::encode_m5_compute_registers(p, &mut buf) {
                Ok(()) => "OK".to_string(), Err(e) => format!("{e:?}") };
            let built = compute::build_m5_compute_registers(p);
            w.bytes(&buf);
            match built {
                Ok(regs) => { w.u8(1); for g in regs { w.u32(g.number); w.u64(g.value) } }
                Err(e) => w.u8(0),
            }
            s
        }
        "descriptor" => {
            let registers = read_params(&mut r);
            let d = M5ComputeDescriptor {
                registers, submit_sequence: r.u64(), scheduler_record: r.u64(),
                descriptor_low_alias: r.u64(), cdm_terminator: r.u64(),
                dispatch_stamps: [r.u64(), r.u64()], event_machine_stamp: r.u32(), queue_id: r.u32(),
                queue_ordinal: r.u32(), has_event: r.u8() != 0, submission_index: r.u32(),
                status: [r.u64(), r.u64()], shared_control: r.u64(),
                shared_control_enabled: r.u8() != 0, event_metadata: r.take(16).try_into().unwrap(),
                zero_page: r.u64(), owner_id: r.u8(), descriptor_work_ordinal: r.u32(),
            };
            let len = r.u32() as usize;
            let fill = r.u8();
            let mut buf = vec![fill; len];
            let s = match compute::encode_m5_compute_descriptor(d, &mut buf) {
                Ok(()) => "OK".to_string(), Err(e) => format!("{e:?}") };
            w.bytes(&buf);
            s
        }
        "session" => {
            let mut rt = RuntimeState { application: r.u8() != 0, crashed: r.u8() != 0,
                application_generation: r.u32(), application_compute_generation: r.u32() };
            let owner_exists = r.u8() != 0;
            let outer_head = r.u32();
            match rt.gate() {
                Err(e) => e.0.to_string(),
                Ok(generation) => {
                    let gate = if generation == 1 { resources::session_gate(owner_exists, outer_head) }
                        else { Ok(()) };
                    match gate {
                        Err(e) => e.0.to_string(),
                        Ok(()) => { w.u32(generation); "OK".to_string() }
                    }
                }
            }
        }
        "owner" => resources::run_owner(&mut r, &mut w),
        _ => panic!("BADOP {op}"),
    };
    (status, w.0)
}

pub(crate) fn read_owner_default() -> TranslatedComputeCommand {
    let raw = [0u8; 8 * 3 + 4 + 1 + 24];
    let mut r = Rd { b: &raw, p: 0 };
    let mut c = read_owner_command(&mut r);
    c.control_stream_base = 0x40_0000_0000;
    c.control_stream_end = 0x40_0000_0030;
    c.control_stream_terminator = 0x40_0000_002c;
    c
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let cases = std::fs::File::open(&args[1]).expect("case file");
    let out = std::io::stdout();
    let mut out = std::io::BufWriter::new(out.lock());
    std::panic::set_hook(Box::new(|_| {}));
    for line in std::io::BufReader::new(cases).lines() {
        let line = line.unwrap();
        let mut f = line.split(' ');
        let (id, op, hex) = (f.next().unwrap(), f.next().unwrap(), f.next().unwrap_or(""));
        let input: Vec<u8> = (0..hex.len() / 2)
            .map(|i| u8::from_str_radix(&hex[2 * i..2 * i + 2], 16).unwrap()).collect();
        let op = op.to_string();
        let result = std::panic::catch_unwind(|| run_case(&op, &input));
        let (status, bytes) = result.unwrap_or_else(|_| ("PANIC".to_string(), Vec::new()));
        let hex: String = bytes.iter().map(|b| format!("{b:02x}")).collect();
        writeln!(out, "{id} {status} {hex}").unwrap();
    }
}
