use std::cell::RefCell;
use std::collections::{HashMap, HashSet, VecDeque};
use std::fs;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::time::SystemTime;

use gltf::{buffer::Source, material::AlphaMode, mesh::Mode};
use mocida::Color;

pub(crate) struct Part {
    pub positions: Vec<[f32; 3]>,
    pub normals: Option<Vec<[f32; 3]>>,
    pub indices: Vec<u32>,
    pub color: Color,
    pub texture: Option<PartTexture>,
    pub cull_back_faces: bool,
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
}

thread_local! {
    static CACHE: RefCell<VecDeque<CachedModel>> = const { RefCell::new(VecDeque::new()) };
}

pub(crate) fn project_model(relative: &str) -> Option<Rc<Model>> {
    let root = std::env::var_os("MOCIDAD_PROJECT")
        .map(PathBuf::from)
        .or_else(|| std::env::current_dir().ok())?
        .canonicalize()
        .ok()?;
    let relative = Path::new(relative);
    if relative.is_absolute() || !relative.extension()?.eq_ignore_ascii_case("glb") {
        return None;
    }
    let path = root.join(relative).canonicalize().ok()?;
    if !path.starts_with(&root) {
        return None;
    }
    let metadata = fs::metadata(&path).ok()?;
    let stamp = (metadata.modified().ok(), metadata.len());
    CACHE.with_borrow_mut(|cache| {
        if let Some(index) = cache.iter().position(|entry| entry.path == path) {
            let entry = cache.remove(index)?;
            if entry.stamp == stamp {
                let model = entry.model.clone();
                cache.push_front(entry);
                return Some(model);
            }
        }
        let model = Rc::new(read_model(&path)?);
        cache.push_front(CachedModel {
            path,
            stamp,
            model: model.clone(),
        });
        cache.truncate(8);
        Some(model)
    })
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

fn read_model(path: &Path) -> Option<Model> {
    let gltf = gltf::Gltf::open(path).ok()?;
    let blob = gltf.blob.as_deref()?;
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
    let mut parts = Vec::new();
    let mut low = [f32::INFINITY; 3];
    let mut high = [f32::NEG_INFINITY; 3];
    while let Some((node, parent, mut name)) = pending.pop() {
        if !visited.insert(node.index()) {
            continue;
        }
        let matrix = node
            .transform()
            .matrix()
            .map(|column| transform(parent, column));
        if let Some(local_name) = node.name() {
            if !name.is_empty() {
                name.push('/');
            }
            name.push_str(local_name);
        }
        pending.extend(node.children().map(|child| (child, matrix, name.clone())));
        let Some(mesh) = node.mesh() else { continue };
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
            let positions: Vec<_> = vertices
                .map(|[x, y, z]| {
                    let [x, y, z, _] = transform(matrix, [x, y, z, 1.0]);
                    [x, y, z]
                })
                .collect();
            if positions.iter().flatten().any(|value| !value.is_finite()) {
                continue;
            }
            let normals = reader.read_normals().and_then(|normals| {
                normals
                    .map(|normal| model_normal(basis, determinant, normal))
                    .collect::<Option<Vec<_>>>()
                    .filter(|normals| normals.len() == positions.len())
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
            let texture = pbr.base_color_texture().and_then(|info| {
                let uv: Vec<_> = reader
                    .read_tex_coords(info.tex_coord())?
                    .into_f32()
                    .flatten()
                    .collect();
                if uv.len() != 2 * positions.len() || uv.iter().any(|coord| !coord.is_finite()) {
                    return None;
                }
                let image = info.texture().source();
                let gltf::image::Source::View { view, .. } = image.source() else {
                    return None;
                };
                if !matches!(view.buffer().source(), Source::Bin) {
                    return None;
                }
                let bytes = blob.get(view.offset()..view.offset().checked_add(view.length())?)?;
                let image = images
                    .entry(image.index())
                    .or_insert_with(|| Rc::from(bytes))
                    .clone();
                let cutoff = if alpha_mode != AlphaMode::Mask {
                    -1.0
                } else if a > 0.0 {
                    threshold / a
                } else if threshold <= 0.0 {
                    0.0
                } else {
                    2.0
                };
                Some(PartTexture {
                    image,
                    uv,
                    force_opaque: alpha_mode == AlphaMode::Opaque,
                    cutoff,
                })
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
            parts.push(Part {
                positions,
                normals,
                indices,
                color,
                texture,
                cull_back_faces: !material.double_sided(),
                path: name.clone(),
            });
        }
    }
    (!parts.is_empty()).then_some(Model {
        parts,
        bounds: (low, high),
    })
}
