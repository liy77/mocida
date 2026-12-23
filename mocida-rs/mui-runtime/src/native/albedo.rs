//! A bounded one-texture atlas for the native Scene3D pipeline.
use std::io::{Cursor, Read};
use std::path::PathBuf;

pub(super) const MAX_BYTES: u64 = 2 * 1024 * 1024;
const MAX_EDGE: u32 = 512;

pub(super) struct Atlas {
    pub width: u32,
    pub height: u32,
    pub rgba: Vec<u8>,
}

impl Atlas {
    pub fn load(path: PathBuf) -> Result<Self, String> {
        let mut bytes = Vec::new();
        std::fs::File::open(&path)
            .and_then(|file| file.take(MAX_BYTES + 1).read_to_end(&mut bytes))
            .map_err(|_| "cannot read native albedo PNG")?;
        Self::decode(&bytes)
    }

    pub fn decode(bytes: &[u8]) -> Result<Self, String> {
        if bytes.len() as u64 > MAX_BYTES {
            return Err("native albedo PNG exceeds 2 MiB".into());
        }
        let mut decoder = png::Decoder::new(Cursor::new(bytes));
        decoder.set_limits(png::Limits {
            bytes: 4 * 1024 * 1024,
        });
        decoder.set_ignore_iccp_chunk(true);
        decoder.set_ignore_text_chunk(true);
        let header = decoder
            .read_header_info()
            .map_err(|_| "invalid native albedo PNG header")?;
        let (w, h) = (header.width, header.height);
        if w == 0 || h == 0 || w > MAX_EDGE || h > MAX_EDGE {
            return Err("native albedo PNG must be within 1..=512 pixels on each axis".into());
        }
        if header.bit_depth != png::BitDepth::Eight
            || !matches!(
                header.color_type,
                png::ColorType::Rgb | png::ColorType::Rgba
            )
        {
            return Err("native albedo PNG must be 8-bit RGB or RGBA".into());
        }
        let mut reader = decoder
            .read_info()
            .map_err(|_| "invalid native albedo PNG")?;
        if reader.info().animation_control.is_some() || reader.info().trns.is_some() {
            return Err("native albedo PNG cannot contain animation or transparency".into());
        }
        let mut pixels = vec![0; reader.output_buffer_size()];
        let decoded = reader
            .next_frame(&mut pixels)
            .map_err(|_| "cannot decode native albedo PNG")?;
        if decoded.width != w || decoded.height != h {
            return Err("native albedo PNG changed dimensions while decoding".into());
        }
        let stride = match decoded.color_type {
            png::ColorType::Rgb => 3,
            png::ColorType::Rgba => 4,
            _ => return Err("unexpected native albedo PNG color format".into()),
        };
        let row_bytes = w as usize * stride;
        if decoded.buffer_size() != row_bytes * h as usize {
            return Err("invalid decoded native albedo row length".into());
        }
        // Reserve a column of solid white for color-only meshes in the same
        // draw batch. Remap textured UVs between the authored texel centers.
        let width = w + 1;
        let mut rgba = vec![255; (width * h * 4) as usize];
        for (row, src) in pixels[..decoded.buffer_size()]
            .chunks_exact(row_bytes)
            .enumerate()
        {
            let offset = (row * width as usize + 1) * 4;
            for (x, pixel) in src.chunks_exact(stride).enumerate() {
                let i = offset + x * 4;
                rgba[i..i + stride].copy_from_slice(pixel);
            }
        }
        Ok(Self {
            width,
            height: h,
            rgba,
        })
    }
}

// A chart maps one set of UVs from a primitive into a shared atlas.
// Each material map keeps its own texture coordinates.
pub(super) struct Chart {
    first: usize,
    slot: usize,
    image: Atlas,
    uv: Vec<f32>,
}
#[derive(Default)]
pub(super) struct Charts {
    layers: Vec<Chart>,
    pixels: usize,
}
impl Charts {
    pub fn add(
        &mut self,
        first: usize,
        slot: usize,
        mut image: Atlas,
        uv: Vec<f32>,
        opaque: bool,
        mask: f32,
        tint: [f32; 3],
    ) -> Result<(), String> {
        if uv.len() % 2 != 0 || uv.iter().any(|v| !v.is_finite()) {
            return Err("invalid material UV".into());
        }
        self.pixels += image.width as usize * image.height as usize;
        if self.pixels > 8_388_608 || self.layers.len() >= 256 {
            return Err("material texture budget exceeded".into());
        }
        for p in image.rgba.chunks_exact_mut(4) {
            if opaque {
                p[3] = 255;
            } else if mask >= 0. {
                p[3] = if p[3] as f32 / 255. >= mask { 255 } else { 0 };
            }
            for i in 0..3 {
                p[i] = (p[i] as f32 * tint[i]).round() as u8;
            }
        }
        self.layers.push(Chart {
            first,
            slot,
            image,
            uv,
        });
        Ok(())
    }
    // Alpha in a normal, emissive or ORM map must never select the blend pass.
    // Keep primitive boundaries even when several share the same GLB node.
    pub fn blended_vertices(&self, count: usize) -> Vec<bool> {
        let mut blend = vec![false; count];
        for layer in &self.layers {
            if layer.slot == 0 && layer.image.rgba.chunks_exact(4).any(|p| p[3] < 255) {
                if let Some(span) = blend.get_mut(layer.first..layer.first + layer.uv.len() / 2) {
                    span.fill(true);
                }
            }
        }
        blend
    }

    pub fn pack(
        &mut self,
        vertices: &mut [super::scene::Vertex],
        attributes: &mut [[f32; 12]],
    ) -> Result<Option<Atlas>, String> {
        if self.layers.is_empty() {
            return Ok(None);
        }
        let mut placements = Vec::new();
        let (mut x, mut y, mut row, mut w) = (1usize, 0usize, 0usize, 1usize);
        for layer in &self.layers {
            let iw = layer.image.width as usize - 1;
            if x + iw > 4096 {
                x = 1;
                y += row;
                row = 0;
            }
            placements.push((x, y));
            x += iw;
            w = w.max(x);
            row = row.max(layer.image.height as usize);
        }
        let h = y + row;
        if h > 8192 || w * h > 16_777_216 {
            return Err("material atlas too large".into());
        }
        let mut rgba = vec![255u8; w * h * 4];
        for (layer, (x, y)) in self.layers.drain(..).zip(placements) {
            let stride = layer.image.width as usize;
            for (j, src) in layer.image.rgba.chunks_exact(stride * 4).enumerate() {
                let start = 4 * ((y + j) * w + x);
                rgba[start..start + (stride - 1) * 4].copy_from_slice(&src[4..]);
            }
            if layer.first + layer.uv.len() / 2 > vertices.len() {
                return Err("invalid chart extent".into());
            }
            for (k, uv) in layer.uv.chunks_exact(2).enumerate() {
                let i = layer.first + k;
                let coord = [
                    (x as f32 + 0.5 + uv[0].clamp(0., 1.) * (stride - 2) as f32) / w as f32,
                    (y as f32 + 0.5 + uv[1].clamp(0., 1.) * (layer.image.height - 1) as f32)
                        / h as f32,
                ];
                if layer.slot == 0 {
                    vertices[i].uv = coord;
                } else {
                    let p = 2 + 2 * layer.slot;
                    attributes[i][p..p + 2].copy_from_slice(&coord);
                }
            }
        }
        Ok(Some(Atlas {
            width: w as u32,
            height: h as u32,
            rgba,
        }))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn transparency_is_scoped_to_its_color_chart() {
        let mut charts = Charts::default();
        for (first, slot, alpha) in [(0, 0, 255), (0, 1, 0), (3, 0, 83)] {
            let image = Atlas {
                width: 2,
                height: 1,
                rgba: vec![255, 255, 255, 255, 12, 23, 45, alpha],
            };
            charts
                .add(first, slot, image, vec![0.; 6], false, -1., [1.; 3])
                .unwrap();
        }
        assert_eq!(
            charts.blended_vertices(6),
            [false, false, false, true, true, true]
        );
    }
}
