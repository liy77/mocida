//! Bounded JPEG texture import. This is an opaque asset, not a photo viewer:
//! EXIF orientation is not applied, and decoded samples use the authored UVs.
use jpeg_decoder::{CodingProcess, Decoder, PixelFormat};
use std::io::Cursor;

pub(super) const MAX_BYTES: u64 = 16 * 1024 * 1024;
const MAX_SOURCE_EDGE: u32 = 8192;
const MAX_SOURCE_PIXELS: u32 = 16 * 1024 * 1024;
// Progressive JPEG stores coefficients at full source resolution even if
// the decoder's IDCT output is reduced. Give that input a tighter cap.
const MAX_PROGRESSIVE_PIXELS: u32 = 4 * 1024 * 1024;
const MAX_DECODE_BYTES: usize = 8 * 1024 * 1024;

/// Decode to proportional RGBA8 with an opaque alpha channel. `max_edge` is
/// an upper limit, not a requested minimum image size: small textures are not
/// upscaled. Use a bounded read when obtaining the bytes from a file.
pub(super) fn decode(bytes: &[u8], max_edge: u32) -> Result<(u32, u32, Vec<u8>), String> {
    if !(64..=512).contains(&max_edge) {
        return Err("native albedo JPEG detail must be in 64..=512".into());
    }
    if bytes.len() as u64 > MAX_BYTES {
        return Err("native albedo JPEG exceeds 16 MiB".into());
    }
    if !bytes.starts_with(&[0xff, 0xd8]) {
        return Err("invalid native albedo JPEG signature".into());
    }

    let mut decoder = Decoder::new(Cursor::new(bytes));
    decoder.set_max_decoding_buffer_size(MAX_DECODE_BYTES);
    decoder
        .read_info()
        .map_err(|err| format!("invalid native albedo JPEG header: {err}"))?;
    let info = decoder
        .info()
        .ok_or("missing native albedo JPEG dimensions")?;
    let (width, height) = (u32::from(info.width), u32::from(info.height));
    if width == 0
        || height == 0
        || width > MAX_SOURCE_EDGE
        || height > MAX_SOURCE_EDGE
        || width * height > MAX_SOURCE_PIXELS
    {
        return Err("native albedo JPEG source exceeds 8192 per axis or 16 megapixels".into());
    }
    match info.coding_process {
        CodingProcess::Lossless => {
            return Err("native albedo JPEG does not support lossless coding".into())
        }
        CodingProcess::DctProgressive if width * height > MAX_PROGRESSIVE_PIXELS => {
            return Err("native albedo progressive JPEG source exceeds 4 megapixels".into());
        }
        _ => (),
    }
    let channels = match info.pixel_format {
        PixelFormat::L8 => 1,
        PixelFormat::RGB24 => 3,
        _ => return Err("native albedo JPEG must be 8-bit grayscale or RGB".into()),
    };
    let edge = width.max(height);
    let (out_width, out_height) = if edge > max_edge {
        let proportional = |n: u32| ((n * max_edge + edge / 2) / edge).max(1);
        (proportional(width), proportional(height))
    } else {
        (width, height)
    };

    // jpeg-decoder selects the smallest supported IDCT scale (1/8, 1/4,
    // 1/2, 1) that satisfies either requested axis. Only request along the
    // dominant axis so extreme aspect ratios cannot pick too small a scale.
    let request = if width >= height {
        (out_width as u16, u16::MAX)
    } else {
        (u16::MAX, out_height as u16)
    };
    let (decoded_width, decoded_height) = decoder
        .scale(request.0, request.1)
        .map_err(|err| format!("cannot scale native albedo JPEG: {err}"))?;
    let (decoded_width, decoded_height) = (usize::from(decoded_width), usize::from(decoded_height));
    let decoded_len = decoded_width * decoded_height * channels;
    if decoded_len == 0 || decoded_len > MAX_DECODE_BYTES {
        return Err("native albedo JPEG decode would exceed its output memory budget".into());
    }
    let pixels = decoder
        .decode()
        .map_err(|err| format!("cannot decode native albedo JPEG: {err}"))?;
    if pixels.len() != decoded_len {
        return Err("invalid native albedo JPEG row length".into());
    }

    let out_w = out_width as usize;
    let out_h = out_height as usize;
    let mut rgba = Vec::with_capacity(out_w * out_h * 4);
    if (decoded_width, decoded_height) == (out_w, out_h) {
        for pixel in pixels.chunks_exact(channels) {
            rgba.extend_from_slice(&match channels {
                1 => [pixel[0], pixel[0], pixel[0], 255],
                _ => [pixel[0], pixel[1], pixel[2], 255],
            });
        }
    } else {
        // Average source-texel rectangles instead of point sampling. The
        // minor IDCT dimension can round one texel smaller than the exact
        // aspect-rounded result; repeat an edge texel when a box is empty.
        let segment = |i: usize, target: usize, source: usize| {
            let start = i * source / target;
            start..(((i + 1) * source / target).max(start + 1)).min(source)
        };
        for y in 0..out_h {
            let ys = segment(y, out_h, decoded_height);
            for x in 0..out_w {
                let xs = segment(x, out_w, decoded_width);
                let count = (xs.len() * ys.len()) as u32;
                let mut rgb = [0_u32; 3];
                for sy in ys.clone() {
                    for sx in xs.clone() {
                        let index = (sy * decoded_width + sx) * channels;
                        for (channel, sum) in rgb.iter_mut().take(channels).enumerate() {
                            *sum += u32::from(pixels[index + channel]);
                        }
                    }
                }
                let [r, g, b] = rgb.map(|sum| ((sum + count / 2) / count) as u8);
                rgba.extend_from_slice(&match channels {
                    1 => [r, r, r, 255],
                    _ => [r, g, b, 255],
                });
            }
        }
    }
    Ok((out_width, out_height, rgba))
}

#[cfg(test)]
mod tests {
    use super::*;

    // Synthetic ImageMagick fixtures: RGB is a 3073x1537 red/blue split,
    // and grayscale is a 17x9 uniform level 96 (JPEG progressive encoding).
    const LARGE: &[u8] = include_bytes!("fixtures/native_jpeg_large.jpg");
    const GRAY: &[u8] = include_bytes!("fixtures/native_jpeg_gray_progressive.jpg");

    #[test]
    fn decodes_large_rgb_jpeg_to_requested_aspect_and_opaque_rgba() {
        let (w, h, rgba) = decode(LARGE, 128).unwrap();
        assert_eq!((w, h), (128, 64));
        assert_eq!(rgba.len(), 128 * 64 * 4);
        let left = &rgba[4 * (32 * 128 + 16)..][..4];
        let right = &rgba[4 * (32 * 128 + 96)..][..4];
        assert!(left[0] >= 190 && left[2] <= 70, "{left:?}");
        assert!(right[2] >= 190 && right[0] <= 70, "{right:?}");
        assert!(rgba.chunks_exact(4).all(|p| p[3] == 255));
    }

    #[test]
    fn decodes_small_progressive_grayscale_jpeg_without_upscaling() {
        let (w, h, rgba) = decode(GRAY, 512).unwrap();
        assert_eq!((w, h), (17, 9));
        assert_eq!(rgba.len(), 17 * 9 * 4);
        assert!(rgba
            .chunks_exact(4)
            .all(|p| { (94..=98).contains(&p[0]) && p[0] == p[1] && p[1] == p[2] && p[3] == 255 }));
    }

    #[test]
    fn rejects_invalid_detail_and_truncated_or_oversized_jpegs() {
        assert!(decode(LARGE, 63).unwrap_err().contains("detail"));
        assert!(decode(LARGE, 513).unwrap_err().contains("detail"));
        assert!(decode(b"not jpeg", 128).unwrap_err().contains("signature"));
        assert!(decode(&[0xff, 0xd8], 128).is_err());
        assert!(decode(&LARGE[..LARGE.len() / 2], 128).is_err());

        let mut sized = LARGE.to_vec();
        let frame = sized.windows(2).position(|m| m == [0xff, 0xc0]).unwrap();
        sized[frame + 5..frame + 7].copy_from_slice(&9000_u16.to_be_bytes());
        assert!(decode(&sized, 128).unwrap_err().contains("source exceeds"));
        sized[frame + 5..frame + 7].copy_from_slice(&8192_u16.to_be_bytes());
        assert!(decode(&sized, 128).unwrap_err().contains("16 megapixels"));

        let mut progressive = LARGE.to_vec();
        progressive[frame + 1] = 0xc2;
        assert!(decode(&progressive, 128)
            .unwrap_err()
            .contains("progressive JPEG source exceeds"));

        let mut too_large = LARGE.to_vec();
        too_large.resize(MAX_BYTES as usize + 1, 0);
        assert!(decode(&too_large, 128).unwrap_err().contains("16 MiB"));
    }
}
