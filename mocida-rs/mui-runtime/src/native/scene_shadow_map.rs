//! Bounded CPU producer for the existing D3D12 directional depth-map packet.
//! Depth is measured ALONG the light ray (smaller = closer to the light),
//! normalized to [0,1]; untouched texels are 1. No GPU/driver calls here.
const MAX_VERTICES: usize = 250_000;
const MAX_CASTERS: usize = 32_768;
const MAX_WORK: usize = 32 * 1024 * 1024;

#[derive(Clone, Copy, Debug)]
pub(super) struct Settings {
    pub size: usize,
    pub bias: f32,
    pub radius: usize,
    pub strength: f32,
}
impl Settings {
    pub(super) fn validate(self) -> Result<(), String> {
        if !matches!(self.size, 256 | 512 | 1024 | 2048)
            || !(0. ..=0.02).contains(&self.bias)
            || self.radius > 3
            || !(0. ..=1.).contains(&self.strength)
        {
            return Err("invalid directional shadow map settings".into());
        }
        Ok(())
    }
}
type V = [f64; 3];
fn dot(a: V, b: V) -> f64 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
fn cross(a: V, b: V) -> V {
    [
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    ]
}
fn unit(v: V) -> Result<V, String> {
    let n = dot(v, v).sqrt();
    if !n.is_finite() || n < 1e-6 {
        return Err("directional shadow map needs a finite nonzero light direction".into());
    }
    Ok(v.map(|x| x / n))
}
fn project(row: [f32; 4], v: [f32; 3]) -> f64 {
    // Use the exact rounded coefficients uploaded to the shader; f64 math
    // here reduces edge-coverage and barycentric instability.
    dot(
        [row[0] as f64, row[1] as f64, row[2] as f64],
        v.map(f64::from),
    ) + f64::from(row[3])
}
fn edge(a: V, b: V, x: f64, y: f64) -> f64 {
    (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0])
}

pub(super) fn build(
    positions: &[[f32; 3]],
    casters: &[[u32; 3]],
    ray: [f32; 3],
    settings: Settings,
) -> Result<Vec<[f32; 4]>, String> {
    build_bounded(positions, casters, ray, settings, MAX_WORK)
}
fn build_bounded(
    positions: &[[f32; 3]],
    casters: &[[u32; 3]],
    ray: [f32; 3],
    settings: Settings,
    max_work: usize,
) -> Result<Vec<[f32; 4]>, String> {
    settings.validate()?;
    if positions.is_empty() || positions.len() > MAX_VERTICES || casters.len() > MAX_CASTERS {
        return Err("directional shadow map geometry budget exceeded".into());
    }
    if positions
        .iter()
        .flatten()
        .any(|v| !v.is_finite() || v.abs() > 1e8)
    {
        return Err("invalid directional shadow map vertex".into());
    }
    let z = unit(ray.map(f64::from))?;
    // Pick the least-aligned axis, so even vertical lights have a stable basis.
    let k = (0..3)
        .min_by(|&a, &b| z[a].abs().total_cmp(&z[b].abs()))
        .unwrap();
    let mut reference = [0.; 3];
    reference[k] = 1.;
    let x = unit(cross(reference, z))?;
    let y = unit(cross(z, x))?;
    let basis = [x, y, z];
    let mut lo = [f64::INFINITY; 3];
    let mut hi = [f64::NEG_INFINITY; 3];
    // Fit both casters and receivers, independently of camera movements.
    for v in positions {
        let p = v.map(f64::from);
        for i in 0..3 {
            let d = dot(basis[i], p);
            lo[i] = lo[i].min(d);
            hi[i] = hi[i].max(d);
        }
    }
    let mut rows = [[0.; 4]; 3];
    for i in 0..3 {
        let extent = hi[i] - lo[i];
        // Two texels around lateral edges and numeric headroom for the
        // uploaded f32 basis/large translated geometry and degenerate axes.
        let pad = (extent * 2. / settings.size as f64)
            .max(hi[i].abs().max(lo[i].abs()) * f64::from(f32::EPSILON) * 8.)
            .max(0.001);
        let near = lo[i] - pad;
        let span = extent + pad * 2.;
        for j in 0..3 {
            rows[i][j] = (basis[i][j] / span) as f32;
        }
        rows[i][3] = (-near / span) as f32;
        if rows[i].iter().any(|x| !x.is_finite()) {
            return Err("invalid directional shadow map basis".into());
        }
    }
    let n = settings.size;
    let nf = n as f64;
    let mut projected = Vec::with_capacity(positions.len());
    for &v in positions {
        let p = rows.map(|row| project(row, v));
        if p.iter()
            .any(|v| !v.is_finite() || *v < -0.001 || *v > 1.001)
        {
            return Err("directional shadow map projection exceeds fitted bounds".into());
        }
        projected.push([
            p[0].clamp(0., 1.) * nf,
            p[1].clamp(0., 1.) * nf,
            p[2].clamp(0., 1.),
        ]);
    }
    // Four float4 header rows; packed depth matches HLSL tree[4+(index>>2)].
    let mut packet = Vec::with_capacity(4 + n * n / 4);
    packet.extend(rows);
    packet.push([settings.bias, settings.radius as f32, settings.strength, 0.]);
    packet.resize(4 + n * n / 4, [1.; 4]);
    let mut work = 0usize;
    for ids in casters {
        let [Some(a), Some(b), Some(c)] = ids.map(|i| projected.get(i as usize).copied()) else {
            return Err("directional shadow map invalid triangle index".into());
        };
        let area = edge(a, b, c[0], c[1]);
        if area.abs() < 1e-12 {
            continue;
        }
        let min_x = a[0].min(b[0]).min(c[0]).floor().clamp(0., nf - 1.) as usize;
        let max_x = a[0].max(b[0]).max(c[0]).ceil().clamp(0., nf - 1.) as usize;
        let min_y = a[1].min(b[1]).min(c[1]).floor().clamp(0., nf - 1.) as usize;
        let max_y = a[1].max(b[1]).max(c[1]).ceil().clamp(0., nf - 1.) as usize;
        work = work
            .checked_add((max_x - min_x + 1) * (max_y - min_y + 1))
            .ok_or("directional shadow map raster work overflow")?;
        if work > max_work {
            return Err("directional shadow map raster work budget exceeded; lower shadowMapSize or scene complexity".into());
        }
        for py in min_y..=max_y {
            for px in min_x..=max_x {
                let sx = px as f64 + 0.5;
                let sy = py as f64 + 0.5;
                let wa = edge(b, c, sx, sy) / area;
                let wb = edge(c, a, sx, sy) / area;
                let wc = edge(a, b, sx, sy) / area;
                if wa < -1e-9 || wb < -1e-9 || wc < -1e-9 {
                    continue;
                }
                let depth = (wa * a[2] + wb * b[2] + wc * c[2]).clamp(0., 1.) as f32;
                let i = px + py * n;
                let texel = &mut packet[4 + i / 4][i % 4];
                *texel = texel.min(depth);
            }
        }
    }
    Ok(packet)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn settings() -> Settings {
        Settings {
            size: 256,
            bias: 0.001,
            radius: 1,
            strength: 1.,
        }
    }
    // CPU equivalent of nearest depth lookup in the shader. Test a definite
    // caster interior and an unoccluded receiver, not only buffer dimensions.
    fn sample(packet: &[[f32; 4]], p: [f32; 3], size: usize) -> (f64, f32) {
        let uvz = [
            project(packet[0], p),
            project(packet[1], p),
            project(packet[2], p),
        ];
        assert!(uvz.iter().all(|v| (0. ..=1.).contains(v)));
        let x = ((uvz[0] * size as f64) as usize).min(size - 1);
        let y = ((uvz[1] * size as f64) as usize).min(size - 1);
        let i = x + y * size;
        (uvz[2], packet[4 + i / 4][i % 4])
    }
    #[test]
    fn directional_depth_occludes_receiver_and_keeps_far_texels_lit() {
        let vertices = [
            [-1., -1., 0.],
            [1., -1., 0.],
            [0., 1., 0.],
            [-3., -3., 2.],
            [3., 3., 2.],
        ];
        let packet = build(&vertices, &[[0, 1, 2]], [0., 0., 1.], settings()).unwrap();
        assert_eq!(packet.len(), 4 + 256 * 256 / 4);
        assert_eq!(packet[3], [0.001, 1., 1., 0.]);
        let (near, stored) = sample(&packet, [0., 0., 0.], 256);
        assert!((near - f64::from(stored)).abs() < 1e-5);
        let (receiver, stored) = sample(&packet, [0., 0., 2.], 256);
        assert!(receiver - 0.003 > f64::from(stored));
        assert_eq!(sample(&packet, [2., 2., 2.], 256).1, 1.);
        // Reversing triangle winding must not flip caster depth semantics.
        assert_eq!(
            build(&vertices, &[[2, 1, 0]], [0., 0., 1.], settings()).unwrap(),
            packet
        );
    }
    #[test]
    fn chooses_nearest_depth_and_rejects_invalid_or_excess_work() {
        let v = [
            [-1., -1., 0.],
            [1., -1., 0.],
            [0., 1., 0.],
            [-1., -1., 1.],
            [1., -1., 1.],
            [0., 1., 1.],
            [0., 0., 2.],
        ];
        let map = build(&v, &[[3, 4, 5], [0, 1, 2]], [0., 0., 1.], settings()).unwrap();
        let near = sample(&map, [0., 0., 0.], 256);
        assert!((near.0 - f64::from(near.1)).abs() < 1e-5);
        assert!(build_bounded(&v, &[[0, 1, 2]], [0., 0., 1.], settings(), 1)
            .unwrap_err()
            .contains("work budget"));
        assert!(build(&v, &[[0, 1, 99]], [0., 0., 1.], settings()).is_err());
        assert!(build(&v, &[], [0.; 3], settings()).is_err());
        assert!(build(&[[f32::NAN, 0., 0.]], &[], [0., 1., 0.], settings()).is_err());
        for s in [
            Settings {
                size: 128,
                ..settings()
            },
            Settings {
                bias: 0.03,
                ..settings()
            },
            Settings {
                radius: 4,
                ..settings()
            },
            Settings {
                strength: f32::NAN,
                ..settings()
            },
        ] {
            assert!(build(&v, &[], [0., 1., 0.], s).is_err());
        }
        let empty = build(&v, &[], [0., 1., 0.], settings()).unwrap();
        assert!(empty[4..].iter().all(|p| *p == [1.; 4]));
    }
}
