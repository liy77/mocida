//! Signal- or clock-driven CPU poses; GPU uploads remain on the UI thread.
use super::{
    lighting, native_gltf, number, token, Draw, Element, Env, Expr, ExprKind, PropValue, Vertex,
};
use crate::find_prop;
use std::{cell::Cell, collections::HashSet, ops::Range, rc::Rc};

pub(super) type Clocks = Vec<(String, Rc<Cell<u32>>)>;
pub(super) fn update(clocks: &Clocks, name: &str, env: &Env) {
    for (signal, clock) in clocks {
        if signal == name {
            if let Some(ms) = env
                .get(name)
                .and_then(|s| s.parse::<u32>().ok())
                .filter(|ms| *ms <= 86_400_000)
            {
                clock.set(ms);
            }
        }
    }
}
pub(super) fn requested(el: &Element) -> bool {
    ["clip", "timeMs", "looping", "play"]
        .iter()
        .any(|key| find_prop(el, key).is_some())
}
pub(super) struct Animated {
    pub model: native_gltf::Model,
    pub pose: Vec<Vec<[f32; 3]>>,
    pub play: bool,
    pub parts: Vec<(usize, Range<usize>, usize)>,
    clip: String,
    clock: Rc<Cell<u32>>,
    duration: f32,
    looping: bool,
    transform: Box<dyn Fn([f32; 3]) -> [f32; 3]>,
    last: f32,
}
impl Animated {
    pub fn new(
        model: native_gltf::Model,
        el: &Element,
        env: &Env,
        integers: &HashSet<String>,
        clocks: &mut Clocks,
        transform: impl Fn([f32; 3]) -> [f32; 3] + 'static,
    ) -> Result<Self, String> {
        let clip = if find_prop(el, "clip").is_some() {
            token(el, "clip").ok_or("Mesh3D: clip needs a literal animation name")?
        } else {
            String::new()
        };
        let duration = model.clip_duration(&clip)?;
        if !(duration.is_finite() && duration > 0.) {
            return Err("native skeletal animation needs a nonzero clip duration".into());
        }
        let looping = lighting::flag(el, "looping", false)?;
        let play = lighting::flag(el, "play", false)?;
        let mut binding = None;
        let start = match find_prop(el, "timeMs").map(|p| &p.value) {
            Some(PropValue::Expr(Expr {
                kind: ExprKind::Ident(signal),
                ..
            })) => {
                if play || !integers.contains(signal) {
                    return Err("Mesh3D: timeMs needs an integer signal and cannot be combined with play: true".into());
                }
                binding = Some(signal.clone());
                env.get(signal)
                    .and_then(|s| s.parse::<u32>().ok())
                    .filter(|ms| *ms <= 86_400_000)
                    .ok_or("Mesh3D: timeMs must be in 0..=86400000")?
            }
            _ => {
                let n = number(el, "timeMs", 0., 86_400_000.)?;
                if n < 0. || n.fract() != 0. {
                    return Err("Mesh3D: timeMs must be whole nonnegative milliseconds".into());
                }
                n as u32
            }
        };
        let clock = Rc::new(Cell::new(start));
        if let Some(key) = binding {
            clocks.push((key, Rc::clone(&clock)));
        }
        let mut a = Self {
            model,
            pose: vec![],
            play,
            parts: vec![],
            clip,
            clock,
            duration,
            looping,
            transform: Box::new(transform),
            last: -1.,
        };
        let t = a.seconds(0);
        a.model.pose_into(&a.clip, t, &mut a.pose)?;
        a.last = t;
        Ok(a)
    }
    fn seconds(&self, elapsed: u64) -> f32 {
        let ms = u64::from(self.clock.get()).saturating_add(if self.play { elapsed } else { 0 });
        let t = ms as f64 / 1000.;
        if self.looping {
            t.rem_euclid(f64::from(self.duration)) as f32
        } else {
            t.min(f64::from(self.duration)) as f32
        }
    }
    pub fn sample(
        &mut self,
        elapsed: u64,
        vertices: &mut [Vertex],
        draws: &mut [Draw],
    ) -> Result<bool, String> {
        let t = self.seconds(elapsed);
        if t == self.last {
            return Ok(false);
        }
        self.model.pose_into(&self.clip, t, &mut self.pose)?;
        for (primitive, range, draw) in &self.parts {
            let p = self
                .pose
                .get(*primitive)
                .ok_or("skeletal animation changed primitive count")?;
            let dst = &mut vertices[range.clone()];
            if dst.len() != p.len() {
                return Err("skeletal animation changed vertex count".into());
            }
            let mut lo = [f32::INFINITY; 3];
            let mut hi = [f32::NEG_INFINITY; 3];
            for (v, &position) in dst.iter_mut().zip(p) {
                v.xyz = (self.transform)(position);
                for (i, &x) in v.xyz.iter().enumerate() {
                    if !x.is_finite() || x.abs() > 1e10 {
                        return Err(
                            "skeletal animation exceeded transformed coordinate budget".into()
                        );
                    }
                    lo[i] = lo[i].min(x);
                    hi[i] = hi[i].max(x);
                }
            }
            if let Some(d) = draws.get_mut(*draw) {
                d.center = std::array::from_fn(|i| (lo[i] + hi[i]) * 0.5);
            }
        }
        self.last = t;
        Ok(true)
    }
}
