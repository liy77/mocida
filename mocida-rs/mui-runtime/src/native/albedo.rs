//! A bounded one-texture atlas for the opaque native Scene3D pipeline.
use std::io::{Cursor, Read};
use std::path::PathBuf;

pub(super) const MAX_BYTES: u64 = 2 * 1024 * 1024;
const MAX_EDGE: u32 = 512;

pub(super) struct Atlas {
    pub path: PathBuf,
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
                if stride == 4 && pixel[3] != 255 {
                    return Err("native albedo PNG cannot contain animation or transparency".into());
                }
                let i = offset + x * 4;
                rgba[i..i + 3].copy_from_slice(&pixel[..3]);
            }
        }
        Ok(Self {
            path,
            width,
            height: h,
            rgba,
        })
    }

    pub fn uv(&self, u: f32, v: f32) -> [f32; 2] {
        // Retain the existing OBJ renderer's unflipped UV convention.
        [
            (1.5 + u * (self.width - 2) as f32) / self.width as f32,
            (0.5 + v * (self.height - 1) as f32) / self.height as f32,
        ]
    }
}
