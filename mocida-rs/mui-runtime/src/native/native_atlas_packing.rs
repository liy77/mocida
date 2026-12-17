//! Deterministic, bounded atlas packing for texture/material tiles.
//!
//! Every plane uses the same XY layout. Tile origins are the top-left
//! **gutter** texel, and the interior starts one texel in on each axis.
//! Gutters protect base-level bilinear filtering, not arbitrary atlas mips.

const MAX_AXIS: u32 = 8192;
const MAX_PIXELS: u64 = 16_777_216;
// Cap CPU work as well as allocation. Callers can use a lower policy limit.
const MAX_TILES: usize = 256;
const WHITE_COLUMN: u32 = 1;
const PADDING: u32 = 2;

#[derive(Clone, Debug, Eq, PartialEq)]
pub(super) struct Packing {
    pub width: u32,
    pub plane_height: u32,
    pub height: u32,
    /// Padded top-left origins in the original texture order.
    pub origins: Vec<[u32; 2]>,
}

#[derive(Clone, Copy)]
struct Tile {
    index: usize,
    w: u32,
    h: u32,
}

#[derive(Clone, Copy)]
struct Skyline {
    left: u32,
    right: u32,
    y: u32,
}

// Placement is performed left-to-right among equally good candidates. Using
// the wasted footprint as a secondary score preferentially fills low shelves
// that do not bridge gaps. Rectangles do not rotate: UV orientation is stable
// and identical for all vertically stacked material maps.
fn try_width(tiles: &[Tile], width: u32, planes: u32) -> Option<Packing> {
    let max_plane = (MAX_AXIS / planes).min((MAX_PIXELS / u64::from(width * planes)) as u32);
    let mut skyline = Vec::with_capacity(tiles.len() + 1);
    skyline.push(Skyline {
        left: WHITE_COLUMN,
        right: width,
        y: 0,
    });
    let mut origins = vec![[0, 0]; tiles.len()];
    let mut used_width = WHITE_COLUMN;
    let mut used_height = 0;
    for tile in tiles {
        let mut best = None;
        for i in 0..skyline.len() {
            let x = skyline[i].left;
            let right = x + tile.w;
            if right > width {
                break;
            }
            let mut y = 0;
            let mut covered = 0;
            let mut j = i;
            loop {
                let segment = skyline[j];
                y = y.max(segment.y);
                let length = right.min(segment.right) - segment.left;
                covered += length * segment.y;
                if right <= segment.right {
                    break;
                }
                j += 1;
            }
            if y + tile.h <= max_plane {
                let score = (y, y * tile.w - covered, x);
                if best.map_or(true, |(previous, _, _)| score < previous) {
                    best = Some((score, i, j));
                }
            }
        }
        let ((y, _, x), i, j) = best?;
        let right = x + tile.w;
        let top = y + tile.h;
        origins[tile.index] = [x, y];
        used_width = used_width.max(right);
        used_height = used_height.max(top);

        let last = skyline[j];
        // Retain the unused tail of the final segment, if touched only partly.
        // At most two segments replace the original inclusive range.
        if right < last.right {
            skyline.splice(
                i..=j,
                [
                    Skyline {
                        left: x,
                        right,
                        y: top,
                    },
                    Skyline {
                        left: right,
                        ..last
                    },
                ],
            );
        } else {
            skyline.splice(
                i..=j,
                [Skyline {
                    left: x,
                    right,
                    y: top,
                }],
            );
        }

        // Adjacent segments with equal heights are redundant starts.
        let mut at = i.saturating_sub(1);
        while at + 1 < skyline.len() && at <= i + 1 {
            if skyline[at].y == skyline[at + 1].y {
                skyline[at].right = skyline[at + 1].right;
                skyline.remove(at + 1);
            } else {
                at += 1;
            }
        }
    }
    Some(Packing {
        width: used_width,
        plane_height: used_height,
        height: used_height * planes,
        origins,
    })
}

fn width_candidates(
    tiles: &[Tile],
    area: u64,
    planes: u32,
    min_width: u32,
    max_width: u32,
) -> Vec<u32> {
    let mut widths = Vec::new();
    let mut add = |width: u32| widths.push(width.clamp(min_width, max_width));
    add(min_width);
    add(max_width);
    // Probe near-square full textures, and wider candidates for height-heavy
    // material planes. Neither dimensions nor tile counts need powers of two.
    let ideal = ((area * u64::from(planes)) as f64).sqrt().ceil() as u32 + WHITE_COLUMN;
    for percent in [55, 65, 75, 85, 95, 100, 105, 115, 130, 150, 175, 200] {
        add(ideal * percent / 100);
    }
    for step in 1..8 {
        add(min_width + (max_width - min_width) * step / 8);
    }
    for power in [128, 256, 512, 1024, 2048, 4096, 8192] {
        add(power);
    }

    // Exact column boundaries assist scenes with many identically-sized
    // materials. Use the most common padded width, with a deterministic
    // width tie-breaker. Near-square and narrow fitting widths are included
    // even when thousands of tiny textures could theoretically fit across.
    let mut padded_widths: Vec<_> = tiles.iter().map(|tile| tile.w).collect();
    padded_widths.sort_unstable();
    let mut mode = (0, 0);
    let mut i = 0;
    while i < padded_widths.len() {
        let pitch = padded_widths[i];
        let next = i + padded_widths[i..].partition_point(|w| *w == pitch);
        mode = mode.max((next - i, pitch));
        i = next;
    }
    if mode.0 > 0 {
        let pitch = mode.1;
        let first = (min_width - WHITE_COLUMN).div_ceil(pitch);
        let last = (max_width - WHITE_COLUMN) / pitch;
        if first <= last {
            if last - first <= 32 {
                for columns in first..=last {
                    add(WHITE_COLUMN + columns * pitch);
                }
            } else {
                let near = (ideal - WHITE_COLUMN) / pitch;
                for columns in [
                    first,
                    first + 1,
                    near.saturating_sub(2),
                    near.saturating_sub(1),
                    near,
                    near + 1,
                    near + 2,
                    last - 1,
                    last,
                ] {
                    add(WHITE_COLUMN + columns * pitch);
                }
            }
        }
    }
    widths.sort_unstable();
    widths.dedup();
    widths
}

/// Pack positive image extents with one duplicated-edge gutter texel per side.
/// Plans 1 or 5 equal-height planes, preserving x=0 as neutral white.
/// Returns a bounded-size layout or an explicit reason the atlas cannot fit.
pub(super) fn pack(extents: &[[u32; 2]], planes: u32) -> Result<Packing, String> {
    if planes != 1 && planes != 5 {
        return Err("native atlas requires 1 or 5 texture planes".into());
    }
    if extents.is_empty() || extents.len() > MAX_TILES {
        return Err(format!(
            "native atlas requires 1..={MAX_TILES} texture tiles"
        ));
    }
    let mut tiles = Vec::with_capacity(extents.len());
    let max_plane = MAX_AXIS / planes;
    let mut area = 0u64;
    let mut widest = 0;
    let mut tallest = 0;
    for (index, &[w, h]) in extents.iter().enumerate() {
        if w == 0 || h == 0 || w > MAX_AXIS - WHITE_COLUMN - PADDING || h > max_plane - PADDING {
            return Err("native atlas tile plus gutters exceeds usable plane dimensions".into());
        }
        let w = w + PADDING;
        let h = h + PADDING;
        widest = widest.max(w);
        tallest = tallest.max(h);
        area += u64::from(w) * u64::from(h);
        tiles.push(Tile { index, w, h });
    }

    let full_area = area * u64::from(planes);
    let plane_budget = MAX_PIXELS / u64::from(planes);
    if full_area >= MAX_PIXELS {
        return Err(format!(
            "native atlas pixel budget exceeded: padded tiles in {planes} plane(s) use {full_area} pixels before the white column (limit {MAX_PIXELS})"
        ));
    }
    // Any possible packing needs both axes at least as large as the widest
    // and tallest tile, plus sufficient area at the maximum legal height.
    let min_width = widest.max(area.div_ceil(u64::from(max_plane)) as u32) + WHITE_COLUMN;
    let max_width = MAX_AXIS.min((plane_budget / u64::from(tallest)) as u32);
    if min_width > max_width {
        return Err("native atlas cannot fit its tile dimensions within the pixel budget".into());
    }

    let widths = width_candidates(&tiles, area, planes, min_width, max_width);
    let mut best = None;
    let mut consider = |order: &[Tile]| {
        for &width in &widths {
            if let Some(layout) = try_width(order, width, planes) {
                let pixels = u64::from(layout.width) * u64::from(layout.height);
                let edge = layout.width.max(layout.height);
                // A modest long-edge penalty prevents 1-column/1-row strips
                // when an almost equal-area fit avoids large texture axes.
                // This is useful on GPUs whose dimension limit is below ours.
                let score = (
                    pixels + u64::from(edge).pow(2) / 32,
                    edge,
                    pixels,
                    layout.width,
                );
                if best.as_ref().map_or(true, |(old, _)| score < *old) {
                    best = Some((score, layout));
                }
            }
        }
    };
    tiles.sort_unstable_by_key(|t| (std::cmp::Reverse(t.h), std::cmp::Reverse(t.w), t.index));
    consider(&tiles);
    if tiles.iter().any(|t| (t.w, t.h) != (tiles[0].w, tiles[0].h)) {
        tiles.sort_unstable_by_key(|t| (std::cmp::Reverse(t.w), std::cmp::Reverse(t.h), t.index));
        consider(&tiles);
    }

    best.map(|(_, result)| result).ok_or_else(|| {
        format!(
            "native atlas could not pack {} padded texture tiles into {planes} plane(s) within {MAX_AXIS} pixels per axis and the {MAX_PIXELS}-pixel budget",
            extents.len()
        )
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn check_layout(extents: &[[u32; 2]], planes: u32, packed: &Packing) {
        assert_eq!(packed.origins.len(), extents.len());
        assert_eq!(packed.height, planes * packed.plane_height);
        assert!(packed.width <= MAX_AXIS && packed.height <= MAX_AXIS);
        assert!(u64::from(packed.width) * u64::from(packed.height) <= MAX_PIXELS);
        for (i, (&[x, y], &[w, h])) in packed.origins.iter().zip(extents).enumerate() {
            assert!(x >= 1 && x + w + 2 <= packed.width && y + h + 2 <= packed.plane_height);
            for (&[ox, oy], &[ow, oh]) in packed.origins[..i].iter().zip(&extents[..i]) {
                assert!(x + w + 2 <= ox || ox + ow + 2 <= x || y + h + 2 <= oy || oy + oh + 2 <= y);
            }
            // Normalized interior texel-center endpoints, expanded by half a
            // texel for bilinear taps, cannot reach a different tile, a
            // different plane, or x=0. This is not a whole-atlas mip guarantee.
            let width = f64::from(packed.width);
            let height = f64::from(packed.height);
            for p in 0..planes {
                let row = p * packed.plane_height + y;
                let left_uv = (f64::from(x) + 1.5) / width;
                let right_uv = (f64::from(x + w) + 0.5) / width;
                let top_uv = (f64::from(row) + 1.5) / height;
                let bottom_uv = (f64::from(row + h) + 0.5) / height;
                assert!(left_uv - 0.5 / width > f64::from(x) / width);
                assert!(right_uv + 0.5 / width < f64::from(x + w + 2) / width);
                assert!(top_uv - 0.5 / height > f64::from(row) / height);
                assert!(bottom_uv + 0.5 / height < f64::from(row + h + 2) / height);
            }
        }
    }

    #[test]
    fn base_only_capacity_includes_neversent_sized_batches() {
        for count in [68, 128] {
            let extents = vec![[256, 256]; count];
            let packed = pack(&extents, 1).unwrap();
            check_layout(&extents, 1, &packed);
            assert!(packed.width.max(packed.height) <= 4096);
            let tile_area = u64::from(258u32).pow(2) * count as u64;
            assert!(u64::from(packed.width) * u64::from(packed.height) < tile_area * 105 / 100);
        }
        let tiny = vec![[1, 1]; MAX_TILES];
        check_layout(&tiny, 1, &pack(&tiny, 1).unwrap());
        assert!(pack(&vec![[256, 256]; MAX_TILES], 1)
            .unwrap_err()
            .contains("pixel budget"));
    }

    #[test]
    fn different_texture_sizes_pack_without_equal_cell_waste() {
        let mut extents = vec![[12, 12]; 67];
        extents.extend([[510, 510], [96, 13], [3, 140], [15, 87], [1, 1]]);
        for planes in [1, 5] {
            let packed = pack(&extents, planes).unwrap();
            check_layout(&extents, planes, &packed);
            assert!(u64::from(packed.width) * u64::from(packed.plane_height) < 340_000);
            assert_eq!(pack(&extents, planes).unwrap(), packed);
        }
    }

    #[test]
    fn forty_materials_can_share_five_bounded_planes() {
        let extents = vec![[128, 128]; 40];
        let packed = pack(&extents, 5).unwrap();
        check_layout(&extents, 5, &packed);
        assert!(u64::from(packed.width) * u64::from(packed.height) < 3_500_000);
        assert!(packed.width.max(packed.height) <= 4096);
    }

    #[test]
    fn deterministic_mixed_size_skyline_keeps_rectangles_disjoint() {
        let mut state = 0x29b3_3b6d_u32;
        let mut next = || {
            state = state.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
            (state >> 12) % 200 + 1
        };
        for scene in 0..24 {
            let extents: Vec<_> = (0..24 + scene).map(|_| [next(), next()]).collect();
            let planes = if scene % 2 == 0 { 1 } else { 5 };
            let packed = pack(&extents, planes).unwrap();
            check_layout(&extents, planes, &packed);
            assert_eq!(pack(&extents, planes).unwrap(), packed);
        }
    }

    #[test]
    fn exact_pixel_budget_including_white_column_is_accepted() {
        let source = [[4093, 4094]];
        let packed = pack(&source, 1).unwrap();
        assert_eq!((packed.width, packed.height), (4096, 4096));
        check_layout(&source, 1, &packed);
    }

    #[test]
    fn reports_fixed_axis_area_and_count_limits() {
        assert!(pack(&[[1, 1]], 0).unwrap_err().contains("planes"));
        assert!(pack(&[[0, 1]], 1).unwrap_err().contains("dimensions"));
        assert!(pack(&[[1, 1637]], 5).unwrap_err().contains("dimensions"));
        assert!(pack(&[[8190, 1]], 1).unwrap_err().contains("dimensions"));
        assert!(pack(&vec![[256, 256]; 68], 5)
            .unwrap_err()
            .contains("pixel budget"));
        assert!(pack(&vec![[1, 1]; MAX_TILES + 1], 1)
            .unwrap_err()
            .contains("tiles"));
        assert!(pack(&[], 1).unwrap_err().contains("tiles"));
    }
}
