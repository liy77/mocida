//! Diffuse lighting and clipped directional shadows for primitive-only
//! native Scene3D. Direction updates rebake the opaque batch from an
//! immutable triangle cache; the GPU requires no new shader or render pass.
use super::scene::{color, number, Vertex};
use super::{find_prop, only, Element, Env, Expr, ExprKind, PropValue};
use mui_syntax::style;
use std::cell::Cell;
use std::collections::HashSet;
use std::ops::Range;
use std::rc::Rc;

type Vec3 = [f32; 3];
const AMBIENT: f32 = 0.38;
const MAX_BAKED_VERTICES: usize = 4_194_304; // UI_NATIVE_3D_MAX_VERTICES
const MAX_DYNAMIC_TRIANGLES: usize = 32_768;
const DIRECTION_PROPS: [(&str, f32); 3] = [("dx", 0.35), ("dy", -1.), ("dz", 0.25)];

#[derive(Copy, Clone)]
pub(super) struct Plane {
    pub x: f32,
    pub y: f32,
    pub z: f32,
    pub size: f32,
}

pub(super) struct Span {
    pub vertices: Range<usize>,
    pub indices: Range<usize>,
    pub plane: Option<Plane>,
    pub is_plane: bool,
    pub casts_shadow: bool,
}

#[derive(Clone, Copy)]
pub(super) struct Light {
    direction: Vec3, // Direction of rays; lighting uses -direction.
    tint: Vec3,
    intensity: f32,
    shadows: bool,
}

#[derive(Clone, Copy)]
struct LightState {
    light: Light,
    raw: Vec3,
    revision: u64,
}

// Changes are written by the native action dispatcher and read by the
// Scene at its next paint; both remain on the owning GUI thread.
#[derive(Clone)]
pub(super) struct LightSignals {
    state: Rc<Cell<LightState>>,
    bindings: Rc<[(usize, String)]>,
}

impl LightSignals {
    pub(super) fn is_dynamic(&self) -> bool {
        !self.bindings.is_empty() && self.state.get().light.intensity > 0.
    }

    pub(super) fn current(&self) -> (Light, u64) {
        let state = self.state.get();
        (state.light, state.revision)
    }

    pub(super) fn update(&self, name: &str, env: &Env) {
        if !self.bindings.iter().any(|(_, signal)| signal == name) {
            return;
        }
        let Some(value) = env.get(name).and_then(|s| s.parse::<i32>().ok()) else {
            return;
        };
        self.apply_value(name, value);
    }

    fn apply_value(&self, name: &str, value: i32) {
        if !self.is_dynamic() || !(-1000..=1000).contains(&value) {
            return;
        }
        let mut state = self.state.get();
        let previous = state.raw;
        for (axis, signal) in self.bindings.iter() {
            if signal == name {
                state.raw[*axis] = value as f32;
            }
        }
        if state.raw == previous {
            return;
        }
        // A live integer signal may transiently point above the plane or
        // through the origin. Preserve the last valid light in these cases.
        let Ok(direction) = Light::normalized_direction(state.raw, state.light.shadows) else {
            return;
        };
        if direction != state.light.direction {
            state.light.direction = direction;
            state.revision = state.revision.wrapping_add(1);
        }
        self.state.set(state);
    }
}

struct Face {
    triangle: [Vertex; 3],
    normal: Vec3,
    casts_shadow: bool,
}

pub(super) struct BakeCache {
    faces: Vec<Face>,
    receiver: Option<(Plane, Vec3)>,
}

pub(super) fn flag(el: &Element, key: &str, default: bool) -> Result<bool, String> {
    if find_prop(el, key).is_none() {
        Ok(default)
    } else {
        style::bool_prop(el, key)
            .ok_or_else(|| format!("{}: {key} must be literal true or false", el.name))
    }
}

fn add(a: Vec3, b: Vec3) -> Vec3 {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}

fn sub(a: Vec3, b: Vec3) -> Vec3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}

fn mul(a: Vec3, b: f32) -> Vec3 {
    a.map(|v| v * b)
}

fn dot(a: Vec3, b: Vec3) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}

fn cross(a: Vec3, b: Vec3) -> Vec3 {
    [
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    ]
}

fn normalize(v: Vec3) -> Option<Vec3> {
    // Cross products of large authored geometry can be finite even when
    // squaring them overflows. Normalize a scaled vector first.
    let scale = v.into_iter().map(f32::abs).fold(0., f32::max);
    if !scale.is_finite() || scale == 0. || !v.into_iter().all(f32::is_finite) {
        return None;
    }
    let scaled = v.map(|n| n / scale);
    let len = dot(scaled, scaled).sqrt();
    (scale > 1e-6 / len).then(|| mul(scaled, 1. / len))
}

impl Light {
    fn normalized_direction(raw: Vec3, shadows: bool) -> Result<Vec3, String> {
        let dir = normalize(raw).ok_or("native DirectionalLight needs a nonzero direction")?;
        if shadows && dir[1] <= 0.05 {
            return Err("native planar shadows need light rays with positive dy".into());
        }
        Ok(dir)
    }

    pub(super) fn parse_reactive(
        el: &Element,
        integers: &HashSet<String>,
        env: &Env,
    ) -> Result<(Self, LightSignals), String> {
        let mut raw = [0.; 3];
        let mut bindings = Vec::new();
        for (i, (name, default)) in DIRECTION_PROPS.iter().copied().enumerate() {
            if let Some(PropValue::Expr(Expr {
                kind: ExprKind::Ident(signal),
                ..
            })) = find_prop(el, name).map(|prop| &prop.value)
            {
                if let Some(value) = integers
                    .contains(signal)
                    .then(|| env.get(signal))
                    .flatten()
                    .and_then(|s| s.parse::<i32>().ok())
                    .filter(|v| (-1000..=1000).contains(v))
                {
                    raw[i] = value as f32;
                    bindings.push((i, signal.clone()));
                    continue;
                }
                return Err(format!(
                    "native DirectionalLight: {name} needs an in-range integer signal (-1000..=1000) or a static number"
                ));
            }
            raw[i] = number(el, name, default, 1000.)?;
        }
        let light = Self::parse_with_direction(el, raw)?;
        let signals = LightSignals {
            state: Rc::new(Cell::new(LightState {
                light,
                raw,
                revision: 0,
            })),
            bindings: bindings.into(),
        };
        Ok((light, signals))
    }

    fn parse_with_direction(el: &Element, raw: Vec3) -> Result<Self, String> {
        only(
            el,
            &[
                "dx",
                "dy",
                "dz",
                "intensity",
                "color",
                "enabled",
                "castsShadow",
            ],
        )?;
        if el.positional.is_some() || !el.children.is_empty() {
            return Err("native DirectionalLight cannot contain children or arguments".into());
        }
        let intensity = number(el, "intensity", 1., 4.)?;
        if intensity <= 0. {
            return Err("native DirectionalLight intensity must be positive".into());
        }
        let enabled = flag(el, "enabled", true)?;
        let shadows = flag(el, "castsShadow", true)? && enabled;
        let direction = Self::normalized_direction(raw, shadows)?;
        let [r, g, b, _] = color(el, "color", [255; 4])?;
        Ok(Self {
            direction,
            tint: [r, g, b].map(|n| f32::from(n) / 255.),
            intensity: if enabled { intensity } else { 0. },
            shadows,
        })
    }

    pub(super) fn has_shadows(&self) -> bool {
        self.shadows
    }

    pub(super) fn bake(
        &self,
        vertices: &mut Vec<Vertex>,
        indices: &mut Vec<u32>,
        spans: &[Span],
        camera_y: f32,
    ) -> Result<(), String> {
        let cache = self.prepare(vertices, indices, spans, camera_y)?;
        cache.bake_into(self, vertices, indices)
    }

    pub(super) fn prepare(
        &self,
        vertices: &[Vertex],
        indices: &[u32],
        spans: &[Span],
        camera_y: f32,
    ) -> Result<BakeCache, String> {
        let count = spans
            .iter()
            .map(|span| span.indices.len() / 3)
            .sum::<usize>();
        if count > MAX_BAKED_VERTICES / 3 {
            return Err("native directional scene exceeds the baked geometry budget".into());
        }
        let shadow_receiver = if self.shadows {
            if spans.iter().any(|s| s.is_plane && s.plane.is_none()) {
                return Err("native shadows require an unrotated horizontal plane".into());
            }
            let mut receivers = spans.iter().filter_map(|s| s.plane.map(|p| (s, p)));
            let (span, plane) = receivers
                .next()
                .ok_or("native shadows need a horizontal plane")?;
            if receivers.next().is_some() || camera_y >= plane.y {
                return Err("native shadows need one plane and a camera above it".into());
            }
            Some((plane, mul(vertices[span.vertices.start].rgb, AMBIENT)))
        } else {
            None
        };
        let mut faces = Vec::new();
        faces
            .try_reserve(count)
            .map_err(|_| "cannot allocate native lighting triangles")?;
        for span in spans {
            let source = &vertices[span.vertices.clone()];
            let center = mul(
                source.iter().fold([0.; 3], |sum, v| add(sum, v.xyz)),
                1. / source.len() as f32,
            );
            for tri in indices[span.indices.clone()].chunks_exact(3) {
                let triangle = [
                    vertices[tri[0] as usize],
                    vertices[tri[1] as usize],
                    vertices[tri[2] as usize],
                ];
                let [a, b, c] = [triangle[0].xyz, triangle[1].xyz, triangle[2].xyz];
                let mut normal = normalize(cross(sub(b, a), sub(c, a))).unwrap_or([0.; 3]);
                // Primitive winding differs by shape; use the volume center
                // so outward directions agree for closed convex primitives.
                if !span.is_plane {
                    let centroid = mul(add(add(a, b), c), 1. / 3.);
                    if dot(normal, sub(centroid, center)) < 0. {
                        normal = mul(normal, -1.);
                    }
                }
                faces.push(Face {
                    triangle,
                    normal,
                    casts_shadow: span.casts_shadow && !span.is_plane,
                });
            }
        }
        Ok(BakeCache {
            faces,
            receiver: shadow_receiver,
        })
    }

    fn project_shadow(&self, triangle: &[Vec3; 3], plane: Plane) -> Result<Polygon, String> {
        let mut footprint = Polygon::from_triangle(triangle).clip(1, plane.y, false)?;
        let bias = (plane.size * 0.0001).max(0.02);
        for v in &mut footprint.points[..footprint.len] {
            let distance = (plane.y - v[1]) / self.direction[1];
            *v = add(*v, mul(self.direction, distance));
            v[1] = plane.y - bias;
        }
        let half = plane.size * 0.5;
        for (axis, limit, keep_greater) in [
            (0, plane.x - half, true),
            (0, plane.x + half, false),
            (2, plane.z - half, true),
            (2, plane.z + half, false),
        ] {
            footprint = footprint.clip(axis, limit, keep_greater)?;
        }
        Ok(footprint)
    }
}

impl BakeCache {
    pub(super) fn check_dynamic_budget(&self) -> Result<(), String> {
        if self.faces.len() > MAX_DYNAMIC_TRIANGLES {
            return Err(format!(
                "native signal-controlled lighting supports at most {MAX_DYNAMIC_TRIANGLES} triangles"
            ));
        }
        Ok(())
    }

    pub(super) fn bake_into(
        &self,
        light: &Light,
        vertices: &mut Vec<Vertex>,
        indices: &mut Vec<u32>,
    ) -> Result<(), String> {
        let reserve = self.faces.len() * 3;
        vertices.clear();
        indices.clear();
        vertices
            .try_reserve(reserve)
            .map_err(|_| "cannot allocate native shaded vertices")?;
        let toward_light = mul(light.direction, -1.);
        for face in &self.faces {
            let mut triangle = face.triangle;
            let irradiance = dot(face.normal, toward_light).max(0.) * light.intensity;
            for vertex in &mut triangle {
                for (channel, rgb) in vertex.rgb.iter_mut().enumerate() {
                    *rgb = (*rgb * (AMBIENT + light.tint[channel] * irradiance)).min(1.);
                }
            }
            vertices.extend_from_slice(&triangle);
        }
        if let Some((plane, rgb)) = self.receiver {
            for face in self.faces.iter().filter(|face| face.casts_shadow) {
                let source = face.triangle.map(|vertex| vertex.xyz);
                let footprint = light.project_shadow(&source, plane)?;
                let count = footprint.len.saturating_sub(2) * 3;
                if vertices.len() + count > MAX_BAKED_VERTICES {
                    return Err("native planar shadows exceed the baked geometry budget".into());
                }
                vertices
                    .try_reserve(count)
                    .map_err(|_| "cannot allocate native shadow vertices")?;
                for k in 1..footprint.len.saturating_sub(1) {
                    for xyz in [
                        footprint.points[0],
                        footprint.points[k],
                        footprint.points[k + 1],
                    ] {
                        vertices.push(Vertex {
                            xyz,
                            rgb,
                            uv: [0.; 2],
                        });
                    }
                }
            }
        }
        indices
            .try_reserve(vertices.len())
            .map_err(|_| "cannot allocate native lighting indices")?;
        indices.extend(0..vertices.len() as u32);
        Ok(())
    }
}

// Each of the five half-plane clips can add at most one vertex to a
// triangle's convex footprint, so eight vertices suffice in exact arithmetic.
// Allow some slack and report a numerical failure instead of panicking.
// Unlike a Vec for every edge and caster on every update, this stays on stack.
#[derive(Default)]
struct Polygon {
    points: [Vec3; 12],
    len: usize,
}

impl Polygon {
    fn from_triangle(triangle: &[Vec3; 3]) -> Self {
        let mut out = Self::default();
        out.points[..3].copy_from_slice(triangle);
        out.len = 3;
        out
    }

    fn push(&mut self, v: Vec3) -> Result<(), String> {
        if self.len == 0 || self.points[self.len - 1] != v {
            *self
                .points
                .get_mut(self.len)
                .ok_or("native shadow produced an invalid footprint")? = v;
            self.len += 1;
        }
        Ok(())
    }

    fn clip(&self, axis: usize, limit: f32, greater: bool) -> Result<Self, String> {
        let mut out = Self::default();
        if let Some(&last) = self.points[..self.len].last() {
            let inside = |v: Vec3| {
                if greater {
                    v[axis] >= limit
                } else {
                    v[axis] <= limit
                }
            };
            let mut start = last;
            for &end in &self.points[..self.len] {
                let start_in = inside(start);
                let end_in = inside(end);
                if start_in != end_in && start[axis] != limit && end[axis] != limit {
                    let t = (limit - start[axis]) / (end[axis] - start[axis]);
                    let mut point = add(start, mul(sub(end, start), t));
                    point[axis] = limit;
                    out.push(point)?;
                }
                if end_in {
                    out.push(end)?;
                }
                start = end;
            }
            if out.len > 1 && out.points[0] == out.points[out.len - 1] {
                out.len -= 1;
            }
        }
        Ok(out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn light(raw: Vec3) -> Light {
        Light {
            direction: Light::normalized_direction(raw, true).unwrap(),
            tint: [1.; 3],
            intensity: 1.,
            shadows: true,
        }
    }

    fn vertex(x: f32, y: f32, z: f32) -> Vertex {
        Vertex {
            xyz: [x, y, z],
            rgb: [1.; 3],
            uv: [0.; 2],
        }
    }

    #[test]
    fn rebake_moves_and_clips_shadow_without_losing_original_faces() {
        let plane = Plane {
            x: 0.,
            y: 6.,
            z: 0.,
            size: 16.,
        };
        let vertices = [
            vertex(-8., 6., -8.),
            vertex(8., 6., -8.),
            vertex(8., 6., 8.),
            vertex(-8., 6., 8.),
            vertex(-2., 0., -2.),
            vertex(2., 0., -2.),
            vertex(0., 0., 2.),
        ];
        let indices = [0, 1, 2, 0, 2, 3, 4, 5, 6];
        let spans = [
            Span {
                vertices: 0..4,
                indices: 0..6,
                plane: Some(plane),
                is_plane: true,
                casts_shadow: false,
            },
            Span {
                vertices: 4..7,
                indices: 6..9,
                plane: None,
                is_plane: false,
                casts_shadow: true,
            },
        ];
        let lhs = light([-1., 1., 0.]);
        let rhs = light([1., 1., 0.]);
        let cache = lhs.prepare(&vertices, &indices, &spans, -1.).unwrap();
        cache.check_dynamic_budget().unwrap();
        let mut output = Vec::new();
        let mut ids = Vec::new();
        cache.bake_into(&lhs, &mut output, &mut ids).unwrap();
        let positions: Vec<_> = output[..9].iter().map(|v| v.xyz).collect();
        assert!(!output[9..].is_empty());
        assert!(output[9..].iter().all(|v| (-8. ..-3.).contains(&v.xyz[0])));
        let shadow_count = output.len() - 9;
        cache.bake_into(&rhs, &mut output, &mut ids).unwrap();
        assert_eq!(
            output[..9].iter().map(|v| v.xyz).collect::<Vec<_>>(),
            positions
        );
        assert_eq!(output.len() - 9, shadow_count);
        assert!(output[9..].iter().all(|v| {
            (3. ..=8.).contains(&v.xyz[0]) && v.xyz[1] < plane.y && v.rgb == [AMBIENT; 3]
        }));
        assert_eq!(ids, (0..output.len() as u32).collect::<Vec<_>>());
        assert!(output.capacity() >= output.len());
    }

    #[test]
    fn invalid_signal_updates_leave_the_last_valid_light_in_place() {
        let raw = [-1., 1., 0.];
        let controls = LightSignals {
            state: Rc::new(Cell::new(LightState {
                light: light(raw),
                raw,
                revision: 0,
            })),
            bindings: vec![(0, "sun_x".into()), (1, "sun_y".into())].into(),
        };
        let copy = controls.clone();
        controls.apply_value("unrelated", 1);
        controls.apply_value("sun_x", -1);
        controls.apply_value("sun_y", 0);
        controls.apply_value("sun_x", 1001);
        assert_eq!(copy.current().1, 0);
        controls.apply_value("sun_x", 1);
        assert_eq!(copy.current().1, 1);
        assert!(copy.current().0.direction[0] > 0.);
        controls.apply_value("sun_y", -1);
        assert_eq!(copy.current().1, 1);
        assert!(copy.current().0.direction[1] > 0.);
    }

    #[test]
    fn parses_direction_bindings_and_updates_from_the_native_environment() {
        let doc = mui_syntax::parse(
            "view Light() { DirectionalLight(dx: sun, dy: slope, dz: 0, castsShadow: true) }",
        );
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let mui_syntax::ast::Node::Element(element) = &doc.views[0].body[0] else {
            panic!("expected a DirectionalLight element");
        };
        let mut env = Env::default();
        env.vars.insert("sun".into(), "-2".into());
        env.vars.insert("slope".into(), "3".into());
        let integers = HashSet::from(["sun".to_string(), "slope".to_string()]);
        let (initial, signals) = Light::parse_reactive(element, &integers, &env).unwrap();
        assert!(signals.is_dynamic());
        assert!(initial.direction[0] < 0.);
        env.vars.insert("sun".into(), "2".into());
        signals.update("sun", &env);
        let (moved, revision) = signals.current();
        assert_eq!(revision, 1);
        assert!(moved.direction[0] > 0.);
        assert!(Light::parse_reactive(element, &HashSet::new(), &env).is_err());
    }

    #[test]
    fn polygon_keeps_only_the_receiver_side_when_touching_a_boundary() {
        let clip = Polygon::from_triangle(&[[-2., 0., 0.], [0., 0., 0.], [2., 0., 1.]])
            .clip(0, 0., true)
            .unwrap();
        assert_eq!(clip.len, 3);
        assert!(clip.points[..clip.len].iter().all(|p| p[0] >= 0.));
        assert_ne!(clip.points[0], clip.points[2]);
    }
}
