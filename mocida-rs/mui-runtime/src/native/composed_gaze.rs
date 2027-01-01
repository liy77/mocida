//! `Image(gaze: N)` moves its picture up to N units toward the mouse pointer, wherever on the
//! desktop it is, and `blink: 1` closes it now and then. A still pointer costs no frames.
use super::*;
use std::cell::RefCell;
use std::time::Instant;

/// One gazing picture of the frame on screen.
pub(super) struct Gazer {
    id: usize,
    center: (f32, f32),
    reach: f32,
    blink: bool,
    shown: (f32, f32),
    closed: bool,
}

thread_local! {
    static SHOWN: RefCell<HashMap<usize, (f32, f32)>> = RefCell::new(HashMap::new());
    static CLOCK: Instant = Instant::now();
}

/// The pointer in the logical coordinates of the window's content.
fn pointer(scale: f32) -> Option<(f32, f32)> {
    let (mut x, mut y) = (0, 0);
    let mut frame: ffi::UINativeRect = unsafe { std::mem::zeroed() };
    let mut content: ffi::UINativeRect = unsafe { std::mem::zeroed() };
    let known = unsafe {
        ffi::UINative_CursorPosition(&mut x, &mut y) != 0
            && ffi::UINative_WindowFrame(&mut frame) != 0
            && ffi::UINative_WindowContentRect(&mut content) != 0
    };
    (known && scale > 0.).then(|| {
        (
            (x - frame.x - content.x) as f32 / scale,
            (y - frame.y - content.y) as f32 / scale,
        )
    })
}

/// How far a picture at `center` looks: nearly all the way once the pointer is a little apart.
fn aim(center: (f32, f32), reach: f32, at: Option<(f32, f32)>) -> (f32, f32) {
    let Some((x, y)) = at else { return (0., 0.) };
    let (dx, dy) = (x - center.0, y - center.1);
    let far = dx.hypot(dy);
    let k = reach / (far + 60.);
    (dx * k, dy * k)
}

/// Whether the eyes of this picture are closed at this moment; each one keeps its own beat.
fn shut(id: usize, ms: u128) -> bool {
    let beat = (id as u128 / 16).wrapping_mul(977) % 3100;
    (ms + beat) % (3800 + beat / 2) < 130
}

fn now() -> u128 {
    CLOCK.with(|c| c.elapsed().as_millis())
}

impl Gazer {
    /// The offset and openness to paint now, easing from what was shown before.
    pub(super) fn look(id: usize, center: (f32, f32), reach: f32, blink: bool, scale: f32) -> Self {
        let target = aim(center, reach, pointer(scale));
        let was = SHOWN.with(|s| s.borrow().get(&id).copied()).unwrap_or(target);
        let mut shown = (was.0 + (target.0 - was.0) * 0.35, was.1 + (target.1 - was.1) * 0.35);
        if (target.0 - shown.0).hypot(target.1 - shown.1) < 0.2 {
            shown = target;
        }
        SHOWN.with(|s| s.borrow_mut().insert(id, shown));
        Gazer { id, center, reach, blink, shown, closed: blink && shut(id, now()) }
    }
    pub(super) fn offset(&self) -> (f32, f32) {
        self.shown
    }
    pub(super) fn closed(&self) -> bool {
        self.closed
    }
    /// Whether painting again would show something else.
    pub(super) fn due(&self, scale: f32) -> bool {
        if self.blink && shut(self.id, now()) != self.closed {
            return true;
        }
        let target = aim(self.center, self.reach, pointer(scale));
        (target.0 - self.shown.0).hypot(target.1 - self.shown.1) >= 0.2
    }
}
