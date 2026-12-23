// SPDX-License-Identifier: MIT
//! Differential reference engine. run.py extracts the seven unchanged public
//! Linux files (hash-pinned, `git show e50ba38b:drivers/gpu/drm/asahi/m5/*`)
//! into ./m5/ next to this file; they are compiled as `crate::m5::*` with no
//! edit and no shim (render.rs's `use crate::m5::render_desc` resolves as in
//! the kernel). This driver only parses cases and serializes results.
#![allow(dead_code, unused_imports, unused_variables, unused_mut, unused_parens)]

pub(crate) mod m5 {
    pub(crate) mod channel;
    pub(crate) mod completion;
    pub(crate) mod render;
    pub(crate) mod render_desc;
    pub(crate) mod render_target;
    pub(crate) mod sksm;
    pub(crate) mod submission;
}

use m5::channel::*;
use m5::completion::*;
use m5::render::{self, M5RenderControls, M5RenderStageControls, M5RenderUscState};
use m5::render_desc::{
    self, G17pFragmentRegisters, G17pRenderParameters, RegisterWrite, RenderDescriptorMetadata,
    RenderDescriptorObjects,
};
use m5::render_target::{self, M5RenderTargetLayout};
use m5::sksm::*;
use m5::submission::*;
use std::cell::{Cell, RefCell};
use std::fmt::Debug;
use std::io::Write;

thread_local! { static PANIC: RefCell<String> = RefCell::new(String::new()); }

struct Case<'a> {
    kv: Vec<(&'a str, &'a str, Cell<bool>)>,
}

fn bad(key: &str) -> ! {
    panic!("BADCASE {key}")
}

fn hexv(key: &str, s: &str) -> u64 {
    u64::from_str_radix(s, 16).unwrap_or_else(|_| bad(key))
}

trait Field: Sized {
    fn from_case(key: &str, v: u64) -> Self;
    fn le(&self) -> Vec<u8>;
}
macro_rules! int_field {
    ($($t:ty),*) => {$(
        impl Field for $t {
            fn from_case(key: &str, v: u64) -> Self { <$t>::try_from(v).unwrap_or_else(|_| bad(key)) }
            fn le(&self) -> Vec<u8> { self.to_le_bytes().to_vec() }
        }
    )*};
}
int_field!(u8, u16, u32, u64);
impl Field for bool {
    fn from_case(key: &str, v: u64) -> Self {
        match v {
            0 => false,
            1 => true,
            _ => bad(key),
        }
    }
    fn le(&self) -> Vec<u8> {
        vec![*self as u8]
    }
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
    fn get<T: Field>(&self, key: &str) -> T {
        T::from_case(key, hexv(key, self.raw(key)))
    }
    /// `-` is None/empty; otherwise `a:b,c:d` with `fields` values per entry.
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
    fn tuple(&self, key: &str, fields: usize) -> Option<Vec<u64>> {
        let mut l = self.list(key, fields);
        match l.len() {
            0 => None,
            1 => l.pop(),
            _ => bad(key),
        }
    }
    fn finish(&self) {
        for (k, _, used) in &self.kv {
            if !used.get() {
                bad(k)
            }
        }
    }
}

fn t<T: TryFrom<u64>>(key: &str, v: u64) -> T {
    T::try_from(v).unwrap_or_else(|_| bad(key))
}

macro_rules! render_parameters {
    ($($f:ident : $t:ty),* $(,)?) => {
        /// Exhaustive literal: a field-set change in the pinned source fails the build.
        fn params(c: &Case) -> G17pRenderParameters {
            G17pRenderParameters { $($f: c.get::<$t>(concat!("p.", stringify!($f)))),* }
        }
        fn serialize_params(p: &G17pRenderParameters) -> Vec<u8> {
            let mut out = Vec::new();
            $(out.extend_from_slice(&Field::le(&p.$f));)*
            out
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

fn stage(c: &Case, prefix: &str) -> M5RenderStageControls {
    M5RenderStageControls {
        resource_flags: c.get(&format!("c.{prefix}.resource_flags")),
        resource_control: c.get(&format!("c.{prefix}.resource_control")),
        ptc_max: c.get(&format!("c.{prefix}.ptc_max")),
        work_key: c.get(&format!("c.{prefix}.work_key")),
    }
}

fn controls(c: &Case) -> M5RenderControls {
    M5RenderControls {
        ta: stage(c, "ta"),
        fragment: stage(c, "fragment"),
        ta_tile_control: c.get("c.ta_tile_control"),
        ta_dispatch_control: c.get("c.ta_dispatch_control"),
        fragment_raster_control: c.get("c.fragment_raster_control"),
        fragment_tile_flags: c.get("c.fragment_tile_flags"),
        store_pipeline_2_bind: c.get("c.store_pipeline_2_bind"),
        store_pipeline_2: c.get("c.store_pipeline_2"),
        partial_store_pipeline_2_bind: c.get("c.partial_store_pipeline_2_bind"),
        partial_store_pipeline_2: c.get("c.partial_store_pipeline_2"),
        partial_tile_flags: c.get("c.partial_tile_flags"),
    }
}

fn objects(c: &Case) -> RenderDescriptorObjects {
    RenderDescriptorObjects {
        record_a: c.get("o.record_a"),
        shared: c.get("o.shared"),
        record_b: c.get("o.record_b"),
        zero: c.get("o.zero"),
    }
}

fn metadata(c: &Case, prefix: &str) -> RenderDescriptorMetadata {
    RenderDescriptorMetadata {
        context_id: c.get(&format!("{prefix}.context_id")),
        submission_ordinal: c.get(&format!("{prefix}.submission_ordinal")),
        command_buffer_state_word: c.get(&format!("{prefix}.command_buffer_state_word")),
        ta_hardware_buffer_id: c.get(&format!("{prefix}.ta_hardware_buffer_id")),
        submit_sequence: c.get(&format!("{prefix}.submit_sequence")),
    }
}

fn usc(c: &Case, prefix: &str) -> M5RenderUscState {
    M5RenderUscState {
        control: c.get(&format!("u.{prefix}.control")),
        required_bytes: c.get(&format!("u.{prefix}.required_bytes")),
        allocated_bytes: c.get(&format!("u.{prefix}.allocated_bytes")),
        statistics: c.get(&format!("u.{prefix}.statistics")),
    }
}

fn registers(c: &Case, key: &str) -> Vec<RegisterWrite> {
    c.list(key, 2)
        .into_iter()
        .map(|v| RegisterWrite { number: t(key, v[0]), value: v[1] })
        .collect()
}

fn channel(c: &Case) -> M5ChannelConfig {
    M5ChannelConfig {
        ring_low: c.get("ch.ring_low"),
        ring_high: c.get("ch.ring_high"),
        queue_id: c.get("ch.queue_id"),
        priority: c.get("ch.priority"),
        install_queue: c.get("ch.install_queue"),
        gpu_context: c.get("ch.gpu_context"),
        event: c.tuple("ch.event", 3).map(|v| M5ChannelEvent {
            address: v[0],
            timestamp: v[1],
            index: t("ch.event", v[2]),
        }),
        channel_control: c.get("ch.channel_control"),
        update_scheduler: c.get("ch.update_scheduler"),
        scheduler_index: c.get("ch.scheduler_index"),
        channel_stamp_index: c.get("ch.channel_stamp_index"),
        update_context: c.get("ch.update_context"),
        owner_context: c.get("ch.owner_context"),
        extended_command: c.get("ch.extended_command"),
    }
}

fn pattern(n: usize) -> Vec<u8> {
    (0..n).map(|i| ((i * 31 + 7) & 0xff) as u8).collect()
}

fn reg_bytes(r: &[RegisterWrite]) -> Vec<u8> {
    let mut out = Vec::new();
    for w in r {
        out.extend_from_slice(&w.number.to_le_bytes());
        out.extend_from_slice(&w.value.to_le_bytes());
    }
    out
}

type Out = (String, Vec<u8>);

fn ok(bytes: Vec<u8>) -> Out {
    ("OK".into(), bytes)
}

fn status<E: Debug>(r: &Result<(), E>) -> String {
    match r {
        Ok(()) => "OK".into(),
        Err(e) => format!("ERR:{e:?}"),
    }
}

fn result<T, E: Debug>(r: Result<T, E>, f: impl FnOnce(T) -> Vec<u8>) -> Out {
    match r {
        Ok(v) => ok(f(v)),
        Err(e) => (format!("ERR:{e:?}"), Vec::new()),
    }
}

fn u64s(v: &[u64]) -> Vec<u8> {
    v.iter().flat_map(|x| x.to_le_bytes()).collect()
}

fn pair(c: &Case, key: &str) -> [u64; 2] {
    let v = c.tuple(key, 2).unwrap_or_else(|| bad(key));
    [v[0], v[1]]
}

fn run(op: &str, c: &Case) -> Out {
    match op {
        "constants" => {
            let s = G17pRenderParameters::source_rsrc8();
            ok(u64s(&[
                render_desc::TA_DESCRIPTOR_SIZE as u64,
                render_desc::FRAGMENT_DESCRIPTOR_SIZE as u64,
                render_desc::G17P_EOT_RESOURCE_SPEC,
                render_desc::G17P_LOAD_RESOURCE_SPEC,
                render_desc::G17P_SOURCE_BG_PIPELINE,
                render_desc::G17P_SOURCE_EOT_PIPELINE,
                render_desc::build_ta_registers(&s).unwrap().len() as u64,
                render_desc::build_fragment_registers(&s).unwrap().len() as u64,
                render_desc::partial_store_registers(&s).len() as u64,
                render_desc::partial_resume_registers(&s).len() as u64,
                render_desc::partial_load_registers(&s).len() as u64,
                render::TA_REGISTER_COUNT as u64,
                render::FRAGMENT_REGISTER_COUNT as u64,
                render_target::PAGE_BYTES as u64,
                render_target::AUX_BYTES as u64,
                M5_CHANNEL_CONFIG_BYTES as u64,
                M5_SKSM_ENTRY_BYTES as u64,
                M5_SKSM_ENTRY_COUNT as u64,
                M5DataMaster::Tiling as u64,
                M5DataMaster::Fragment as u64,
                M5DataMaster::Compute as u64,
                M5_25G76_CHANNEL_STATE_RESET_SIZE as u64,
                MAX_GRAPHICS_GENERATION as u64,
                GRAPHICS_POINTER_COUNT as u64,
            ]))
        }
        "source_rsrc8" => ok(serialize_params(&G17pRenderParameters::source_rsrc8())),
        "g17p_ta_regs" => result(render_desc::build_ta_registers(&params(c)), |r| reg_bytes(&r)),
        "g17p_frag_regs" => {
            result(render_desc::build_fragment_registers(&params(c)), |r| reg_bytes(&r))
        }
        "g17p_partial_store" => ok(reg_bytes(&render_desc::partial_store_registers(&params(c)))),
        "g17p_partial_resume" => ok(reg_bytes(&render_desc::partial_resume_registers(&params(c)))),
        "g17p_partial_load" => ok(reg_bytes(&render_desc::partial_load_registers(&params(c)))),
        "g17p_ta_desc" => {
            let regs = registers(c, "regs");
            let mut raw = pattern(c.get::<u64>("raw_len") as usize);
            let r = render_desc::build_ta_descriptor_base(
                &params(c), objects(c), metadata(c, "m"), &regs, &mut raw);
            (status(&r), raw)
        }
        "g17p_frag_desc" => {
            let (main, store) = (registers(c, "regs.main"), registers(c, "regs.store"));
            let (resume, load) = (registers(c, "regs.resume"), registers(c, "regs.load"));
            let mut raw = pattern(c.get::<u64>("raw_len") as usize);
            let r = render_desc::build_fragment_descriptor_base(
                &params(c), objects(c), metadata(c, "m"),
                G17pFragmentRegisters { main: &main, store: &store, resume: &resume, load: &load },
                &mut raw);
            (status(&r), raw)
        }
        "m5_ta_regs" => result(render::build_ta_registers(&params(c), &controls(c)), |r| reg_bytes(&r)),
        "m5_frag_regs" => {
            result(render::build_fragment_registers(&params(c), &controls(c)), |r| reg_bytes(&r))
        }
        "m5_partial_store" => {
            result(render::build_partial_store_registers(&params(c), &controls(c)), |r| reg_bytes(&r))
        }
        "m5_partial_resume" => {
            result(render::build_partial_resume_registers(&params(c), &controls(c)), |r| reg_bytes(&r))
        }
        "m5_partial_load" => {
            result(render::build_partial_load_registers(&params(c), &controls(c)), |r| reg_bytes(&r))
        }
        "m5_ta_desc" | "m5_frag_desc" => {
            let mut raw = pattern(c.get::<u64>("raw_len") as usize);
            let (p, ctl, o, m, low) = (params(c), controls(c), objects(c), metadata(c, "m"), c.get("low"));
            let r = if op == "m5_ta_desc" {
                render::build_ta_descriptor_base(&p, &ctl, o, m, low, &mut raw)
            } else {
                render::build_fragment_descriptor_base(&p, &ctl, o, m, low, &mut raw)
            };
            (status(&r), raw)
        }
        "m5_usc" => {
            let mut ta = pattern(c.get::<u64>("ta_len") as usize);
            let mut fragment = pattern(c.get::<u64>("fragment_len") as usize);
            let r = render::apply_usc_submission_state(&mut ta, &mut fragment, usc(c, "ta"), usc(c, "fragment"));
            ta.extend_from_slice(&fragment);
            (status(&r), ta)
        }
        "job" => {
            // graphics_job.rs encode_descriptors over graph[0..0x8000], then the
            // case's job overrides (test input transcribed by cases.py).
            let mut graph = vec![0u8; 0x8000];
            let (p, ctl, o) = (params(c), controls(c), objects(c));
            let (mt, mf) = (metadata(c, "mt"), metadata(c, "mf"));
            let (ta_low, fragment_low) = (c.get("ta_low"), c.get("fragment_low"));
            let (uta, ufr) = (usc(c, "ta"), usc(c, "fragment"));
            let overrides = c.list("ov", 3);
            let (ta, fragment) = graph.split_at_mut(0x4000);
            let mut r = render::build_ta_descriptor_base(
                &p, &ctl, o, mt, ta_low, &mut ta[..render_desc::TA_DESCRIPTOR_SIZE]);
            if r.is_ok() {
                r = render::build_fragment_descriptor_base(&p, &ctl, o, mf, fragment_low,
                    &mut fragment[..render_desc::FRAGMENT_DESCRIPTOR_SIZE]);
            }
            if r.is_ok() {
                r = render::apply_usc_submission_state(ta, fragment, uta, ufr);
            }
            if r.is_ok() {
                for v in overrides {
                    let (offset, width) = (v[0] as usize, v[1] as usize);
                    graph[offset..offset + width].copy_from_slice(&v[2].to_le_bytes()[..width]);
                }
            }
            (status(&r), graph)
        }
        "metrics_record" => result(render::parameter_buffer_metrics_record(c.get("scene_metrics")),
                                   |v| v.to_le_bytes().to_vec()),
        "pb_descriptor" => result(
            render::initial_parameter_buffer_descriptor(c.get("page_list"), c.get("page_count")),
            |d| d.iter().flat_map(|x| x.to_le_bytes()).collect()),
        "target_layout" => match M5RenderTargetLayout::new(
            c.get("width"), c.get("height"), c.get("layers"), c.get("utile_width"),
            c.get("utile_height"), c.get("clusters")) {
            Some(l) => ok(u64s(&[l.tilemap_bytes as u64, l.heapmeta_offset as u64,
                                 l.heapmeta_bytes as u64, l.target_bytes as u64,
                                 l.tpc_bytes as u64])),
            None => ("NONE".into(), Vec::new()),
        },
        "deflake" => {
            let mut page = pattern(c.get::<u64>("page_len") as usize);
            let r = render_target::initialize_deflake(&mut page, c.get("width"), c.get("height"));
            (if r.is_some() { "OK".into() } else { "NONE".into() }, page)
        }
        "channel_config" => result(encode_m5_channel_config(channel(c)), |b| b.to_vec()),
        "channel_config_for" => {
            let gsu = c.tuple("gpu_state_update", 1).map(|v| v[0]);
            let pb = c.tuple("pb", 4).map(|v| M5ParameterBufferEvent {
                address: v[0], timestamp: v[1],
                hardware_buffer_id: t("pb", v[2]), manager_id: t("pb", v[3]),
            });
            result(encode_m5_channel_config_for(channel(c), c.get("data_master"),
                                                c.get("channel_data_master"), gsu, pb),
                   |b| b.to_vec())
        }
        "sksm_entry" => {
            let barriers: Vec<M5SksmDependency> = c.list("barriers", 3).into_iter()
                .map(|v| M5SksmDependency { queue_id: t("barriers", v[0]), stamp: v[1],
                                            kind: t("barriers", v[2]) })
                .collect();
            let rce_list = c.list("rce", 2);
            if rce_list.len() != 4 { bad("rce") }
            let rce: [M5SksmRce; 4] = core::array::from_fn(|i| M5SksmRce {
                address: rce_list[i][0], tag: t("rce", rce_list[i][1]) });
            let masks = c.tuple("event_mask", 4).unwrap_or_else(|| bad("event_mask"));
            let queue = M5SksmQueue {
                id: c.get("q.id"), priority: c.get("q.priority"),
                current_stamp: c.get("q.current_stamp"), submitted: c.get("q.submitted"),
                previous_stamp: c.tuple("q.previous_stamp", 1).map(|v| v[0]),
            };
            let operands = M5SksmOperands {
                barriers: &barriers,
                first_predecessor: c.get("first_predecessor"),
                implicit_dependency_type: c.get("implicit_dependency_type"),
                mcache: c.tuple("mcache", 3).map(|v| M5SksmMcache {
                    address: v[0], index: t("mcache", v[1]), count: t("mcache", v[2]) }),
                flag_bit1: c.get("flag_bit1"),
                flag_bit61: c.get("flag_bit61"),
                flag_bit63: c.get("flag_bit63"),
                payload: pair(c, "payload"),
                qos_byte_32: c.get("qos_byte_32"),
                qos_class_40: c.get("qos_class_40"),
                qos_word_48: c.get("qos_word_48"),
                event_mask: [masks[0], masks[1], masks[2], masks[3]],
                rce_kind: c.get("rce_kind"),
                rce,
                auxiliary: c.get("auxiliary"),
            };
            result(prepare_m5_sksm_entry(queue, operands), |e| {
                let mut out = e.bytes.to_vec();
                let q = e.queue_after;
                out.extend_from_slice(&e.offset.to_le_bytes());
                out.push(q.id);
                out.push(q.priority);
                out.extend_from_slice(&q.current_stamp.to_le_bytes());
                out.extend_from_slice(&q.submitted.to_le_bytes());
                out.push(q.previous_stamp.is_some() as u8);
                out.extend_from_slice(&q.previous_stamp.unwrap_or(0).to_le_bytes());
                out
            })
        }
        "add_kicks" => result(encode_m5_sksm_add_kicks(c.get("queue_id"), c.get("priority"),
                                                       c.get("first_stamp"), c.get("count")),
                              |b| b.to_vec()),
        "add_kicks_for" => {
            let dm = match c.get::<u64>("dm") {
                0 => M5DataMaster::Tiling,
                1 => M5DataMaster::Fragment,
                2 => M5DataMaster::Compute,
                _ => bad("dm"),
            };
            result(encode_m5_sksm_add_kicks_for(dm, c.get("queue_id"), c.get("priority"),
                                                c.get("first_stamp"), c.get("count")),
                   |b| b.to_vec())
        }
        "state_reset" => ok(encode_m5_25g76_channel_state_reset(M5ChannelStateResetValues {
            uncached_state: c.get("uncached_state"),
            command_pointer_ring: c.get("command_pointer_ring"),
            gpu_va_10: c.get("gpu_va_10"),
            word_48: c.get("word_48"),
            gpu_va_9c: c.get("gpu_va_9c"),
        }).to_vec()),
        "pointer_head" => ok(graphics_pointer_head(c.get("generation")).to_le_bytes().to_vec()),
        "pair_complete" => {
            let s = pair(c, "g.signalled");
            let st = pair(c, "g.stamps");
            let g = M5GraphicsCompletion {
                submitted: c.get("g.submitted"), completed: c.get("g.completed"),
                linked: c.get("g.linked"), list: pair(c, "g.list"),
                stamps: [t("g.stamps", st[0]), t("g.stamps", st[1])],
                signalled: (s[0] as u128) | ((s[1] as u128) << 64),
            };
            ok(vec![g.pair_complete_at(c.get("list_address"), c.get("stamp")) as u8])
        }
        "compute_complete" => {
            let s = pair(c, "cc.signalled");
            let cc = M5ComputeCompletion {
                submitted: c.get("cc.submitted"), completed: c.get("cc.completed"),
                linked: c.get("cc.linked"), list: pair(c, "cc.list"), stamp: c.get("cc.stamp"),
                signalled: (s[0] as u128) | ((s[1] as u128) << 64),
            };
            ok(vec![cc.complete_at(c.get("list_address"), c.get("queue_id"), c.get("stamp")) as u8])
        }
        _ => bad(op),
    }
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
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
        let hex: String = if bytes.is_empty() {
            "-".into()
        } else {
            bytes.iter().map(|b| format!("{b:02x}")).collect()
        };
        writeln!(out, "{id} {st} {hex}").unwrap();
    }
}
