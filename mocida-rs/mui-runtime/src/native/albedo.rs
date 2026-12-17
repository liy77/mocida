//! A bounded, edge-padded texture atlas for the native Scene3D pipeline.
use super::{native_atlas_packing, native_jpeg};
use std::io::{Cursor, Read};
use std::path::{Path, PathBuf};

pub(super) const MAX_BYTES: u64 = 2 * 1024 * 1024;
const MAX_EDGE: u32 = 512;
pub(super) const MAX_TEXTURES: usize = 128;
pub(super) const MAX_FILE_BYTES: u64 = native_jpeg::MAX_BYTES;
const DECODED_BUDGET: usize = 64 * 1024 * 1024;

struct Texture {
    path: PathBuf,
    width: u32,
    height: u32,
    rgba: Vec<u8>,
    detail: Option<u32>,
    repeat: bool,
}

#[derive(Clone, Copy, Eq, PartialEq)]
enum RoughnessEncoding {
    Combined,
    ObjRed,
}

impl Texture {
    fn load(path: PathBuf, detail: Option<u32>, repeat: bool) -> Result<Self, String> {
        Self::load_as(path, detail, repeat, RoughnessEncoding::Combined)
    }

    fn load_as(
        path: PathBuf,
        detail: Option<u32>,
        repeat: bool,
        roughness: RoughnessEncoding,
    ) -> Result<Self, String> {
        let file = std::fs::File::open(&path).map_err(|_| "cannot open native texture")?;
        let mut bytes = Vec::new();
        file.take(MAX_FILE_BYTES + 1)
            .read_to_end(&mut bytes)
            .map_err(|_| "cannot read native texture")?;
        Self::decode_detail(path, &bytes, detail, repeat, roughness)
    }

    fn decode(path: PathBuf, bytes: &[u8]) -> Result<Self, String> {
        Self::decode_detail(path, bytes, None, false, RoughnessEncoding::Combined)
    }

    fn decode_detail(
        path: PathBuf,
        bytes: &[u8],
        detail: Option<u32>,
        repeat: bool,
        roughness: RoughnessEncoding,
    ) -> Result<Self, String> {
        let jpeg = path
            .extension()
            .and_then(|x| x.to_str())
            .is_some_and(|ext| ext.eq_ignore_ascii_case("jpg") || ext.eq_ignore_ascii_case("jpeg"));
        if jpeg {
            let (width, height, mut rgba) = native_jpeg::decode(bytes, detail.unwrap_or(MAX_EDGE))?;
            if roughness == RoughnessEncoding::ObjRed {
                pack_obj_roughness(&mut rgba);
            }
            return Ok(Self {
                path,
                width,
                height,
                rgba,
                detail,
                repeat,
            });
        }
        let max_bytes = if detail.is_some() {
            MAX_FILE_BYTES
        } else {
            MAX_BYTES
        };
        if bytes.len() as u64 > max_bytes {
            return Err("native albedo PNG exceeds its encoded byte budget".into());
        }
        let mut decoder = png::Decoder::new(Cursor::new(bytes));
        decoder.set_limits(png::Limits {
            bytes: if detail.is_some() {
                40 * 1024 * 1024
            } else {
                4 * 1024 * 1024
            },
        });
        decoder.set_transformations(png::Transformations::EXPAND);
        decoder.set_ignore_iccp_chunk(true);
        decoder.set_ignore_text_chunk(true);
        let header = decoder
            .read_header_info()
            .map_err(|_| "invalid native albedo PNG header")?;
        let (w, h) = (header.width, header.height);
        let edge = if detail.is_some() { 4096 } else { MAX_EDGE };
        if w == 0 || h == 0 || w > edge || h > edge || u64::from(w) * u64::from(h) > 8_388_608 {
            return Err(format!("native albedo PNG must be within 1..={edge} pixels per axis and source pixel budget"));
        }
        if header.bit_depth == png::BitDepth::Sixteen {
            return Err("native albedo PNG does not support 16-bit samples".into());
        }
        let mut reader = decoder
            .read_info()
            .map_err(|_| "invalid native albedo PNG")?;
        if reader.info().animation_control.is_some() {
            return Err("native albedo PNG cannot contain animation".into());
        }
        let mut pixels = vec![0; reader.output_buffer_size()];
        let decoded = reader
            .next_frame(&mut pixels)
            .map_err(|_| "cannot decode native albedo PNG")?;
        if decoded.width != w || decoded.height != h {
            return Err("native albedo PNG changed dimensions while decoding".into());
        }
        let stride = match decoded.color_type {
            png::ColorType::Grayscale => 1,
            png::ColorType::GrayscaleAlpha => 2,
            png::ColorType::Rgb => 3,
            png::ColorType::Rgba => 4,
            _ => return Err("unexpected native albedo PNG color format".into()),
        };
        let row_bytes = w as usize * stride;
        if decoded.bit_depth != png::BitDepth::Eight
            || decoded.buffer_size() != row_bytes * h as usize
        {
            return Err("invalid decoded native albedo row length".into());
        }
        let mut rgba = Vec::with_capacity((w * h * 4) as usize);
        for pixel in pixels[..decoded.buffer_size()].chunks_exact(stride) {
            rgba.extend_from_slice(&match stride {
                1 => [pixel[0], pixel[0], pixel[0], 255],
                2 => [pixel[0], pixel[0], pixel[0], pixel[1]],
                3 => [pixel[0], pixel[1], pixel[2], 255],
                _ => [pixel[0], pixel[1], pixel[2], pixel[3]],
            });
        }
        if roughness == RoughnessEncoding::ObjRed {
            // Roughness is a linear scalar from R, not a color or an
            // alpha-weighted texture. Pack before the PNG downsampling step.
            pack_obj_roughness(&mut rgba);
        }
        let (width, height, rgba) = limit_extent(w, h, rgba, detail.unwrap_or(MAX_EDGE));
        Ok(Self {
            path,
            width,
            height,
            rgba,
            detail,
            repeat,
        })
    }
}

fn pack_obj_roughness(rgba: &mut [u8]) {
    for p in rgba.chunks_exact_mut(4) {
        p.copy_from_slice(&[255, p[0], 255, 255]);
    }
}

fn limit_extent(w: u32, h: u32, rgba: Vec<u8>, max: u32) -> (u32, u32, Vec<u8>) {
    let side = w.max(h);
    if side <= max {
        return (w, h, rgba);
    }
    let nw = ((w * max + side / 2) / side).max(1);
    let nh = ((h * max + side / 2) / side).max(1);
    let mut out = Vec::with_capacity((nw * nh * 4) as usize);
    for y in 0..nh {
        for x in 0..nw {
            let mut sum = [0u64; 4];
            let mut count = 0u64;
            for sy in y * h / nh..(y + 1) * h / nh {
                for sx in x * w / nw..(x + 1) * w / nw {
                    let i = pixel(sx, sy, w);
                    let alpha = u64::from(rgba[i + 3]);
                    for k in 0..3 {
                        sum[k] += u64::from(rgba[i + k]) * alpha;
                    }
                    sum[3] += alpha;
                    count += 1;
                }
            }
            for &s in &sum[..3] {
                out.push(if sum[3] > 0 { (s / sum[3]) as u8 } else { 0 });
            }
            out.push((sum[3] / count) as u8);
        }
    }
    (nw, nh, out)
}

#[derive(Default)]
pub(super) struct Textures(Vec<Texture>, Vec<MaterialLayers>);
type Encoded<'a> = Option<(&'a PathBuf, &'a [u8])>;
struct MaterialLayers {
    tile: usize,
    keys: [Option<PathBuf>; 5],
    emission: [u32; 3],
    maps: [Option<Texture>; 4],
    flags: u32,
    detail: Option<u32>,
    repeat: bool,
    roughness: RoughnessEncoding,
}

fn srgb_to_linear(x: f32) -> f32 {
    if x <= 0.04045 {
        x / 12.92
    } else {
        ((x + 0.055) / 1.055).powf(2.4)
    }
}
fn linear_to_srgb(x: f32) -> u8 {
    let y = if x <= 0.0031308 {
        x * 12.92
    } else {
        1.055 * x.powf(1. / 2.4) - 0.055
    };
    (y.clamp(0., 1.) * 255.).round() as u8
}
fn pixel(x: u32, y: u32, width: u32) -> usize {
    ((y * width + x) * 4) as usize
}
fn solid(rgba: [u8; 4]) -> Texture {
    Texture {
        path: PathBuf::new(),
        width: 1,
        height: 1,
        rgba: rgba.to_vec(),
        detail: None,
        repeat: false,
    }
}

fn tile_to_plane(
    out: &mut [u8],
    width: u32,
    at: [u32; 2],
    extent: [u32; 2],
    source: &Texture,
    repeat: bool,
) {
    // Scale distinct source resolutions onto the same normalized material UV
    // extent. Preserve edge texels in a one-pixel gutter on each plane.
    let axis = |n: u32, dst: u32, src: u32| {
        let i = if repeat {
            (n + dst - 1) % dst
        } else {
            n.saturating_sub(1).min(dst - 1)
        };
        if dst == 1 {
            0
        } else {
            (i * (src - 1) + (dst - 1) / 2) / (dst - 1)
        }
    };
    let [w, h] = extent;
    for dy in 0..h + 2 {
        let sy = axis(dy, h, source.height);
        for dx in 0..w + 2 {
            let sx = axis(dx, w, source.width);
            let src = pixel(sx, sy, source.width);
            let dst = pixel(at[0] + dx, at[1] + dy, width);
            out[dst..dst + 4].copy_from_slice(&source.rgba[src..src + 4]);
        }
    }
}

impl Textures {
    #[cfg(test)]
    fn add(&mut self, path: PathBuf) -> Result<usize, String> {
        self.add_rgba(path, false)
    }

    pub fn add_rgba(&mut self, path: PathBuf, allow_alpha: bool) -> Result<usize, String> {
        self.add_file(path, allow_alpha, None, false)
    }

    pub fn add_encoded(&mut self, key: PathBuf, bytes: &[u8]) -> Result<usize, String> {
        self.insert(key, true, None, false, |key| Texture::decode(key, bytes))
    }

    pub fn add_pbr(
        &mut self,
        base: Encoded<'_>,
        maps: [Encoded<'_>; 4],
        emissive: [f32; 3],
    ) -> Result<(usize, u32), String> {
        let all = [base, maps[0], maps[1], maps[2], maps[3]];
        let keys = all.map(|asset| asset.map(|(p, _)| p.clone()));
        self.recipe(
            keys,
            emissive,
            None,
            false,
            RoughnessEncoding::Combined,
            |i| {
                all[i]
                    .map(|(path, bytes)| Texture::decode(path.clone(), bytes))
                    .transpose()
            },
        )
    }

    pub fn add_file(
        &mut self,
        path: PathBuf,
        allow_alpha: bool,
        detail: Option<u32>,
        repeat: bool,
    ) -> Result<usize, String> {
        self.insert(path, allow_alpha, detail, repeat, |path| {
            Texture::load(path, detail, repeat)
        })
    }

    pub fn add_obj_material(
        &mut self,
        base: Option<&Path>,
        roughness: Option<&Path>,
        normal: Option<&Path>,
        allow_alpha: bool,
        detail: Option<u32>,
        repeat: bool,
    ) -> Result<(usize, u32), String> {
        let all = [base, roughness, normal, None, None];
        let roughness = if roughness.is_some() {
            RoughnessEncoding::ObjRed
        } else {
            RoughnessEncoding::Combined
        };
        let check_alpha = |tex: &Texture| -> Result<(), String> {
            if !allow_alpha && tex.rgba.chunks_exact(4).any(|p| p[3] != 255) {
                Err("native albedo cannot contain transparency unless the mesh opts in with an alpha mode".into())
            } else {
                Ok(())
            }
        };
        let picked = self.recipe(
            all.map(|path| path.map(Path::to_path_buf)),
            [0.; 3],
            detail,
            repeat,
            roughness,
            |i| {
                let encoding = if i == 1 {
                    roughness
                } else {
                    RoughnessEncoding::Combined
                };
                let tex = all[i]
                    .map(|path| Texture::load_as(path.to_path_buf(), detail, repeat, encoding))
                    .transpose()?;
                if i == 0 {
                    if let Some(base) = &tex {
                        check_alpha(base)?;
                    }
                }
                Ok(tex)
            },
        )?;
        check_alpha(&self.0[picked.0])?;
        Ok(picked)
    }

    fn decoded_bytes(&self) -> usize {
        self.0.iter().map(|t| t.rgba.len()).sum::<usize>()
            + self
                .1
                .iter()
                .flat_map(|m| m.maps.iter().flatten())
                .map(|t| t.rgba.len())
                .sum::<usize>()
    }

    fn recipe(
        &mut self,
        keys: [Option<PathBuf>; 5],
        emissive: [f32; 3],
        detail: Option<u32>,
        repeat: bool,
        roughness: RoughnessEncoding,
        mut decode: impl FnMut(usize) -> Result<Option<Texture>, String>,
    ) -> Result<(usize, u32), String> {
        let emission = emissive.map(f32::to_bits);
        if let Some(previous) = self.1.iter().find(|m| {
            m.keys == keys
                && m.emission == emission
                && m.detail == detail
                && m.repeat == repeat
                && m.roughness == roughness
        }) {
            return Ok((previous.tile, previous.flags));
        }
        if self.0.len() >= MAX_TEXTURES {
            return Err(format!(
                "native Scene3D supports at most {MAX_TEXTURES} atlas tiles"
            ));
        }
        let mut base = decode(0)?.unwrap_or_else(|| solid([255; 4]));
        let mut maps = [decode(1)?, decode(2)?, decode(3)?, decode(4)?];
        if emissive.iter().any(|&x| x > 0.) {
            if maps[3].is_none() {
                maps[3] = Some(solid([255; 4]));
            }
            if let Some(tex) = &mut maps[3] {
                for pixel in tex.rgba.chunks_exact_mut(4) {
                    for i in 0..3 {
                        pixel[i] = linear_to_srgb(
                            srgb_to_linear(f32::from(pixel[i]) / 255.) * emissive[i],
                        );
                    }
                }
            }
        } else {
            maps[3] = None;
        }
        let flags = maps.iter().enumerate().fold(0, |bits, (i, map)| {
            bits | if map.is_some() { 4 << i } else { 0 }
        });
        let width = maps
            .iter()
            .flatten()
            .map(|t| t.width)
            .max()
            .unwrap_or(1)
            .max(base.width);
        let height = maps
            .iter()
            .flatten()
            .map(|t| t.height)
            .max()
            .unwrap_or(1)
            .max(base.height);
        if base.width != width || base.height != height {
            let mut padded = vec![0; ((width + 2) * (height + 2) * 4) as usize];
            tile_to_plane(
                &mut padded,
                width + 2,
                [0, 0],
                [width, height],
                &base,
                false,
            );
            base.rgba.clear();
            for row in 1..=height {
                let start = pixel(1, row, width + 2);
                base.rgba
                    .extend_from_slice(&padded[start..start + width as usize * 4]);
            }
            base.width = width;
            base.height = height;
        }
        // Material recipes occupy a dedicated tile; regular albedo path lookups
        // must not deduplicate to a resampled recipe's base image.
        if self.decoded_bytes()
            + base.rgba.len()
            + maps.iter().flatten().map(|t| t.rgba.len()).sum::<usize>()
            > DECODED_BUDGET
        {
            return Err("native Scene3D exceeds the 64 MiB decoded texture budget".into());
        }
        base.path = PathBuf::new();
        base.repeat = repeat;
        let tile = self.0.len();
        self.0.push(base);
        self.1.push(MaterialLayers {
            tile,
            keys,
            emission,
            maps,
            flags,
            detail,
            repeat,
            roughness,
        });
        Ok((tile, flags))
    }

    fn insert(
        &mut self,
        key: PathBuf,
        allow_alpha: bool,
        detail: Option<u32>,
        repeat: bool,
        decode: impl FnOnce(PathBuf) -> Result<Texture, String>,
    ) -> Result<usize, String> {
        let check_alpha = |texture: &Texture| -> Result<(), String> {
            if !allow_alpha && texture.rgba.chunks_exact(4).any(|pixel| pixel[3] != 255) {
                return Err("native albedo PNG cannot contain animation or transparency unless the mesh opts in with an alpha mode".into());
            }
            Ok(())
        };
        if let Some(index) = self
            .0
            .iter()
            .position(|tex| tex.path == key && tex.detail == detail && tex.repeat == repeat)
        {
            check_alpha(&self.0[index])?;
            return Ok(index);
        }
        if self.0.len() == MAX_TEXTURES {
            return Err(format!(
                "native Scene3D supports at most {MAX_TEXTURES} distinct albedo tiles"
            ));
        }
        let index = self.0.len();
        let texture = decode(key)?;
        check_alpha(&texture)?;
        if self.decoded_bytes() + texture.rgba.len() > DECODED_BUDGET {
            return Err("native Scene3D exceeds the 64 MiB decoded texture budget".into());
        }
        self.0.push(texture);
        Ok(index)
    }

    pub fn build(self) -> Result<Option<Atlas>, String> {
        if self.0.is_empty() {
            return Ok(None);
        }
        let extents = self
            .0
            .iter()
            .map(|t| [t.width, t.height])
            .collect::<Vec<_>>();
        let pack = native_atlas_packing::pack(&extents, if self.1.is_empty() { 1 } else { 5 })?;
        let (width, height, plane_height) = (pack.width, pack.height, pack.plane_height);
        let mut rgba = vec![255; (width * height * 4) as usize];
        let mut tiles = Vec::with_capacity(self.0.len());
        for (i, tex) in self.0.into_iter().enumerate() {
            let [x, y] = pack.origins[i];
            let extent = [tex.width, tex.height];
            tile_to_plane(&mut rgba, width, [x, y], extent, &tex, tex.repeat);
            if let Some(pbr) = self.1.iter().find(|m| m.tile == i) {
                for (map, data) in pbr.maps.iter().enumerate() {
                    if let Some(data) = data {
                        tile_to_plane(
                            &mut rgba,
                            width,
                            [x, y + (map as u32 + 1) * plane_height],
                            extent,
                            data,
                            tex.repeat,
                        );
                    }
                }
            }
            tiles.push([x + 1, y + 1, tex.width, tex.height]);
        }
        Ok(Some(Atlas {
            width,
            height,
            rgba,
            tiles,
        }))
    }
}

pub(super) struct Atlas {
    pub width: u32,
    pub height: u32,
    pub rgba: Vec<u8>,
    tiles: Vec<[u32; 4]>,
}

impl Atlas {
    pub fn repeat_rect(&self, tile: usize) -> [u32; 2] {
        let [x, y, w, h] = self.tiles[tile];
        [x | (y << 16), w | (h << 16)]
    }
    pub fn uv(&self, tile: usize, u: f32, v: f32) -> [f32; 2] {
        let [x, y, w, h] = self.tiles[tile];
        // Retain the existing OBJ UV convention and texel-center endpoints.
        [
            (x as f32 + 0.5 + u * (w - 1) as f32) / self.width as f32,
            (y as f32 + 0.5 + v * (h - 1) as f32) / self.height as f32,
        ]
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn atlas_keeps_white_edges_tiles_and_uv_orientation_separate() {
        let colors = [
            [220, 0, 0, 255],
            [0, 210, 0, 255],
            [0, 0, 200, 255],
            [180, 180, 0, 255],
        ];
        let red = [212, 64, 50, 255];
        let atlas = Textures(
            vec![
                Texture {
                    detail: None,
                    repeat: false,
                    path: "a".into(),
                    width: 2,
                    height: 2,
                    rgba: colors.concat(),
                },
                Texture {
                    detail: None,
                    repeat: false,
                    path: "b".into(),
                    width: 1,
                    height: 1,
                    rgba: red.to_vec(),
                },
                Texture {
                    detail: None,
                    repeat: false,
                    path: "c".into(),
                    width: 1,
                    height: 1,
                    rgba: red.to_vec(),
                },
                Texture {
                    detail: None,
                    repeat: false,
                    path: "d".into(),
                    width: 1,
                    height: 1,
                    rgba: red.to_vec(),
                },
            ],
            Vec::new(),
        )
        .build()
        .unwrap()
        .unwrap();
        let pixel = |x: u32, y: u32| {
            let index = ((y * atlas.width + x) * 4) as usize;
            &atlas.rgba[index..index + 4]
        };
        let sample_center = |tile, u, v| {
            let [x, y] = atlas.uv(tile, u, v);
            pixel(
                (x * atlas.width as f32) as u32,
                (y * atlas.height as f32) as u32,
            )
        };
        assert_eq!(pixel(0, 0), &[255; 4]);
        let [x, y, w, h] = atlas.tiles[0];
        assert_eq!(pixel(x - 1, y - 1), &colors[0]);
        assert_eq!(pixel(x + w, y + h), &colors[3]);
        for (i, color) in colors.iter().enumerate() {
            assert_eq!(sample_center(0, (i % 2) as f32, (i / 2) as f32), color);
        }
        assert_eq!(sample_center(1, 1., 1.), &red); // 1x1 maps to one texel
        assert_eq!(sample_center(3, 0., 0.), &red); // second row
        assert!(Textures::default().build().unwrap().is_none());
    }

    #[test]
    fn periodic_gutters_wrap_in_both_axes() {
        let tex = Texture {
            path: "repeat".into(),
            width: 2,
            height: 2,
            rgba: vec![1, 0, 0, 255, 2, 0, 0, 255, 3, 0, 0, 255, 4, 0, 0, 255],
            detail: None,
            repeat: true,
        };
        let atlas = Textures(vec![tex], Vec::new()).build().unwrap().unwrap();
        let [x, y, w, h] = atlas.tiles[0];
        let at = |x, y| atlas.rgba[pixel(x, y, atlas.width)];
        assert_eq!(at(x - 1, y - 1), 4);
        assert_eq!(at(x + w, y - 1), 3);
        assert_eq!(at(x - 1, y + h), 2);
        assert_eq!(at(x + w, y + h), 1);
    }

    fn rgba_png(w: u32, h: u32, bytes: &[u8]) -> Vec<u8> {
        let mut encoded = Vec::new();
        {
            let mut encoder = png::Encoder::new(&mut encoded, w, h);
            encoder.set_color(png::ColorType::Rgba);
            encoder.set_depth(png::BitDepth::Eight);
            encoder
                .write_header()
                .unwrap()
                .write_image_data(bytes)
                .unwrap();
        }
        encoded
    }

    struct Temp(PathBuf);
    impl Temp {
        fn new() -> Self {
            use std::sync::atomic::{AtomicUsize, Ordering};
            static NEXT: AtomicUsize = AtomicUsize::new(0);
            let dir = std::env::temp_dir().join(format!(
                "mocida-roughness-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            std::fs::create_dir(&dir).unwrap();
            Self(dir)
        }
    }
    impl Drop for Temp {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }

    #[test]
    fn obj_roughness_uses_red_before_alpha_weighted_resampling() {
        let data = rgba_png(
            2,
            2,
            &[
                20, 88, 163, 0, 60, 88, 163, 0, 100, 88, 163, 0, 140, 88, 163, 0,
            ],
        );
        let tex = Texture::decode_detail(
            "roughness.png".into(),
            &data,
            Some(1),
            false,
            RoughnessEncoding::ObjRed,
        )
        .unwrap();
        assert_eq!((tex.width, tex.height), (1, 1));
        assert_eq!(tex.rgba, [255, 80, 255, 255]);
    }

    #[test]
    fn obj_roughness_and_gltf_combined_mr_never_share_a_recipe_key() {
        let temp = Temp::new();
        let data = rgba_png(2, 1, &[7, 89, 170, 255, 9, 90, 171, 255]);
        let path = temp.0.join("shared.png");
        std::fs::write(&path, &data).unwrap();
        let mut textures = Textures::default();
        let (gltf, gltf_flags) = textures
            .add_pbr(None, [Some((&path, &data)), None, None, None], [0.; 3])
            .unwrap();
        let (obj, obj_flags) = textures
            .add_obj_material(None, Some(&path), None, false, None, false)
            .unwrap();
        assert_eq!((gltf_flags, obj_flags), (4, 4));
        assert_ne!(gltf, obj);
        assert_eq!(
            textures
                .add_obj_material(None, Some(&path), None, false, None, false)
                .unwrap()
                .0,
            obj
        );
        let atlas = textures.build().unwrap().unwrap();
        let layer_height = atlas.height / 5;
        let at = |tile: usize, off: u32| {
            let [x, y, _, _] = atlas.tiles[tile];
            let p = pixel(x + off, y + layer_height, atlas.width);
            &atlas.rgba[p..p + 4]
        };
        assert_eq!(at(gltf, 0), [7, 89, 170, 255]);
        assert_eq!(at(gltf, 1), [9, 90, 171, 255]);
        assert_eq!(at(obj, 0), [255, 7, 255, 255]);
        assert_eq!(at(obj, 1), [255, 9, 255, 255]);
    }

    #[test]
    fn obj_roughness_jpeg_repeat_and_detail_compose_with_base_and_normal_maps() {
        let temp = Temp::new();
        let jpeg = temp.0.join("roughness.jpg");
        std::fs::write(
            &jpeg,
            include_bytes!("fixtures/native_jpeg_gray_progressive.jpg"),
        )
        .unwrap();
        let base = temp.0.join("base.png");
        std::fs::write(&base, rgba_png(1, 1, &[200, 34, 18, 255])).unwrap();
        let normal = temp.0.join("normal.png");
        std::fs::write(&normal, rgba_png(1, 1, &[128, 132, 248, 255])).unwrap();
        let decoded = Texture::load(jpeg.clone(), Some(64), true).unwrap();
        let mut textures = Textures::default();
        let (tile, flags) = textures
            .add_obj_material(
                Some(&base),
                Some(&jpeg),
                Some(&normal),
                false,
                Some(64),
                true,
            )
            .unwrap();
        assert_eq!(flags, 4 | 8);
        let atlas = textures.build().unwrap().unwrap();
        let plane_height = atlas.height / 5;
        let [x, y, w, h] = atlas.tiles[tile];
        assert_eq!((w, h), (decoded.width, decoded.height));
        let at = |x, y| {
            let start = pixel(x, y, atlas.width);
            &atlas.rgba[start..start + 4]
        };
        assert_eq!(at(x, y), [200, 34, 18, 255]);
        assert_eq!(at(x, y + 2 * plane_height), [128, 132, 248, 255]);
        let mr = |sx, sy| [255, decoded.rgba[pixel(sx, sy, w)], 255, 255];
        assert_eq!(at(x, y + plane_height), mr(0, 0));
        assert_eq!(at(x - 1, y + plane_height - 1), mr(w - 1, h - 1));
        assert_eq!(at(x + w, y + plane_height), mr(0, 0));
    }

    #[test]
    fn texture_paths_are_deduplicated_and_the_budget_is_hard() {
        let mut textures = Textures(
            (0..MAX_TEXTURES)
                .map(|i| Texture {
                    detail: None,
                    repeat: false,
                    path: i.to_string().into(),
                    width: 1,
                    height: 1,
                    rgba: vec![255; 4],
                })
                .collect(),
            Vec::new(),
        );
        assert_eq!(textures.add("3".into()).unwrap(), 3);
        assert!(textures
            .add("extra".into())
            .unwrap_err()
            .contains("at most 128"));
    }
}
