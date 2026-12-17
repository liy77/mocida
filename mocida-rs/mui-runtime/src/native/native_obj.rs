//! Bounded, document-local OBJ geometry for the native scene host.
//! General polygons are triangulated without dropping attribute corners or
//! changing their winding. This loader does not resolve external material files.

use super::Assets;
use std::collections::{HashMap, VecDeque};
use std::fs::File;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::rc::Rc;

const MAX_BYTES: u64 = 16 * 1024 * 1024;
const MAX_CACHED_BYTES: usize = 24 * 1024 * 1024;
const MAX_CACHE_ENTRIES: usize = 8;
const MAX_LINE_BYTES: usize = 64 * 1024;
const MAX_VERTICES: usize = 250_000;
const MAX_INDICES: usize = 750_000;
const MAX_CORNERS: usize = 128;
const MAX_COMPONENT: f32 = 1e6;

#[derive(Debug)]
pub(super) struct Mesh {
    /// Packed XYZ. Distinct UV/normal seams retain distinct vertices.
    pub positions: Vec<f32>,
    pub indices: Vec<u32>,
    /// Complete UV set or empty. Values retain the authored OBJ convention.
    pub uvs: Vec<f32>,
    /// Complete normalized XYZ normals or empty. Positions/indices are unchanged.
    pub normals: Vec<f32>,
    material_record: Option<&'static str>,
}

impl Mesh {
    fn bytes(&self) -> usize {
        (self.positions.capacity()
            + self.uvs.capacity()
            + self.normals.capacity()
            + self.indices.capacity())
            * std::mem::size_of::<f32>()
    }

    fn validate_texture(&self, repeat_uv: bool) -> Result<(), String> {
        if self.uvs.is_empty() {
            return Err("native albedo requires a valid OBJ UV index for each face corner".into());
        }
        if repeat_uv {
            if self
                .uvs
                .iter()
                .any(|value| !(-65_536.0..=65_536.0).contains(value))
            {
                return Err("native repeating OBJ UVs require finite values within ±65536".into());
            }
            return Ok(());
        }
        if self.uvs.iter().any(|value| !(0.0..=1.0).contains(value)) {
            return Err(
                "native OBJ atlas requires normalized UVs in [0,1]; use explicit repeat wrapping for repeating OBJ UVs"
                    .into(),
            );
        }
        Ok(())
    }
}

/// Per-scene LRU keyed by the canonical path, so meshes sharing one asset
/// do not repeatedly parse it. A fresh scene/reload receives a fresh cache.
#[derive(Default)]
pub(super) struct Cache {
    entries: VecDeque<(PathBuf, Rc<Mesh>)>,
    bytes: usize,
}

impl Cache {
    pub fn load(
        &mut self,
        src: &str,
        assets: &Assets,
        textured: bool,
        repeat_uv: bool,
        override_materials: bool,
    ) -> Result<Rc<Mesh>, String> {
        let path = assets.resolve_scene_asset(src, "obj", MAX_BYTES)?;
        self.load_path(path, textured, repeat_uv, override_materials)
            .map_err(|error| format!("native OBJ {src}: {error}"))
    }

    fn load_path(
        &mut self,
        path: PathBuf,
        textured: bool,
        repeat_uv: bool,
        override_materials: bool,
    ) -> Result<Rc<Mesh>, String> {
        let mesh = if let Some(index) = self.entries.iter().position(|entry| entry.0 == path) {
            let entry = self.entries.remove(index).expect("located cache entry");
            let mesh = Rc::clone(&entry.1);
            self.entries.push_back(entry);
            mesh
        } else {
            let mesh = Rc::new(parse(&read_obj(&path)?)?);
            let bytes = mesh.bytes();
            if bytes <= MAX_CACHED_BYTES {
                while self.entries.len() == MAX_CACHE_ENTRIES
                    || self.bytes + bytes > MAX_CACHED_BYTES
                {
                    let (_, entry) = self.entries.pop_front().expect("cache size accounting");
                    self.bytes -= entry.bytes();
                }
                self.entries.push_back((path, Rc::clone(&mesh)));
                self.bytes += bytes;
            }
            mesh
        };
        if let Some(kind) = mesh.material_record {
            if !override_materials {
                return Err(format!(
                    "native OBJ does not import external materials ({kind}); use explicit MUI materials or export glTF/GLB"
                ));
            }
        }
        if repeat_uv && !textured {
            return Err("native OBJ repeat wrapping requires an explicit texture".into());
        }
        if textured {
            mesh.validate_texture(repeat_uv)?;
        }
        Ok(mesh)
    }
}

fn read_obj(path: &Path) -> Result<String, String> {
    let meta = path.metadata().map_err(|_| "cannot stat native OBJ")?;
    // Reject a FIFO or other special file before trying to open it.
    if !meta.is_file() || !(1..=MAX_BYTES).contains(&meta.len()) {
        return Err("native OBJ must be a nonempty regular file through 16 MiB".into());
    }
    let file = File::open(path).map_err(|_| "cannot open native OBJ")?;
    if !file
        .metadata()
        .map_err(|_| "cannot stat opened native OBJ")?
        .is_file()
    {
        return Err("opened native OBJ is not a regular file".into());
    }
    let mut text = String::new();
    file.take(MAX_BYTES + 1)
        .read_to_string(&mut text)
        .map_err(|_| "cannot read UTF-8 native OBJ")?;
    if text.is_empty() || text.len() as u64 > MAX_BYTES {
        return Err("native OBJ input is empty or exceeds 16 MiB".into());
    }
    Ok(text)
}

#[derive(Clone, Copy, Debug, Eq, Hash, PartialEq)]
struct Corner {
    pos: usize,
    uv: Option<usize>,
    normal: Option<usize>,
}

#[derive(Default)]
struct Parser {
    points: Vec<[f32; 3]>,
    tex_coords: Vec<[f32; 2]>,
    normal_records: Vec<[f32; 3]>,
    remap: HashMap<Corner, u32>,
    positions: Vec<f32>,
    indices: Vec<u32>,
    uvs: Vec<f32>,
    normals: Vec<f32>,
    missing_uv: bool,
    missing_normal: bool,
    material_record: Option<&'static str>,
}

impl Parser {
    fn record(&mut self, line: &str) -> Result<(), String> {
        let mut words = line.split_whitespace();
        let Some(kind) = words.next() else {
            return Ok(());
        };
        match kind {
            "v" => {
                if self.points.len() >= MAX_VERTICES {
                    return Err("too many OBJ position records".into());
                }
                let mut vertex = [
                    number(words.next())?,
                    number(words.next())?,
                    number(words.next())?,
                ];
                if let Some(w) = words.next() {
                    let w = number(Some(w))?;
                    if w == 0. || words.next().is_some() {
                        return Err("OBJ v requires XYZ and an optional nonzero homogeneous weight; vertex colors are unsupported".into());
                    }
                    vertex = vertex.map(|value| value / w);
                    if vertex
                        .iter()
                        .any(|value| !(-MAX_COMPONENT..=MAX_COMPONENT).contains(value))
                    {
                        return Err("OBJ position is outside its coordinate budget".into());
                    }
                }
                self.points.push(vertex);
            }
            "vt" => {
                if self.tex_coords.len() >= MAX_VERTICES {
                    return Err("too many OBJ texture coordinates".into());
                }
                let u = number(words.next())?;
                let v = words
                    .next()
                    .map(|text| number(Some(text)))
                    .transpose()?
                    .unwrap_or(0.);
                if let Some(w) = words.next() {
                    if number(Some(w))? != 0. || words.next().is_some() {
                        return Err("native OBJ texture coordinates must be two-dimensional".into());
                    }
                }
                self.tex_coords.push([u, v]);
            }
            "vn" => {
                if self.normal_records.len() >= MAX_VERTICES {
                    return Err("too many OBJ normal records".into());
                }
                let xyz = [
                    number(words.next())?,
                    number(words.next())?,
                    number(words.next())?,
                ];
                let length = xyz
                    .iter()
                    .map(|&x| f64::from(x).powi(2))
                    .sum::<f64>()
                    .sqrt();
                if words.next().is_some() || length <= 1e-12 {
                    return Err("OBJ vn requires a nonzero XYZ normal".into());
                }
                self.normal_records
                    .push(xyz.map(|x| (f64::from(x) / length) as f32));
            }
            "f" => self.face(words)?,
            "o" | "g" => (), // Group and object names do not change mesh geometry.
            "s" => {
                if !words.next().is_some_and(|value| {
                    value == "off" || value == "on" || value.parse::<u32>().is_ok()
                }) || words.next().is_some()
                {
                    return Err("OBJ smoothing requires off, on, or a numeric group".into());
                }
            }
            "mtllib" | "usemtl" => {
                // Keep only the declaration kind, never a path/name. The
                // caller must opt in to replacing every authored material.
                if words.next().is_none() {
                    return Err(format!("OBJ {kind} needs a material file or name"));
                }
                self.material_record.get_or_insert(if kind == "mtllib" {
                    "mtllib"
                } else {
                    "usemtl"
                });
            }
            _ => return Err(format!("unsupported native OBJ record {kind:?}")),
        }
        Ok(())
    }

    fn face<'a>(&mut self, mut words: impl Iterator<Item = &'a str>) -> Result<(), String> {
        let mut read_corner = || {
            words
                .next()
                .ok_or_else(|| "OBJ face requires at least three corners".to_owned())
                .and_then(|word| self.corner(word))
        };
        let first = [read_corner()?, read_corner()?, read_corner()?];
        if self.indices.len() + 3 > MAX_INDICES {
            return Err("native OBJ exceeds its triangle index budget".into());
        }
        let Some(fourth) = words.next() else {
            // Typical triangulated game assets take this allocation-free
            // face path. Keep even degenerate authored triangles in order.
            let [a, b, c] = first;
            let triangle = [self.vertex(a)?, self.vertex(b)?, self.vertex(c)?];
            self.indices.extend(triangle);
            return Ok(());
        };
        let mut face = Vec::with_capacity(8);
        face.extend(first);
        face.push(self.corner(fourth)?);
        for text in words {
            if face.len() >= MAX_CORNERS {
                return Err("native OBJ supports at most 128 corners per face".into());
            }
            face.push(self.corner(text)?);
        }
        if self.indices.len() + (face.len() - 2) * 3 > MAX_INDICES {
            return Err("native OBJ exceeds its triangle index budget".into());
        }
        let triangles = triangulate(&face, &self.points)?;
        // Register the corners in original face order. A concave polygon's
        // deterministic ear order must not change the vertex/attribute mapping.
        let face_indices = face
            .into_iter()
            .map(|corner| self.vertex(corner))
            .collect::<Result<Vec<_>, _>>()?;
        for triangle in triangles {
            self.indices.extend(triangle.map(|i| face_indices[i]));
        }
        Ok(())
    }

    fn corner(&self, text: &str) -> Result<Corner, String> {
        let mut fields = text.split('/');
        let position = index(
            fields.next().unwrap_or_default(),
            self.points.len(),
            "OBJ face requires a valid OBJ vertex index",
        )?;
        let mut uv = None;
        let mut normal = None;
        if let Some(texture) = fields.next() {
            if let Some(value) = fields.next() {
                // The second field can be empty only in the valid v//vn form.
                normal = Some(index(
                    value,
                    self.normal_records.len(),
                    "OBJ face requires a valid OBJ normal index",
                )?);
                if !texture.is_empty() {
                    uv = Some(index(
                        texture,
                        self.tex_coords.len(),
                        "OBJ face requires a valid OBJ UV index",
                    )?);
                }
            } else {
                uv = Some(index(
                    texture,
                    self.tex_coords.len(),
                    "OBJ face requires a valid OBJ UV index",
                )?);
            }
        }
        if fields.next().is_some() {
            return Err("OBJ corner must be v, v/vt, v//vn or v/vt/vn".into());
        }
        Ok(Corner {
            pos: position,
            uv,
            normal,
        })
    }

    fn vertex(&mut self, corner: Corner) -> Result<u32, String> {
        if let Some(&existing) = self.remap.get(&corner) {
            return Ok(existing);
        }
        let index = self.positions.len() / 3;
        if index == MAX_VERTICES {
            return Err("native OBJ exceeds its expanded vertex budget".into());
        }
        self.positions.extend(self.points[corner.pos]);
        if let Some(uv) = corner.uv {
            self.uvs.extend(self.tex_coords[uv]);
        } else {
            self.missing_uv = true;
            self.uvs.extend([0.; 2]);
        }
        if let Some(normal) = corner.normal {
            self.normals.extend(self.normal_records[normal]);
        } else {
            self.missing_normal = true;
            self.normals.extend([0.; 3]);
        }
        self.remap.insert(corner, index as u32);
        Ok(index as u32)
    }

    fn finish(self) -> Result<Mesh, String> {
        if self.indices.is_empty() {
            return Err("native OBJ has no triangle faces".into());
        }
        Ok(Mesh {
            positions: self.positions,
            indices: self.indices,
            uvs: if self.missing_uv {
                Vec::new()
            } else {
                self.uvs
            },
            normals: if self.missing_normal {
                Vec::new()
            } else {
                self.normals
            },
            material_record: self.material_record,
        })
    }
}

fn number(value: Option<&str>) -> Result<f32, String> {
    value
        .and_then(|s| s.parse::<f32>().ok())
        .filter(|value| (-MAX_COMPONENT..=MAX_COMPONENT).contains(value))
        .ok_or_else(|| "OBJ coordinates require finite numbers within ±1000000".into())
}

fn index(text: &str, length: usize, diagnostic: &str) -> Result<usize, String> {
    let value = text.parse::<i64>().map_err(|_| diagnostic.to_owned())?;
    let count = length as i64;
    let zero_based = if value > 0 {
        value - 1
    } else if value < 0 {
        count + value
    } else {
        -1
    };
    if !(0..count).contains(&zero_based) {
        return Err(diagnostic.to_owned());
    }
    Ok(zero_based as usize)
}

fn parse(source: &str) -> Result<Mesh, String> {
    let source = source.strip_prefix('\u{feff}').unwrap_or(source);
    let mut parser = Parser::default();
    let mut logical = String::new();
    let mut first = 0;
    let mut joining = false;
    for (i, raw) in source.lines().enumerate() {
        let line = raw.split_once('#').map_or(raw, |(head, _)| head).trim();
        let (line, continued) = if let Some(prefix) = line.strip_suffix('\\') {
            (prefix.trim_end(), true)
        } else {
            (line, false)
        };
        let result = if joining || continued {
            if !joining {
                first = i;
            }
            if logical.len() + line.len() + 1 > MAX_LINE_BYTES {
                return Err(format!(
                    "line {}: OBJ logical line exceeds 64 KiB",
                    first + 1
                ));
            }
            logical.push_str(line);
            logical.push(' ');
            joining = continued;
            if joining {
                continue;
            }
            let result = parser.record(&logical);
            logical.clear();
            result.map_err(|err| format!("line {}: {err}", first + 1))
        } else if line.len() <= MAX_LINE_BYTES {
            parser
                .record(line)
                .map_err(|err| format!("line {}: {err}", i + 1))
        } else {
            Err(format!("line {}: OBJ logical line exceeds 64 KiB", i + 1))
        };
        result?;
    }
    if joining {
        return Err(format!("line {}: incomplete OBJ continuation", first + 1));
    }
    parser.finish()
}

type Point2 = [f64; 2];
type Point3 = [f64; 3];

fn sub(a: Point3, b: Point3) -> Point3 {
    std::array::from_fn(|i| a[i] - b[i])
}

fn cross(a: Point3, b: Point3) -> Point3 {
    std::array::from_fn(|i| a[(i + 1) % 3] * b[(i + 2) % 3] - a[(i + 2) % 3] * b[(i + 1) % 3])
}

fn dot(a: Point3, b: Point3) -> f64 {
    a.into_iter().zip(b).map(|(x, y)| x * y).sum()
}

fn turn(a: Point2, b: Point2, c: Point2) -> f64 {
    (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])
}

fn intersect(a: Point2, b: Point2, c: Point2, d: Point2, eps: f64, edge_eps: f64) -> bool {
    let ab = [turn(a, b, c), turn(a, b, d)];
    let cd = [turn(c, d, a), turn(c, d, b)];
    fn opposite([a, b]: [f64; 2], eps: f64) -> bool {
        (a > eps && b < -eps) || (b > eps && a < -eps)
    }
    fn between(p: Point2, a: Point2, b: Point2, eps: f64) -> bool {
        (0..2).all(|i| p[i] >= a[i].min(b[i]) - eps && p[i] <= a[i].max(b[i]) + eps)
    }
    (opposite(ab, eps) && opposite(cd, eps))
        || (ab[0].abs() <= eps && between(c, a, b, edge_eps))
        || (ab[1].abs() <= eps && between(d, a, b, edge_eps))
        || (cd[0].abs() <= eps && between(a, c, d, edge_eps))
        || (cd[1].abs() <= eps && between(b, c, d, edge_eps))
}

fn triangulate(face: &[Corner], source: &[[f32; 3]]) -> Result<Vec<[usize; 3]>, String> {
    let n = face.len();
    let origin = source[face[0].pos].map(f64::from);
    let world = face
        .iter()
        .map(|corner| sub(source[corner.pos].map(f64::from), origin))
        .collect::<Vec<_>>();
    let scale = world
        .iter()
        .flatten()
        .copied()
        .map(f64::abs)
        .fold(0., f64::max);
    let edge_eps = (scale * 1e-12).max(1e-30);
    let eps = (scale * scale * 1e-12).max(1e-60);
    let mut normal = [0.; 3];
    for i in 0..n {
        let wedge = cross(world[i], world[(i + 1) % n]);
        for axis in 0..3 {
            normal[axis] += wedge[axis];
        }
    }
    let drop_axis = (0..3)
        .max_by(|&a, &b| normal[a].abs().total_cmp(&normal[b].abs()))
        .expect("three axes");
    if normal[drop_axis].abs() <= eps {
        return Err("native OBJ polygon has zero area or inconsistent winding".into());
    }
    if n > 4 {
        // Exported meshes often retain slightly warped quads: split them
        // along the deterministic projected diagonal, preserving all XYZ.
        // Larger warped n-gons have ambiguous surfaces; require the exporter
        // to triangulate those. All polygons still face the projection guards.
        let length = dot(normal, normal).sqrt();
        let flatness = (scale * 1e-4).max(edge_eps);
        if world
            .iter()
            .any(|&p| dot(normal, p).abs() / length > flatness)
        {
            return Err("native OBJ polygon is nonplanar; triangulate it in the exporter".into());
        }
    }
    let points = world
        .iter()
        .map(|p| [p[(drop_axis + 1) % 3], p[(drop_axis + 2) % 3]])
        .collect::<Vec<_>>();
    for i in 0..n {
        let next = (i + 1) % n;
        if (points[i][0] - points[next][0])
            .abs()
            .max((points[i][1] - points[next][1]).abs())
            <= edge_eps
        {
            return Err("native OBJ polygon has a repeated edge vertex".into());
        }
        for j in i + 1..n {
            let j_next = (j + 1) % n;
            if next == j || j_next == i {
                continue;
            }
            if intersect(
                points[i],
                points[next],
                points[j],
                points[j_next],
                eps,
                edge_eps,
            ) {
                return Err(
                    "native OBJ polygon intersects itself; triangulate it in the exporter".into(),
                );
            }
        }
    }
    let sense = normal[drop_axis].signum();
    if (0..n).all(|i| turn(points[i], points[(i + 1) % n], points[(i + 2) % n]) * sense > eps) {
        return Ok((1..n - 1).map(|i| [0, i, i + 1]).collect());
    }
    let mut ring: Vec<_> = (0..n).collect();
    let mut triangles = Vec::with_capacity(n - 2);
    while ring.len() > 3 {
        let len = ring.len();
        let ear = (0..len)
            .find(|&i| {
                let [a, b, c] = [ring[(i + len - 1) % len], ring[i], ring[(i + 1) % len]];
                if turn(points[a], points[b], points[c]) * sense <= eps {
                    return false;
                }
                !ring.iter().any(|&m| {
                    m != a
                        && m != b
                        && m != c
                        && turn(points[a], points[b], points[m]) * sense >= -eps
                        && turn(points[b], points[c], points[m]) * sense >= -eps
                        && turn(points[c], points[a], points[m]) * sense >= -eps
                })
            })
            .ok_or("cannot triangulate native OBJ polygon without a degenerate triangle")?;
        triangles.push([
            ring[(ear + len - 1) % len],
            ring[ear],
            ring[(ear + 1) % len],
        ]);
        ring.remove(ear);
    }
    if turn(points[ring[0]], points[ring[1]], points[ring[2]]) * sense <= eps {
        return Err("cannot triangulate native OBJ polygon without a degenerate triangle".into());
    }
    triangles.push([ring[0], ring[1], ring[2]]);
    Ok(triangles)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};

    fn signed_area(mesh: &Mesh, triangle: &[u32]) -> f64 {
        let [a, b, c] = std::array::from_fn(|i| {
            let s = triangle[i] as usize * 3;
            [
                f64::from(mesh.positions[s]),
                f64::from(mesh.positions[s + 1]),
            ]
        });
        turn(a, b, c)
    }

    #[test]
    fn polygon_faces_preserve_corner_order_winding_normal_seams_and_relative_indices() {
        let obj = "\u{feff}# negative v/vt/vn indices, a convex polygon, and a normal seam\n\
                   o Hull\n\
                   v 0 0 0\n\
                   v 2 0 0\n\
                   v 2 2 0\n\
                   v 0 2 0\n\
                   vt 0 0\n\
                   vt 1 0\n\
                   vt 1 1\n\
                   vt 0 1\n\
                   vn 0 0 2\n\
                   vn 0 0 -4\n\
                   s 1\n\
                   f -4/-4/-2 -3/-3/-2 \\\n\
                   -2/-2/-2 -1/-1/-2 # convex quad\n\
                   g Back\n\
                   f 1/1/2 3/3/2 2/2/2\n";
        let mesh = parse(obj).unwrap();
        mesh.validate_texture(false).unwrap();
        assert_eq!(mesh.indices, [0, 1, 2, 0, 2, 3, 4, 5, 6]);
        assert_eq!(
            &mesh.positions[..12],
            &[0., 0., 0., 2., 0., 0., 2., 2., 0., 0., 2., 0.]
        );
        assert_eq!(&mesh.uvs[..8], &[0., 0., 1., 0., 1., 1., 0., 1.]);
        assert_eq!(&mesh.normals[..3], &[0., 0., 1.]);
        assert_eq!(&mesh.normals[mesh.normals.len() - 3..], &[0., 0., -1.]);
        assert!(signed_area(&mesh, &mesh.indices[..3]) > 0.);
        assert!(signed_area(&mesh, &mesh.indices[6..]) < 0.);
    }

    #[test]
    fn ear_clips_both_windings_and_keeps_collinear_corners() {
        let data = "v 0 0 0\nv 1 0 0\nv 2 0 0\nv 2 2 0\nv 1 .7 0\nv 0 2 0\n";
        for (order, sign) in [("1 2 3 4 5 6", 1.0), ("6 5 4 3 2 1", -1.0)] {
            let model = parse(&format!("{data}f {order}")).unwrap();
            assert_eq!(model.positions.len(), 18);
            assert_eq!(model.indices.len(), 12);
            let areas = model
                .indices
                .chunks_exact(3)
                .map(|t| signed_area(&model, t) * sign)
                .collect::<Vec<_>>();
            assert!(areas.iter().all(|x| *x > 0.));
            assert!((areas.iter().sum::<f64>() - 5.4).abs() < 1e-5);
            assert!((0..6).all(|i| model.indices.contains(&i)));
        }
    }

    #[test]
    fn warped_quads_keep_xyz_winding_and_reject_projected_crossings() {
        let quad = "v 0 0 0\nv 3 0 0\nv 3 3 1\nv 0 3 0\n";
        let mesh = parse(&format!("{quad}f 1 2 3 4")).unwrap();
        assert_eq!(mesh.indices, [0, 1, 2, 0, 2, 3]);
        assert_eq!(
            mesh.positions,
            [0., 0., 0., 3., 0., 0., 3., 3., 1., 0., 3., 0.]
        );
        let reverse = parse(&format!("{quad}f 4 3 2 1")).unwrap();
        assert!(reverse
            .indices
            .chunks_exact(3)
            .all(|t| signed_area(&reverse, t) < 0.));
        let twisted = "v 0 0 0\nv 3 2 .1\nv 0 2 .2\nv 2 0 .5\nf 1 2 3 4";
        assert!(parse(twisted).unwrap_err().contains("intersects itself"));
    }

    #[test]
    fn rejects_invalid_faces_geometry_and_unsupported_surface_records() {
        let geometry = "v 0 0 0\nv 3 2 0\nv 0 2 0\nv 2 0 0\n";
        let crossing = parse(&format!("{geometry}f 1 2 3 4")).unwrap_err();
        assert!(crossing.contains("intersects itself"), "{crossing}");
        let nonplanar = "v 0 0 0\nv 3 0 0\nv 3 3 0\nv 1 3 2\nv 0 2 0\nf 1 2 3 4 5";
        assert!(parse(nonplanar).unwrap_err().contains("nonplanar"));
        for (obj, expected) in [
            ("v NaN 0 0", "finite numbers"),
            ("v 1 1 1 0", "nonzero homogeneous weight"),
            ("vn 0 0 0", "nonzero XYZ normal"),
            ("vt 0 0 1", "two-dimensional"),
            ("curv 1 2", "unsupported native OBJ record"),
            ("v 0 0 0\nv 0 1 0\nv 1 1 0\nf 1 2 -4", "vertex index"),
            (
                "v 0 0 0\nv 0 1 0\nv 1 1 0\nvt 0 0\nf 1/2 2/1 3/1",
                "valid OBJ UV index",
            ),
        ] {
            assert!(parse(obj).unwrap_err().contains(expected), "{obj:?}");
        }
    }

    #[test]
    fn supports_positions_and_normals_without_uvs_and_bounded_repeat() {
        let base = "v 0 0 0\nv 0 1 0\nv 1 1 0\n";
        let geometric = parse(&format!("{base}vn 0 0 2\nf 1//1 2//1 3//1")).unwrap();
        assert_eq!(geometric.normals, [0., 0., 1., 0., 0., 1., 0., 0., 1.]);
        assert!(geometric.uvs.is_empty());
        assert!(geometric
            .validate_texture(true)
            .unwrap_err()
            .contains("face corner"));
        let valid = parse(&format!(
            "{base}vt -1.5 0\nvt 4 1\nvt 65536 -3\nf 1/1 2/2 3/3"
        ))
        .unwrap();
        assert!(valid
            .validate_texture(false)
            .unwrap_err()
            .contains("normalized UVs"));
        valid.validate_texture(true).unwrap();
        assert_eq!(valid.uvs, [-1.5, 0., 4., 1., 65536., -3.]);
        let invalid = parse(&format!("{base}vt 65537 0\nf 1/1 2/1 3/1")).unwrap();
        assert!(invalid
            .validate_texture(true)
            .unwrap_err()
            .contains("65536"));
    }

    #[test]
    fn visible_repeat_fixture_has_one_concave_face_and_authored_uv_range() {
        let source =
            include_str!("../../../../mui/examples/assets/native_scene3d_obj_repeated.obj");
        let model = parse(source).unwrap();
        assert_eq!(model.indices.len(), 9);
        assert_eq!(model.normals.len(), 15);
        assert_eq!(model.material_record, Some("mtllib"));
        model.validate_texture(true).unwrap();
        assert!(model.validate_texture(false).is_err());
    }

    #[test]
    fn caches_geometry_while_material_override_stays_explicit() {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let dir = std::env::temp_dir().join(format!(
            "mocida-obj-import-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        std::fs::create_dir(&dir).unwrap();
        struct Temp(PathBuf);
        impl Drop for Temp {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let temp = Temp(dir);
        let path = temp.0.join("asset.obj");
        std::fs::write(&path, "mtllib not-present/never-read.mtl\nusemtl Wood\n            v 0 0 0\nv 0 1 0\nv 1 1 0\nvt -1.5 0\nvt 4 1\nvt 1 -3\nf 1/1 2/2 3/3").unwrap();
        let canonical = path.canonicalize().unwrap();
        let mut cache = Cache::default();
        assert!(cache
            .load_path(canonical.clone(), true, true, false)
            .unwrap_err()
            .contains("external materials"));
        let mesh = cache
            .load_path(canonical.clone(), true, true, true)
            .unwrap();
        assert!(cache
            .load_path(canonical.clone(), true, false, true)
            .unwrap_err()
            .contains("normalized UVs"));
        std::fs::write(&path, "v 0 0 0\nv 0 1 0\nv 3 1 0\nf 1 2 3").unwrap();
        let second = cache
            .load_path(canonical.clone(), true, true, true)
            .unwrap();
        assert!(Rc::ptr_eq(&mesh, &second));
        let reloaded = Cache::default()
            .load_path(canonical, false, false, false)
            .unwrap();
        assert_eq!(reloaded.positions[6], 3.0);
    }
}
