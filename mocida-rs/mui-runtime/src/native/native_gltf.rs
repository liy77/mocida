//! Bounded static glTF 2.0 geometry and base-color import for native Scene3D.
//! The native material contract is deliberately unlit: no extra material maps,
//! animation, morph targets or skinning are silently discarded.

use super::Assets;
use gltf::accessor::{DataType, Dimensions};
use gltf::buffer::Source as BufferSource;
use gltf::image::Source as ImageSource;
use gltf::material::AlphaMode;
use gltf::mesh::{Mode, Semantic};
use std::borrow::Cow;
use std::collections::{HashMap, HashSet};
use std::fs::File;
use std::io::Read;
use std::path::{Component, Path, PathBuf};
use std::rc::Rc;

const MAX_MODEL_BYTES: usize = 24 * 1024 * 1024;
const MAX_BUFFER_BYTES: usize = 24 * 1024 * 1024;
const MAX_PNG_BYTES: usize = 2 * 1024 * 1024;
const MAX_NODES: usize = 1024;
const MAX_IMPORTED_PNGS: usize = 8;
const MAX_DEPTH: usize = 64;
const MAX_PRIMITIVES: usize = 128;
const MAX_VERTICES: usize = 250_000;
const MAX_INDICES: usize = 750_000;

#[derive(Clone, Copy, Debug, PartialEq)]
pub(super) enum Alpha {
    Opaque,
    Mask(f32),
    Blend,
}

#[derive(Clone, Debug)]
pub(super) struct Png {
    pub key: PathBuf,
    pub bytes: Rc<[u8]>,
}

#[derive(Debug)]
pub(super) struct Primitive {
    pub positions: Vec<[f32; 3]>,
    pub indices: Vec<u32>,
    pub uvs: Option<Vec<[f32; 2]>>,
    pub rgba: [f32; 4],
    pub png: Option<Png>,
    pub alpha: Alpha,
    pub double_sided: bool,
    pub path: String,
}

impl Primitive {
    pub fn matches(&self, part: &str) -> bool {
        part.is_empty()
            || self.path == part
            || self
                .path
                .strip_suffix(part)
                .is_some_and(|tail| tail.ends_with('/'))
    }
}

fn read_bounded(path: &Path, limit: usize) -> Result<Vec<u8>, String> {
    // A non-file (for example, a FIFO on Unix) must be rejected before open.
    let preflight = std::fs::metadata(path).map_err(|_| "cannot stat native glTF resource")?;
    if !preflight.is_file() || preflight.len() == 0 || preflight.len() > limit as u64 {
        return Err("empty, oversized or non-file native glTF resource".into());
    }
    let file = File::open(path).map_err(|_| "cannot open native glTF resource")?;
    let metadata = file
        .metadata()
        .map_err(|_| "cannot stat native glTF resource")?;
    if !metadata.is_file() || metadata.len() == 0 || metadata.len() > limit as u64 {
        return Err("empty, oversized or non-file native glTF resource".into());
    }
    let mut bytes = Vec::new();
    file.take(limit as u64 + 1)
        .read_to_end(&mut bytes)
        .map_err(|_| "cannot read native glTF resource")?;
    if bytes.is_empty() || bytes.len() > limit {
        return Err("native glTF resource exceeds its byte limit or is empty".into());
    }
    Ok(bytes)
}

fn hex(ch: u8) -> Option<u8> {
    match ch {
        b'0'..=b'9' => Some(ch - b'0'),
        b'a'..=b'f' => Some(ch - b'a' + 10),
        b'A'..=b'F' => Some(ch - b'A' + 10),
        _ => None,
    }
}

fn windows_device(segment: &str) -> bool {
    let stem = segment
        .split('.')
        .next()
        .unwrap_or_default()
        .trim_end()
        .to_ascii_uppercase();
    matches!(
        stem.as_str(),
        "CON" | "CONIN$" | "CONOUT$" | "PRN" | "AUX" | "NUL"
    ) || ["COM", "LPT"].into_iter().any(|head| {
        stem.strip_prefix(head).is_some_and(|suffix| {
            matches!(
                suffix,
                "1" | "2" | "3" | "4" | "5" | "6" | "7" | "8" | "9" | "¹" | "²" | "³"
            )
        })
    })
}

fn local_resource(root: &Path, uri: &str, extension: &str) -> Result<PathBuf, String> {
    let invalid = || format!("native glTF expects a local model-relative .{extension} resource");
    if uri.len() > 2048 || uri.contains(['?', '#', ':', '\\']) {
        return Err(invalid());
    }
    let mut bytes = uri.bytes();
    let mut decoded = Vec::with_capacity(uri.len());
    while let Some(ch) = bytes.next() {
        if ch == b'%' {
            let a = bytes.next().and_then(hex).ok_or_else(invalid)?;
            let b = bytes.next().and_then(hex).ok_or_else(invalid)?;
            decoded.push(a * 16 + b);
        } else {
            decoded.push(ch);
        }
    }
    let path = std::str::from_utf8(&decoded).map_err(|_| invalid())?;
    let rel = Path::new(path);
    if path.starts_with('/')
        || path.contains(['\\', ':', '%', '?', '#', '<', '>', '|', '*', '"'])
        || path.chars().any(char::is_control)
        || path.split('/').any(|name| {
            name.is_empty()
                || name == ".."
                || name.ends_with([' ', '.']) && name != "."
                || windows_device(name)
        })
        || rel
            .components()
            .any(|part| !matches!(part, Component::Normal(_) | Component::CurDir))
        || !rel
            .extension()
            .and_then(|e| e.to_str())
            .is_some_and(|e| e.eq_ignore_ascii_case(extension))
    {
        return Err(invalid());
    }
    let result = root
        .join(rel)
        .canonicalize()
        .map_err(|_| "native glTF resource is missing")?;
    if !result.starts_with(root) {
        return Err("native glTF resource escapes the model directory".into());
    }
    Ok(result)
}

fn b64(ch: u8) -> Option<u8> {
    match ch {
        b'A'..=b'Z' => Some(ch - b'A'),
        b'a'..=b'z' => Some(ch - b'a' + 26),
        b'0'..=b'9' => Some(ch - b'0' + 52),
        b'+' => Some(62),
        b'/' => Some(63),
        _ => None,
    }
}

fn data_uri(uri: &str, mime_types: &[&str], cap: usize) -> Result<Vec<u8>, String> {
    let invalid = "invalid or unsupported native glTF base64 data URI";
    let (mime, encoded) = uri
        .strip_prefix("data:")
        .and_then(|src| src.split_once(";base64,"))
        .ok_or(invalid)?;
    if !mime_types.contains(&mime) || encoded.is_empty() || encoded.len() % 4 != 0 {
        return Err(invalid.into());
    }
    let pad = if encoded.ends_with("==") {
        2
    } else {
        usize::from(encoded.ends_with('='))
    };
    let decoded_len = encoded.len() / 4 * 3 - pad;
    if decoded_len == 0 || decoded_len > cap {
        return Err("native glTF data URI exceeds its decoded byte limit or is empty".into());
    }
    let mut result = Vec::with_capacity(decoded_len);
    let mut chunks = encoded.as_bytes().chunks_exact(4).peekable();
    while let Some(q) = chunks.next() {
        let a = b64(q[0]).ok_or(invalid)?;
        let b = b64(q[1]).ok_or(invalid)?;
        result.push(a << 2 | b >> 4);
        if chunks.peek().is_none() && pad == 2 {
            if b & 15 != 0 || q[2] != b'=' || q[3] != b'=' {
                return Err(invalid.into());
            }
            continue;
        }
        let c = b64(q[2]).ok_or(invalid)?;
        result.push(b << 4 | c >> 2);
        if chunks.peek().is_none() && pad == 1 {
            if c & 3 != 0 || q[3] != b'=' {
                return Err(invalid.into());
            }
            continue;
        }
        let d = b64(q[3]).ok_or(invalid)?;
        result.push(c << 6 | d);
    }
    Ok(result)
}

fn load_buffers<'a>(gltf: &'a gltf::Gltf, root: &Path) -> Result<Vec<Cow<'a, [u8]>>, String> {
    if gltf.buffers().len() > 16 {
        return Err("too many native glTF buffers (limit: 16)".into());
    }
    let mut total: usize = 0;
    let mut buffers = Vec::new();
    for buffer in gltf.buffers() {
        let length = buffer.length();
        total = total
            .checked_add(length)
            .ok_or("native glTF buffer size overflow")?;
        if length == 0 || total > MAX_BUFFER_BYTES {
            return Err("native glTF buffers exceed the 24 MiB limit or are empty".into());
        }
        let data = match buffer.source() {
            BufferSource::Bin => {
                let raw = gltf.blob.as_deref().ok_or("missing GLB binary chunk")?;
                if raw.len() < length || raw.len() - length > 3 {
                    return Err("GLB binary chunk length disagrees with its buffer".into());
                }
                Cow::Borrowed(&raw[..length])
            }
            BufferSource::Uri(uri) if uri.starts_with("data:") => Cow::Owned(data_uri(
                uri,
                &["application/octet-stream", "application/gltf-buffer"],
                length,
            )?),
            BufferSource::Uri(uri) => {
                let path = local_resource(root, uri, "bin")?;
                Cow::Owned(read_bounded(&path, length)?)
            }
        };
        if data.len() != length {
            return Err("native glTF buffer length disagrees with its declaration".into());
        }
        buffers.push(data);
    }
    Ok(buffers)
}

fn validate_accessor(accessor: &gltf::Accessor<'_>) -> Result<(), String> {
    if accessor.sparse().is_some() {
        return Err("native glTF does not support sparse accessors".into());
    }
    let view = accessor
        .view()
        .ok_or("native glTF accessor has no buffer view")?;
    let size = accessor.size();
    let stride = view.stride().unwrap_or(size);
    let component = accessor.data_type().size();
    let end = accessor
        .count()
        .checked_sub(1)
        .and_then(|n| n.checked_mul(stride))
        .and_then(|n| n.checked_add(size))
        .and_then(|n| n.checked_add(accessor.offset()))
        .ok_or("native glTF accessor is empty or overflows its buffer view")?;
    let start = view
        .offset()
        .checked_add(accessor.offset())
        .ok_or("native glTF accessor offset overflow")?;
    if end > view.length() || stride < size || stride % component != 0 || start % component != 0 {
        return Err("native glTF accessor is out of bounds or misaligned".into());
    }
    Ok(())
}

type Matrix = [[f32; 4]; 4];

fn transform(m: Matrix, point: [f32; 4]) -> [f32; 4] {
    std::array::from_fn(|r| (0..4).map(|c| m[c][r] * point[c]).sum())
}

fn identity() -> Matrix {
    std::array::from_fn(|c| std::array::from_fn(|r| if c == r { 1. } else { 0. }))
}

fn determinant(m: Matrix) -> f32 {
    m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
        - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
        + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0])
}

fn triangles(mode: Mode, source: &[u32], right_handed: bool) -> Result<Vec<u32>, String> {
    let mut indices: Vec<u32> = match mode {
        Mode::Triangles if source.len() % 3 == 0 => source.to_owned(),
        Mode::TriangleStrip => source
            .windows(3)
            .enumerate()
            .flat_map(|(i, t)| [t[i % 2], t[1 - i % 2], t[2]])
            .collect(),
        Mode::TriangleFan if !source.is_empty() => source[1..]
            .windows(2)
            .flat_map(|edge| [source[0], edge[0], edge[1]])
            .collect(),
        _ => return Err("native glTF needs a triangle list, strip or fan".into()),
    };
    if !right_handed {
        for triangle in indices.chunks_exact_mut(3) {
            triangle.swap(1, 2);
        }
    }
    Ok(indices)
}

struct Import<'a> {
    model: &'a Path,
    root: &'a Path,
    buffers: Vec<Cow<'a, [u8]>>,
    images: HashMap<usize, Png>,
    vertices: usize,
    indices: usize,
}

impl Import<'_> {
    fn image(&mut self, image: gltf::Image<'_>) -> Result<Png, String> {
        let index = image.index();
        if let Some(cached) = self.images.get(&index) {
            return Ok(cached.clone());
        }
        if self.images.len() == MAX_IMPORTED_PNGS {
            return Err("native glTF exceeds its eight base-color images".into());
        }
        let embedded_key = || self.model.join(format!("image-{index}.png"));
        let png: Png = match image.source() {
            ImageSource::View { view, mime_type } if mime_type == "image/png" => {
                if view.length() == 0 || view.length() > MAX_PNG_BYTES {
                    return Err("native glTF PNG exceeds 2 MiB or is empty".into());
                }
                let data = self
                    .buffers
                    .get(view.buffer().index())
                    .ok_or("missing glTF image buffer")?;
                let end = view
                    .offset()
                    .checked_add(view.length())
                    .ok_or("invalid glTF image bounds")?;
                let bytes = data
                    .get(view.offset()..end)
                    .ok_or("invalid glTF image bounds")?;
                Png {
                    key: embedded_key(),
                    bytes: Rc::from(bytes),
                }
            }
            ImageSource::Uri { uri, mime_type }
                if mime_type.is_none() || mime_type == Some("image/png") =>
            {
                if uri.starts_with("data:") {
                    let bytes = data_uri(uri, &["image/png"], MAX_PNG_BYTES)?;
                    Png {
                        key: embedded_key(),
                        bytes: Rc::from(bytes),
                    }
                } else {
                    let key = local_resource(self.root, uri, "png")?;
                    let data = read_bounded(&key, MAX_PNG_BYTES)?;
                    Png {
                        key,
                        bytes: Rc::from(data),
                    }
                }
            }
            _ => return Err("native glTF supports only PNG base-color images".into()),
        };
        if !png.bytes.starts_with(b"\x89PNG\r\n\x1a\n") {
            return Err("native glTF base-color image is not a PNG".into());
        }
        self.images.insert(index, png.clone());
        Ok(png)
    }

    fn primitive(
        &mut self,
        prim: gltf::Primitive<'_>,
        matrix: Matrix,
        path: String,
    ) -> Result<Primitive, String> {
        if prim.morph_targets().next().is_some() {
            return Err("native glTF does not support morph targets".into());
        }
        if prim.attributes().any(|(semantic, _)| {
            matches!(
                semantic,
                Semantic::Colors(_) | Semantic::Joints(_) | Semantic::Weights(_)
            )
        }) {
            return Err(
                "native glTF does not support vertex colors, joints or skin weights".into(),
            );
        }
        let position_accessor = prim
            .get(&Semantic::Positions)
            .ok_or("native glTF primitive needs POSITION")?;
        let count = position_accessor.count();
        if position_accessor.data_type() != DataType::F32
            || position_accessor.dimensions() != Dimensions::Vec3
            || count > MAX_VERTICES - self.vertices
        {
            return Err("native glTF POSITION must be float VEC3 within the vertex budget".into());
        }
        validate_accessor(&position_accessor)?;
        let mode = prim.mode();
        let declared = match prim.indices() {
            Some(accessor) => {
                if !matches!(
                    accessor.data_type(),
                    DataType::U8 | DataType::U16 | DataType::U32
                ) || accessor.dimensions() != Dimensions::Scalar
                    || accessor.normalized()
                {
                    return Err("native glTF indices must be unsigned, unnormalized scalars".into());
                }
                validate_accessor(&accessor)?;
                accessor.count()
            }
            None => count,
        };
        let target_count = match mode {
            Mode::Triangles if declared % 3 == 0 => Some(declared),
            Mode::TriangleStrip | Mode::TriangleFan => {
                declared.checked_sub(2).and_then(|n| n.checked_mul(3))
            }
            _ => return Err("native glTF needs a triangle list, strip or fan".into()),
        };
        if !target_count.is_some_and(|n| (3..=MAX_INDICES - self.indices).contains(&n)) {
            return Err("native glTF triangle count is empty or exceeds its index budget".into());
        }

        let material = prim.material();
        let pbr = material.pbr_metallic_roughness();
        if pbr.metallic_roughness_texture().is_some()
            || material.normal_texture().is_some()
            || material.occlusion_texture().is_some()
            || material.emissive_texture().is_some()
            || material.emissive_factor() != [0.; 3]
        {
            return Err("native glTF unlit materials support only base color, not PBR, occlusion or emission maps".into());
        }
        let mut rgba = pbr.base_color_factor();
        if !rgba.iter().all(|n| (0.0..=1.0).contains(n)) {
            return Err("native glTF base color factor must use finite normalized RGBA".into());
        }
        let alpha = match material.alpha_mode() {
            AlphaMode::Opaque => {
                rgba[3] = 1.0;
                Alpha::Opaque
            }
            AlphaMode::Mask => {
                let cutoff = material.alpha_cutoff().unwrap_or(0.5);
                if !(0.0..=1.0).contains(&cutoff) {
                    return Err("native glTF alpha cutoff must be between zero and one".into());
                }
                Alpha::Mask(cutoff)
            }
            AlphaMode::Blend => Alpha::Blend,
        };
        let texture = pbr.base_color_texture();
        if let Some(tex) = &texture {
            let accessor = prim
                .get(&Semantic::TexCoords(tex.tex_coord()))
                .ok_or("native glTF albedo needs its TEXCOORD stream")?;
            if accessor.dimensions() != Dimensions::Vec2
                || accessor.count() != count
                || match accessor.data_type() {
                    DataType::F32 => accessor.normalized(),
                    DataType::U8 | DataType::U16 => !accessor.normalized(),
                    _ => true,
                }
            {
                return Err("native glTF needs normalized VEC2 texture coordinates".into());
            }
            validate_accessor(&accessor)?;
            let sampler = tex.texture().sampler();
            if sampler.mag_filter() == Some(gltf::texture::MagFilter::Nearest)
                || matches!(
                    sampler.min_filter(),
                    Some(
                        gltf::texture::MinFilter::Nearest
                            | gltf::texture::MinFilter::NearestMipmapNearest
                            | gltf::texture::MinFilter::NearestMipmapLinear
                    )
                )
            {
                return Err("native glTF albedo supports only linear sampling".into());
            }
        }
        let reader = prim.reader(|buf| self.buffers.get(buf.index()).map(AsRef::as_ref));
        let positions: Vec<_> = reader
            .read_positions()
            .ok_or("cannot read native glTF POSITION data")?
            // Preserve the coordinate convention used by the existing SDL GLB importer.
            .map(|[x, y, z]| {
                let [x, y, z, _] = transform(matrix, [x, y, z, 1.0]);
                [x, y, z]
            })
            .collect();
        if positions.len() != count
            || positions
                .iter()
                .flatten()
                .any(|&x| !(-1e6..=1e6).contains(&x))
        {
            return Err("native glTF geometry contains invalid or oversized coordinates".into());
        }
        let source = match reader.read_indices() {
            Some(iter) => iter.into_u32().collect::<Vec<_>>(),
            None if prim.indices().is_none() => (0..count as u32).collect(),
            None => return Err("cannot read native glTF index data".into()),
        };
        if source.len() != declared || source.iter().any(|&i| i as usize >= count) {
            return Err("native glTF index is outside its vertex range".into());
        }
        let indices = triangles(mode, &source, determinant(matrix) >= 0.)?;
        let uvs = if let Some(texture) = &texture {
            let uvs = reader
                .read_tex_coords(texture.tex_coord())
                .ok_or("cannot read native glTF TEXCOORD data")?
                .into_f32()
                .collect::<Vec<_>>();
            if uvs.len() != count || uvs.iter().flatten().any(|n| !(0.0..=1.0).contains(n)) {
                return Err(
                    "native glTF atlas requires UVs in [0,1]; use a non-repeating texture".into(),
                );
            }
            Some(uvs)
        } else {
            None
        };
        let png = texture
            .map(|tex| self.image(tex.texture().source()))
            .transpose()?;
        self.vertices += positions.len();
        self.indices += indices.len();
        Ok(Primitive {
            positions,
            indices,
            uvs,
            rgba,
            png,
            alpha,
            double_sided: material.double_sided(),
            path,
        })
    }
}

fn load_path(model: &Path) -> Result<Vec<Primitive>, String> {
    let root = model
        .parent()
        .ok_or("native glTF needs a model directory")?;
    let bytes = read_bounded(model, MAX_MODEL_BYTES)?;
    let gltf = gltf::Gltf::from_slice(&bytes)
        .map_err(|_| "invalid native glTF 2.0 or required extension")?;
    for extension in gltf.extensions_used() {
        if extension != "KHR_materials_unlit" {
            return Err(format!(
                "native glTF does not support extension {extension}"
            ));
        }
    }
    if gltf.animations().next().is_some() || gltf.skins().next().is_some() {
        return Err("native glTF does not support animation or skinning".into());
    }
    if gltf.nodes().len() > MAX_NODES || gltf.images().len() > 64 {
        return Err("native glTF exceeds its node or image budget".into());
    }
    let buffers = load_buffers(&gltf, root)?;
    for view in gltf.views() {
        let bytes = buffers
            .get(view.buffer().index())
            .ok_or("missing native glTF buffer")?;
        if view.length() == 0
            || !view
                .offset()
                .checked_add(view.length())
                .is_some_and(|end| end <= bytes.len())
        {
            return Err("native glTF buffer view is outside its buffer".into());
        }
    }
    let scene = gltf
        .default_scene()
        .or_else(|| gltf.scenes().next())
        .ok_or("native glTF has no scenes")?;
    let mut todo = scene
        .nodes()
        .take(MAX_NODES + 1)
        .map(|node| (node, identity(), String::new(), 1usize))
        .collect::<Vec<_>>();
    if todo.len() > MAX_NODES {
        return Err("native glTF exceeds its node budget".into());
    }
    todo.reverse();
    let mut seen = HashSet::new();
    let mut result = Vec::new();
    let mut importer = Import {
        model,
        root,
        buffers,
        images: HashMap::new(),
        vertices: 0,
        indices: 0,
    };
    while let Some((node, parent, mut path, depth)) = todo.pop() {
        if depth > MAX_DEPTH || !seen.insert(node.index()) {
            return Err("native glTF node graph is too deep or has a cycle/shared child".into());
        }
        let matrix = node.transform().matrix().map(|c| transform(parent, c));
        if matrix.iter().flatten().any(|value| !value.is_finite())
            || matrix.iter().map(|column| column[3]).ne([0., 0., 0., 1.])
        {
            return Err("native glTF needs finite affine node transforms".into());
        }
        if let Some(name) = node.name() {
            if name.len() > 192 {
                return Err("native glTF node name exceeds 192 bytes".into());
            }
            if !path.is_empty() {
                path.push('/');
            }
            path.push_str(name);
        }
        let children = node.children().take(MAX_NODES + 1).collect::<Vec<_>>();
        if todo
            .len()
            .saturating_add(children.len())
            .saturating_add(seen.len())
            > MAX_NODES
        {
            return Err("native glTF exceeds its node budget".into());
        }
        todo.extend(
            children
                .into_iter()
                .rev()
                .map(|child| (child, matrix, path.clone(), depth + 1)),
        );
        if let Some(mesh) = node.mesh() {
            for prim in mesh.primitives() {
                if result.len() == MAX_PRIMITIVES {
                    return Err("native glTF exceeds its 128 primitive limit".into());
                }
                result.push(importer.primitive(prim, matrix, path.clone())?);
            }
        }
    }
    if result.is_empty() {
        return Err("native glTF does not contain renderable triangles".into());
    }
    Ok(result)
}

pub(super) fn load(src: &str, assets: &Assets) -> Result<Vec<Primitive>, String> {
    let path = Path::new(src);
    let ext = path
        .extension()
        .and_then(|e| e.to_str())
        .unwrap_or_default();
    let format = if ext.eq_ignore_ascii_case("glb") {
        "glb"
    } else if ext.eq_ignore_ascii_case("gltf") {
        "gltf"
    } else {
        return Err("native glTF requires a .gltf or .glb file".into());
    };
    let model = assets.resolve_scene_asset(src, format, MAX_MODEL_BYTES as u64)?;
    load_path(&model)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};

    const JSON: &str =
        include_str!("../../../../mui/examples/assets/native-scene-gltf/external.gltf");
    const BINARY: &[u8] =
        include_bytes!("../../../../mui/examples/assets/native-scene-gltf/card.bin");
    const PNG: &[u8] =
        include_bytes!("../../../../mui/examples/assets/native-scene-gltf/tile colors.png");
    const GLB: &[u8] =
        include_bytes!("../../../../mui/examples/assets/native-scene-gltf/embedded.glb");

    struct Fixture(PathBuf);
    impl Fixture {
        fn new() -> Self {
            static COUNTER: AtomicUsize = AtomicUsize::new(0);
            let path = std::env::temp_dir().join(format!(
                "mocida-gltf-test-{}-{}",
                std::process::id(),
                COUNTER.fetch_add(1, Ordering::Relaxed),
            ));
            std::fs::create_dir(&path).unwrap();
            let path = path.canonicalize().unwrap();
            std::fs::write(path.join("card.bin"), BINARY).unwrap();
            std::fs::write(path.join("tile colors.png"), PNG).unwrap();
            std::fs::write(path.join("external.gltf"), JSON).unwrap();
            std::fs::write(path.join("embedded.glb"), GLB).unwrap();
            Self(path)
        }
    }
    impl Drop for Fixture {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }

    fn near(a: f32, b: f32) {
        assert!((a - b).abs() < 0.00001, "{a} != {b}");
    }

    #[test]
    fn gltf_external_assets_normalized_uvs_and_hierarchy() {
        let f = Fixture::new();
        let prims = load_path(&f.0.join("external.gltf")).unwrap();
        let [p] = prims.as_slice() else {
            panic!("expected exactly one primitive")
        };
        near(p.positions[0][0], -0.397);
        near(p.positions[0][1], -0.45);
        assert_eq!(p.positions[0][2], 0.);
        assert_eq!(p.indices, [0, 1, 2, 0, 2, 3]);
        assert_eq!(p.uvs.as_ref().unwrap()[2], [1., 1.]);
        assert_eq!(p.rgba, [0.9, 0.98, 1., 1.]);
        assert_eq!(p.alpha, Alpha::Opaque);
        assert!(p.double_sided && p.matches("Card") && p.matches("Root/Card"));
        assert!(!p.matches("Root"));
        let png = p.png.as_ref().unwrap();
        assert_eq!(png.key, f.0.join("tile colors.png").canonicalize().unwrap());
        assert_eq!(png.bytes.as_ref(), PNG);
    }

    #[test]
    fn glb_uses_embedded_png_blend_alpha_and_fixes_mirrored_winding() {
        let f = Fixture::new();
        let prims = load_path(&f.0.join("embedded.glb")).unwrap();
        let [p] = prims.as_slice() else {
            panic!("expected exactly one primitive")
        };
        near(p.positions[0][0], 0.955);
        near(p.positions[0][1], -0.375);
        assert_eq!(p.indices, [0, 2, 1, 0, 3, 2]);
        assert_eq!(p.rgba, [1., 1., 1., 0.8]);
        assert_eq!(p.alpha, Alpha::Blend);
        let png = p.png.as_ref().unwrap();
        assert!(png.key.ends_with("embedded.glb/image-0.png"));
        assert!(png.bytes.starts_with(b"\x89PNG\r\n\x1a\n"));
    }

    #[test]
    fn mask_threshold_is_preserved_and_unsupported_maps_are_not_silently_dropped() {
        let f = Fixture::new();
        let model = f.0.join("external.gltf");
        let source = JSON.replacen(
            r#""doubleSided": true"#,
            r#""doubleSided": true, "alphaMode": "MASK", "alphaCutoff": 0.35"#,
            1,
        );
        assert_ne!(source, JSON);
        std::fs::write(&model, source).unwrap();
        assert_eq!(load_path(&model).unwrap()[0].alpha, Alpha::Mask(0.35));

        let source = JSON.replacen(
            r#""doubleSided": true"#,
            r#""doubleSided": true, "normalTexture": { "index": 0 }"#,
            1,
        );
        std::fs::write(&model, source).unwrap();
        assert!(load_path(&model).unwrap_err().contains("only base color"));
    }

    #[test]
    fn rejects_remote_escaping_and_malformed_buffer_ranges() {
        let f = Fixture::new();
        let model = f.0.join("external.gltf");
        for uri in [
            "https://example.test/card.bin",
            "../card.bin",
            "%2e%2e/card.bin",
            "C%3A/card.bin",
            "NUL.bin",
        ] {
            let source = JSON.replace("card.bin", uri);
            std::fs::write(&model, source).unwrap();
            assert!(
                load_path(&model).unwrap_err().contains("model-relative"),
                "{uri}"
            );
        }
        let source = JSON.replace("\"byteOffset\": 80", "\"byteOffset\": 81");
        assert_ne!(source, JSON);
        std::fs::write(&model, source).unwrap();
        assert!(load_path(&model)
            .unwrap_err()
            .contains("outside its buffer"));
    }

    #[cfg(unix)]
    #[test]
    fn rejects_symlink_escape() {
        let f = Fixture::new();
        let outside = Fixture::new();
        std::os::unix::fs::symlink(outside.0.join("card.bin"), f.0.join("escape.bin")).unwrap();
        assert!(local_resource(&f.0, "escape.bin", "bin")
            .unwrap_err()
            .contains("escapes"));
    }

    #[test]
    fn triangle_strip_and_fan_are_indexed_triangle_lists() {
        assert_eq!(
            triangles(Mode::TriangleStrip, &[0, 1, 2, 3], true).unwrap(),
            [0, 1, 2, 2, 1, 3]
        );
        assert_eq!(
            triangles(Mode::TriangleFan, &[0, 1, 2, 3], false).unwrap(),
            [0, 2, 1, 0, 3, 2]
        );
        assert!(triangles(Mode::Lines, &[0, 1], true).is_err());
    }

    #[test]
    fn data_uri_enforces_format_and_decoded_budget() {
        let mime = &["application/octet-stream"];
        assert_eq!(
            data_uri("data:application/octet-stream;base64,YQ==", mime, 1).unwrap(),
            b"a"
        );
        assert_eq!(
            data_uri("data:application/octet-stream;base64,YWI=", mime, 2).unwrap(),
            b"ab"
        );
        assert_eq!(
            data_uri("data:application/octet-stream;base64,YWJj", mime, 3).unwrap(),
            b"abc"
        );
        for bad in [
            "data:application/octet-stream;base64,YR==",
            "data:application/octet-stream;base64,YWJ=YQ==",
            "http://example.com/a",
            "data:image/png;base64,YQ==",
        ] {
            assert!(data_uri(bad, mime, 16).is_err(), "{bad}");
        }
        assert!(data_uri("data:application/octet-stream;base64,YWJj", mime, 2).is_err());
    }
}
