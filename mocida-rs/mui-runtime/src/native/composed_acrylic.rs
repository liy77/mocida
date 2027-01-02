//! `Rectangle(backdrop: "acrylic")`: the system's acrylic behind the window shows through it.
//! The alpha of the rectangle's color is how much of the paint stays. Everything else in the
//! window stays opaque.
use super::paint::{Frame, Ink};
use super::{keyword, Element, Node, Rect};

#[cfg(windows)]
fn available() -> bool {
    extern "C" {
        fn UINative_WindowAcrylic() -> i32;
    }
    unsafe { UINative_WindowAcrylic() != 0 }
}
#[cfg(not(windows))]
fn available() -> bool {
    false
}

/// Asks for the window's acrylic while there is no window yet, when any branch of the document
/// has an acrylic rectangle.
pub(super) fn prepare(root: &Element) {
    if wanted(root) {
        available();
    }
}

fn wanted(el: &Element) -> bool {
    el.name == "Rectangle" && keyword(el, "backdrop") == "acrylic" || any(&el.children)
}

fn any(nodes: &[Node]) -> bool {
    nodes.iter().any(|node| match node {
        Node::Element(el) => wanted(el),
        Node::If { then, els, .. } => any(then) || els.as_ref().is_some_and(|els| any(els)),
        Node::For { body, .. } => any(body),
        Node::Match { arms, .. } => arms.iter().any(|arm| any(&arm.body)),
        _ => false,
    })
}

/// Turns the ink of an acrylic rectangle into premultiplied paint and remembers where it lies.
/// Without acrylic the color is painted solid.
pub(super) fn veil(frame: &mut Frame, cover: Rect, ink: &mut Ink) {
    let color = ink.fill;
    ink.end = None;
    let alpha = color >> 24;
    if !available() || cover.w <= 0. || cover.h <= 0. {
        ink.fill = color | 0xff00_0000;
        return;
    }
    let over = |channel: u32| ((color >> channel & 0xff) * alpha / 255) << channel;
    ink.fill = 0xff00_0000 | over(16) | over(8) | over(0);
    let cover = frame.px(cover);
    frame.veils.push((cover, alpha as u8));
}

/// The painters write opaque pixels. Gives the acrylic areas their alpha back: the tint's where
/// only the tint lies, and at least the brightness of what was drawn on it, which keeps the
/// pixels premultiplied. Doing it twice changes nothing, so a partial repaint is enough.
pub(super) fn settle(frame: &mut Frame) {
    let (width, height) = (frame.width, frame.height);
    for i in 0..frame.veils.len() {
        let (r, tint) = frame.veils[i];
        let (left, top) = (r.x.max(0.) as usize, r.y.max(0.) as usize);
        let (right, bottom) = (((r.x + r.w) as usize).min(width), ((r.y + r.h) as usize).min(height));
        for y in top..bottom {
            for pixel in &mut frame.pixels[y * width + left.min(right)..y * width + right] {
                let p = *pixel;
                let peak = (p >> 16 & 0xff).max(p >> 8 & 0xff).max(p & 0xff);
                *pixel = p & 0x00ff_ffff | peak.max(u32::from(tint)) << 24;
            }
        }
    }
}
