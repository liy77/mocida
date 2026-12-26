//! Static mesh residency. Never retain a native mesh pointer across frames.
use super::{
    dim_prop, int_signal_prop, mesh3d_resolve_geometry, prop_bool, prop_string_value, style, Ctx,
    Element, MeshGeom, Rc, RefCell, Signal,
};
use crate::world_systems::{cell, config, in_range};
use mocida::sys::{self, UIScene3D};
use std::sync::OnceLock;

type Stream = unsafe extern "C" fn(
    *mut UIScene3D,
    i32,
    *const f32,
    i32,
    *const u32,
    i32,
    *const f32,
    i32,
) -> i32;
#[cfg(windows)]
fn stream_api() -> Option<Stream> {
    // Older installations retain the visibility fallback and their normal eager loader.
    use std::ffi::{c_char, c_void};
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn GetModuleHandleA(name: *const c_char) -> *mut c_void;
        fn GetProcAddress(module: *mut c_void, name: *const c_char) -> *mut c_void;
    }
    static API: OnceLock<Option<Stream>> = OnceLock::new();
    *API.get_or_init(|| unsafe {
        let dll = GetModuleHandleA(c"mocida.dll".as_ptr());
        if dll.is_null() {
            return None;
        }
        let p = GetProcAddress(dll, c"UIScene3D_StreamGeometry".as_ptr());
        if p.is_null() {
            return None;
        }
        Some(std::mem::transmute::<*mut c_void, Stream>(p))
    })
}
#[cfg(not(windows))]
fn stream_api() -> Option<Stream> {
    unsafe extern "C" {
        fn UIScene3D_StreamGeometry(
            scene: *mut UIScene3D,
            index: i32,
            xyz: *const f32,
            count: i32,
            ids: *const u32,
            n: i32,
            uv: *const f32,
            smooth: i32,
        ) -> i32;
    }
    Some(UIScene3D_StreamGeometry)
}

#[derive(Default)]
struct Rule {
    prefix: String,
    stream: bool,
    layer: String,
    group: String,
    echo: Option<[i32; 3]>,
    variants: Vec<String>,
}
fn rules() -> &'static [Rule] {
    static RULES: OnceLock<Vec<Rule>> = OnceLock::new();
    RULES.get_or_init(|| {
        let text = std::fs::read_to_string("data/world_meshes.tsv").unwrap_or_default();
        text.lines()
            .filter(|s| !s.starts_with('#'))
            .filter_map(|line| {
                let mut cols = line.split_whitespace();
                let prefix = cols.next()?.into();
                let stream = cols.next()? == "cell";
                let layer = cols.next()?.into();
                let group = cols.next()?.replace("-", "");
                let echo = u32::from_str_radix(cols.next()?, 16)
                    .ok()
                    .map(|v| [(v >> 16) as i32, ((v >> 8) & 255) as i32, (v & 255) as i32]);
                let variants = cols.map(str::to_owned).collect();
                Some(Rule {
                    prefix,
                    stream,
                    layer,
                    group,
                    echo,
                    variants,
                })
            })
            .collect()
    })
}

struct Slot {
    index: i32,
    shape: String,
    part: Option<String>,
    smooth: bool,
    streamed: bool,
    anchor: [f32; 2],
    resident: bool,
    failed: bool,
    lod: [f32; 2],
    layer: String,
    base: [i32; 3],
    echo: Option<[i32; 3]>,
    visible: bool,
}
pub(super) struct World {
    scene: *mut UIScene3D,
    slots: Vec<Slot>,
    size: f32,
    scale: f32,
    sanity: Option<Rc<RefCell<Signal<i32>>>>,
    table: bool,
    last: Option<([i32; 2], bool)>,
    trace: bool,
    omitted: usize,
    variants: usize,
}

impl World {
    pub fn new(ctx: &Ctx, el: &Element, scene: *mut UIScene3D) -> Self {
        let campaign = int_signal_prop(ctx, el, "campaignSanity");
        let scale = dim_prop(ctx, el, "sanityScale")
            .unwrap_or(if campaign.is_some() { 100000. } else { 100. })
            .max(1.);
        let sanity = int_signal_prop(ctx, el, "worldSanity").or(campaign);
        Self {
            scene,
            slots: vec![],
            size: dim_prop(ctx, el, "cellSize").unwrap_or(1800.).max(1.),
            table: prop_bool(el, "worldRules").unwrap_or(sanity.is_some()),
            scale,
            sanity,
            last: None,
            trace: std::env::var_os("MOCIDA_WORLD_TRACE").is_some(),
            omitted: 0,
            variants: 0,
        }
    }

    // Return the geometry plus a pending slot to finish after material binding.
    pub(super) fn resolve(
        &mut self,
        ctx: &Ctx,
        el: &Element,
        shape: &str,
        part: Option<&str>,
    ) -> Option<MeshGeom> {
        let cfg = config();
        if !(cfg.layers || cfg.pcg || cfg.partition)
            || super::find_prop(el, "visibleSignal").is_some()
        {
            return mesh3d_resolve_geometry(shape, part);
        }
        let default = Rule::default();
        let rule = if self.table {
            rules().iter().find(|r| shape.starts_with(&r.prefix))
        } else {
            None
        }
        .unwrap_or(&default);
        let stream = cfg.partition && prop_bool(el, "streamCell").unwrap_or(rule.stream);
        let group = prop_string_value(ctx, el, "pcgGroup").unwrap_or_else(|| rule.group.clone());
        let layer = prop_string_value(ctx, el, "worldLayer").unwrap_or_else(|| rule.layer.clone());
        let echo = style::color_prop(el, "echoColor")
            .map(|c| [c.r as i32, c.g as i32, c.b as i32])
            .or(rule.echo);
        let anchor = [("lodX", "x"), ("lodZ", "z")].map(|(l, p)| {
            dim_prop(ctx, el, l)
                .or_else(|| dim_prop(ctx, el, p))
                .unwrap_or(0.)
        });
        let mut shape = shape.to_string();
        if cfg.pcg && !group.is_empty() {
            let roll = cfg.roll(&group, anchor[0], anchor[1]);
            if !rule.variants.is_empty() {
                let prefix = &rule.variants[roll as usize % rule.variants.len()];
                shape = shape.replacen(&rule.prefix, prefix, 1);
                self.variants += 1;
            } else if roll % 100 >= cfg.density as u32 {
                self.omitted += 1;
                return None;
            }
        }
        if !stream && echo.is_none() && !matches!(layer.as_str(), "real" | "echo") {
            return mesh3d_resolve_geometry(&shape, part);
        }
        let lazy = stream && stream_api().is_some();
        let geom = if lazy {
            // Reserve one stable index. Replace before first draw.
            MeshGeom {
                positions: vec![0.; 9],
                indices: vec![],
                uvs: vec![],
                color: None,
            }
        } else {
            mesh3d_resolve_geometry(&shape, part)?
        };
        self.slots.push(Slot {
            index: unsafe { sys::UIScene3D_MeshCount(self.scene) },
            shape,
            part: part.map(str::to_owned),
            smooth: prop_bool(el, "smoothShading").unwrap_or(false),
            streamed: stream,
            anchor,
            resident: !lazy,
            failed: false,
            lod: [
                dim_prop(ctx, el, "lodMin").unwrap_or(0.),
                dim_prop(ctx, el, "lodMax").unwrap_or(f32::INFINITY),
            ],
            layer,
            base: [0; 3],
            echo,
            visible: prop_bool(el, "visible").unwrap_or(true),
        });
        Some(geom)
    }

    pub fn mount(mut self, ctx: &mut Ctx) {
        if self.slots.is_empty() && !self.trace {
            return;
        }
        for slot in &mut self.slots {
            if let Some(m) = unsafe { sys::UIScene3D_MeshAt(self.scene, slot.index).as_ref() } {
                slot.base = [m.color.r, m.color.g, m.color.b];
            }
        }
        self.update();
        ctx.reactive.worlds.push(RefCell::new(self));
    }

    pub fn update(&mut self) {
        let Some(cam) = (unsafe { sys::UIScene3D_Camera(self.scene).as_ref() }) else {
            return;
        };
        let cfg = config();
        let sanity = self
            .sanity
            .as_ref()
            .map_or(100., |v| v.borrow().get() as f32 * 100. / self.scale);
        let echo = cfg.hallucination(sanity, self.last.is_some_and(|(_, h)| h));
        let here = cell(cam.x, cam.z, self.size);
        let changed = self.last != Some((here, echo));
        let (mut loads, mut drops, mut shown) = (0, 0, 0);
        for slot in &mut self.slots {
            if slot.failed {
                continue;
            }
            let [x, z] = slot.anchor;
            let want = (!slot.streamed || in_range(here, cell(x, z, self.size), cfg.radius))
                && match slot.layer.as_str() {
                    "real" => !echo,
                    "echo" => echo,
                    _ => true,
                };
            if changed && slot.streamed && (slot.resident != want || self.last.is_none()) {
                if let Some(api) = stream_api() {
                    let mut ptr = std::ptr::null();
                    let mut uv = std::ptr::null();
                    let mut ids = std::ptr::null();
                    let (mut count, mut n) = (0, 0);
                    let geometry;
                    if want {
                        geometry = mesh3d_resolve_geometry(&slot.shape, slot.part.as_deref());
                        let Some(g) = geometry.as_ref() else {
                            slot.failed = true;
                            eprintln!("[world] missing {}", slot.shape);
                            continue;
                        };
                        count = (g.positions.len() / 3) as i32;
                        n = g.indices.len() as i32;
                        ptr = g.positions.as_ptr();
                        ids = g.indices.as_ptr();
                        if g.uvs.len() == count as usize * 2 {
                            uv = g.uvs.as_ptr()
                        }
                    }
                    if unsafe {
                        api(
                            self.scene,
                            slot.index,
                            ptr,
                            count,
                            ids,
                            n,
                            uv,
                            slot.smooth as i32,
                        )
                    } == 0
                    {
                        eprintln!("[world] failed to stream {}", slot.shape);
                        slot.failed = true;
                        continue;
                    }
                    if want {
                        loads += 1
                    } else if slot.resident {
                        drops += 1
                    }
                    slot.resident = want;
                }
            }
            let Some(m) = (unsafe { sys::UIScene3D_MeshAt(self.scene, slot.index).as_mut() })
            else {
                continue;
            };
            let distance = (cam.x - x).hypot(cam.z - z);
            m.visible = (slot.visible
                && want
                && slot.resident
                && distance >= slot.lod[0]
                && distance < slot.lod[1]) as i32;
            shown += m.visible;
            if changed {
                let [r, g, b] = if echo {
                    slot.echo.unwrap_or(slot.base)
                } else {
                    slot.base
                };
                m.color.r = r;
                m.color.g = g;
                m.color.b = b;
            }
        }
        if changed && self.trace {
            eprintln!("[world] cell={here:?} echo={echo} sanity={sanity:.1} slots={} shown={shown} loaded={loads} released={drops} omitted={} variants={} seed={}", self.slots.len(),self.omitted,self.variants,cfg.seed);
        }
        self.last = Some((here, echo));
    }
}
