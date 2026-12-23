//! Painter ordering for alpha-blended triangles. Partition in world space
//! so intersections generate matching vertices on both sides, even when the
//! camera changes. Opaque depth and the shadow BVH use the unsplit mesh.
use super::*;
type Point = [f64; 3];
type Face = [u32; 3];
fn sub(a: Point, b: Point) -> Point {
    std::array::from_fn(|i| a[i] - b[i])
}
fn dot(a: Point, b: Point) -> f64 {
    a.into_iter().zip(b).map(|(x, y)| x * y).sum()
}
fn mix<const N: usize>(a: [f32; N], b: [f32; N], t: f64) -> [f32; N] {
    std::array::from_fn(|i| ((1. - t) * a[i] as f64 + t * b[i] as f64) as f32)
}
struct Plane {
    n: Point,
    d: f64,
}
impl Plane {
    fn through([a, b, c]: [Point; 3]) -> Option<Self> {
        let [x, y, z] = sub(b, a);
        let [u, v, w] = sub(c, a);
        let n = [y * w - z * v, z * u - x * w, x * v - y * u];
        let length = dot(n, n).sqrt();
        if length < 1e-12 {
            return None;
        }
        let n = n.map(|v| v / length);
        Some(Self { n, d: dot(n, a) })
    }
    fn side(&self, p: Point) -> f64 {
        let s = dot(self.n, p) - self.d;
        if s.abs() < 1e-6 * (1. + self.d.abs()) {
            0.
        } else {
            s
        }
    }
}
struct Tree<'a> {
    mesh: &'a mut Vec<Vertex>,
    attr: &'a mut Vec<[f32; 12]>,
    out: &'a mut Vec<u32>,
    eye: Point,
    forward: Point,
    parallel: bool,
    work: usize,
}
impl Tree<'_> {
    fn pos(&self, i: u32) -> Point {
        self.mesh[i as usize].xyz.map(f64::from)
    }
    fn split(&mut self, a: u32, b: u32, t: f64) -> Result<u32, String> {
        if self.mesh.len() >= MAX_SCENE_VERTICES {
            return Err("transparency split vertex budget exceeded".into());
        }
        let [x, y] = [a, b].map(|i| self.mesh[i as usize]);
        let id = self.mesh.len() as u32;
        self.mesh.push(Vertex {
            xyz: mix(x.xyz, y.xyz, t),
            rgb: mix(x.rgb, y.rgb, t),
            uv: mix(x.uv, y.uv, t),
        });
        self.attr
            .push(mix(self.attr[a as usize], self.attr[b as usize], t));
        Ok(id)
    }
    fn visit(&mut self, mut faces: Vec<Face>, level: usize) -> Result<(), String> {
        if faces.is_empty() {
            return Ok(());
        }
        self.work = self
            .work
            .checked_sub(faces.len())
            .ok_or("transparency partition budget exceeded")?;
        if level > 128 || self.out.len() + faces.len() * 3 > 750000 {
            return Err("transparency partition too large".into());
        }
        if faces.len() == 1 {
            self.out.extend(faces[0]);
            return Ok(());
        }
        // Choose a balanced axis for large sets, then exact polygon planes.
        let plane = if faces.len() > 80 {
            let mut lo = [f64::INFINITY; 3];
            let mut hi = [f64::NEG_INFINITY; 3];
            for &id in faces.iter().flatten() {
                let p = self.pos(id);
                for i in 0..3 {
                    lo[i] = lo[i].min(p[i]);
                    hi[i] = hi[i].max(p[i]);
                }
            }
            let axis = (0..3)
                .max_by(|&a, &b| (hi[a] - lo[a]).total_cmp(&(hi[b] - lo[b])))
                .unwrap();
            let mut n = [0.; 3];
            n[axis] = 1.;
            Plane {
                n,
                d: (lo[axis] + hi[axis]) * 0.5,
            }
        } else if let Some(p) = faces
            .iter()
            .find_map(|f| Plane::through(f.map(|i| self.pos(i))))
        {
            p
        } else {
            let z = |f: &Face| dot(self.pos(f[0]), self.forward);
            faces.sort_by(|a, b| z(b).total_cmp(&z(a)));
            self.out.extend(faces.into_iter().flatten());
            return Ok(());
        };
        let mut halves = [vec![], vec![]];
        let mut middle = vec![];
        for f in faces {
            let side = f.map(|i| plane.side(self.pos(i)));
            let positive = side.iter().any(|d| *d > 0.);
            let negative = side.iter().any(|d| *d < 0.);
            if !positive && !negative {
                middle.push(f);
                continue;
            }
            if !positive || !negative {
                halves[positive as usize].push(f);
                continue;
            }
            let mut polygons = [[0u32; 4]; 2];
            let mut len = [0; 2];
            for i in 0..3 {
                let j = (i + 1) % 3;
                for k in 0..2 {
                    if (k == 0 && side[i] <= 0.) || (k == 1 && side[i] >= 0.) {
                        polygons[k][len[k]] = f[i];
                        len[k] += 1;
                    }
                }
                if side[i] * side[j] < 0. {
                    let id = self.split(f[i], f[j], side[i] / (side[i] - side[j]))?;
                    for k in 0..2 {
                        polygons[k][len[k]] = id;
                        len[k] += 1;
                    }
                }
            }
            for k in 0..2 {
                let p = polygons[k];
                halves[k].push([p[0], p[1], p[2]]);
                if len[k] == 4 {
                    halves[k].push([p[0], p[2], p[3]]);
                }
            }
        }
        let close = if self.parallel {
            -dot(plane.n, self.forward)
        } else {
            plane.side(self.eye)
        };
        if close < 0. {
            halves.swap(0, 1);
        }
        let [far, near] = halves;
        self.visit(far, level + 1)?;
        self.out.extend(middle.into_iter().flatten());
        self.visit(near, level + 1)
    }
}
pub(super) fn order(
    c: Camera,
    parallel: bool,
    mesh: &mut Vec<Vertex>,
    attr: &mut Vec<[f32; 12]>,
    out: &mut Vec<u32>,
    faces: Vec<Face>,
) -> Result<(), String> {
    let (sy, cy) = c.yaw.to_radians().sin_cos();
    let (sp, cp) = c.pitch.to_radians().sin_cos();
    let direction = if parallel {
        [
            sy * (cp + 0.35 * sp),
            0.35 * cp - sp,
            -cy * (cp + 0.35 * sp),
        ]
    } else {
        [sy * cp, -sp, -cy * cp]
    };
    Tree {
        mesh,
        attr,
        out,
        eye: [c.x, c.y, c.z].map(f64::from),
        forward: direction.map(f64::from),
        parallel,
        work: 6000000,
    }
    .visit(faces, 0)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn crossing_triangles_are_clipped_and_interpolated() {
        let mut mesh = [
            [-1., -1., -2.],
            [1., -1., -2.],
            [0., 1., -2.],
            [-1., 0., -3.],
            [1., 0., -1.],
            [0., 1., -1.],
        ]
        .map(|xyz| Vertex {
            xyz,
            rgb: [1.; 3],
            uv: [xyz[0], xyz[1]],
        })
        .to_vec();
        let mut attr = vec![[0.5; 12]; 6];
        let mut out = vec![];
        let c = Camera {
            x: 0.,
            y: 0.,
            z: 0.,
            yaw: 0.,
            pitch: 0.,
            fov: 60.,
            near: 1.,
            far: 1000.,
        };
        order(
            c,
            false,
            &mut mesh,
            &mut attr,
            &mut out,
            vec![[0, 1, 2], [3, 4, 5]],
        )
        .unwrap();
        assert_eq!(mesh.len(), 8);
        assert_eq!(&out[3..6], &[0, 1, 2]);
        assert!(out[..3].iter().all(|&i| mesh[i as usize].xyz[2] <= -2.));
        assert!(out[6..].iter().all(|&i| mesh[i as usize].xyz[2] >= -2.));
        assert_eq!(mesh[6].uv, [0., 0.]);
        assert_eq!(attr.len(), 8);
    }
}
