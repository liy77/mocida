//! Windows backend of the desktop glass: each top-level window under the see-through window
//! is captured on its own with Windows.Graphics.Capture, so the window itself is never in the
//! picture and still shows in screenshots. Frames arrive only when those windows change, and
//! window moves are followed by WinEvents: nothing polls.
use super::{Backdrop, GENERATION};
use std::sync::atomic::{AtomicBool, AtomicIsize, Ordering};
use std::sync::{Arc, Mutex};
use windows::core::{factory, IInspectable, Interface};
use windows::Foundation::TypedEventHandler;
use windows::Graphics::Capture::{Direct3D11CaptureFramePool, GraphicsCaptureItem, GraphicsCaptureSession};
use windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;
use windows::Graphics::DirectX::DirectXPixelFormat;
use windows::Win32::Foundation::{HMODULE, HWND, RECT};
use windows::Win32::Graphics::Direct3D::D3D_DRIVER_TYPE_HARDWARE;
use windows::Win32::Graphics::Direct3D11::{
    D3D11CreateDevice, ID3D11Device, ID3D11DeviceContext, ID3D11Texture2D, D3D11_BOX, D3D11_CPU_ACCESS_READ,
    D3D11_CREATE_DEVICE_BGRA_SUPPORT, D3D11_MAP_READ, D3D11_MAPPED_SUBRESOURCE, D3D11_SDK_VERSION, D3D11_TEXTURE2D_DESC,
    D3D11_USAGE_DEFAULT, D3D11_USAGE_STAGING,
};
use windows::Win32::Graphics::Dwm::{DwmGetWindowAttribute, DWMWA_CLOAKED, DWMWA_EXTENDED_FRAME_BOUNDS};
use windows::Win32::Graphics::Dxgi::Common::DXGI_SAMPLE_DESC;
use windows::Win32::Graphics::Dxgi::IDXGIDevice;
use windows::Win32::System::WinRT::Direct3D11::{CreateDirect3D11DeviceFromDXGIDevice, IDirect3DDxgiInterfaceAccess};
use windows::Win32::System::WinRT::Graphics::Capture::IGraphicsCaptureItemInterop;

#[link(name = "gdi32")]
extern "system" {
    fn CreateCompatibleDC(dc: isize) -> isize;
    fn DeleteDC(dc: isize) -> i32;
    fn CreateDIBSection(
        dc: isize,
        info: *const CaptureBmi,
        usage: u32,
        bits: *mut *mut u32,
        section: isize,
        offset: u32,
    ) -> isize;
    fn SelectObject(dc: isize, obj: isize) -> isize;
    fn DeleteObject(obj: isize) -> i32;
    fn BitBlt(
        dst: isize,
        dx: i32,
        dy: i32,
        w: i32,
        h: i32,
        src: isize,
        sx: i32,
        sy: i32,
        rop: u32,
    ) -> i32;
}

#[repr(C)]
struct CaptureBmi {
    size: u32,
    width: i32,
    height: i32,
    planes: u16,
    bit_count: u16,
    compression: u32,
    size_image: u32,
    x_ppm: i32,
    y_ppm: i32,
    clr_used: u32,
    clr_important: u32,
}

#[link(name = "user32")]
extern "system" {
    fn GetWindow(hwnd: isize, cmd: u32) -> isize;
    fn GetTopWindow(hwnd: isize) -> isize;
    fn GetDC(hwnd: isize) -> isize;
    fn ReleaseDC(hwnd: isize, dc: isize) -> i32;
    fn IsWindowVisible(hwnd: isize) -> i32;
    fn IsIconic(hwnd: isize) -> i32;
    fn GetWindowLongPtrW(hwnd: isize, index: i32) -> isize;
    fn GetWindowRect(hwnd: isize, rect: *mut RECT) -> i32;
    fn GetWindowThreadProcessId(hwnd: isize, pid: *mut u32) -> u32;
    fn GetAncestor(hwnd: isize, flags: u32) -> isize;
    fn SetWinEventHook(min: u32, max: u32, module: isize, proc_: WinEventProc, pid: u32, tid: u32, flags: u32) -> isize;
    fn UnhookWinEvent(hook: isize) -> i32;
}

type WinEventProc = unsafe extern "system" fn(isize, u32, isize, i32, i32, u32, u32);

const GW_HWNDNEXT: u32 = 2;
const GA_ROOT: u32 = 2;
const GWL_EXSTYLE: i32 = -20;
const WS_EX_LAYERED: isize = 0x0008_0000;
const WS_EX_TRANSPARENT: isize = 0x20;
const WS_EX_NOREDIRECTIONBITMAP: isize = 0x0020_0000;
const WINEVENT_OUTOFCONTEXT: u32 = 0;
const WINEVENT_SKIPOWNPROCESS: u32 = 2;

struct Shared {
    /// The window's latest frame, copied on the GPU so the capture pool can go on.
    texture: Option<ID3D11Texture2D>,
    /// The window content's size in that texture.
    content: (i32, i32),
    fresh: bool,
}

struct Source {
    hwnd: isize,
    bounds: RECT,
    shared: Arc<Mutex<Shared>>,
    pool: Direct3D11CaptureFramePool,
    session: GraphicsCaptureSession,
    /// The last crop read back, in screen pixels.
    crop: Option<(RECT, Vec<u32>)>,
}

impl Drop for Source {
    fn drop(&mut self) {
        let _ = self.session.Close();
        let _ = self.pool.Close();
    }
}

struct Gpu {
    device: ID3D11Device,
    context: ID3D11DeviceContext,
    direct3d: IDirect3DDevice,
}
// Every use of the device goes through the GPU mutex.
unsafe impl Send for Gpu {}

struct State {
    window: isize,
    rect: RECT,
    sources: Vec<Source>,
}
// The capture objects are agile and only touched under the mutex.
unsafe impl Send for State {}

static GPU: Mutex<Option<Gpu>> = Mutex::new(None);
static STATE: Mutex<Option<State>> = Mutex::new(None);
static DIRTY: AtomicBool = AtomicBool::new(true);
static RUNNING: AtomicBool = AtomicBool::new(false);
static HOOKS: Mutex<Vec<isize>> = Mutex::new(Vec::new());
static NOTIFY: Mutex<Option<fn()>> = Mutex::new(None);
static FAILED: AtomicIsize = AtomicIsize::new(0);
/// The last picture built, for a call that arrives while one is being built.
static LAST: Mutex<Option<Backdrop>> = Mutex::new(None);

fn notify() {
    if let Some(f) = NOTIFY.lock().ok().and_then(|n| *n) {
        f();
    }
}

fn gpu() -> Option<std::sync::MutexGuard<'static, Option<Gpu>>> {
    let mut slot = GPU.lock().ok()?;
    if slot.is_none() {
        unsafe {
            let mut device: Option<ID3D11Device> = None;
            let mut context: Option<ID3D11DeviceContext> = None;
            D3D11CreateDevice(
                None,
                D3D_DRIVER_TYPE_HARDWARE,
                HMODULE::default(),
                D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                None,
                D3D11_SDK_VERSION,
                Some(&mut device),
                None,
                Some(&mut context),
            )
            .ok()?;
            let (device, context) = (device?, context?);
            let dxgi: IDXGIDevice = device.cast().ok()?;
            let direct3d: IDirect3DDevice = CreateDirect3D11DeviceFromDXGIDevice(&dxgi).ok()?.cast().ok()?;
            *slot = Some(Gpu { device, context, direct3d });
        }
    }
    Some(slot)
}

unsafe extern "system" fn on_event(_: isize, _: u32, hwnd: isize, object: i32, child: i32, _: u32, _: u32) {
    if !RUNNING.load(Ordering::SeqCst) {
        unhook();
        return;
    }
    // Only whole top-level windows: carets, cursors and controls move all the time.
    if object != 0 || child != 0 || hwnd == 0 || unsafe { GetAncestor(hwnd, GA_ROOT) } != hwnd {
        return;
    }
    DIRTY.store(true, Ordering::SeqCst);
    notify();
}

fn unhook() {
    if let Ok(mut hooks) = HOOKS.lock() {
        for hook in hooks.drain(..) {
            unsafe { UnhookWinEvent(hook) };
        }
    }
}

/// Starts following what is behind `window`; `on_change` is called (from any thread) when the
/// picture changed. Call it on a thread with a message loop; it does nothing while following.
pub fn follow(window: isize, on_change: fn()) {
    if let Ok(mut n) = NOTIFY.lock() {
        *n = Some(on_change);
    }
    if RUNNING.swap(true, Ordering::SeqCst) {
        return;
    }
    if !GraphicsCaptureSession::IsSupported().unwrap_or(false) {
        return;
    }
    DIRTY.store(true, Ordering::SeqCst);
    if let Ok(mut state) = STATE.lock() {
        *state = Some(State { window, rect: RECT::default(), sources: Vec::new() });
    }
    if let Ok(mut hooks) = HOOKS.lock() {
        let flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
        // Foreground, move/size end and minimize; then show, hide, reorder and location.
        for (min, max) in [(0x0003, 0x0017), (0x8001, 0x800B)] {
            let hook = unsafe { SetWinEventHook(min, max, 0, on_event, 0, 0, flags) };
            if hook != 0 {
                hooks.push(hook);
            }
        }
    }
}

/// Stops every capture. The WinEvent hooks go with the next event if this thread did not set them.
pub fn stop() {
    if !RUNNING.swap(false, Ordering::SeqCst) {
        return;
    }
    // try_lock: see `backdrop`. A state left behind is replaced by the next `follow`.
    if let Ok(mut state) = STATE.try_lock() {
        *state = None;
    }
    unhook();
}

fn intersect(a: &RECT, b: &RECT) -> RECT {
    RECT { left: a.left.max(b.left), top: a.top.max(b.top), right: a.right.min(b.right), bottom: a.bottom.min(b.bottom) }
}

fn empty(r: &RECT) -> bool {
    r.right <= r.left || r.bottom <= r.top
}

fn same(a: &RECT, b: &RECT) -> bool {
    (a.left, a.top, a.right, a.bottom) == (b.left, b.top, b.right, b.bottom)
}

fn bounds(hwnd: isize) -> RECT {
    let mut r = RECT::default();
    let ok = unsafe {
        DwmGetWindowAttribute(
            HWND(hwnd as *mut _),
            DWMWA_EXTENDED_FRAME_BOUNDS,
            (&mut r as *mut RECT).cast(),
            std::mem::size_of::<RECT>() as u32,
        )
    };
    if ok.is_err() {
        unsafe { GetWindowRect(hwnd, &mut r) };
    }
    r
}

fn cloaked(hwnd: isize) -> bool {
    let mut value = 0u32;
    let ok = unsafe {
        DwmGetWindowAttribute(HWND(hwnd as *mut _), DWMWA_CLOAKED, (&mut value as *mut u32).cast(), 4)
    };
    ok.is_ok() && value != 0
}

/// The visible windows under `rect`, top first, down to the first one that covers it all.
fn windows_below(window: isize, rect: &RECT) -> Vec<(isize, RECT)> {
    let own = std::process::id();
    let mut out = Vec::new();
    let mut hwnd = if window == 0 {
        unsafe { GetTopWindow(0) }
    } else {
        unsafe { GetWindow(window, GW_HWNDNEXT) }
    };
    let mut guard = 0;
    while hwnd != 0 && guard < 512 {
        guard += 1;
        let next = unsafe { GetWindow(hwnd, GW_HWNDNEXT) };
        let mut pid = 0u32;
        unsafe { GetWindowThreadProcessId(hwnd, &mut pid) };
        let ex = unsafe { GetWindowLongPtrW(hwnd, GWL_EXSTYLE) };
        let skip = pid == own
            || unsafe { IsWindowVisible(hwnd) } == 0
            || unsafe { IsIconic(hwnd) } != 0
            || ex & WS_EX_TRANSPARENT != 0
            || cloaked(hwnd);
        if !skip {
            let b = bounds(hwnd);
            let part = intersect(&b, rect);
            if !empty(&part) {
                out.push((hwnd, b));
                // Layered and composition windows may be see-through: keep looking under them.
                let opaque = ex & (WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP) == 0;
                if opaque && same(&part, rect) {
                    break;
                }
            }
        }
        hwnd = next;
    }
    out
}

fn capture(hwnd: isize, dev: &Gpu) -> Option<Source> {
    let interop = factory::<GraphicsCaptureItem, IGraphicsCaptureItemInterop>().ok()?;
    let item: GraphicsCaptureItem = unsafe { interop.CreateForWindow(HWND(hwnd as *mut _)) }.ok()?;
    let size = item.Size().ok()?;
    let pool = Direct3D11CaptureFramePool::CreateFreeThreaded(&dev.direct3d, DirectXPixelFormat::B8G8R8A8UIntNormalized, 1, size).ok()?;
    let session = pool.CreateCaptureSession(&item).ok()?;
    let _ = session.SetIsCursorCaptureEnabled(false);
    let _ = session.SetIsBorderRequired(false);
    let shared = Arc::new(Mutex::new(Shared { texture: None, content: (0, 0), fresh: false }));
    let slot = shared.clone();
    let pool_size = Mutex::new(size);
    pool.FrameArrived(&TypedEventHandler::<Direct3D11CaptureFramePool, IInspectable>::new(move |sender, _| {
        let Ok(pool) = sender.ok() else { return Ok(()) };
        let Ok(frame) = pool.TryGetNextFrame() else { return Ok(()) };
        let content = frame.ContentSize().unwrap_or_default();
        let copied = (|| -> Option<()> {
            let texture: ID3D11Texture2D =
                unsafe { frame.Surface().ok()?.cast::<IDirect3DDxgiInterfaceAccess>().ok()?.GetInterface().ok()? };
            let guard = gpu()?;
            let gpu = guard.as_ref()?;
            let mut desc = D3D11_TEXTURE2D_DESC::default();
            unsafe { texture.GetDesc(&mut desc) };
            let mut shared = slot.lock().ok()?;
            let reuse = shared.texture.as_ref().is_some_and(|t| {
                let mut d = D3D11_TEXTURE2D_DESC::default();
                unsafe { t.GetDesc(&mut d) };
                (d.Width, d.Height) == (desc.Width, desc.Height)
            });
            if !reuse {
                let own = D3D11_TEXTURE2D_DESC {
                    Usage: D3D11_USAGE_DEFAULT,
                    BindFlags: 0,
                    CPUAccessFlags: 0,
                    MiscFlags: 0,
                    MipLevels: 1,
                    ArraySize: 1,
                    SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 },
                    ..desc
                };
                let mut t: Option<ID3D11Texture2D> = None;
                unsafe { gpu.device.CreateTexture2D(&own, None, Some(&mut t)) }.ok()?;
                shared.texture = t;
            }
            unsafe { gpu.context.CopyResource(shared.texture.as_ref()?, &texture) };
            shared.content = (content.Width, content.Height);
            shared.fresh = true;
            Some(())
        })();
        let _ = frame.Close();
        // A resized window needs a pool of its new size.
        if let Ok(mut known) = pool_size.lock() {
            if (content.Width, content.Height) != (known.Width, known.Height) && content.Width > 0 && content.Height > 0 {
                if let Some(guard) = gpu() {
                    if let Some(gpu) = guard.as_ref() {
                        let _ = pool.Recreate(&gpu.direct3d, DirectXPixelFormat::B8G8R8A8UIntNormalized, 1, content);
                        *known = content;
                    }
                }
            }
        }
        if copied.is_some() {
            notify();
        }
        Ok(())
    }))
    .ok()?;
    session.StartCapture().ok()?;
    Some(Source { hwnd, bounds: bounds(hwnd), shared, pool, session, crop: None })
}

/// Reads back the part of the source under `rect`, when its frame or place changed.
fn read_crop(source: &mut Source, rect: &RECT, gpu: &Gpu) {
    let Ok(mut shared) = source.shared.lock() else { return };
    let part = intersect(&source.bounds, rect);
    let unchanged = source.crop.as_ref().is_some_and(|(r, _)| same(r, &part));
    if (!shared.fresh && unchanged) || empty(&part) {
        return;
    }
    let Some(texture) = shared.texture.clone() else { return };
    let (cw, ch) = shared.content;
    let (bw, bh) = (source.bounds.right - source.bounds.left, source.bounds.bottom - source.bounds.top);
    if cw <= 0 || ch <= 0 || bw <= 0 || bh <= 0 {
        return;
    }
    shared.fresh = false;
    drop(shared);
    let mut desc = D3D11_TEXTURE2D_DESC::default();
    unsafe { texture.GetDesc(&mut desc) };
    // The frame covers the window's visible bounds, in its own pixels.
    let (sx, sy) = (cw as f64 / bw as f64, ch as f64 / bh as f64);
    let x0 = (((part.left - source.bounds.left) as f64) * sx).floor().max(0.) as u32;
    let y0 = (((part.top - source.bounds.top) as f64) * sy).floor().max(0.) as u32;
    let x1 = ((((part.right - source.bounds.left) as f64) * sx).ceil() as u32).min(desc.Width).min(cw as u32);
    let y1 = ((((part.bottom - source.bounds.top) as f64) * sy).ceil() as u32).min(desc.Height).min(ch as u32);
    if x1 <= x0 || y1 <= y0 {
        return;
    }
    let (tw, th) = (x1 - x0, y1 - y0);
    let staging_desc = D3D11_TEXTURE2D_DESC {
        Width: tw,
        Height: th,
        MipLevels: 1,
        ArraySize: 1,
        Format: desc.Format,
        SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 },
        Usage: D3D11_USAGE_STAGING,
        BindFlags: 0,
        CPUAccessFlags: D3D11_CPU_ACCESS_READ.0 as u32,
        MiscFlags: 0,
    };
    let mut staging: Option<ID3D11Texture2D> = None;
    if unsafe { gpu.device.CreateTexture2D(&staging_desc, None, Some(&mut staging)) }.is_err() {
        return;
    }
    let Some(staging) = staging else { return };
    let area = D3D11_BOX { left: x0, top: y0, front: 0, right: x1, bottom: y1, back: 1 };
    unsafe { gpu.context.CopySubresourceRegion(&staging, 0, 0, 0, 0, &texture, 0, Some(&area)) };
    let mut mapped = D3D11_MAPPED_SUBRESOURCE::default();
    if unsafe { gpu.context.Map(&staging, 0, D3D11_MAP_READ, 0, Some(&mut mapped)) }.is_err() {
        return;
    }
    // Resampled to screen pixels of `part`.
    let (pw, ph) = (part.right - part.left, part.bottom - part.top);
    let mut pixels = vec![0u32; (pw * ph) as usize];
    for y in 0..ph {
        let ty = ((((part.top + y - source.bounds.top) as f64 + 0.5) * sy) as u32).clamp(y0, y1 - 1) - y0;
        let row = unsafe { (mapped.pData as *const u8).add(ty as usize * mapped.RowPitch as usize) as *const u32 };
        for x in 0..pw {
            let tx = ((((part.left + x - source.bounds.left) as f64 + 0.5) * sx) as u32).clamp(x0, x1 - 1) - x0;
            pixels[(y * pw + x) as usize] = unsafe { *row.add(tx as usize) } & 0x00ff_ffff;
        }
    }
    unsafe { gpu.context.Unmap(&staging, 0) };
    source.crop = Some((part, pixels));
    GENERATION.fetch_add(1, Ordering::Relaxed);
}

/// The picture behind the window now, or None until the first frames arrived.
pub fn backdrop() -> Option<Backdrop> {
    if !RUNNING.load(Ordering::SeqCst) {
        return None;
    }
    // Starting or closing a capture is a COM call that pumps messages, so the window procedure
    // can get here again on the same thread: waiting for the lock would deadlock it on itself.
    let Ok(mut guard) = STATE.try_lock() else {
        return LAST.lock().ok()?.clone();
    };
    let state = guard.as_mut()?;
    let mut rect = RECT::default();
    unsafe { GetWindowRect(state.window, &mut rect) };
    let (w, h) = (rect.right - rect.left, rect.bottom - rect.top);
    if w <= 0 || h <= 0 {
        return None;
    }
    let gpu_guard = gpu()?;
    let gpu = gpu_guard.as_ref()?;
    if DIRTY.swap(false, Ordering::SeqCst) || !same(&rect, &state.rect) {
        state.rect = rect;
        let below = windows_below(state.window, &rect);
        let mut kept = Vec::new();
        for (hwnd, b) in &below {
            if let Some(i) = state.sources.iter().position(|s| s.hwnd == *hwnd) {
                let mut s = state.sources.swap_remove(i);
                s.bounds = *b;
                kept.push(s);
            } else if FAILED.load(Ordering::Relaxed) != *hwnd {
                match capture(*hwnd, gpu) {
                    Some(mut s) => {
                        s.bounds = *b;
                        kept.push(s);
                    }
                    None => FAILED.store(*hwnd, Ordering::Relaxed),
                }
            }
        }
        state.sources = kept;
        GENERATION.fetch_add(1, Ordering::Relaxed);
    }
    let mut pixels = vec![0x0010_1216u32; (w * h) as usize];
    let mut any = false;
    // Bottom window first.
    for source in state.sources.iter_mut().rev() {
        read_crop(source, &rect, gpu);
        let Some((part, crop)) = source.crop.as_ref() else { continue };
        any = true;
        let pw = part.right - part.left;
        for y in part.top.max(rect.top)..part.bottom.min(rect.bottom) {
            let src = ((y - part.top) * pw) as usize;
            let dst = ((y - rect.top) * w + (part.left - rect.left)) as usize;
            let n = (part.right.min(rect.right) - part.left) as usize;
            if dst + n <= pixels.len() && src + n <= crop.len() {
                pixels[dst..dst + n].copy_from_slice(&crop[src..src + n]);
            }
        }
    }
    let back = any.then_some(Backdrop { pixels, width: w, height: h, generation: GENERATION.load(Ordering::Relaxed) });
    if let Ok(mut last) = LAST.lock() {
        last.clone_from(&back);
    }
    back
}

/// One-shot capture of the live desktop at screen rectangle `(x, y, w, h)` before a transient
/// floating window (such as a comment balloon) is shown. Instant (< 1ms) and reliable.
pub fn capture_rect(x: i32, y: i32, w: i32, h: i32) -> Option<Backdrop> {
    if w <= 0 || h <= 0 {
        return None;
    }
    let screen = unsafe { GetDC(0) };
    if screen == 0 {
        return None;
    }
    let mem = unsafe { CreateCompatibleDC(screen) };
    if mem == 0 {
        unsafe { ReleaseDC(0, screen) };
        return None;
    }
    let mut bits: *mut u32 = std::ptr::null_mut();
    let bmi = CaptureBmi {
        size: std::mem::size_of::<CaptureBmi>() as u32,
        width: w,
        height: -h,
        planes: 1,
        bit_count: 32,
        compression: 0,
        size_image: 0,
        x_ppm: 0,
        y_ppm: 0,
        clr_used: 0,
        clr_important: 0,
    };
    let bmp = unsafe { CreateDIBSection(mem, &bmi, 0, &mut bits, 0, 0) };
    let mut pixels = Vec::new();
    if bmp != 0 && !bits.is_null() {
        let old = unsafe { SelectObject(mem, bmp) };
        const SRCCOPY: u32 = 0x00CC_0020;
        let ok = unsafe { BitBlt(mem, 0, 0, w, h, screen, x, y, SRCCOPY) } != 0;
        if ok {
            let slice = unsafe { std::slice::from_raw_parts(bits, (w * h) as usize) };
            pixels = slice.iter().map(|&p| p & 0x00ff_ffff).collect();
        }
        unsafe {
            SelectObject(mem, old);
            DeleteObject(bmp);
        }
    }
    unsafe {
        DeleteDC(mem);
        ReleaseDC(0, screen);
    }
    (!pixels.is_empty()).then_some(Backdrop {
        pixels,
        width: w,
        height: h,
        generation: GENERATION.fetch_add(1, Ordering::Relaxed) + 1,
    })
}
