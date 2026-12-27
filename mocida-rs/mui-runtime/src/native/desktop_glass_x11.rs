//! X11 backend of the desktop glass. One thread owns its own Xlib connection: it follows the
//! root window's children and the Damage of the windows under the see-through window, and reads
//! the part of their pixmaps behind it. Those windows are redirected with Composite (automatic
//! mode, so the screen does not change), which keeps their whole content even where the
//! see-through window covers them, with or without a compositing manager. The wallpaper comes
//! from the root pixmap that desktops publish. Xlib, Xcomposite and Xdamage load at run time:
//! a Wayland session without XWayland simply has no desktop glass.
use super::{Backdrop, GENERATION};
use std::collections::HashMap;
use std::ffi::{c_char, c_int, c_long, c_uint, c_ulong, c_void, CStr};
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Mutex, Once, OnceLock};
use std::time::{Duration, Instant};

type Display = c_void;
type Xid = c_ulong;
type ErrorHandler = Option<unsafe extern "C" fn(*mut Display, *mut XErrorEvent) -> c_int>;

#[repr(C)]
#[allow(dead_code)]
struct XErrorEvent {
    kind: c_int,
    display: *mut Display,
    resource: Xid,
    serial: c_ulong,
    error_code: u8,
    request_code: u8,
    minor_code: u8,
}

#[repr(C)]
#[allow(dead_code)]
struct XWindowAttributes {
    x: c_int,
    y: c_int,
    width: c_int,
    height: c_int,
    border_width: c_int,
    depth: c_int,
    visual: *mut c_void,
    root: Xid,
    class: c_int,
    bit_gravity: c_int,
    win_gravity: c_int,
    backing_store: c_int,
    backing_planes: c_ulong,
    backing_pixel: c_ulong,
    save_under: c_int,
    colormap: Xid,
    map_installed: c_int,
    map_state: c_int,
    all_event_masks: c_long,
    your_event_mask: c_long,
    do_not_propagate_mask: c_long,
    override_redirect: c_int,
    screen: *mut c_void,
}

#[repr(C)]
#[allow(dead_code)]
struct ImageFuncs {
    create_image: *mut c_void,
    destroy_image: Option<unsafe extern "C" fn(*mut XImage) -> c_int>,
    get_pixel: Option<unsafe extern "C" fn(*mut XImage, c_int, c_int) -> c_ulong>,
    put_pixel: *mut c_void,
    sub_image: *mut c_void,
    add_pixel: *mut c_void,
}

#[repr(C)]
#[allow(dead_code)]
struct XImage {
    width: c_int,
    height: c_int,
    xoffset: c_int,
    format: c_int,
    data: *mut c_char,
    byte_order: c_int,
    bitmap_unit: c_int,
    bitmap_bit_order: c_int,
    bitmap_pad: c_int,
    depth: c_int,
    bytes_per_line: c_int,
    bits_per_pixel: c_int,
    red_mask: c_ulong,
    green_mask: c_ulong,
    blue_mask: c_ulong,
    obdata: *mut c_char,
    f: ImageFuncs,
}

#[repr(C)]
struct PollFd {
    fd: c_int,
    events: i16,
    revents: i16,
}

extern "C" {
    fn dlopen(name: *const c_char, flags: c_int) -> *mut c_void;
    fn dlsym(library: *mut c_void, name: *const c_char) -> *mut c_void;
    fn poll(fds: *mut PollFd, count: c_ulong, timeout: c_int) -> c_int;
}

const RTLD_NOW: c_int = 2;
const ZPIXMAP: c_int = 2;
const ALL_PLANES: c_ulong = !0;
const IS_VIEWABLE: c_int = 2;
const INPUT_OUTPUT: c_int = 1;
const SUBSTRUCTURE_NOTIFY_MASK: c_long = 1 << 19;
const PROPERTY_CHANGE_MASK: c_long = 1 << 22;
const XA_PIXMAP: Xid = 20;
const REDIRECT_AUTOMATIC: c_int = 0;
const DAMAGE_REPORT_NON_EMPTY: c_int = 3;
// Event types that change what is stacked under the window.
const STRUCTURE_EVENTS: [c_int; 7] = [17, 18, 19, 21, 22, 24, 26];
const PROPERTY_NOTIFY: c_int = 28;
/// Shown where nothing covers the screen and no wallpaper pixmap is published.
const BASE: u32 = 0x0010_1216;

struct Xlib {
    open_display: unsafe extern "C" fn(*const c_char) -> *mut Display,
    close_display: unsafe extern "C" fn(*mut Display) -> c_int,
    default_root: unsafe extern "C" fn(*mut Display) -> Xid,
    intern_atom: unsafe extern "C" fn(*mut Display, *const c_char, c_int) -> Xid,
    select_input: unsafe extern "C" fn(*mut Display, Xid, c_long) -> c_int,
    query_tree: unsafe extern "C" fn(*mut Display, Xid, *mut Xid, *mut Xid, *mut *mut Xid, *mut c_uint) -> c_int,
    free: unsafe extern "C" fn(*mut c_void) -> c_int,
    window_attributes: unsafe extern "C" fn(*mut Display, Xid, *mut XWindowAttributes) -> c_int,
    translate: unsafe extern "C" fn(*mut Display, Xid, Xid, c_int, c_int, *mut c_int, *mut c_int, *mut Xid) -> c_int,
    get_image: unsafe extern "C" fn(*mut Display, Xid, c_int, c_int, c_uint, c_uint, c_ulong, c_int) -> *mut XImage,
    #[allow(clippy::type_complexity)]
    window_property: unsafe extern "C" fn(
        *mut Display,
        Xid,
        Xid,
        c_long,
        c_long,
        c_int,
        Xid,
        *mut Xid,
        *mut c_int,
        *mut c_ulong,
        *mut c_ulong,
        *mut *mut u8,
    ) -> c_int,
    #[allow(clippy::type_complexity)]
    geometry: unsafe extern "C" fn(
        *mut Display,
        Xid,
        *mut Xid,
        *mut c_int,
        *mut c_int,
        *mut c_uint,
        *mut c_uint,
        *mut c_uint,
        *mut c_uint,
    ) -> c_int,
    pending: unsafe extern "C" fn(*mut Display) -> c_int,
    next_event: unsafe extern "C" fn(*mut Display, *mut [c_long; 24]) -> c_int,
    sync: unsafe extern "C" fn(*mut Display, c_int) -> c_int,
    free_pixmap: unsafe extern "C" fn(*mut Display, Xid) -> c_int,
    set_error_handler: unsafe extern "C" fn(ErrorHandler) -> ErrorHandler,
    connection: unsafe extern "C" fn(*mut Display) -> c_int,
    composite_query: unsafe extern "C" fn(*mut Display, *mut c_int, *mut c_int) -> c_int,
    redirect: unsafe extern "C" fn(*mut Display, Xid, c_int),
    unredirect: unsafe extern "C" fn(*mut Display, Xid, c_int),
    name_pixmap: unsafe extern "C" fn(*mut Display, Xid) -> Xid,
    damage: Option<Damage>,
}

struct Damage {
    query: unsafe extern "C" fn(*mut Display, *mut c_int, *mut c_int) -> c_int,
    create: unsafe extern "C" fn(*mut Display, Xid, c_int) -> Xid,
    destroy: unsafe extern "C" fn(*mut Display, Xid),
    subtract: unsafe extern "C" fn(*mut Display, Xid, Xid, Xid),
}

fn library(names: &[&CStr]) -> Option<*mut c_void> {
    names.iter().map(|n| unsafe { dlopen(n.as_ptr(), RTLD_NOW) }).find(|h| !h.is_null())
}

/// # Safety
/// `T` must be the `unsafe extern "C" fn` type of the symbol.
unsafe fn symbol<T: Copy>(library: *mut c_void, name: &CStr) -> Option<T> {
    let found = unsafe { dlsym(library, name.as_ptr()) };
    (!found.is_null()).then(|| unsafe { std::mem::transmute_copy::<*mut c_void, T>(&found) })
}

fn load() -> Option<Xlib> {
    let x = library(&[c"libX11.so.6", c"libX11.so"])?;
    let c = library(&[c"libXcomposite.so.1", c"libXcomposite.so"])?;
    let damage = library(&[c"libXdamage.so.1", c"libXdamage.so"]).and_then(|d| unsafe {
        Some(Damage {
            query: symbol(d, c"XDamageQueryExtension")?,
            create: symbol(d, c"XDamageCreate")?,
            destroy: symbol(d, c"XDamageDestroy")?,
            subtract: symbol(d, c"XDamageSubtract")?,
        })
    });
    unsafe {
        Some(Xlib {
            open_display: symbol(x, c"XOpenDisplay")?,
            close_display: symbol(x, c"XCloseDisplay")?,
            default_root: symbol(x, c"XDefaultRootWindow")?,
            intern_atom: symbol(x, c"XInternAtom")?,
            select_input: symbol(x, c"XSelectInput")?,
            query_tree: symbol(x, c"XQueryTree")?,
            free: symbol(x, c"XFree")?,
            window_attributes: symbol(x, c"XGetWindowAttributes")?,
            translate: symbol(x, c"XTranslateCoordinates")?,
            get_image: symbol(x, c"XGetImage")?,
            window_property: symbol(x, c"XGetWindowProperty")?,
            geometry: symbol(x, c"XGetGeometry")?,
            pending: symbol(x, c"XPending")?,
            next_event: symbol(x, c"XNextEvent")?,
            sync: symbol(x, c"XSync")?,
            free_pixmap: symbol(x, c"XFreePixmap")?,
            set_error_handler: symbol(x, c"XSetErrorHandler")?,
            connection: symbol(x, c"XConnectionNumber")?,
            composite_query: symbol(c, c"XCompositeQueryExtension")?,
            redirect: symbol(c, c"XCompositeRedirectWindow")?,
            unredirect: symbol(c, c"XCompositeUnredirectWindow")?,
            name_pixmap: symbol(c, c"XCompositeNameWindowPixmap")?,
            damage,
        })
    }
}

fn xlib() -> Option<&'static Xlib> {
    static XLIB: OnceLock<Option<Xlib>> = OnceLock::new();
    XLIB.get_or_init(load).as_ref()
}

// Errors on this module's connections are expected (a window can vanish between two requests)
// and only flag the request; errors on other connections, such as GDK's, go to their handler.
static WATCH_DISPLAY: AtomicUsize = AtomicUsize::new(0);
static CAPTURE_DISPLAY: AtomicUsize = AtomicUsize::new(0);
static FAULT: AtomicBool = AtomicBool::new(false);
static PREVIOUS: OnceLock<ErrorHandler> = OnceLock::new();
static INSTALL: Once = Once::new();

unsafe extern "C" fn on_error(display: *mut Display, event: *mut XErrorEvent) -> c_int {
    let d = display as usize;
    if d != 0 && (d == WATCH_DISPLAY.load(Ordering::SeqCst) || d == CAPTURE_DISPLAY.load(Ordering::SeqCst)) {
        FAULT.store(true, Ordering::SeqCst);
        return 0;
    }
    match PREVIOUS.get().copied().flatten() {
        Some(previous) => unsafe { previous(display, event) },
        None => 0,
    }
}

fn install_error_handler(x: &Xlib) {
    INSTALL.call_once(|| {
        let previous = unsafe { (x.set_error_handler)(Some(on_error)) };
        let _ = PREVIOUS.set(previous);
    });
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
struct Area {
    x: i32,
    y: i32,
    w: i32,
    h: i32,
}

impl Area {
    fn intersect(&self, o: &Area) -> Option<Area> {
        let (x, y) = (self.x.max(o.x), self.y.max(o.y));
        let (r, b) = ((self.x + self.w).min(o.x + o.w), (self.y + self.h).min(o.y + o.h));
        (r > x && b > y).then_some(Area { x, y, w: r - x, h: b - y })
    }
}

static RUNNING: AtomicBool = AtomicBool::new(false);
static EPOCH: AtomicU64 = AtomicU64::new(0);
static WINDOW: AtomicUsize = AtomicUsize::new(0);
static NOTIFY: Mutex<Option<fn()>> = Mutex::new(None);
/// The part of the window to show the desktop under, in its pixels; None for all of it.
static AREA: Mutex<Option<Area>> = Mutex::new(None);
static PICTURE: Mutex<Option<(Vec<u32>, i32, i32, u64)>> = Mutex::new(None);

fn notify() {
    if let Some(f) = NOTIFY.lock().ok().and_then(|n| *n) {
        f();
    }
}

/// Starts following what is behind the X11 window `window`; `on_change` is called (from the
/// watcher thread) when the picture changed. Does nothing while already following it.
pub fn follow(window: isize, on_change: fn()) {
    if let Ok(mut n) = NOTIFY.lock() {
        *n = Some(on_change);
    }
    if window <= 0 {
        return;
    }
    let previous = WINDOW.swap(window as usize, Ordering::SeqCst);
    if RUNNING.load(Ordering::SeqCst) && previous == window as usize {
        return;
    }
    if xlib().is_none() {
        return;
    }
    RUNNING.store(true, Ordering::SeqCst);
    let epoch = EPOCH.fetch_add(1, Ordering::SeqCst) + 1;
    if let Ok(mut p) = PICTURE.lock() {
        *p = None;
    }
    let spawned = std::thread::Builder::new()
        .name("mocida-desktop-glass".into())
        .spawn(move || watch(epoch));
    if spawned.is_err() {
        RUNNING.store(false, Ordering::SeqCst);
    }
}

/// Limits the picture to `area` of the window (x, y, width, height in its pixels), such as the
/// content inside client-side decorations; None shows the whole window.
pub fn set_area(area: Option<(i32, i32, i32, i32)>) {
    let area = area.filter(|a| a.2 > 0 && a.3 > 0).map(|(x, y, w, h)| Area { x, y, w, h });
    if let Ok(mut slot) = AREA.lock() {
        *slot = area;
    }
}

/// Stops following; the watcher thread lets its windows go within a quarter second.
pub fn stop() {
    RUNNING.store(false, Ordering::SeqCst);
    EPOCH.fetch_add(1, Ordering::SeqCst);
    if let Ok(mut p) = PICTURE.lock() {
        *p = None;
    }
}

/// The picture behind the window now, or None until the first one arrived.
pub fn backdrop() -> Option<Backdrop> {
    if !RUNNING.load(Ordering::SeqCst) {
        return None;
    }
    let picture = PICTURE.lock().ok()?;
    let (pixels, width, height, generation) = picture.as_ref()?;
    Some(Backdrop { pixels: pixels.clone(), width: *width, height: *height, generation: *generation })
}

/// One-shot capture of the screen at `(x, y, w, h)` before a transient floating window (such
/// as a comment balloon) is shown.
pub fn capture_rect(x: i32, y: i32, w: i32, h: i32) -> Option<Backdrop> {
    if w <= 0 || h <= 0 {
        return None;
    }
    let xl = xlib()?;
    install_error_handler(xl);
    let display = unsafe { (xl.open_display)(std::ptr::null()) };
    if display.is_null() {
        return None;
    }
    CAPTURE_DISPLAY.store(display as usize, Ordering::SeqCst);
    let root = unsafe { (xl.default_root)(display) };
    let mut pixels = vec![BASE; (w * h) as usize];
    let screen = size_of(xl, display, root);
    let want = Area { x, y, w, h };
    let mut any = false;
    if let Some(part) = screen.and_then(|s| s.intersect(&want)) {
        any = read_into(xl, display, root, part, part, &mut pixels, want, false);
    }
    CAPTURE_DISPLAY.store(0, Ordering::SeqCst);
    unsafe { (xl.close_display)(display) };
    any.then(|| Backdrop {
        pixels,
        width: w,
        height: h,
        generation: GENERATION.fetch_add(1, Ordering::Relaxed) + 1,
    })
}

/// Size of a drawable as an area at the origin.
fn size_of(xl: &Xlib, display: *mut Display, drawable: Xid) -> Option<Area> {
    let (mut root, mut x, mut y, mut w, mut h, mut border, mut depth) = (0, 0, 0, 0, 0, 0, 0);
    FAULT.store(false, Ordering::SeqCst);
    let ok = unsafe {
        (xl.geometry)(display, drawable, &mut root, &mut x, &mut y, &mut w, &mut h, &mut border, &mut depth)
    };
    (ok != 0 && !FAULT.load(Ordering::SeqCst) && w > 0 && h > 0).then_some(Area {
        x: 0,
        y: 0,
        w: w as i32,
        h: h as i32,
    })
}

/// How a pixel value of an image maps to 8-bit channels.
struct Channels {
    shifts: [(c_ulong, u32, u32); 3],
    alpha: Option<(c_ulong, u32, u32)>,
}

fn channel(mask: c_ulong) -> (c_ulong, u32, u32) {
    if mask == 0 {
        return (0, 0, 0);
    }
    let shift = mask.trailing_zeros();
    let bits = (mask >> shift).count_ones();
    (mask, shift, bits)
}

fn scale(v: c_ulong, (mask, shift, bits): (c_ulong, u32, u32)) -> u32 {
    if mask == 0 || bits == 0 {
        return 0;
    }
    let raw = ((v & mask) >> shift) as u32;
    if bits >= 8 {
        raw >> (bits - 8)
    } else {
        let max = (1u32 << bits) - 1;
        (raw * 255 + max / 2) / max
    }
}

/// Reads `part` of `drawable` (at `origin` in the drawable's coordinates) into `pixels`, a
/// `target`-sized picture, over what is there when `blend` (premultiplied 32-bit windows).
#[allow(clippy::too_many_arguments)]
fn read_into(
    xl: &Xlib,
    display: *mut Display,
    drawable: Xid,
    part: Area,
    origin: Area,
    pixels: &mut [u32],
    target: Area,
    blend: bool,
) -> bool {
    FAULT.store(false, Ordering::SeqCst);
    let image = unsafe {
        (xl.get_image)(display, drawable, origin.x, origin.y, part.w as c_uint, part.h as c_uint, ALL_PLANES, ZPIXMAP)
    };
    if image.is_null() {
        return false;
    }
    let img = unsafe { &*image };
    if FAULT.load(Ordering::SeqCst) || img.width < part.w || img.height < part.h {
        destroy(image);
        return false;
    }
    // A pixmap has no visual, and the server tells no channels for it.
    let (red, green, blue) = match (img.red_mask, img.green_mask, img.blue_mask) {
        (0, 0, 0) if img.depth == 16 => (0xf800, 0x7e0, 0x1f),
        (0, 0, 0) => (0xff_0000, 0xff00, 0xff),
        told => told,
    };
    let colour = red | green | blue;
    let ch = Channels {
        shifts: [channel(red), channel(green), channel(blue)],
        alpha: (blend && img.depth == 32).then(|| channel(!colour & 0xffff_ffff)),
    };
    let fast = img.bits_per_pixel == 32 && !img.data.is_null() && img.bytes_per_line >= part.w * 4;
    let little = img.byte_order == 0;
    let standard = (red, green, blue) == (0xff_0000, 0xff00, 0xff);
    for row in 0..part.h {
        let ty = part.y - target.y + row;
        if ty < 0 || ty >= target.h {
            continue;
        }
        let line = if fast {
            unsafe { img.data.add((row * img.bytes_per_line) as usize) as *const u8 }
        } else {
            std::ptr::null()
        };
        for col in 0..part.w {
            let tx = part.x - target.x + col;
            if tx < 0 || tx >= target.w {
                continue;
            }
            let value: c_ulong = if fast {
                let b = unsafe { std::slice::from_raw_parts(line.add(col as usize * 4), 4) };
                let bytes = [b[0], b[1], b[2], b[3]];
                (if little { u32::from_le_bytes(bytes) } else { u32::from_be_bytes(bytes) }) as c_ulong
            } else {
                match img.f.get_pixel {
                    Some(get) => unsafe { get(image, col, row) },
                    None => 0,
                }
            };
            let rgb = if standard {
                value as u32 & 0x00ff_ffff
            } else {
                (scale(value, ch.shifts[0]) << 16) | (scale(value, ch.shifts[1]) << 8) | scale(value, ch.shifts[2])
            };
            let i = (ty * target.w + tx) as usize;
            pixels[i] = match ch.alpha {
                Some(a) => {
                    let alpha = scale(value, a);
                    if alpha >= 255 {
                        rgb
                    } else {
                        let under = pixels[i];
                        let mix = |k: u32| {
                            let src = (rgb >> k) & 0xff;
                            let dst = (under >> k) & 0xff;
                            (src + dst * (255 - alpha) / 255).min(255) << k
                        };
                        mix(16) | mix(8) | mix(0)
                    }
                }
                None => rgb,
            };
        }
    }
    destroy(image);
    true
}

fn destroy(image: *mut XImage) {
    if let Some(d) = unsafe { (*image).f.destroy_image } {
        unsafe { d(image) };
    }
}

struct Watched {
    damage: Xid,
}

struct Watcher<'a> {
    xl: &'a Xlib,
    display: *mut Display,
    root: Xid,
    damage_event: Option<c_int>,
    atoms: [Xid; 3],
    watched: HashMap<Xid, Watched>,
    /// Windows under the see-through window, bottom first, with their outer screen areas.
    below: Vec<(Xid, Area, bool)>,
    own: Option<Area>,
}

impl Watcher<'_> {
    fn children(&self, window: Xid) -> (Xid, Vec<Xid>) {
        let (mut root, mut parent, mut list, mut count) = (0, 0, std::ptr::null_mut::<Xid>(), 0u32);
        FAULT.store(false, Ordering::SeqCst);
        let ok = unsafe { (self.xl.query_tree)(self.display, window, &mut root, &mut parent, &mut list, &mut count) };
        let mut out = Vec::new();
        if ok != 0 && !FAULT.load(Ordering::SeqCst) && !list.is_null() {
            out.extend_from_slice(unsafe { std::slice::from_raw_parts(list, count as usize) });
        }
        if !list.is_null() {
            unsafe { (self.xl.free)(list.cast()) };
        }
        (if ok != 0 { parent } else { 0 }, out)
    }

    /// The root child holding `window` (its frame under a reparenting window manager).
    fn top_level(&self, mut window: Xid) -> Xid {
        for _ in 0..32 {
            let (parent, _) = self.children(window);
            if parent == 0 || parent == self.root {
                return window;
            }
            window = parent;
        }
        window
    }

    fn attributes(&self, window: Xid) -> Option<XWindowAttributes> {
        let mut a: XWindowAttributes = unsafe { std::mem::zeroed() };
        FAULT.store(false, Ordering::SeqCst);
        let ok = unsafe { (self.xl.window_attributes)(self.display, window, &mut a) };
        (ok != 0 && !FAULT.load(Ordering::SeqCst)).then_some(a)
    }

    /// The see-through window's area on the screen, limited to the requested part of it.
    fn own_area(&self, window: Xid) -> Option<Area> {
        let a = self.attributes(window)?;
        if a.map_state != IS_VIEWABLE {
            return None;
        }
        let (mut x, mut y, mut child) = (0, 0, 0);
        FAULT.store(false, Ordering::SeqCst);
        let ok = unsafe { (self.xl.translate)(self.display, window, self.root, 0, 0, &mut x, &mut y, &mut child) };
        if ok == 0 || FAULT.load(Ordering::SeqCst) {
            return None;
        }
        let whole = Area { x, y, w: a.width, h: a.height };
        match AREA.lock().ok().and_then(|g| *g) {
            Some(p) => whole.intersect(&Area { x: x + p.x, y: y + p.y, w: p.w, h: p.h }),
            None => Some(whole),
        }
    }

    fn restack(&mut self, window: Xid) {
        self.own = self.own_area(window);
        let mut below = Vec::new();
        if let Some(own) = self.own {
            let top = self.top_level(window);
            let (_, stack) = self.children(self.root);
            let end = stack.iter().position(|&w| w == top).unwrap_or(stack.len());
            for &w in &stack[..end] {
                let Some(a) = self.attributes(w) else { continue };
                if a.map_state != IS_VIEWABLE || a.class != INPUT_OUTPUT {
                    continue;
                }
                let outer = Area { x: a.x, y: a.y, w: a.width + 2 * a.border_width, h: a.height + 2 * a.border_width };
                if outer.intersect(&own).is_some() {
                    below.push((w, outer, a.depth == 32));
                }
            }
        }
        let keep: Vec<Xid> = below.iter().map(|b| b.0).collect();
        let gone: Vec<Xid> = self.watched.keys().copied().filter(|w| !keep.contains(w)).collect();
        for w in gone {
            if let Some(watched) = self.watched.remove(&w) {
                self.release(w, watched);
            }
        }
        for &w in &keep {
            if self.watched.contains_key(&w) {
                continue;
            }
            FAULT.store(false, Ordering::SeqCst);
            unsafe { (self.xl.redirect)(self.display, w, REDIRECT_AUTOMATIC) };
            let damage = match (&self.xl.damage, self.damage_event) {
                (Some(d), Some(_)) => unsafe { (d.create)(self.display, w, DAMAGE_REPORT_NON_EMPTY) },
                _ => 0,
            };
            unsafe { (self.xl.sync)(self.display, 0) };
            self.watched.insert(w, Watched { damage });
        }
        self.below = below;
    }

    fn release(&self, window: Xid, watched: Watched) {
        FAULT.store(false, Ordering::SeqCst);
        if let (Some(d), true) = (&self.xl.damage, watched.damage != 0) {
            unsafe { (d.destroy)(self.display, watched.damage) };
        }
        unsafe { (self.xl.unredirect)(self.display, window, REDIRECT_AUTOMATIC) };
        unsafe { (self.xl.sync)(self.display, 0) };
    }

    fn wallpaper(&self) -> Option<Xid> {
        for &atom in &self.atoms[1..] {
            let (mut kind, mut format, mut count, mut after, mut data) = (0, 0, 0, 0, std::ptr::null_mut::<u8>());
            FAULT.store(false, Ordering::SeqCst);
            let status = unsafe {
                (self.xl.window_property)(
                    self.display,
                    self.root,
                    atom,
                    0,
                    1,
                    0,
                    XA_PIXMAP,
                    &mut kind,
                    &mut format,
                    &mut count,
                    &mut after,
                    &mut data,
                )
            };
            let mut found = None;
            if status == 0 && !FAULT.load(Ordering::SeqCst) && !data.is_null() && kind == XA_PIXMAP && format == 32 && count == 1 {
                let pixmap = unsafe { *(data as *const Xid) };
                if pixmap != 0 {
                    found = Some(pixmap);
                }
            }
            if !data.is_null() {
                unsafe { (self.xl.free)(data.cast()) };
            }
            if found.is_some() {
                return found;
            }
        }
        None
    }

    fn compose(&self) -> Option<(Vec<u32>, i32, i32)> {
        let own = self.own?;
        let mut pixels = vec![BASE; (own.w * own.h) as usize];
        if let Some(pixmap) = self.wallpaper() {
            if let Some(part) = size_of(self.xl, self.display, pixmap).and_then(|s| s.intersect(&own)) {
                read_into(self.xl, self.display, pixmap, part, part, &mut pixels, own, false);
            }
        }
        for &(window, outer, argb) in &self.below {
            let Some(part) = outer.intersect(&own) else { continue };
            FAULT.store(false, Ordering::SeqCst);
            let pixmap = unsafe { (self.xl.name_pixmap)(self.display, window) };
            unsafe { (self.xl.sync)(self.display, 0) };
            if pixmap == 0 || FAULT.load(Ordering::SeqCst) {
                continue;
            }
            let origin = Area { x: part.x - outer.x, y: part.y - outer.y, ..part };
            read_into(self.xl, self.display, pixmap, part, origin, &mut pixels, own, argb);
            unsafe { (self.xl.free_pixmap)(self.display, pixmap) };
        }
        Some((pixels, own.w, own.h))
    }

    /// Reads the queued events; returns (stacking changed, content changed).
    fn drain(&mut self) -> (bool, bool) {
        let (mut structure, mut content) = (false, false);
        while unsafe { (self.xl.pending)(self.display) } > 0 {
            let mut event = [0 as c_long; 24];
            unsafe { (self.xl.next_event)(self.display, &mut event) };
            let kind = unsafe { *(event.as_ptr() as *const c_int) } & 0x7f;
            if STRUCTURE_EVENTS.contains(&kind) {
                structure = true;
            } else if kind == PROPERTY_NOTIFY {
                // XPropertyEvent: type, serial, send_event, display, window, atom.
                let atom = event[5] as Xid;
                structure |= self.atoms.contains(&atom);
            } else if Some(kind) == self.damage_event {
                // XDamageNotifyEvent: type, serial, send_event, display, drawable, damage.
                let damage = event[5] as Xid;
                if let Some(d) = &self.xl.damage {
                    unsafe { (d.subtract)(self.display, damage, 0, 0) };
                }
                content = true;
            }
        }
        (structure, content)
    }
}

fn watch(epoch: u64) {
    let Some(xl) = xlib() else { return };
    install_error_handler(xl);
    let display = unsafe { (xl.open_display)(std::ptr::null()) };
    if display.is_null() {
        if EPOCH.load(Ordering::SeqCst) == epoch {
            RUNNING.store(false, Ordering::SeqCst);
        }
        return;
    }
    WATCH_DISPLAY.store(display as usize, Ordering::SeqCst);
    let (mut base, mut error) = (0, 0);
    let composite = unsafe { (xl.composite_query)(display, &mut base, &mut error) } != 0;
    let damage_event = xl
        .damage
        .as_ref()
        .filter(|d| unsafe { (d.query)(display, &mut base, &mut error) } != 0)
        .map(|_| base);
    let root = unsafe { (xl.default_root)(display) };
    let atom = |name: &CStr| unsafe { (xl.intern_atom)(display, name.as_ptr(), 0) };
    let atoms = [atom(c"_NET_CLIENT_LIST_STACKING"), atom(c"_XROOTPMAP_ID"), atom(c"ESETROOT_PMAP_ID")];
    let mut w = Watcher {
        xl,
        display,
        root,
        damage_event,
        atoms,
        watched: HashMap::new(),
        below: Vec::new(),
        own: None,
    };
    if composite {
        unsafe { (xl.select_input)(display, root, SUBSTRUCTURE_NOTIFY_MASK | PROPERTY_CHANGE_MASK) };
        let fd = unsafe { (xl.connection)(display) };
        let live = || RUNNING.load(Ordering::SeqCst) && EPOCH.load(Ordering::SeqCst) == epoch;
        let (mut structure, mut content) = (true, true);
        let mut last = Instant::now() - Duration::from_secs(1);
        let mut window = 0;
        let mut area = None;
        while live() {
            let (s, c) = w.drain();
            structure |= s;
            content |= c;
            let now_window = WINDOW.load(Ordering::SeqCst) as Xid;
            let now_area = AREA.lock().ok().and_then(|g| *g);
            if now_window != window || now_area != area {
                (window, area) = (now_window, now_area);
                structure = true;
            }
            // The see-through window can also move inside its frame or change size.
            if !structure && w.own != w.own_area(window) {
                structure = true;
            }
            let wait = Duration::from_millis(16).saturating_sub(last.elapsed());
            if (structure || content) && wait.is_zero() {
                if structure {
                    w.restack(window);
                }
                if let Some((pixels, width, height)) = w.compose() {
                    let generation = GENERATION.fetch_add(1, Ordering::Relaxed) + 1;
                    let fresh = live();
                    if let (true, Ok(mut p)) = (fresh, PICTURE.lock()) {
                        *p = Some((pixels, width, height, generation));
                    }
                    if fresh {
                        notify();
                    }
                }
                structure = false;
                content = false;
                last = Instant::now();
            }
            let timeout = if structure || content { wait.as_millis().max(1) as c_int } else { 250 };
            let mut fds = PollFd { fd, events: 1, revents: 0 };
            unsafe { poll(&mut fds, 1, timeout) };
        }
    }
    for (window, watched) in std::mem::take(&mut w.watched) {
        w.release(window, watched);
    }
    WATCH_DISPLAY.store(0, Ordering::SeqCst);
    unsafe { (xl.close_display)(display) };
}
