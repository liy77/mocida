use super::*;
use crate::glb::animation::Clip;
use std::{ffi::CString, time::Instant};

#[derive(Default)]
pub(super) struct Pass {
    pub vertex: Option<CString>,
    pub fragment: Option<CString>,
}
pub(in crate::native) fn shader_path(path: &str, browser: bool) -> Result<String, String> {
    if path.contains(['\\', '%', '?', '#']) {
        return Err("invalid shader path".into());
    }
    let stem = path
        .strip_suffix(".wgsl")
        .or_else(|| path.strip_suffix(".hlsl"))
        .ok_or("ShaderPass expects a local .wgsl or .hlsl path")?;
    Ok(format!("{stem}.{}", if browser { "wgsl" } else { "hlsl" }))
}
impl Pass {
    pub fn parse(root: &Element, name: &str, assets: &Assets) -> Result<Self, String> {
        let mut pass = None;
        for node in &root.children {
            let Node::Element(e) = node else { continue };
            if e.name != "ShaderPass" {
                continue;
            }
            only(e, &["name", "vertex", "vert", "fragment", "frag"])?;
            let id = e
                .positional
                .as_ref()
                .and_then(static_text)
                .or_else(|| token(e, "name"))
                .ok_or("ShaderPass needs a name")?;
            if id != name {
                continue;
            }
            if pass.is_some() || !e.children.is_empty() {
                return Err("duplicate or nested ShaderPass".into());
            }
            let stage = |long, short| -> Result<Option<CString>, String> {
                let key = if find_prop(e, long).is_some() {
                    long
                } else {
                    short
                };
                if find_prop(e, key).is_none() {
                    return Ok(None);
                }
                let value = token(e, key).ok_or("shader source must be a literal path")?;
                let path = shader_path(&value, assets.browser)?;
                let file = assets.resolve_scene_asset(
                    &path,
                    if assets.browser { "wgsl" } else { "hlsl" },
                    65536,
                )?;
                let src = std::fs::read_to_string(file).map_err(|_| "shader must be UTF-8")?;
                Ok(Some(CString::new(src).map_err(|_| "NUL in shader")?))
            };
            let shader = Pass {
                vertex: stage("vertex", "vert")?,
                fragment: stage("fragment", "frag")?,
            };
            if shader.vertex.is_none() && shader.fragment.is_none() {
                return Err("empty ShaderPass".into());
            }
            pass = Some(shader);
        }
        match pass {
            Some(pass) => Ok(pass),
            None if matches!(name, "hd2d" | "unlit" | "lit_sprite") => Ok(Self::default()),
            None => Err(format!("unknown Scene3D shader {name}")),
        }
    }
}

pub(super) struct Motion {
    clip: Clip,
    morph: Option<(usize, Rc<Cell<f32>>)>,
    offset: usize,
    transform: [[f32; 4]; 3],
    time: Option<Rc<Cell<f32>>>,
    speed: f32,
    repeat: bool,
    last: Option<f32>,
    playing: Option<Rc<Cell<f32>>>,
    elapsed: f32,
    running: bool,
}
#[derive(Default)]
pub(super) struct Timeline {
    pub bindings: Vec<(String, Rc<Cell<f32>>)>,
    motions: Vec<Motion>,
    stamp: Option<Instant>,
    lighting: Option<(lighting::Light, Vec<lighting::Span>, Vec<Vertex>, Vec<u32>)>,
    pub version: u32,
}
impl Timeline {
    pub fn playing(&self) -> bool {
        self.motions.iter().any(|m| {
            m.time.is_none() && m.speed != 0. && m.playing.as_ref().is_none_or(|s| s.get() != 0.)
        })
    }
    pub fn active(&self) -> bool {
        !self.motions.is_empty()
    }
    pub fn attach(
        &mut self,
        clip: Clip,
        el: &Element,
        offset: usize,
        transform: [[f32; 4]; 3],
        env: &Env,
    ) -> Result<(), String> {
        let mut input = |key: &str| -> Result<Option<Rc<Cell<f32>>>, String> {
            let Some(p) = find_prop(el, key) else {
                return Ok(None);
            };
            if let PropValue::Expr(e) = &p.value {
                if let ExprKind::Ident(n) = &e.kind {
                    let value = env
                        .get(n)
                        .and_then(|s| s.parse::<i32>().ok())
                        .ok_or("clip input requires numeric signal")?;
                    let cell = Rc::new(Cell::new(value as f32));
                    self.bindings.push((n.clone(), cell.clone()));
                    return Ok(Some(cell));
                }
            }
            let v = if let Some(b) = style::bool_prop(el, key) {
                i32::from(b) as f32
            } else {
                number(el, key, 0., 86400000.)?
            };
            Ok(Some(Rc::new(Cell::new(v))))
        };
        let time = input(if find_prop(el, "time").is_some() {
            "time"
        } else {
            "animTime"
        })?;
        let playing = input("playing")?;
        let morph = if let Some(signal) = input("morphSignal")? {
            let target = number(el, "morphIndex", 0., 63.)?;
            if target < 0. || target.fract() != 0. || !clip.has_morph(target as usize) {
                return Err("invalid morphIndex".into());
            }
            Some((target as usize, signal))
        } else {
            None
        };
        let time = if morph.is_some()
            && find_prop(el, "clip").is_none()
            && find_prop(el, "anim").is_none()
        {
            Some(Rc::new(Cell::new(0.)))
        } else {
            time
        };
        self.motions.push(Motion {
            morph,
            clip,
            offset,
            transform,
            time: time.clone(),
            playing,
            speed: number(el, "speed", 1., 100.)?,
            repeat: style::bool_prop(el, "repeat")
                .or_else(|| style::bool_prop(el, "loop"))
                .unwrap_or(time.is_none()),
            last: None,
            elapsed: 0.,
            running: false,
        });
        Ok(())
    }
}
impl Scene {
    pub(in crate::native) fn moving(&self) -> bool {
        self.timeline.playing()
    }
    pub(in crate::native) fn dynamic(&self) -> bool {
        self.timeline.active()
    }
    pub(super) fn light_motion(&mut self, light: lighting::Light, spans: Vec<lighting::Span>) {
        self.timeline.lighting = Some((light, spans, self.vertices.clone(), self.indices.clone()));
    }
    pub(in crate::native) fn advance(&mut self) -> Result<(), String> {
        let tl = &mut self.timeline;
        if !tl.active() && !self.fx.enabled {
            return Ok(());
        }
        let now = Instant::now();
        let dt = tl
            .stamp
            .replace(now)
            .map_or(0., |t| now.duration_since(t).as_secs_f32());
        let mut dirty = false;
        for motion in &mut tl.motions {
            let running = motion.playing.as_ref().is_none_or(|s| s.get() != 0.);
            if running && motion.running {
                motion.elapsed += dt * motion.speed;
            }
            motion.running = running;
            let seconds = motion
                .time
                .as_ref()
                .map_or(motion.elapsed, |v| v.get() * 0.001);
            if let Some((index, signal)) = &motion.morph {
                let value = Some((*index, (signal.get() / 100.).clamp(-10., 10.)));
                if motion.clip.override_weight != value {
                    motion.clip.override_weight = value;
                    dirty = true;
                }
            }
            if motion.last != Some(seconds) {
                dirty = true;
                motion.last = Some(seconds);
            }
        }
        if dirty {
            if let Some((_, _, base, faces)) = &tl.lighting {
                self.fx.unsettle();
                self.vertices.clone_from(base);
                self.indices.clone_from(faces);
            }
            for m in &mut tl.motions {
                let mut i = m.offset;
                let t = m.transform;
                let vertices = &mut self.vertices;
                m.clip.pose(m.last.unwrap(), m.repeat, |[x, y, z]| {
                    vertices[i].xyz = t.map(|[a, b, c, d]| a * x + b * y + c * z + d);
                    i += 1;
                });
            }
            if self
                .vertices
                .iter()
                .flat_map(|v| v.xyz)
                .any(|n| !n.is_finite() || n.abs() > 1e8)
            {
                return Err("invalid animated pose".into());
            }
            if let Some((light, spans, ..)) = &tl.lighting {
                light.bake(
                    &mut self.vertices,
                    &mut self.indices,
                    spans,
                    self.camera.get().y,
                )?;
                if self.vertices.len() > MAX_SCENE_VERTICES {
                    return Err("animated shadow budget exceeded".into());
                }
            }
        }
        let changed = self.fx.update(
            self.camera.get(),
            &mut self.vertices,
            &mut self.indices,
            dirty,
        )?;
        if !dirty && !changed {
            return Ok(());
        }
        self.last_frame = None;
        tl.version = tl.version.wrapping_add(1);
        #[cfg(feature = "native-scene3d")]
        if !self.context.is_null()
            && (unsafe { UINative3D_UpdateGeometry(self.context, &self.mesh()) } == 0
                || !self.send_effects(self.context))
        {
            return Err(driver_error());
        }
        Ok(())
    }
}
