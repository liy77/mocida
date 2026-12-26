use std::cell::RefCell;
use std::collections::{HashMap, HashSet, VecDeque};
use std::fs;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::time::SystemTime;

use gltf::{buffer::Source, material::AlphaMode, mesh::Mode};
use mocida::Color;

#[cfg(any(feature="native-scene3d",feature="webgpu"))]
#[path="glb_animation.rs"]
pub(crate) mod animation;

pub(crate) struct Part {
    morph: Vec<Vec<[f32;3]>>,
    pub emissive_map: Option<PartTexture>,
    pub emissive: [f32;3],
    node: usize,
    skin: Option<usize>,
    pub positions: Vec<[f32; 3]>,
    pub normals: Option<Vec<[f32; 3]>>,
    pub tangents: Option<Vec<[f32; 4]>>,
    pub indices: Vec<u32>,
    pub color: Color,
    pub texture: Option<PartTexture>,
    pub metallic_roughness: Option<PartTexture>,
    pub normal_map: Option<PartTexture>,
    pub occlusion: Option<PartTexture>,
    pub uv: Vec<f32>,
    pub cull_back_faces: bool,
    pub metallic: f32,
    pub roughness: f32,
    /// Optional skinning (JOINTS_0 / WEIGHTS_0) — applied when a clip is sampled.
    pub joints: Option<Vec<[u16; 4]>>,
    pub weights: Option<Vec<[f32; 4]>>,
    path: String,
}

pub(crate) struct PartTexture {
    pub image: Rc<[u8]>,
    pub uv: Vec<f32>,
    pub force_opaque: bool,
    pub cutoff: f32,
}

pub(crate) struct Model {
    pub parts: Vec<Part>,
    pub bounds: ([f32; 3], [f32; 3]),
}

impl Part {
    pub fn matches(&self, part: &str) -> bool {
        part.is_empty()
            || self.path == part
            || self
                .path
                .strip_suffix(part)
                .is_some_and(|prefix| prefix.ends_with('/'))
    }
}

struct CachedModel {
    path: PathBuf,
    stamp: (Option<SystemTime>, u64),
    model: Rc<Model>,
    bytes: usize,
}

const MODEL_CACHE_BYTES: usize = 128 * 1024 * 1024;
const MODEL_CACHE_ENTRIES: usize = 128;

impl Model {
    fn retained_bytes(&self) -> usize {
        fn vector<T>(values: &Vec<T>) -> usize {
            values.capacity().saturating_mul(std::mem::size_of::<T>())
        }
        fn texture(value: &Option<PartTexture>, seen: &mut HashSet<usize>) -> usize {
            value.as_ref().map_or(0, |texture| {
                let image = if seen.insert(texture.image.as_ptr() as usize) {
                    texture.image.len().saturating_add(2 * std::mem::size_of::<usize>())
                } else { 0 };
                image.saturating_add(vector(&texture.uv))
            })
        }
        let mut images = HashSet::new();
        let mut bytes = std::mem::size_of::<Self>().saturating_add(vector(&self.parts));
        for part in &self.parts {
            for allocation in [
                vector(&part.positions), vector(&part.indices), vector(&part.uv), part.path.capacity(),
                part.normals.as_ref().map_or(0, vector), part.tangents.as_ref().map_or(0, vector),
                part.joints.as_ref().map_or(0, vector), part.weights.as_ref().map_or(0, vector),
                texture(&part.texture, &mut images), texture(&part.metallic_roughness, &mut images),
                texture(&part.normal_map, &mut images), texture(&part.occlusion, &mut images),
            ] { bytes = bytes.saturating_add(allocation); }
        }
        bytes
    }
}

struct ModelCache {
    entries: VecDeque<CachedModel>,
    bytes: usize,
    limit: usize,
}

impl Default for ModelCache {
    fn default() -> Self {
        let limit = std::env::var("MOCIDA_MODEL_CACHE_BYTES").ok()
            .and_then(|value| value.parse::<usize>().ok()).unwrap_or(MODEL_CACHE_BYTES);
        Self { entries: VecDeque::new(), bytes: 0, limit }
    }
}

impl ModelCache {
    fn remove(&mut self, index: usize) -> Option<CachedModel> {
        let entry = self.entries.remove(index)?;
        self.bytes = self.bytes.saturating_sub(entry.bytes);
        Some(entry)
    }

    fn get(&mut self, path: &Path, stamp: (Option<SystemTime>, u64)) -> Option<Rc<Model>> {
        let index = self.entries.iter().position(|entry| entry.path == path)?;
        let entry = self.remove(index)?;
        if entry.stamp != stamp { return None; }
        let model = entry.model.clone();
        self.bytes = self.bytes.saturating_add(entry.bytes);
        self.entries.push_front(entry);
        Some(model)
    }

    fn insert(&mut self, path: PathBuf, stamp: (Option<SystemTime>, u64), model: Rc<Model>) {
        if let Some(index) = self.entries.iter().position(|entry| entry.path == path) { self.remove(index); }
        let bytes = model.retained_bytes().saturating_add(path.capacity());
        // An oversized live model remains usable by its scene, but the cache
        // must not pin it in memory after that scene has been closed.
        if bytes > self.limit { self.trace("bypass"); return; }
        while !self.entries.is_empty() && (self.entries.len() >= MODEL_CACHE_ENTRIES
            || self.bytes.saturating_add(bytes) > self.limit) {
            self.remove(self.entries.len() - 1);
        }
        self.bytes = self.bytes.saturating_add(bytes);
        self.entries.push_front(CachedModel { path, stamp, model, bytes });
        self.trace("insert");
    }

    fn clear(&mut self) {
        self.entries.clear();
        self.bytes = 0;
        self.trace("clear");
    }

    fn trace(&self, operation: &str) {
        if std::env::var_os("MOCIDA_MODEL_CACHE_TRACE").is_some() {
            eprintln!("mocida model cache: {operation} entries={} bytes={} limit={}", self.entries.len(), self.bytes, self.limit);
        }
    }
}

thread_local! {
    static CACHE: RefCell<ModelCache> = RefCell::new(ModelCache::default());
}

pub(crate) fn clear_model_cache() { CACHE.with_borrow_mut(ModelCache::clear); }

#[cfg(test)]
mod cache_tests {
    use super::*;

    #[test]
    fn skinning_uses_each_parts_own_palette_and_identity_default() {
        let gltf = gltf::Gltf::from_slice(br#"{"asset":{"version":"2.0"},"nodes":[{},{}],"skins":[{"joints":[0]},{"joints":[1]}]}"#).unwrap();
        fn part(skin_index: Option<usize>) -> Part {
            Part {
                node: 0, morph: vec![], emissive: [0.; 3], emissive_map: None,
                positions: vec![[0.0, 0.0, 0.0]], normals: None, tangents: None,
                indices: vec![], color: Color::WHITE, texture: None, metallic_roughness: None,
                normal_map: None, occlusion: None, uv: vec![], cull_back_faces: false,
                metallic: 0.0, roughness: 0.5, joints: Some(vec![[0, 0, 0, 0]]),
                weights: Some(vec![[1.0, 0.0, 0.0, 0.0]]), skin: skin_index, path: String::new(),
            }
        }
        let identity = [[1.0, 0.0, 0.0, 0.0], [0.0, 1.0, 0.0, 0.0], [0.0, 0.0, 1.0, 0.0], [0.0, 0.0, 0.0, 1.0]];
        let mut a = identity;
        let mut b = identity;
        a[3][0] = 2.0;
        b[3][0] = 7.0;
        let mut parts = [part(Some(0)), part(Some(1)), part(None)];
        skin_parts(&gltf, &[], &[(0, a), (1, b)].into_iter().collect(), &mut parts);
        assert_eq!(parts[0].positions[0], [2.0, 0.0, 0.0]);
        assert_eq!(parts[1].positions[0], [7.0, 0.0, 0.0]);
        assert_eq!(parts[2].positions[0], [0.0, 0.0, 0.0]);
    }

    fn model(vertices: usize) -> Rc<Model> {
        Rc::new(Model { bounds: ([0.0; 3], [1.0; 3]), parts: vec![Part {
            node: 0, morph: vec![], emissive: [0.; 3], emissive_map: None,
            positions: Vec::with_capacity(vertices), normals: None, tangents: None,
            indices: Vec::new(), color: Color::WHITE, texture: None, metallic_roughness: None,
            normal_map: None, occlusion: None, uv: Vec::new(), cull_back_faces: false,
            metallic: 0.0, roughness: 0.5, joints: None, weights: None, skin: None, path: String::new(),
        }] })
    }

    #[test]
    fn byte_budget_evicts_least_recent_and_does_not_pin_oversized_models() {
        let first = model(128);
        let cost = first.retained_bytes() + PathBuf::from("one").capacity();
        let mut cache = ModelCache { entries: VecDeque::new(), bytes: 0, limit: cost * 2 };
        let stamp = (None, 1);
        cache.insert("one".into(), stamp, first.clone());
        cache.insert("two".into(), stamp, model(128));
        assert!(cache.get(Path::new("one"), stamp).is_some());
        cache.insert("tri".into(), stamp, model(128));
        assert!(cache.get(Path::new("two"), stamp).is_none());
        assert!(cache.get(Path::new("one"), stamp).is_some());
        assert!(cache.bytes <= cache.limit);
        let oversized = model(1024);
        let weak = Rc::downgrade(&oversized);
        cache.insert("big".into(), stamp, oversized);
        assert!(weak.upgrade().is_none(), "cache retained the oversized allocation");
    }

    #[test]
    fn changed_files_and_explicit_invalidation_release_cache_ownership() {
        let first = model(128);
        let weak = Rc::downgrade(&first);
        let mut cache = ModelCache { entries: VecDeque::new(), bytes: 0, limit: 100_000 };
        cache.insert("one".into(), (None, 1), first);
        assert!(cache.get(Path::new("one"), (None, 2)).is_none());
        assert!(weak.upgrade().is_none());
        assert_eq!(cache.bytes, 0);
        let next = model(128);
        let weak = Rc::downgrade(&next);
        cache.insert("one".into(), (None, 2), next);
        cache.clear();
        assert!(weak.upgrade().is_none());
        assert_eq!(cache.bytes, 0);
    }

    #[test]
    fn accounting_counts_reserved_geometry_and_deduplicates_shared_image_storage() {
        let mut value = model(128);
        let before = value.retained_bytes();
        assert!(before >= 128 * std::mem::size_of::<[f32; 3]>());
        let image: Rc<[u8]> = vec![1; 8192].into();
        let part = &mut Rc::get_mut(&mut value).unwrap().parts[0];
        part.texture = Some(PartTexture { image: image.clone(), uv: Vec::new(), force_opaque: true, cutoff: 0.5 });
        part.normal_map = Some(PartTexture { image, uv: Vec::new(), force_opaque: true, cutoff: 0.5 });
        assert_eq!(value.retained_bytes() - before, 8192 + 2 * std::mem::size_of::<usize>());
    }

    /// Native allocator probe over real asset data. The opt-in legacy mode is
    /// confined to this ignored test so the old retention can be measured.
    #[test]
    #[ignore = "requires MOCIDA_MEMORY_MODEL and a process memory sampler"]
    fn real_asset_cache_memory_probe() {
        let source = PathBuf::from(std::env::var_os("MOCIDA_MEMORY_MODEL").expect("MOCIDA_MEMORY_MODEL"));
        let legacy = std::env::var_os("MOCIDA_MEMORY_PROBE_LEGACY").is_some();
        let began = std::time::Instant::now();
        let stamp = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_millis();
        let root = std::env::temp_dir().join(format!("mocida-cache-probe-{}-{stamp}", std::process::id()));
        let models = root.join("models");
        std::fs::create_dir_all(&models).unwrap();
        let prior = std::env::var_os("MOCIDAD_PROJECT");
        std::env::set_var("MOCIDAD_PROJECT", &root);
        clear_model_cache();
        let paths: Vec<_> = (0..24).map(|i| models.join(format!("model-{i:02}.glb"))).collect();
        for path in &paths { std::fs::hard_link(&source, path).unwrap(); }
        let mut old_cache = HashMap::<usize, Rc<Model>>::new();
        for round in 0..4 {
            for (index, path) in paths.iter().enumerate() {
                let model = if legacy {
                    old_cache.entry(index).or_insert_with(|| Rc::new(read_model(path).unwrap())).clone()
                } else {
                    project_model(&format!("models/model-{index:02}.glb")).unwrap()
                };
                assert!(!model.parts.is_empty());
                drop(model);
                std::thread::sleep(std::time::Duration::from_millis(180));
            }
            let (entries, bytes) = if legacy {
                (old_cache.len(), old_cache.values().map(|m| m.retained_bytes()).sum())
            } else {
                CACHE.with_borrow(|cache| { assert!(cache.bytes <= cache.limit); (cache.entries.len(), cache.bytes) })
            };
            eprintln!("MODEL_MEMORY_PROBE elapsed={:.3} legacy={legacy} round={round} entries={entries} bytes={bytes}", began.elapsed().as_secs_f64());
        }
        old_cache.clear(); clear_model_cache();
        eprintln!("MODEL_MEMORY_PROBE elapsed={:.3} phase=cleared", began.elapsed().as_secs_f64());
        std::thread::sleep(std::time::Duration::from_secs(3));
        for path in paths { std::fs::remove_file(path).unwrap(); }
        std::fs::remove_dir(&models).unwrap(); std::fs::remove_dir(&root).unwrap();
        if let Some(value) = prior { std::env::set_var("MOCIDAD_PROJECT", value); }
        else { std::env::remove_var("MOCIDAD_PROJECT"); }
    }
}

pub(crate) fn project_asset(relative: &str) -> Option<PathBuf> {
    let root = std::env::var_os("MOCIDAD_PROJECT")
        .map(PathBuf::from)
        .or_else(|| std::env::current_dir().ok())?
        .canonicalize()
        .ok()?;
    let relative = Path::new(relative);
    if relative.is_absolute() {
        return None;
    }
    let path = root.join(relative).canonicalize().ok()?;
    path.starts_with(&root).then_some(path)
}

pub(crate) fn project_model(relative: &str) -> Option<Rc<Model>> {
    project_model_clip(relative, "", 0.0)
}

/// Load a model; when `clip` is non-empty, sample that glTF animation at `time`.
pub(crate) fn project_model_clip(relative: &str, clip: &str, time: f32) -> Option<Rc<Model>> {
    let path = project_asset(relative)?;
    let extension = path.extension()?.to_str()?;
    let is_obj = extension.eq_ignore_ascii_case("obj");
    if !is_obj && !extension.eq_ignore_ascii_case("glb") {
        return None;
    }
    let metadata = fs::metadata(&path).ok()?;
    let stamp = (metadata.modified().ok(), metadata.len());
    // Animated poses are not cached (time scrubbing); bind pose still is.
    let use_cache = clip.is_empty();
    if use_cache {
        let hit = CACHE.with_borrow_mut(|cache| cache.get(&path, stamp));
        if hit.is_some() {
            return hit;
        }
    }
    let model = Rc::new(if is_obj {
        read_obj(&path)?
    } else {
        read_model_posed(&path, clip, time)?
    });
    if use_cache {
        CACHE.with_borrow_mut(|cache| cache.insert(path, stamp, model.clone()));
    }
    Some(model)
}

fn obj_index(raw: &str, len: usize) -> Option<usize> {
    let raw: isize = raw.parse().ok()?;
    let index = if raw > 0 { raw - 1 } else if raw < 0 {
        isize::try_from(len).ok()?.checked_add(raw)?
    } else {
        return None;
    };
    usize::try_from(index).ok().filter(|&index| index < len)
}

fn obj_vector<const N: usize>(values: &mut std::str::SplitWhitespace<'_>) -> Option<[f32; N]> {
    let mut vector = [0.0_f32; N];
    for value in &mut vector {
        *value = values.next()?.parse().ok()?;
        if !value.is_finite() { return None; }
    }
    Some(vector)
}

fn read_obj(path: &Path) -> Option<Model> {
    let text = fs::read_to_string(path).ok()?;
    let mut source_positions = Vec::new();
    let mut source_uv = Vec::new();
    let mut source_normals = Vec::new();
    let mut positions = Vec::new();
    let mut normals = Vec::new();
    let mut uv = Vec::new();
    let mut indices = Vec::new();
    let mut corners = HashMap::new();
    let mut complete_uv = true;
    let mut complete_normals = true;
    let mut low = [f32::INFINITY; 3];
    let mut high = [f32::NEG_INFINITY; 3];
    for line in text.lines() {
        let mut fields = line.split('#').next()?.split_whitespace();
        match fields.next() {
            Some("v") => source_positions.push(obj_vector::<3>(&mut fields)?),
            Some("vt") => source_uv.push(obj_vector::<2>(&mut fields)?),
            Some("vn") => source_normals.push(obj_vector::<3>(&mut fields)?),
            Some("f") => {
                let mut face = Vec::new();
                for corner in fields {
                    let mut fields = corner.split('/');
                    let position = obj_index(fields.next()?, source_positions.len())?;
                    let texcoord = fields.next().and_then(|raw| obj_index(raw, source_uv.len()));
                    let normal = fields.next().and_then(|raw| obj_index(raw, source_normals.len()));
                    let id = *corners.entry((position, texcoord, normal)).or_insert_with(|| {
                        let id = positions.len() as u32;
                        let point = source_positions[position];
                        for (axis, value) in point.into_iter().enumerate() {
                            low[axis] = low[axis].min(value);
                            high[axis] = high[axis].max(value);
                        }
                        positions.push(point);
                        complete_uv &= texcoord.is_some();
                        complete_normals &= normal.is_some();
                        uv.extend(texcoord.map_or([0.0; 2], |index| source_uv[index]));
                        normals.push(normal.map_or([0.0; 3], |index| source_normals[index]));
                        id
                    });
                    face.push(id);
                }
                for pair in face.get(1..).unwrap_or_default().windows(2) {
                    indices.extend_from_slice(&[face[0], pair[0], pair[1]]);
                }
            }
            _ => {}
        }
    }
    if indices.is_empty() { return None; }
    let part = Part {
        node: 0, skin: None, morph:vec![], emissive:[0.;3], emissive_map:None,
        positions,
        normals: complete_normals.then_some(normals),
        tangents: None,
        indices,
        color: Color::WHITE,
        texture: None,
        metallic_roughness: None,
        normal_map: None,
        occlusion: None,
        uv: if complete_uv { uv } else { Vec::new() },
        cull_back_faces: false,
        metallic: 0.0,
        roughness: 0.5,
        joints: None,
        weights: None,
        path: String::new(),
    };
    Some(Model { parts: vec![part], bounds: (low, high) })
}

type Matrix = [[f32; 4]; 4];

fn transform(matrix: Matrix, point: [f32; 4]) -> [f32; 4] {
    std::array::from_fn(|row| (0..4).map(|col| matrix[col][row] * point[col]).sum())
}

fn normal_basis(matrix: Matrix) -> ([[f64; 3]; 3], f64) {
    let columns = matrix.map(|[x, y, z, _]| [f64::from(x), f64::from(y), f64::from(z)]);
    let cross = |[ax, ay, az]: [f64; 3], [bx, by, bz]: [f64; 3]| {
        [ay * bz - az * by, az * bx - ax * bz, ax * by - ay * bx]
    };
    let cofactors = [
        cross(columns[1], columns[2]),
        cross(columns[2], columns[0]),
        cross(columns[0], columns[1]),
    ];
    let determinant = columns[0]
        .into_iter()
        .zip(cofactors[0])
        .map(|(a, b)| a * b)
        .sum();
    (cofactors, determinant)
}

fn model_normal(basis: [[f64; 3]; 3], determinant: f64, normal: [f32; 3]) -> Option<[f32; 3]> {
    if !determinant.is_finite() || determinant == 0.0 {
        return None;
    }
    // The cofactor matrix is the inverse transpose times the determinant.
    // Normalizing removes the determinant's magnitude, retaining its sign.
    let v: [f64; 3] = std::array::from_fn(|row| {
        (0..3)
            .map(|col| basis[col][row] * f64::from(normal[col]))
            .sum()
    });
    let length = v[0].hypot(v[1]).hypot(v[2]);
    (length.is_finite() && length > 0.0)
        .then(|| v.map(|component| (component * determinant.signum() / length) as f32))
}

fn sample_f32(times: &[f32], values: &[f32], stride: usize, t: f32) -> Option<Vec<f32>> {
    if times.is_empty() || values.len() < stride || values.len() % stride != 0 {
        return None;
    }
    let n = times.len();
    if n * stride != values.len() {
        return None;
    }
    if t <= times[0] {
        return Some(values[..stride].to_vec());
    }
    if t >= times[n - 1] {
        return Some(values[(n - 1) * stride..].to_vec());
    }
    let mut i = 0usize;
    while i + 1 < n && !(times[i] <= t && t <= times[i + 1]) {
        i += 1;
    }
    let t0 = times[i];
    let t1 = times[i + 1];
    let u = if (t1 - t0).abs() < 1e-8 { 0.0 } else { (t - t0) / (t1 - t0) };
    let a = &values[i * stride..(i + 1) * stride];
    let b = &values[(i + 1) * stride..(i + 2) * stride];
    Some(
        a.iter()
            .zip(b.iter())
            .map(|(x, y)| x + (y - x) * u)
            .collect(),
    )
}

fn trs_matrix(t: [f32; 3], q: [f32; 4], s: [f32; 3]) -> Matrix {
    let [x, y, z, w] = q;
    let [sx, sy, sz] = s;
    let xx = x * x;
    let yy = y * y;
    let zz = z * z;
    let xy = x * y;
    let xz = x * z;
    let yz = y * z;
    let wx = w * x;
    let wy = w * y;
    let wz = w * z;
    [
        [
            (1.0 - 2.0 * (yy + zz)) * sx,
            (2.0 * (xy + wz)) * sx,
            (2.0 * (xz - wy)) * sx,
            0.0,
        ],
        [
            (2.0 * (xy - wz)) * sy,
            (1.0 - 2.0 * (xx + zz)) * sy,
            (2.0 * (yz + wx)) * sy,
            0.0,
        ],
        [
            (2.0 * (xz + wy)) * sz,
            (2.0 * (yz - wx)) * sz,
            (1.0 - 2.0 * (xx + yy)) * sz,
            0.0,
        ],
        [t[0], t[1], t[2], 1.0],
    ]
}

fn sample_animation(
    gltf: &gltf::Gltf,
    blob: &[u8],
    clip: &str,
    time: f32,
) -> HashMap<usize, Matrix> {
    let mut out = HashMap::new();
    let Some(anim) = gltf
        .document
        .animations()
        .find(|a| a.name().is_some_and(|n| n == clip))
        .or_else(|| {
            if clip.is_empty() {
                None
            } else {
                gltf.document.animations().next()
            }
        })
    else {
        return out;
    };
    // Per-node TRS accumulators (start from bind pose defaults).
    let mut trans: HashMap<usize, [f32; 3]> = HashMap::new();
    let mut rot: HashMap<usize, [f32; 4]> = HashMap::new();
    let mut scale: HashMap<usize, [f32; 3]> = HashMap::new();
    for node in gltf.document.nodes() {
        let (t, r, s) = match node.transform() {
            gltf::scene::Transform::Decomposed {
                translation,
                rotation,
                scale,
            } => (translation, rotation, scale),
            gltf::scene::Transform::Matrix { .. } => continue,
        };
        trans.insert(node.index(), t);
        rot.insert(node.index(), r);
        scale.insert(node.index(), s);
    }
    for channel in anim.channels() {
        let reader = channel.reader(|buffer| match buffer.source() {
            Source::Bin if buffer.length() <= blob.len() => Some(blob),
            _ => None,
        });
        let Some(inputs) = reader.read_inputs() else {
            continue;
        };
        let times: Vec<f32> = inputs.collect();
        let target = channel.target();
        let node = target.node().index();
        match reader.read_outputs() {
            Some(gltf::animation::util::ReadOutputs::Translations(v)) => {
                let values: Vec<f32> = v.flatten().collect();
                if let Some(sample) = sample_f32(&times, &values, 3, time) {
                    trans.insert(node, [sample[0], sample[1], sample[2]]);
                }
            }
            Some(gltf::animation::util::ReadOutputs::Rotations(v)) => {
                let values: Vec<f32> = v.into_f32().flatten().collect();
                if let Some(sample) = sample_f32(&times, &values, 4, time) {
                    rot.insert(node, [sample[0], sample[1], sample[2], sample[3]]);
                }
            }
            Some(gltf::animation::util::ReadOutputs::Scales(v)) => {
                let values: Vec<f32> = v.flatten().collect();
                if let Some(sample) = sample_f32(&times, &values, 3, time) {
                    scale.insert(node, [sample[0], sample[1], sample[2]]);
                }
            }
            _ => {}
        }
    }
    for (idx, t) in &trans {
        let q = rot.get(idx).copied().unwrap_or([0.0, 0.0, 0.0, 1.0]);
        let s = scale.get(idx).copied().unwrap_or([1.0, 1.0, 1.0]);
        out.insert(*idx, trs_matrix(*t, q, s));
    }
    out
}

pub(crate) fn read_model(path: &Path) -> Option<Model> {
    read_model_posed(path, "", 0.0)
}

fn read_model_posed(path: &Path, clip: &str, time: f32) -> Option<Model> {
    let gltf = gltf::Gltf::open(path).ok()?;
    read_document(&gltf,clip,time,false)
}

fn read_document(gltf:&gltf::Gltf,clip:&str,time:f32,raw:bool)->Option<Model>{
    let blob = gltf.blob.as_deref()?;
    let overrides = if clip.is_empty() {
        HashMap::new()
    } else {
        sample_animation(&gltf, blob, clip, time)
    };
    let scene = gltf
        .document
        .default_scene()
        .or_else(|| gltf.document.scenes().next())?;
    let identity = std::array::from_fn(|column| {
        std::array::from_fn(|row| if row == column { 1.0 } else { 0.0 })
    });
    let mut pending: Vec<_> = scene
        .nodes()
        .map(|node| (node, identity, String::new()))
        .collect();
    let mut visited = HashSet::new();
    let mut images: HashMap<usize, Rc<[u8]>> = HashMap::new();
    let mut morph_budget=2_000_000usize;
    let mut parts = Vec::new();
    let mut node_globals: HashMap<usize, Matrix> = HashMap::new();
    let mut low = [f32::INFINITY; 3];
    let mut high = [f32::NEG_INFINITY; 3];
    while let Some((node, parent, mut name)) = pending.pop() {
        if !visited.insert(node.index()) {
            continue;
        }
        let local = overrides
            .get(&node.index())
            .copied()
            .unwrap_or_else(|| node.transform().matrix());
        let matrix = local.map(|column| transform(parent, column));
        node_globals.insert(node.index(), matrix);
        if let Some(local_name) = node.name() {
            if !name.is_empty() {
                name.push('/');
            }
            name.push_str(local_name);
        }
        pending.extend(node.children().map(|child| (child, matrix, name.clone())));
        let Some(mesh) = node.mesh() else { continue };
        let skin_index = node.skin().map(|skin| skin.index());
        let will_skin = raw || skin_index.is_some() && !clip.is_empty();
        let (basis, determinant) = normal_basis(matrix);
        for primitive in mesh.primitives() {
            let mode = primitive.mode();
            if !matches!(
                mode,
                Mode::Triangles | Mode::TriangleStrip | Mode::TriangleFan
            ) {
                continue;
            }
            let reader = primitive.reader(|buffer| match buffer.source() {
                Source::Bin if buffer.length() <= blob.len() => Some(blob),
                _ => None,
            });
            let Some(vertices) = reader.read_positions() else {
                continue;
            };
            // Skinned meshes stay in bind pose until `skin_parts` runs.
            let mut positions:Vec<[f32;3]>=vertices.collect();
            let mut morph=Vec::new();
            let defaults=node.weights().or_else(||mesh.weights());
            for (index,(dp,_,_)) in reader.read_morph_targets().enumerate(){
                if index>=64{return None;}
                morph_budget=morph_budget.checked_sub(positions.len())?;
                let delta=dp.map(|v|v.collect::<Vec<_>>()).unwrap_or_else(||vec![[0.;3];positions.len()]);
                if delta.len()!=positions.len() || delta.iter().flatten().any(|v|!v.is_finite()){return None;}
                if raw { morph.push(delta); }
                else if let Some(weight)=defaults.and_then(|w|w.get(index)){
                    for (p,d) in positions.iter_mut().zip(delta){
                        for axis in 0..3{p[axis]+=d[axis]*weight;}
                    }
                }
            }
            if !will_skin {
                for point in &mut positions {
                    let [x,y,z]=*point;
                    let [x,y,z,_]=transform(matrix,[x,y,z,1.]);
                    *point=[x,y,z];
                }
            }
            if positions.iter().flatten().any(|value| !value.is_finite()) {
                continue;
            }
            let normals = reader.read_normals().and_then(|normals| {
                let normals = if will_skin {
                    Some(normals.collect::<Vec<_>>())
                } else {
                    normals
                        .map(|normal| model_normal(basis, determinant, normal))
                        .collect::<Option<Vec<_>>>()
                }?;
                (normals.len() == positions.len()).then_some(normals)
            });
            let indices: Vec<_> = match reader.read_indices() {
                Some(indices) => indices.into_u32().collect(),
                None if primitive.indices().is_none() => {
                    (0..u32::try_from(positions.len()).ok()?).collect()
                }
                None => continue,
            };
            if indices.len() < 3
                || indices
                    .iter()
                    .any(|&index| index as usize >= positions.len())
            {
                continue;
            }
            let mut indices: Vec<_> = match mode {
                Mode::TriangleStrip => indices
                    .windows(3)
                    .enumerate()
                    .flat_map(|(i, tri)| [tri[i % 2], tri[1 - i % 2], tri[2]])
                    .collect(),
                Mode::TriangleFan => indices[1..]
                    .windows(2)
                    .flat_map(|edge| [indices[0], edge[0], edge[1]])
                    .collect(),
                _ => indices,
            };
            if determinant < 0.0 {
                for triangle in indices.chunks_exact_mut(3) {
                    triangle.swap(1, 2);
                }
            }
            for index in &indices {
                for (axis, value) in positions[*index as usize].into_iter().enumerate() {
                    low[axis] = low[axis].min(value);
                    high[axis] = high[axis].max(value);
                }
            }
            let material = primitive.material();
            let pbr = material.pbr_metallic_roughness();
            let [r, g, b, a] = pbr.base_color_factor();
            let alpha_mode = material.alpha_mode();
            let threshold = material.alpha_cutoff().unwrap_or(0.5);
            let mut load_map = |tex_coord: u32, image_index: usize, view_offset: usize, view_len: usize,
                                force_opaque: bool, cutoff: f32|
             -> Option<PartTexture> {
                let uv: Vec<_> = reader
                    .read_tex_coords(tex_coord)?
                    .into_f32()
                    .flatten()
                    .collect();
                if uv.len() != 2 * positions.len() || uv.iter().any(|coord| !coord.is_finite()) {
                    return None;
                }
                let bytes = blob.get(view_offset..view_offset.checked_add(view_len)?)?;
                let image = images
                    .entry(image_index)
                    .or_insert_with(|| Rc::from(bytes))
                    .clone();
                Some(PartTexture {
                    image,
                    uv,
                    force_opaque,
                    cutoff,
                })
            };
            let mut texture_from_info = |info: gltf::texture::Info<'_>, force_opaque: bool, cutoff: f32| {
                let image = info.texture().source();
                let gltf::image::Source::View { view, .. } = image.source() else {
                    return None;
                };
                if !matches!(view.buffer().source(), Source::Bin) {
                    return None;
                }
                load_map(
                    info.tex_coord(),
                    image.index(),
                    view.offset(),
                    view.length(),
                    force_opaque,
                    cutoff,
                )
            };
            let albedo_cutoff = if alpha_mode != AlphaMode::Mask {
                -1.0
            } else if a > 0.0 {
                threshold / a
            } else if threshold <= 0.0 {
                0.0
            } else {
                2.0
            };
            let texture = pbr.base_color_texture().and_then(|info| {
                texture_from_info(info, alpha_mode == AlphaMode::Opaque, albedo_cutoff)
            });
            let metallic_roughness = pbr.metallic_roughness_texture().and_then(|info| {
                texture_from_info(info, true, -1.0)
            });
            let emissive_map=material.emissive_texture().and_then(|info| texture_from_info(info,true,-1.));
            let normal_map = material.normal_texture().and_then(|info| {
                let image = info.texture().source();
                let gltf::image::Source::View { view, .. } = image.source() else {
                    return None;
                };
                if !matches!(view.buffer().source(), Source::Bin) {
                    return None;
                }
                load_map(
                    info.tex_coord(),
                    image.index(),
                    view.offset(),
                    view.length(),
                    true,
                    -1.0,
                )
            });
            let occlusion = material.occlusion_texture().and_then(|info| {
                let image = info.texture().source();
                let gltf::image::Source::View { view, .. } = image.source() else {
                    return None;
                };
                if !matches!(view.buffer().source(), Source::Bin) {
                    return None;
                }
                load_map(
                    info.tex_coord(),
                    image.index(),
                    view.offset(),
                    view.length(),
                    true,
                    -1.0,
                )
            });
            let alpha = match alpha_mode {
                AlphaMode::Opaque => 1.0,
                AlphaMode::Mask => {
                    if a >= threshold {
                        1.0
                    } else {
                        0.0
                    }
                }
                AlphaMode::Blend => a,
            };
            let srgb = |c: f32| {
                (255.0
                    * if c <= 0.0031308 {
                        c * 12.92
                    } else {
                        c.powf(1.0 / 2.4) * 1.055 - 0.055
                    })
                .round() as i32
            };
            let color = Color::rgba(srgb(r), srgb(g), srgb(b), alpha);
            let metallic = pbr.metallic_factor();
            let roughness = pbr.roughness_factor();
            let tangents = reader.read_tangents().map(|iter| {
                iter.map(|t| [t[0], t[1], t[2], t[3]]).collect::<Vec<_>>()
            });
            let tangents = tangents.filter(|t| t.len() == positions.len());
            let tangents = tangents.or_else(|| {
                normals
                    .as_ref()
                    .and_then(|n| compute_tangents(&positions, n, &indices, texture.as_ref().map(|t| t.uv.as_slice())))
            });
            let joints = reader.read_joints(0).map(|j| {
                j.into_u16()
                    .map(|v| [v[0], v[1], v[2], v[3]])
                    .collect::<Vec<_>>()
            });
            let weights = reader.read_weights(0).map(|w| {
                w.into_f32()
                    .map(|v| [v[0], v[1], v[2], v[3]])
                    .collect::<Vec<_>>()
            });
            let (joints, weights) = match (joints, weights) {
                (Some(j), Some(w)) if j.len() == positions.len() && w.len() == positions.len() => {
                    (Some(j), Some(w))
                }
                _ => (None, None),
            };
            parts.push(Part {
                morph, emissive_map, emissive: material.emissive_factor(),
                node: node.index(), skin: node.skin().map(|s|s.index()),
                uv: reader.read_tex_coords(0).map(|uv| uv.into_f32().flatten().collect::<Vec<_>>())
                    .filter(|uv| uv.len() == positions.len() * 2 && uv.iter().all(|v| v.is_finite()))
                    .unwrap_or_default(),
                positions,
                normals,
                tangents,
                indices,
                color,
                texture,
                metallic_roughness,
                normal_map,
                occlusion,
                cull_back_faces: !material.double_sided(),
                metallic,
                roughness,
                joints,
                weights,
                path: name.clone(),
            });
        }
    }
    // When a clip is sampled, skin any parts that carry JOINTS/WEIGHTS.
    if !clip.is_empty() {
        skin_parts(&gltf, blob, &node_globals, &mut parts);
        for part in &parts {
            for index in &part.indices {
                for (axis, value) in part.positions[*index as usize].into_iter().enumerate() {
                    low[axis] = low[axis].min(value);
                    high[axis] = high[axis].max(value);
                }
            }
        }
    }
    (!parts.is_empty()).then_some(Model {
        parts,
        bounds: (low, high),
    })
}

/// Build xyzw tangents from positions/normals/uvs (Lengyel).
fn compute_tangents(
    positions: &[[f32; 3]],
    normals: &[[f32; 3]],
    indices: &[u32],
    uvs: Option<&[f32]>,
) -> Option<Vec<[f32; 4]>> {
    let uv = uvs.filter(|u| u.len() == positions.len() * 2)?;
    let mut tan = vec![[0.0f32; 3]; positions.len()];
    let mut bit = vec![[0.0f32; 3]; positions.len()];
    for tri in indices.chunks_exact(3) {
        let (i0, i1, i2) = (tri[0] as usize, tri[1] as usize, tri[2] as usize);
        let p0 = positions[i0];
        let p1 = positions[i1];
        let p2 = positions[i2];
        let u0 = [uv[i0 * 2], uv[i0 * 2 + 1]];
        let u1 = [uv[i1 * 2], uv[i1 * 2 + 1]];
        let u2 = [uv[i2 * 2], uv[i2 * 2 + 1]];
        let e1 = [p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]];
        let e2 = [p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]];
        let du1 = u1[0] - u0[0];
        let dv1 = u1[1] - u0[1];
        let du2 = u2[0] - u0[0];
        let dv2 = u2[1] - u0[1];
        let det = du1 * dv2 - du2 * dv1;
        if det.abs() < 1e-8 {
            continue;
        }
        let r = 1.0 / det;
        let t = [
            (e1[0] * dv2 - e2[0] * dv1) * r,
            (e1[1] * dv2 - e2[1] * dv1) * r,
            (e1[2] * dv2 - e2[2] * dv1) * r,
        ];
        let b = [
            (e2[0] * du1 - e1[0] * du2) * r,
            (e2[1] * du1 - e1[1] * du2) * r,
            (e2[2] * du1 - e1[2] * du2) * r,
        ];
        for i in [i0, i1, i2] {
            tan[i][0] += t[0];
            tan[i][1] += t[1];
            tan[i][2] += t[2];
            bit[i][0] += b[0];
            bit[i][1] += b[1];
            bit[i][2] += b[2];
        }
    }
    let mut out = Vec::with_capacity(positions.len());
    for i in 0..positions.len() {
        let n = normals[i];
        let t = tan[i];
        let ndt = n[0] * t[0] + n[1] * t[1] + n[2] * t[2];
        let mut tx = t[0] - n[0] * ndt;
        let mut ty = t[1] - n[1] * ndt;
        let mut tz = t[2] - n[2] * ndt;
        let len = (tx * tx + ty * ty + tz * tz).sqrt();
        if len > 1e-8 {
            tx /= len;
            ty /= len;
            tz /= len;
        } else {
            // Arbitrary tangent orthogonal to normal.
            let axis = if n[1].abs() < 0.9 {
                [0.0, 1.0, 0.0]
            } else {
                [1.0, 0.0, 0.0]
            };
            tx = n[1] * axis[2] - n[2] * axis[1];
            ty = n[2] * axis[0] - n[0] * axis[2];
            tz = n[0] * axis[1] - n[1] * axis[0];
            let len = (tx * tx + ty * ty + tz * tz).sqrt().max(1e-8);
            tx /= len;
            ty /= len;
            tz /= len;
        }
        let cx = n[1] * tz - n[2] * ty;
        let cy = n[2] * tx - n[0] * tz;
        let cz = n[0] * ty - n[1] * tx;
        let w = if cx * bit[i][0] + cy * bit[i][1] + cz * bit[i][2] < 0.0 {
            -1.0
        } else {
            1.0
        };
        out.push([tx, ty, tz, w]);
    }
    Some(out)
}

fn mat4_mul(a: Matrix, b: Matrix) -> Matrix {
    let mut out = [[0.0f32; 4]; 4];
    for col in 0..4 {
        for row in 0..4 {
            out[col][row] = (0..4).map(|k| a[k][row] * b[col][k]).sum();
        }
    }
    out
}

fn mat4_transform_point(m: Matrix, p: [f32; 3]) -> [f32; 3] {
    let [x, y, z, w] = transform(m, [p[0], p[1], p[2], 1.0]);
    let inv = if w.abs() > 1e-8 { 1.0 / w } else { 1.0 };
    [x * inv, y * inv, z * inv]
}

fn mat4_transform_dir(m: Matrix, p: [f32; 3]) -> [f32; 3] {
    let [x, y, z, _] = transform(m, [p[0], p[1], p[2], 0.0]);
    let len = (x * x + y * y + z * z).sqrt();
    if len > 1e-8 {
        [x / len, y / len, z / len]
    } else {
        p
    }
}

/// Apply linear-blend skinning using animated joint globals × inverse bind.
fn skin_parts(
    gltf: &gltf::Gltf,
    blob: &[u8],
    node_globals: &HashMap<usize, Matrix>,
    parts: &mut [Part],
) {
    // Build joint palette per skin index once.
    let mut palettes: HashMap<usize, Vec<Matrix>> = HashMap::new();
    for skin in gltf.document.skins() {
        let reader = skin.reader(|buffer| match buffer.source() {
            Source::Bin if buffer.length() <= blob.len() => Some(blob),
            _ => None,
        });
        let joints: Vec<_> = skin.joints().map(|n| n.index()).collect();
        let ibms: Vec<Matrix> = match reader.read_inverse_bind_matrices() {
            Some(m) => m.collect(),
            None if skin.inverse_bind_matrices().is_none() =>
                vec![trs_matrix([0.;3],[0.,0.,0.,1.],[1.;3]); joints.len()],
            None => continue,
        };
        if joints.len() != ibms.len() {
            continue;
        }
        let mut palette = Vec::with_capacity(joints.len());
        for (ji, &node) in joints.iter().enumerate() {
            let global = node_globals
                .get(&node)
                .copied()
                .unwrap_or_else(|| [[1.0, 0.0, 0.0, 0.0], [0.0, 1.0, 0.0, 0.0], [0.0, 0.0, 1.0, 0.0], [0.0, 0.0, 0.0, 1.0]]);
            palette.push(mat4_mul(global, ibms[ji]));
        }
        palettes.insert(skin.index(), palette);
    }
    if palettes.is_empty() {
        return;
    }
    for part in parts.iter_mut() {
        let Some(palette) = part.skin.and_then(|index| palettes.get(&index)) else { continue; };
        let (Some(joints), Some(weights)) = (&part.joints, &part.weights) else {
            continue;
        };
        let mut skinned = part.positions.clone();
        let mut skinned_n = part.normals.clone();
        for (i, pos) in part.positions.iter().enumerate() {
            let j = joints[i];
            let w = weights[i];
            let mut out = [0.0f32; 3];
            let mut wsum = 0.0f32;
            for k in 0..4 {
                let ji = j[k] as usize;
                if ji >= palette.len() || w[k] <= 0.0 {
                    continue;
                }
                let p = mat4_transform_point(palette[ji], *pos);
                out[0] += p[0] * w[k];
                out[1] += p[1] * w[k];
                out[2] += p[2] * w[k];
                wsum += w[k];
            }
            if wsum > 1e-5 {
                skinned[i] = out.map(|v|v/wsum);
            }
            if let (Some(normals), Some(out_n)) = (&part.normals, skinned_n.as_mut()) {
                let n0 = normals[i];
                let mut n = [0.0f32; 3];
                for k in 0..4 {
                    let ji = j[k] as usize;
                    if ji >= palette.len() || w[k] <= 0.0 {
                        continue;
                    }
                    let d = mat4_transform_dir(palette[ji], n0);
                    n[0] += d[0] * w[k];
                    n[1] += d[1] * w[k];
                    n[2] += d[2] * w[k];
                }
                let len = (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt();
                if len > 1e-5 {
                    out_n[i] = [n[0] / len, n[1] / len, n[2] / len];
                }
            }
        }
        part.positions = skinned;
        if let Some(n) = skinned_n {
            part.normals = Some(n);
        }
    }
}
