//! A bounded, edge-padded texture atlas for the native Scene3D pipeline.
use std::io::{Cursor, Read};
use std::path::PathBuf;

pub(super) const MAX_BYTES: u64 = 2 * 1024 * 1024;
const MAX_EDGE: u32 = 512;
pub(super) const MAX_TEXTURES: usize = 8;

struct Texture {
    path: PathBuf,
    width: u32,
    height: u32,
    rgba: Vec<u8>,
}

impl Texture {
    fn load(path: PathBuf) -> Result<Self, String> {
        let mut bytes = Vec::new();
        std::fs::File::open(&path)
            .and_then(|file| file.take(MAX_BYTES + 1).read_to_end(&mut bytes))
            .map_err(|_| "cannot read native albedo PNG")?;
        Self::decode(path, &bytes)
    }

    fn decode(path: PathBuf, bytes: &[u8]) -> Result<Self, String> {
        if bytes.len() as u64 > MAX_BYTES {
            return Err("native albedo PNG exceeds 2 MiB".into());
        }
        let mut decoder = png::Decoder::new(Cursor::new(bytes));
        decoder.set_limits(png::Limits {
            bytes: 4 * 1024 * 1024,
        });
        decoder.set_transformations(png::Transformations::EXPAND);
        decoder.set_ignore_iccp_chunk(true);
        decoder.set_ignore_text_chunk(true);
        let header = decoder
            .read_header_info()
            .map_err(|_| "invalid native albedo PNG header")?;
        let (w, h) = (header.width, header.height);
        if w == 0 || h == 0 || w > MAX_EDGE || h > MAX_EDGE {
            return Err("native albedo PNG must be within 1..=512 pixels on each axis".into());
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
        Ok(Self {
            path,
            width: w,
            height: h,
            rgba,
        })
    }
}

#[derive(Default)]
pub(super) struct Textures(Vec<Texture>);

impl Textures {
    #[cfg(test)]
    fn add(&mut self, path: PathBuf) -> Result<usize, String> {
        self.add_rgba(path, false)
    }

    pub fn add_rgba(&mut self, path: PathBuf, allow_alpha: bool) -> Result<usize, String> {
        self.insert(path, allow_alpha, Texture::load)
    }

    pub fn add_encoded(&mut self, key: PathBuf, bytes: &[u8]) -> Result<usize, String> {
        self.insert(key, true, |key| Texture::decode(key, bytes))
    }

    fn insert(
        &mut self,
        key: PathBuf,
        allow_alpha: bool,
        decode: impl FnOnce(PathBuf) -> Result<Texture, String>,
    ) -> Result<usize, String> {
        let check_alpha = |texture: &Texture| -> Result<(), String> {
            if !allow_alpha && texture.rgba.chunks_exact(4).any(|pixel| pixel[3] != 255) {
                return Err("native albedo PNG cannot contain animation or transparency unless the mesh opts in with an alpha mode".into());
            }
            Ok(())
        };
        if let Some(index) = self.0.iter().position(|tex| tex.path == key) {
            check_alpha(&self.0[index])?;
            return Ok(index);
        }
        if self.0.len() == MAX_TEXTURES {
            return Err(format!(
                "native Scene3D supports at most {MAX_TEXTURES} distinct albedo PNGs"
            ));
        }
        let index = self.0.len();
        let texture = decode(key)?;
        check_alpha(&texture)?;
        self.0.push(texture);
        Ok(index)
    }

    pub fn build(self) -> Option<Atlas> {
        if self.0.is_empty() {
            return None;
        }
        let pitch_x = self.0.iter().map(|tex| tex.width).max().unwrap() + 2;
        let pitch_y = self.0.iter().map(|tex| tex.height).max().unwrap() + 2;
        let columns = self.0.len().min(3) as u32;
        let rows = (self.0.len() as u32).div_ceil(columns);
        // A separate white column samples color-only meshes at (0,0).
        let width = 1 + columns * pitch_x;
        let height = rows * pitch_y;
        let mut rgba = vec![255; (width * height * 4) as usize];
        let mut tiles = Vec::with_capacity(self.0.len());
        for (i, tex) in self.0.into_iter().enumerate() {
            let x = 1 + i as u32 % columns * pitch_x;
            let y = i as u32 / columns * pitch_y;
            // Gutter texels repeat the nearest edge, so filtering cannot
            // sample a differently colored tile or the white column.
            for ty in 0..tex.height + 2 {
                let sy = ty.saturating_sub(1).min(tex.height - 1);
                for tx in 0..tex.width + 2 {
                    let sx = tx.saturating_sub(1).min(tex.width - 1);
                    let src = ((sy * tex.width + sx) * 4) as usize;
                    let dst = (((y + ty) * width + x + tx) * 4) as usize;
                    rgba[dst..dst + 4].copy_from_slice(&tex.rgba[src..src + 4]);
                }
            }
            tiles.push([x + 1, y + 1, tex.width, tex.height]);
        }
        Some(Atlas {
            width,
            height,
            rgba,
            tiles,
        })
    }
}

pub(super) struct Atlas {
    pub width: u32,
    pub height: u32,
    pub rgba: Vec<u8>,
    tiles: Vec<[u32; 4]>,
}

impl Atlas {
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
        let atlas = Textures(vec![
            Texture {
                path: "a".into(),
                width: 2,
                height: 2,
                rgba: colors.concat(),
            },
            Texture {
                path: "b".into(),
                width: 1,
                height: 1,
                rgba: red.to_vec(),
            },
            Texture {
                path: "c".into(),
                width: 1,
                height: 1,
                rgba: red.to_vec(),
            },
            Texture {
                path: "d".into(),
                width: 1,
                height: 1,
                rgba: red.to_vec(),
            },
        ])
        .build()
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
        assert_eq!(pixel(1, 0), &colors[0]); // top-left gutter
        assert_eq!(pixel(4, 3), &colors[3]); // bottom-right gutter
        for (i, color) in colors.iter().enumerate() {
            assert_eq!(sample_center(0, (i % 2) as f32, (i / 2) as f32), color);
        }
        assert_eq!(sample_center(1, 1., 1.), &red); // 1x1 maps to one texel
        assert_eq!(sample_center(3, 0., 0.), &red); // second row
        assert!(Textures::default().build().is_none());
    }

    #[test]
    fn texture_paths_are_deduplicated_and_the_budget_is_hard() {
        let mut textures = Textures(
            (0..MAX_TEXTURES)
                .map(|i| Texture {
                    path: i.to_string().into(),
                    width: 1,
                    height: 1,
                    rgba: vec![255; 4],
                })
                .collect(),
        );
        assert_eq!(textures.add("3".into()).unwrap(), 3);
        assert!(textures
            .add("extra".into())
            .unwrap_err()
            .contains("at most 8"));
    }
}
