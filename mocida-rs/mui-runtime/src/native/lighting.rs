//! Static diffuse lighting and clipped directional shadows for opaque
//! native Scene3D. The resulting packet uses the same opaque GPU depth path.
use super::scene::{color, number, Vertex};
use super::{find_prop, only, Element};
use mui_syntax::style;
use std::ops::Range;

type Vec3 = [f32; 3];
const AMBIENT: f32 = 0.38;
const MAX_CASTER_TRIANGLES: usize = 4096;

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
    pub normals: Option<Vec<Vec3>>,
    pub casts_shadow: bool,
}

pub(super) struct Light {
    direction: Vec3, // Direction of rays; lighting uses -direction.
    tint: Vec3,
    intensity: f32,
    shadows: bool,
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

pub(super) fn normalize(v: Vec3) -> Option<Vec3> {
    let len = dot(v, v).sqrt();
    (len > 1e-6).then(|| mul(v, 1. / len))
}

impl Light {
    pub(super) fn parse(el: &Element) -> Result<Self, String> {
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
        let direction = normalize([
            number(el, "dx", 0.35, 1000.)?,
            number(el, "dy", -1., 1000.)?,
            number(el, "dz", 0.25, 1000.)?,
        ])
        .ok_or("native DirectionalLight needs a nonzero direction")?;
        let intensity = number(el, "intensity", 1., 4.)?;
        if intensity <= 0. {
            return Err("native DirectionalLight intensity must be positive".into());
        }
        let enabled = flag(el, "enabled", true)?;
        let shadows = flag(el, "castsShadow", true)? && enabled;
        if shadows && direction[1] <= 0.05 {
            return Err("native planar shadows need light rays with positive dy".into());
        }
        let [r, g, b, _] = color(el, "color", [255; 4])?;
        Ok(Self {
            direction,
            tint: [r, g, b].map(|n| f32::from(n) / 255.),
            intensity: if enabled { intensity } else { 0. },
            shadows,
        })
    }

    pub(super) fn bake(
        &self,
        vertices: &mut Vec<Vertex>,
        indices: &mut Vec<u32>,
        spans: &[Span],
        camera_y: f32,
    ) -> Result<(), String> {
        let shadow_receiver = if self.shadows {
            let caster_triangles: usize = spans
                .iter()
                .filter(|s| s.casts_shadow)
                .map(|s| s.indices.len() / 3)
                .sum();
            if caster_triangles > MAX_CASTER_TRIANGLES {
                return Err("native planar shadows accept up to 4096 caster triangles".into());
            }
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
        let mut baked = Vec::with_capacity(indices.len());
        for span in spans {
            let source = &vertices[span.vertices.clone()];
            let center = if !span.is_plane && span.normals.is_none() {
                mul(
                    source.iter().fold([0.; 3], |sum, v| add(sum, v.xyz)),
                    1. / source.len() as f32,
                )
            } else {
                [0.; 3]
            };
            for tri in indices[span.indices.clone()].chunks_exact(3) {
                let mut triangle = [
                    vertices[tri[0] as usize],
                    vertices[tri[1] as usize],
                    vertices[tri[2] as usize],
                ];
                let [a, b, c] = [triangle[0].xyz, triangle[1].xyz, triangle[2].xyz];
                let mut normal = normalize(cross(sub(b, a), sub(c, a))).unwrap_or([0.; 3]);
                // Primitive winding differs by shape; use the volume center
                // so outward directions agree for closed convex primitives.
                if !span.is_plane && span.normals.is_none() {
                    let centroid = mul(add(add(a, b), c), 1. / 3.);
                    if dot(normal, sub(centroid, center)) < 0. {
                        normal = mul(normal, -1.);
                    }
                }
                for (corner, v) in triangle.iter_mut().enumerate() {
                    let normal = span
                        .normals
                        .as_ref()
                        .map_or(normal, |n| n[tri[corner] as usize - span.vertices.start]);
                    let irradiance = dot(normal, mul(self.direction, -1.)).max(0.) * self.intensity;
                    for (channel, rgb) in v.rgb.iter_mut().enumerate() {
                        *rgb = (*rgb * (AMBIENT + self.tint[channel] * irradiance)).min(1.);
                    }
                }
                baked.extend_from_slice(&triangle);
            }
        }
        if let Some((plane, rgb)) = shadow_receiver {
            for span in spans.iter().filter(|s| s.casts_shadow && !s.is_plane) {
                for tri in indices[span.indices.clone()].chunks_exact(3) {
                    let original = [
                        vertices[tri[0] as usize].xyz,
                        vertices[tri[1] as usize].xyz,
                        vertices[tri[2] as usize].xyz,
                    ];
                    self.project_shadow(&original, plane, rgb, &mut baked);
                }
            }
        }
        *indices = (0..baked.len() as u32).collect();
        *vertices = baked;
        Ok(())
    }

    fn project_shadow(&self, triangle: &[Vec3], plane: Plane, rgb: Vec3, out: &mut Vec<Vertex>) {
        let mut footprint = clip(triangle, 1, plane.y, false);
        let bias = (plane.size * 0.0001).max(0.02);
        for v in &mut footprint {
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
            footprint = clip(&footprint, axis, limit, keep_greater);
        }
        for k in 1..footprint.len().saturating_sub(1) {
            for xyz in [footprint[0], footprint[k], footprint[k + 1]] {
                out.push(Vertex {
                    xyz,
                    rgb,
                    uv: [0.; 2],
                });
            }
        }
    }
}

fn clip(input: &[Vec3], axis: usize, limit: f32, greater: bool) -> Vec<Vec3> {
    let mut result = Vec::new();
    if let Some(&last) = input.last() {
        let inside = |v: Vec3| {
            if greater {
                v[axis] >= limit
            } else {
                v[axis] <= limit
            }
        };
        let mut start = last;
        for &end in input {
            if inside(start) != inside(end) {
                let t = (limit - start[axis]) / (end[axis] - start[axis]);
                result.push(add(start, mul(sub(end, start), t)));
            }
            if inside(end) {
                result.push(end);
            }
            start = end;
        }
    }
    result
}
