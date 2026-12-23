// SPDX-License-Identifier: MIT
//! Differential reference engine for the G17 render translator. run.py
//! extracts the unchanged public Linux files (hash-pinned, `git show
//! e50ba38b:drivers/gpu/drm/asahi/m5/*`) into ./m5/ next to this file.
//! render_desc.rs, render.rs and submission.rs compile as `crate::m5::*`
//! modules; command.rs is `include!`d unchanged into `crate::m5::command` so
//! that two harness accessors in the same module can reach its private
//! `UapiRenderCommand::parse` and `UapiAttachmentList::parse`. The only shim
//! the pinned files need is `kernel::uapi`'s ADD3 compute flag (unused by the
//! render path). drm.rs and graphics_job.rs cannot be compiled on a host, so
//! the excerpts between `BEGIN EXCERPT` / `END EXCERPT` are copied verbatim
//! and run.py compares them line-for-line with the pinned files; the code
//! around them is the shim (queue, VM, runtime, address space, errno).
//!
//! run.py builds this file twice. The `linux` build includes m5/command.rs
//! exactly as pinned. The `uapi` build (`--cfg uapi_layout`) includes a copy
//! whose render-payload constants and `UapiRenderCommand::parse` are replaced
//! by the verbatim e50ba38 `g18/uapi/command.rs` ones (the asahi_drm.h layout)
//! and adds the one G17 rule the KMD keeps on top: a nonzero exact-prior
//! ordinal is refused (ENOTSUPP) before `admit_reference_render`. The C must
//! equal the `uapi` build; run.py classifies every `uapi`/`linux` difference.
#![allow(dead_code, unused_imports, unused_variables, unused_mut, unused_parens, unexpected_cfgs,
         non_upper_case_globals, non_snake_case)]

extern crate self as kernel;

/// Shim for bindgen's `kernel::uapi` (asahi_drm.h e50ba38: `(1L << 0)`).
pub mod uapi {
    pub const drm_asahi_compute_flags_DRM_ASAHI_COMPUTE_G17P_ADD3_PROOF: u32 = 1 << 0;
}

pub(crate) mod m5 {
    pub(crate) mod render;
    pub(crate) mod render_desc;
    pub(crate) mod submission;
    pub(crate) mod command {
        include!("m5/command.rs");

        // Harness accessors (not part of the pinned file).
        pub(crate) fn harness_parse_render(raw: &[u8]) -> Result<UapiRenderCommand, UapiTranslateError> {
            UapiRenderCommand::parse(raw)
        }
        pub(crate) fn harness_parse_attachments(
            raw: &[u8],
        ) -> Result<UapiAttachmentList, UapiTranslateError> {
            UapiAttachmentList::parse(raw)
        }
    }
}

use m5::command::{
    self, GpuAccess, GpuAddressSpace, QueueUscWindow, RenderInternalState, TranslatedRenderCommand,
    UapiAttachment, UapiAttachmentList, UapiHelperProgram, UapiProgram, UapiRenderCommand,
    UapiTimestamp, UapiTimestamps, UapiTranslateError, UapiZlsBuffer,
};
use m5::render::{self as render, M5RenderControls, M5RenderStageControls};
use m5::render_desc::{self as render_desc, G17pRenderParameters};
use m5::submission::G17PRenderOrder;
use std::cell::{Cell, RefCell};
use std::io::Write;

thread_local! {
    static PANIC: RefCell<String> = RefCell::new(String::new());
    /// Address-space model: regions (base, size, perm bit0 read / bit1 write)
    /// and the log of every covers() call while logging is on.
    static SPACE: RefCell<(Vec<(u64, u64, u64)>, Vec<(u64, u64, u8)>, bool)> =
        RefCell::new((Vec::new(), Vec::new(), false));
    static PROFILE: RefCell<Option<(G17pRenderParameters, M5RenderControls)>> = RefCell::new(None);
    static SUBMITTED: RefCell<Option<(G17pRenderParameters, M5RenderControls, u32, [u64; 2])>> =
        RefCell::new(None);
}

// ---- Case file ------------------------------------------------------------------------------

struct Case<'a> {
    kv: Vec<(&'a str, &'a str, Cell<bool>)>,
}

fn bad(key: &str) -> ! {
    panic!("BADCASE {key}")
}

fn hexv(key: &str, s: &str) -> u64 {
    u64::from_str_radix(s, 16).unwrap_or_else(|_| bad(key))
}

impl<'a> Case<'a> {
    fn raw(&self, key: &str) -> &'a str {
        for (k, v, used) in &self.kv {
            if *k == key {
                used.set(true);
                return *v;
            }
        }
        bad(key)
    }
    fn get(&self, key: &str) -> u64 {
        hexv(key, self.raw(key))
    }
    /// `-` is zero bytes; otherwise an even-length hex string.
    fn bytes(&self, key: &str) -> Vec<u8> {
        let s = self.raw(key);
        if s == "-" {
            return Vec::new();
        }
        if s.len() % 2 != 0 {
            bad(key)
        }
        (0..s.len() / 2).map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).unwrap_or_else(|_| bad(key))).collect()
    }
    /// `-` is absent (no SET_*_ATTACHMENTS command).
    fn opt_bytes(&self, key: &str) -> Option<Vec<u8>> {
        if self.raw(key) == "-" {
            None
        } else {
            Some(self.bytes(key))
        }
    }
    fn list(&self, key: &str, fields: usize) -> Vec<Vec<u64>> {
        let s = self.raw(key);
        if s == "-" {
            return Vec::new();
        }
        s.split(',')
            .map(|entry| {
                let v: Vec<u64> = entry.split(':').map(|x| hexv(key, x)).collect();
                if v.len() != fields {
                    bad(key)
                }
                v
            })
            .collect()
    }
    fn finish(&self) {
        for (k, _, used) in &self.kv {
            if !used.get() {
                bad(k)
            }
        }
    }
}

// ---- Serialization (exhaustive destructuring: a field-set change fails the build) -------------

trait Le {
    fn put(&self, out: &mut Vec<u8>);
}
macro_rules! le {
    ($($t:ty),*) => {$(impl Le for $t { fn put(&self, out: &mut Vec<u8>) { out.extend_from_slice(&self.to_le_bytes()) } })*};
}
le!(u8, u16, u32, u64);
impl Le for bool {
    fn put(&self, out: &mut Vec<u8>) {
        out.push(*self as u8)
    }
}
impl Le for Option<u64> {
    fn put(&self, out: &mut Vec<u8>) {
        out.push(self.is_some() as u8);
        self.unwrap_or(0).put(out);
    }
}

struct Reader<'a> {
    b: &'a [u8],
    at: usize,
    key: &'static str,
}
trait FromLe: Sized {
    fn take(r: &mut Reader) -> Self;
}
macro_rules! from_le {
    ($($t:ty),*) => {$(impl FromLe for $t { fn take(r: &mut Reader) -> Self {
        const N: usize = core::mem::size_of::<$t>();
        if r.at + N > r.b.len() { bad(r.key) }
        let v = <$t>::from_le_bytes(r.b[r.at..r.at + N].try_into().unwrap());
        r.at += N;
        v
    } })*};
}
from_le!(u8, u16, u32, u64);
impl FromLe for bool {
    fn take(r: &mut Reader) -> Self {
        match u8::take(r) {
            0 => false,
            1 => true,
            _ => bad(r.key),
        }
    }
}

macro_rules! render_parameters {
    ($($f:ident : $t:ty),* $(,)?) => {
        fn params_from(b: &[u8]) -> G17pRenderParameters {
            let mut r = Reader { b, at: 0, key: "profile" };
            let p = G17pRenderParameters { $($f: <$t>::take(&mut r)),* };
            if r.at != b.len() { bad("profile") }
            p
        }
        fn ser_params(p: &G17pRenderParameters, out: &mut Vec<u8>) {
            $(p.$f.put(out);)*
        }
    };
}
render_parameters!(
    width: u32, height: u32, context_base: u64, context_generation: u8, tilemap: u64,
    layermeta: u64, heapmeta: u64, tpc: u64, tpc_size: u64, deflake_1: u64, deflake_2: u64,
    deflake_3: u64, encoder: u64, ta_status: u64, fragment_status: u64,
    store_pipeline_bind: u64, store_pipeline: u64, load_pipeline_bind: u64, load_pipeline: u64,
    partial_store_pipeline_bind: u64, partial_store_pipeline: u64,
    partial_load_pipeline_bind: u64, partial_load_pipeline: u64, scissor_array: u64,
    depth_bias_array: u64, aux_fb: u64, occlusion_query_base: u64, depth_buffer: u64,
    stencil_buffer: u64, depth_aux_buffer: u64, stencil_aux_buffer: u64, depth_stride: u64,
    stencil_stride: u64, depth_aux_stride: u64, stencil_aux_stride: u64,
    depth_clear_value_bits: u32, stencil_clear_value: u32, depth_flags: u64,
    partial_depth_flags: u64, depth_dimensions: u64, merge_upper_x_bits: u32,
    merge_upper_y_bits: u32, layers: u16, utile_width: u8, utile_height: u8, utile_config: u64,
    multisample_control: u64, ppp_control: u64, tib_blocks: u64, tile_config: u64,
    aux_fb_flags: u64, aux_fb_page_count: u64, cycle: u64, record_index: u64, lifecycle: u64,
    fragment_lifecycle: u64, sampler_array: u64, sampler_count: u32, process_empty_tiles: bool,
    ta_timestamp_start: u64, ta_timestamp_end: u64, fragment_timestamp_start: u64,
    fragment_timestamp_end: u64, absolute_pointers: bool, bg_resource_prefix: u64,
    native_pm_bytes: bool, ta_hardware_buffer_id: u32, usc_flist_hardware_buffer_id: u32,
    native_ta_registers: u32, gpc_perf_state_map: u32, gpc_perf_state_map_low: u32,
    gpc_perf_state_control: u32, parameter_buffer: u64,
);

fn stage_from(r: &mut Reader) -> M5RenderStageControls {
    M5RenderStageControls {
        resource_flags: u64::take(r),
        resource_control: u64::take(r),
        ptc_max: u32::take(r),
        work_key: u64::take(r),
    }
}

fn controls_from(b: &[u8]) -> M5RenderControls {
    let mut r = Reader { b, at: 0, key: "controls" };
    let c = M5RenderControls {
        ta: stage_from(&mut r),
        fragment: stage_from(&mut r),
        ta_tile_control: u64::take(&mut r),
        ta_dispatch_control: u64::take(&mut r),
        fragment_raster_control: u64::take(&mut r),
        fragment_tile_flags: u64::take(&mut r),
        store_pipeline_2_bind: u64::take(&mut r),
        store_pipeline_2: u64::take(&mut r),
        partial_store_pipeline_2_bind: u64::take(&mut r),
        partial_store_pipeline_2: u64::take(&mut r),
        partial_tile_flags: u64::take(&mut r),
    };
    if r.at != b.len() {
        bad("controls")
    }
    c
}

fn ser_stage(s: &M5RenderStageControls, o: &mut Vec<u8>) {
    let M5RenderStageControls { resource_flags, resource_control, ptc_max, work_key } = *s;
    resource_flags.put(o);
    resource_control.put(o);
    ptc_max.put(o);
    work_key.put(o);
}

fn ser_controls(c: &M5RenderControls, o: &mut Vec<u8>) {
    let M5RenderControls {
        ta, fragment, ta_tile_control, ta_dispatch_control, fragment_raster_control,
        fragment_tile_flags, store_pipeline_2_bind, store_pipeline_2,
        partial_store_pipeline_2_bind, partial_store_pipeline_2, partial_tile_flags,
    } = *c;
    ser_stage(&ta, o);
    ser_stage(&fragment, o);
    for v in [ta_tile_control, ta_dispatch_control, fragment_raster_control, fragment_tile_flags,
              store_pipeline_2_bind, store_pipeline_2, partial_store_pipeline_2_bind,
              partial_store_pipeline_2, partial_tile_flags] {
        v.put(o);
    }
}

fn ser_helper(h: &UapiHelperProgram, o: &mut Vec<u8>) {
    let UapiHelperProgram { binary, config, data } = *h;
    binary.put(o);
    config.put(o);
    data.put(o);
}

fn ser_zls(z: &UapiZlsBuffer, o: &mut Vec<u8>) {
    let UapiZlsBuffer { base, compression_base, stride, compression_stride } = *z;
    base.put(o);
    compression_base.put(o);
    stride.put(o);
    compression_stride.put(o);
}

fn ser_program(p: &UapiProgram, o: &mut Vec<u8>) {
    let UapiProgram { usc, resource_spec } = *p;
    usc.put(o);
    resource_spec.put(o);
}

fn ser_stamps(t: &UapiTimestamps, o: &mut Vec<u8>) {
    let UapiTimestamps { start, end } = *t;
    for s in [start, end] {
        let UapiTimestamp { handle, offset } = s;
        handle.put(o);
        offset.put(o);
    }
}

fn ser_command(c: &UapiRenderCommand) -> Vec<u8> {
    let UapiRenderCommand {
        flags, depth_dimensions, vdm_base, vertex_helper, fragment_helper, scissor_base,
        depth_bias_base, occlusion_query_base, depth, stencil, zls_control, multisample_control,
        sampler_heap, ppp_control, width, height, layers, sampler_count, utile_width,
        utile_height, samples, sample_size, merge_upper_x, merge_upper_y, background,
        end_of_tile, partial_background, partial_end_of_tile, depth_clear, stencil_clear,
        vertex_timestamps, fragment_timestamps, prior_vdm, prior_cdm, g18_resources,
    } = *c;
    let mut o = Vec::new();
    flags.put(&mut o);
    depth_dimensions.put(&mut o);
    vdm_base.put(&mut o);
    ser_helper(&vertex_helper, &mut o);
    ser_helper(&fragment_helper, &mut o);
    scissor_base.put(&mut o);
    depth_bias_base.put(&mut o);
    occlusion_query_base.put(&mut o);
    ser_zls(&depth, &mut o);
    ser_zls(&stencil, &mut o);
    zls_control.put(&mut o);
    multisample_control.put(&mut o);
    sampler_heap.put(&mut o);
    ppp_control.put(&mut o);
    width.put(&mut o);
    height.put(&mut o);
    layers.put(&mut o);
    sampler_count.put(&mut o);
    utile_width.put(&mut o);
    utile_height.put(&mut o);
    samples.put(&mut o);
    sample_size.put(&mut o);
    merge_upper_x.put(&mut o);
    merge_upper_y.put(&mut o);
    for p in [background, end_of_tile, partial_background, partial_end_of_tile] {
        ser_program(&p, &mut o);
    }
    depth_clear.put(&mut o);
    stencil_clear.put(&mut o);
    ser_stamps(&vertex_timestamps, &mut o);
    ser_stamps(&fragment_timestamps, &mut o);
    prior_vdm.put(&mut o);
    prior_cdm.put(&mut o);
    for w in g18_resources {
        w.put(&mut o);
    }
    o
}

fn ser_list(l: &UapiAttachmentList, o: &mut Vec<u8>) {
    let UapiAttachmentList { entries, count } = *l;
    for e in entries {
        let UapiAttachment { address, size } = e;
        address.put(o);
        size.put(o);
    }
    count.put(o);
}

fn ser_translated(t: &TranslatedRenderCommand, o: &mut Vec<u8>) {
    let TranslatedRenderCommand {
        render_order, render_barrier, compute_barrier, compute_wait_through, flags, vdm_base,
        parameters, vertex_attachments, fragment_attachments, vertex_timestamps,
        fragment_timestamps,
    } = *t;
    let G17PRenderOrder { sequence, wait_through } = render_order;
    sequence.put(o);
    wait_through.put(o);
    render_barrier.put(o);
    compute_barrier.put(o);
    compute_wait_through.put(o);
    flags.put(o);
    vdm_base.put(o);
    ser_params(&parameters, o);
    ser_list(&vertex_attachments, o);
    ser_list(&fragment_attachments, o);
    ser_stamps(&vertex_timestamps, o);
    ser_stamps(&fragment_timestamps, o);
}

// ---- Address-space model --------------------------------------------------------------------

fn access_code(access: GpuAccess) -> u8 {
    match access {
        GpuAccess::Read => 0,
        GpuAccess::Write => 1,
        GpuAccess::ReadWrite => 2,
    }
}

/// The C harness implements exactly this predicate.
fn model_covers(address: u64, size: u64, access: GpuAccess) -> bool {
    SPACE.with(|s| {
        let mut s = s.borrow_mut();
        if s.2 {
            s.1.push((address, size, access_code(access)));
        }
        let need = match access {
            GpuAccess::Read => 1,
            GpuAccess::Write => 2,
            GpuAccess::ReadWrite => 3,
        };
        s.0.iter().any(|&(base, length, perm)| {
            perm & need == need && address >= base && size <= length && address - base <= length - size
        })
    })
}

struct Model;
impl GpuAddressSpace for Model {
    fn covers(&self, address: u64, size: u64, access: GpuAccess) -> bool {
        model_covers(address, size, access)
    }
}

fn set_space(regions: Vec<Vec<u64>>, logging: bool) {
    SPACE.with(|s| {
        let mut s = s.borrow_mut();
        s.0 = regions.into_iter().map(|v| (v[0], v[1], v[2])).collect();
        s.1.clear();
        s.2 = logging;
    });
}

fn take_log(o: &mut Vec<u8>) {
    SPACE.with(|s| {
        let mut s = s.borrow_mut();
        (s.1.len() as u32).put(o);
        for &(address, size, access) in &s.1 {
            address.put(o);
            size.put(o);
            access.put(o);
        }
        s.1.clear();
        s.2 = false;
    });
}

// ---- drm.rs shim around the verbatim excerpts ------------------------------------------------

mod drm_excerpt {
    use super::*;
    use crate::m5::command;

    #[derive(Debug, Copy, Clone, PartialEq, Eq)]
    pub(crate) struct Errno(pub(crate) i32);
    pub(crate) const EINVAL: Errno = Errno(22);
    pub(crate) const ENOTSUPP: Errno = Errno(524);
    pub(crate) type Result<T = (), E = Errno> = core::result::Result<T, E>;
    macro_rules! pr_err {
        ($($arg:tt)*) => { drop(format!($($arg)*)) };
    }

    pub(crate) struct Vm;
    impl Vm {
        fn retain_job(&self) -> Result {
            Ok(())
        }
    }
    struct UserAddressSpace<'a> {
        vm: &'a Vm,
    }
    impl command::GpuAddressSpace for UserAddressSpace<'_> {
        fn covers(&self, address: u64, size: u64, access: command::GpuAccess) -> bool {
            model_covers(address, size, access)
        }
    }
    pub(crate) struct Clpc;
    impl Clpc {
        fn busy(&self) {}
    }
    pub(crate) struct Runtime;
    impl Runtime {
        fn lock(&self) -> &Self {
            self
        }
        fn submit_application(&self, _vm: &Vm, parameters: G17pRenderParameters,
                              controls: M5RenderControls, count: u32, usc: [u64; 2]) -> Result {
            SUBMITTED.with(|s| *s.borrow_mut() = Some((parameters, controls, count, usc)));
            Ok(())
        }
    }
    struct M5FirmwareMemory;
    impl M5FirmwareMemory {
        fn reference_render_profile() -> (G17pRenderParameters, M5RenderControls) {
            PROFILE.with(|p| p.borrow().unwrap())
        }
    }

    pub(crate) struct M5Queue {
        pub(crate) vm: Vm,
        pub(crate) window: command::QueueUscWindow,
        pub(crate) clpc: Clpc,
        pub(crate) runtime: Runtime,
    }

    impl M5Queue {
        /// M5Queue::submit's closure for a render command buffer (the
        /// compute branch at drm.rs 272-303 is not part of this port).
        pub(crate) fn submit_render(&self, cmdbuf_raw: &[u8]) -> Result {
            // BEGIN EXCERPT drm.rs 263-271
            let _vm_job = self.vm.retain_job()?;
            let address_space = UserAddressSpace { vm: &self.vm };
            let mut parser = command::UapiCommandParser::new(cmdbuf_raw);
            let command = parser.next_hardware().map_err(|_| EINVAL)?.ok_or(EINVAL)?;
            if parser.next_hardware().map_err(|_| EINVAL)?.is_some() {
                pr_err!("M5 submit admission rejected: more than one hardware command\n");
                return Err(ENOTSUPP);
            }
            parser.finish().map_err(|_| EINVAL)?;
            // END EXCERPT
            // BEGIN EXCERPT drm.rs 304-309
            let command::ParsedHardwareCommand::Render {
                payload, vertex_attachments, fragment_attachments, ..
            } = command else {
                pr_err!("M5 submit admission rejected: neither a render nor a compute command\n");
                return Err(ENOTSUPP);
            };
            // END EXCERPT
            // G17 KMD (uapi build only): no EXACT_PRIOR_BARRIERS feature.
            #[cfg(uapi_layout)]
            if payload.prior_vdm != 0 || payload.prior_cdm != 0 {
                return Err(ENOTSUPP);
            }
            // BEGIN EXCERPT drm.rs 310-363
            admit_reference_render(&payload).map_err(|error| {
                pr_err!("M5 render admission rejected size={}x{} layers={} utiles={}x{} samples={} sample_bytes={} positions={:#x}\n",
                    payload.width, payload.height, payload.layers,
                    payload.utile_width, payload.utile_height, payload.samples,
                    payload.sample_size, payload.multisample_control);
                error
            })?;
            command::validate_m5_reference_depth(&payload, &address_space)
                .map_err(|error| {
                    pr_err!("M5 depth admission rejected {:?}: size={}x{} dimensions={:#x} control={:#x} stride={:#x} meta_stride={:#x} base={:#x} meta={:#x} clear={:#x}\n",
                        error, payload.width, payload.height, payload.depth_dimensions,
                        payload.zls_control, payload.depth.stride, payload.depth.compression_stride,
                        payload.depth.base, payload.depth.compression_base, payload.depth_clear);
                    ENOTSUPP
                })?;
            let (parameters, mut controls) = M5FirmwareMemory::reference_render_profile();
            let mut translated = command::translate_render_command(payload,
                vertex_attachments, fragment_attachments, self.window, &address_space,
                command::RenderInternalState { parameters }).map_err(|_| EINVAL)?;
            // Native single-layer M5 ZLS does not encode an array stride.
            // The full data/metadata ranges were validated above.
            translated.parameters.depth_stride = 0;
            translated.parameters.depth_aux_stride = 0;
            translated.parameters.stencil_stride = 0;
            translated.parameters.stencil_aux_stride = 0;
            if payload.samples > 1 {
                // 25G76 2x/4x captures: 10051 carries samples << 16,
                // d491 enables multisampling, and PTC gains eight entries.
                // The UAPI already supplies sample positions and utile size.
                translated.parameters.tib_blocks = u64::from(payload.samples) << 16;
                controls.fragment.resource_flags |= 1 << 32;
                controls.fragment.ptc_max = 0xd6;
            }
            // Native 25G76 indexed draws use 15021=0x10c000. The reference
            // triangle's low bit causes fragment recovery with larger
            // indexed overdraw, even after the tiling stage completes.
            // Bit18 selects the narrow depth plane: the same controlled
            // render against a Depth16Unorm attachment publishes 0x14c001
            // where the 32-bit one publishes 0x10c001, and that bit is the
            // only difference in the whole register program beyond the ZLS
            // format field and the integer clear value.
            let z16 = payload.zls_control & (3 << 25) == (2 << 25);
            translated.parameters.aux_fb_flags =
                if z16 { 0x14c000 } else { 0x10c000 };
            // M5's second store-program pair refers to the same EOT program
            // in the admitted native profile, with caller-owned program VAs.
            controls.store_pipeline_2 = translated.parameters.store_pipeline;
            controls.store_pipeline_2_bind = translated.parameters.store_pipeline_bind;
            controls.partial_store_pipeline_2 = translated.parameters.partial_store_pipeline;
            controls.partial_store_pipeline_2_bind = translated.parameters.partial_store_pipeline_bind;
            let _busy = self.clpc.busy();
            self.runtime.lock().submit_application(&self.vm, translated.parameters,
                controls, 1, [0x7d4000, 0x934000])?;
            Ok(())
            // END EXCERPT
        }
    }

    // BEGIN EXCERPT drm.rs 374-397
    fn admit_reference_render(command: &command::UapiRenderCommand) -> Result {
        // A single 32-bit color target has an eight-byte aligned sample stride
        // in Mesa's tilebuffer layout; sample_size includes that padding.
        let sample_layout = match command.samples {
            1 => command.utile_width == 32 && command.utile_height == 32,
            2 => command.utile_width == 32 && command.utile_height == 32
                && command.sample_size == 8 && command.multisample_control == 0x44cc,
            4 => command.utile_width == 32 && command.utile_height == 16
                && command.sample_size == 8 && command.multisample_control == 0xeaa2_6e26,
            _ => false,
        };
        let timestamps = [command.vertex_timestamps.start, command.vertex_timestamps.end,
            command.fragment_timestamps.start, command.fragment_timestamps.end];
        if !(1..=command::M5_MAX_RENDER_DIMENSION).contains(&u32::from(command.width))
            || !(1..=command::M5_MAX_RENDER_DIMENSION).contains(&u32::from(command.height))
            || command.layers != 1
            || !sample_layout
            || command.sampler_heap != 0 || command.sampler_count != 0
            || command.occlusion_query_base != 0
            || timestamps.iter().any(|timestamp| timestamp.handle != 0 || timestamp.offset != 0) {
            return Err(ENOTSUPP);
        }
        Ok(())
    }
    // END EXCERPT

    pub(crate) fn admit(command: &command::UapiRenderCommand) -> Result {
        admit_reference_render(command)
    }
}

// ---- graphics_job.rs shim around the verbatim triangle_parameters() ----------------------------

mod graphics_job_excerpt {
    use crate::m5::{render, render_desc};
    // BEGIN EXCERPT resources/graphics_job.rs 13-13
    const HIGH: u64 = 0xffff_fc20_c100_0000;
    // END EXCERPT
    // BEGIN EXCERPT resources/graphics_job.rs 30-30
    const TIMESTAMPS: usize = 0x38000;
    // END EXCERPT
    // BEGIN EXCERPT resources/graphics_job.rs 35-36
    const USER_BASE: u64 = 0x10_0000_0000;
    pub(super) const PB_HARDWARE_ID: u32 = 0;
    // END EXCERPT
    mod graphics_usc {
        // BEGIN EXCERPT resources/graphics_usc.rs 12-12
        pub(super) const HARDWARE_ID: u32 = 1;
        // END EXCERPT
    }

    // BEGIN EXCERPT resources/graphics_job.rs 437-512
    pub(super) fn triangle_parameters() -> (render_desc::G17pRenderParameters, render::M5RenderControls) {
        let mut p = render_desc::G17pRenderParameters::source_rsrc8();
        p.aux_fb = 0x10000288000;
        p.aux_fb_flags = 0x10c001;
        p.aux_fb_page_count = 0x100000;
        p.context_base = USER_BASE;
        p.cycle = 0x220040;
        p.deflake_1 = 0x1000068340;
        p.deflake_2 = 0x1000068040;
        p.deflake_3 = 0x1000068000;
        p.depth_aux_buffer = 0;
        p.depth_aux_stride = 0;
        p.depth_buffer = 0;
        p.depth_clear_value_bits = 0x3f800000;
        p.depth_dimensions = 0;
        p.depth_flags = 0;
        p.depth_stride = 0;
        p.encoder = 0x1000018000;
        p.fragment_lifecycle = 0x4089f4c0508e74c;
        p.fragment_status = 0x1000258000;
        p.heapmeta = 0x1000261000;
        p.width = 256;
        p.height = 256;
        p.layers = 1;
        p.lifecycle = 0x4089f4c0508e74d;
        p.load_pipeline = 0x10000170200;
        p.load_pipeline_bind = 0xffff800000000040;
        p.merge_upper_x_bits = 0x3bddb3d9;
        p.merge_upper_y_bits = 0x3bddb3d9;
        p.multisample_control = 0x88;
        p.occlusion_query_base = 0;
        p.ppp_control = 0x202;
        p.record_index = 0x80041;
        p.stencil_aux_buffer = 0;
        p.stencil_aux_stride = 0;
        p.stencil_buffer = 0;
        p.stencil_clear_value = 0;
        p.stencil_stride = 0;
        p.store_pipeline = 0x10000170400;
        p.store_pipeline_bind = 0;
        p.ta_hardware_buffer_id = PB_HARDWARE_ID;
        p.ta_status = 0x1000078000;
        p.tib_blocks = 0;
        p.tile_config = 0x10280;
        p.tilemap = 0x1000260000;
        p.tpc = 0x1000288000;
        p.usc_flist_hardware_buffer_id = graphics_usc::HARDWARE_ID;
        p.utile_config = 0xa000;
        p.utile_height = 32;
        p.utile_width = 32;
        p.absolute_pointers = false;
        p.partial_store_pipeline_bind = 0;
        p.partial_store_pipeline = 0x10000170400;
        p.partial_load_pipeline_bind = 0xffff800000000040;
        p.partial_load_pipeline = 0x10000170000;
        p.depth_bias_array = 0x100002d8000;
        p.scissor_array = 0x10000180000;
        p.ta_timestamp_start = HIGH + TIMESTAMPS as u64;
        p.ta_timestamp_end = p.ta_timestamp_start + 8;
        p.fragment_timestamp_start = p.ta_timestamp_start;
        p.fragment_timestamp_end = p.ta_timestamp_end;
        let controls = render::M5RenderControls {
            ta: render::M5RenderStageControls {
                resource_flags: 0x4054b, resource_control: 0x200000001, ptc_max: 0xc6, work_key: 0x300,
            },
            fragment: render::M5RenderStageControls {
                resource_flags: 0x104054b, resource_control: 0x200000001, ptc_max: 0xce, work_key: 0x300,
            },
            ta_tile_control: 0x10c08860, ta_dispatch_control: 0x700,
            fragment_raster_control: 0x200000ff0200, fragment_tile_flags: 0x200003717f,
            store_pipeline_2_bind: 0, store_pipeline_2: 0x10000170400,
            partial_store_pipeline_2_bind: 0, partial_store_pipeline_2: 0x10000170400,
            partial_tile_flags: 0x200000,
        };
        (p, controls)
    }
    // END EXCERPT

    pub(crate) fn profile() -> (render_desc::G17pRenderParameters, render::M5RenderControls) {
        triangle_parameters()
    }
}

// ---- Operations -----------------------------------------------------------------------------

type Out = (String, Vec<u8>);

fn err_name(e: UapiTranslateError) -> String {
    format!("ERR:{e:?}")
}

fn window(c: &Case) -> QueueUscWindow {
    let w = c.list("win", 3);
    if w.len() != 1 {
        bad("win")
    }
    QueueUscWindow { base: w[0][0], user_start: w[0][1], user_end: w[0][2] }
}

fn attachments(raw: &Option<Vec<u8>>) -> Result<UapiAttachmentList, UapiTranslateError> {
    match raw {
        None => Ok(UapiAttachmentList::EMPTY),
        Some(b) => command::harness_parse_attachments(b),
    }
}

/// Staged class of a drm.rs refusal: Prior (uapi build), Reference and
/// Depth(..) are ENOTSUPP.
enum Staged {
    Translate(UapiTranslateError),
    Prior,
    Reference,
    Depth(UapiTranslateError),
}

fn staged_name(s: &Staged) -> String {
    match s {
        Staged::Translate(e) => err_name(*e),
        Staged::Prior => "ERR:Prior".into(),
        Staged::Reference => "ERR:Reference".into(),
        Staged::Depth(e) => format!("ERR:Depth({e:?})"),
    }
}

fn command_buffer(c: &Case, va: &Option<Vec<u8>>, fa: &Option<Vec<u8>>, payload: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    for (kind, raw) in [(2u16, va.as_deref()), (3u16, fa.as_deref()), (0u16, Some(payload))] {
        if let Some(raw) = raw {
            let size = u16::try_from(raw.len()).unwrap_or_else(|_| bad("size"));
            for v in [kind, size, 0xffff, 0xffff] {
                out.extend_from_slice(&v.to_le_bytes());
            }
            out.extend_from_slice(raw);
        }
    }
    out
}

fn run(op: &str, c: &Case) -> Out {
    match op {
        "parse" => match command::harness_parse_render(&c.bytes("payload")) {
            Ok(cmd) => ("OK".into(), ser_command(&cmd)),
            Err(e) => (err_name(e), Vec::new()),
        },
        "barrier" => {
            // UapiCommandParser on a one-command buffer: a RENDER header with
            // the case's barriers and an empty (zero-extended) payload.
            let mut cmdbuf = Vec::new();
            let barrier = |key: &str| u16::try_from(c.get(key)).unwrap_or_else(|_| bad(key));
            for v in [0u16, 0, barrier("vdm"), barrier("cdm")] {
                cmdbuf.extend_from_slice(&v.to_le_bytes());
            }
            let mut parser = command::UapiCommandParser::new(&cmdbuf);
            match parser.next_hardware() {
                Ok(Some(_)) => ("OK".into(), Vec::new()),
                Ok(None) => ("ERR:NoCommand".into(), Vec::new()),
                Err(e) => (err_name(e), Vec::new()),
            }
        }
        "attachments" => match command::harness_parse_attachments(&c.bytes("raw")) {
            Ok(l) => {
                let mut o = Vec::new();
                ser_list(&l, &mut o);
                ("OK".into(), o)
            }
            Err(e) => (err_name(e), Vec::new()),
        },
        "window" => match window(c).validate() {
            Ok(()) => ("OK".into(), Vec::new()),
            Err(e) => (err_name(e), Vec::new()),
        },
        "translate" => {
            let (payload, va, fa) = (c.bytes("payload"), c.opt_bytes("va"), c.opt_bytes("fa"));
            let (win, profile) = (window(c), params_from(&c.bytes("profile")));
            set_space(c.list("regions", 3), true);
            let r = (|| {
                let v = attachments(&va)?;
                let f = attachments(&fa)?;
                let cmd = command::harness_parse_render(&payload)?;
                command::translate_render_command(cmd, v, f, win, &Model,
                                                  RenderInternalState { parameters: profile })
            })();
            let mut o = Vec::new();
            let status = match r {
                Ok(t) => {
                    ser_translated(&t, &mut o);
                    "OK".into()
                }
                Err(e) => err_name(e),
            };
            take_log(&mut o);
            (status, o)
        }
        "depth" => {
            let payload = c.bytes("payload");
            set_space(c.list("regions", 3), true);
            let r = command::harness_parse_render(&payload)
                .and_then(|cmd| command::validate_m5_reference_depth(&cmd, &Model));
            let mut o = Vec::new();
            take_log(&mut o);
            (match r {
                Ok(()) => "OK".into(),
                Err(e) => err_name(e),
            }, o)
        }
        "admit" => match command::harness_parse_render(&c.bytes("payload")) {
            Err(e) => (err_name(e), Vec::new()),
            Ok(cmd) => match drm_excerpt::admit(&cmd) {
                Ok(()) => ("OK".into(), Vec::new()),
                Err(_) => ("ERR:Reference".into(), Vec::new()),
            },
        },
        "submit" => {
            let (payload, va, fa) = (c.bytes("payload"), c.opt_bytes("va"), c.opt_bytes("fa"));
            let win = window(c);
            let regions = c.list("regions", 3);
            let profile = params_from(&c.bytes("profile"));
            let profile_controls = controls_from(&c.bytes("controls"));
            // 1. The staged calls, for the precise refusal (no logging).
            set_space(regions.clone(), false);
            let staged: Result<(), Staged> = (|| {
                let v = attachments(&va).map_err(Staged::Translate)?;
                let f = attachments(&fa).map_err(Staged::Translate)?;
                let cmd = command::harness_parse_render(&payload).map_err(Staged::Translate)?;
                #[cfg(uapi_layout)]
                if cmd.prior_vdm != 0 || cmd.prior_cdm != 0 {
                    return Err(Staged::Prior);
                }
                drm_excerpt::admit(&cmd).map_err(|_| Staged::Reference)?;
                command::validate_m5_reference_depth(&cmd, &Model).map_err(Staged::Depth)?;
                command::translate_render_command(cmd, v, f, win, &Model,
                    RenderInternalState { parameters: profile }).map_err(Staged::Translate)?;
                Ok(())
            })();
            // 2. The verbatim drm.rs path on the same command buffer (logged).
            let cmdbuf = command_buffer(c, &va, &fa, &payload);
            PROFILE.with(|p| *p.borrow_mut() = Some((profile, profile_controls)));
            SUBMITTED.with(|s| *s.borrow_mut() = None);
            set_space(regions, true);
            let queue = drm_excerpt::M5Queue {
                vm: drm_excerpt::Vm, window: win, clpc: drm_excerpt::Clpc,
                runtime: drm_excerpt::Runtime,
            };
            let verbatim = queue.submit_render(&cmdbuf);
            let mut log = Vec::new();
            take_log(&mut log);
            let mut o = Vec::new();
            let status = match (&verbatim, &staged) {
                (Ok(()), Ok(())) => {
                    let (p, ctl, count, usc) = SUBMITTED.with(|s| s.borrow().unwrap());
                    ser_params(&p, &mut o);
                    ser_controls(&ctl, &mut o);
                    count.put(&mut o);
                    usc[0].put(&mut o);
                    usc[1].put(&mut o);
                    "OK".to_string()
                }
                (Err(errno), Err(s)) => {
                    let want = match s {
                        Staged::Translate(_) => drm_excerpt::EINVAL,
                        _ => drm_excerpt::ENOTSUPP,
                    };
                    if *errno == want { staged_name(s) } else { format!("INCONSISTENT:{errno:?}") }
                }
                _ => "INCONSISTENT:outcome".to_string(),
            };
            o.extend_from_slice(&log);
            (status, o)
        }
        "job" => {
            // Stage 1 (drivers/AppleAgxWddm/FAILURE-MODES-stage1-tib.md, failure
            // mode 12): the "submit" op's verbatim drm.rs path, then what the
            // retained job does with submit_application's output:
            // graphics_job.rs from_memory / target_memory.rs apply (`own`),
            // render.rs's TA and fragment records and USC state, and
            // graphics_job.rs's encode_descriptors / rebuild_retired_frame
            // overrides for the generation (`ov`). `own` and `ov` are test
            // input (graphics_job.rs cannot be built on a host; the encoders
            // harness's transcription). Output: TA (0x9c0) || fragment (0x2240).
            let one = |key: &str, n: usize| -> Vec<u64> {
                let v = c.list(key, n);
                if v.len() != 1 {
                    bad(key)
                }
                v[0].clone()
            };
            let (own, obj, mt, mf) = (one("own", 18), one("obj", 4), one("mt", 5), one("mf", 5));
            let (low, uk, overrides) = (one("low", 2), one("usc", 3), c.list("ov", 3));
            let (status, _) = run("submit", c);
            if status != "OK" {
                return (status, Vec::new());
            }
            let (mut p, ctl, _count, usc) = SUBMITTED.with(|s| s.borrow().unwrap());
            let w32 = |key: &str, v: u64| u32::try_from(v).unwrap_or_else(|_| bad(key));
            p.context_base = own[0];
            p.tilemap = own[1];
            p.heapmeta = own[2];
            p.tpc = own[3];
            p.deflake_3 = own[4];
            p.deflake_2 = own[5];
            p.deflake_1 = own[6];
            p.ta_status = own[7];
            p.fragment_status = own[8];
            p.aux_fb = own[9];
            p.cycle = own[10];
            p.record_index = own[11];
            p.ta_hardware_buffer_id = w32("own", own[12]);
            p.usc_flist_hardware_buffer_id = w32("own", own[13]);
            p.ta_timestamp_start = own[14];
            p.ta_timestamp_end = own[15];
            p.fragment_timestamp_start = own[16];
            p.fragment_timestamp_end = own[17];
            let objects = render_desc::RenderDescriptorObjects {
                record_a: obj[0], shared: obj[1], record_b: obj[2], zero: obj[3],
            };
            let meta = |key: &str, m: &[u64]| render_desc::RenderDescriptorMetadata {
                context_id: w32(key, m[0]), submission_ordinal: m[1],
                command_buffer_state_word: w32(key, m[2]), ta_hardware_buffer_id: w32(key, m[3]),
                submit_sequence: m[4],
            };
            let uta = render::M5RenderUscState {
                control: uk[0], required_bytes: usc[0], allocated_bytes: uk[1], statistics: uk[2],
            };
            let ufr = render::M5RenderUscState {
                control: uk[0], required_bytes: usc[1], allocated_bytes: uk[1], statistics: uk[2] + 0x40,
            };
            let mut graph = vec![0u8; 0x8000];
            let (ta, fragment) = graph.split_at_mut(0x4000);
            let mut r = render::build_ta_descriptor_base(&p, &ctl, objects, meta("mt", &mt), low[0],
                &mut ta[..render_desc::TA_DESCRIPTOR_SIZE]);
            if r.is_ok() {
                r = render::build_fragment_descriptor_base(&p, &ctl, objects, meta("mf", &mf), low[1],
                    &mut fragment[..render_desc::FRAGMENT_DESCRIPTOR_SIZE]);
            }
            if r.is_ok() {
                r = render::apply_usc_submission_state(ta, fragment, uta, ufr);
            }
            if r.is_err() {
                return ("ERR:Render".into(), Vec::new());
            }
            for v in overrides {
                let (offset, width) = (v[0] as usize, v[1] as usize);
                if width > 8 || offset + width > graph.len() {
                    bad("ov")
                }
                graph[offset..offset + width].copy_from_slice(&v[2].to_le_bytes()[..width]);
            }
            let mut o = graph[..render_desc::TA_DESCRIPTOR_SIZE].to_vec();
            o.extend_from_slice(&graph[0x4000..0x4000 + render_desc::FRAGMENT_DESCRIPTOR_SIZE]);
            ("OK".into(), o)
        }
        _ => bad(op),
    }
}

fn hex(bytes: &[u8]) -> String {
    if bytes.is_empty() {
        "-".into()
    } else {
        bytes.iter().map(|b| format!("{b:02x}")).collect()
    }
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() == 3 && args[1] == "--triangle-profile" {
        let (p, c) = graphics_job_excerpt::profile();
        let (mut pb, mut cb) = (Vec::new(), Vec::new());
        ser_params(&p, &mut pb);
        ser_controls(&c, &mut cb);
        std::fs::write(&args[2], format!("profile {}\ncontrols {}\n", hex(&pb), hex(&cb))).expect("output");
        return;
    }
    let text = std::fs::read_to_string(&args[1]).expect("case file");
    let mut out = std::io::BufWriter::new(std::fs::File::create(&args[2]).expect("output"));
    std::panic::set_hook(Box::new(|info| {
        let message = if let Some(s) = info.payload().downcast_ref::<&str>() {
            s.to_string()
        } else if let Some(s) = info.payload().downcast_ref::<String>() {
            s.clone()
        } else {
            String::new()
        };
        PANIC.with(|p| *p.borrow_mut() = message);
    }));
    for line in text.lines() {
        let mut parts = line.split(' ');
        let id = parts.next().unwrap();
        let op = parts.next().unwrap();
        let kv: Vec<_> = parts
            .map(|kv| {
                let (k, v) = kv.split_once('=').expect("key=value");
                (k, v, Cell::new(false))
            })
            .collect();
        let case = Case { kv };
        let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            let r = run(op, &case);
            case.finish();
            r
        }));
        let (st, bytes) = match result {
            Ok(r) => r,
            Err(_) => {
                let message = PANIC.with(|p| p.borrow().clone());
                if message.starts_with("BADCASE") {
                    (message.replace(' ', ":"), Vec::new())
                } else {
                    ("PANIC".into(), Vec::new())
                }
            }
        };
        writeln!(out, "{id} {st} {}", hex(&bytes)).unwrap();
    }
}
