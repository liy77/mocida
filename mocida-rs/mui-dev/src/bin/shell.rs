//! Desktop shell behaviour for apps whose sidecar has a `tray: <tooltip>` line:
//! one instance per UI file, closing hides to the notification area, and jobs
//! may print `NOTIFY title<TAB>body` to raise a system notification.
use std::ffi::c_void;
use std::path::Path;
use std::sync::atomic::{AtomicBool, AtomicIsize, Ordering};
use std::sync::OnceLock;

type Hwnd = isize;
const WM_CLOSE: u32 = 0x0010;
const TRAY_MSG: u32 = 0x8000 + 77;
const WM_LBUTTONUP: u32 = 0x0202;
const WM_RBUTTONUP: u32 = 0x0205;
const NIN_BALLOONUSERCLICK: u32 = 0x0405;
const NIM_ADD: u32 = 0;
const NIM_MODIFY: u32 = 1;
const NIM_DELETE: u32 = 2;
const NIF_MESSAGE: u32 = 1;
const NIF_ICON: u32 = 2;
const NIF_TIP: u32 = 4;
const NIF_INFO: u32 = 0x10;

#[repr(C)]
struct NotifyIconData {
    size: u32,
    window: Hwnd,
    id: u32,
    flags: u32,
    callback: u32,
    icon: isize,
    tip: [u16; 128],
    state: u32,
    state_mask: u32,
    info: [u16; 256],
    version: u32,
    info_title: [u16; 64],
    info_flags: u32,
    guid: [u8; 16],
    balloon_icon: isize,
}

#[repr(C)]
struct Point {
    x: i32,
    y: i32,
}

type SubclassProc = unsafe extern "system" fn(Hwnd, u32, usize, isize, usize, usize) -> isize;

#[link(name = "user32")]
extern "system" {
    fn FindWindowExW(parent: Hwnd, after: Hwnd, class: *const u16, title: *const u16) -> Hwnd;
    fn GetWindowThreadProcessId(window: Hwnd, pid: *mut u32) -> u32;
    fn ShowWindow(window: Hwnd, command: i32) -> i32;
    fn IsIconic(window: Hwnd) -> i32;
    fn IsWindowVisible(window: Hwnd) -> i32;
    fn SetForegroundWindow(window: Hwnd) -> i32;
    fn GetForegroundWindow() -> Hwnd;
    fn PostMessageW(window: Hwnd, msg: u32, wparam: usize, lparam: isize) -> i32;
    fn LoadIconW(instance: isize, name: *const u16) -> isize;
    fn LoadImageW(instance: isize, name: *const u16, kind: u32, w: i32, h: i32, flags: u32) -> isize;
    fn CreatePopupMenu() -> isize;
    fn GetSystemMetrics(index: i32) -> i32;
    fn AppendMenuW(menu: isize, flags: u32, id: usize, text: *const u16) -> i32;
    fn TrackPopupMenu(menu: isize, flags: u32, x: i32, y: i32, reserved: i32, window: Hwnd, rect: *const c_void) -> i32;
    fn DestroyMenu(menu: isize) -> i32;
    fn GetCursorPos(point: *mut Point) -> i32;
    fn RegisterWindowMessageW(name: *const u16) -> u32;
}

#[link(name = "shell32")]
extern "system" {
    fn Shell_NotifyIconW(message: u32, data: *const NotifyIconData) -> i32;
}

#[link(name = "comctl32")]
extern "system" {
    fn SetWindowSubclass(window: Hwnd, proc: SubclassProc, id: usize, data: usize) -> i32;
    fn DefSubclassProc(window: Hwnd, msg: u32, wparam: usize, lparam: isize) -> isize;
}

#[link(name = "kernel32")]
extern "system" {
    fn CreateMutexW(attributes: *const c_void, owner: i32, name: *const u16) -> *mut c_void;
    fn GetLastError() -> u32;
    fn GetModuleHandleW(name: *const u16) -> isize;
    fn GetCurrentProcessId() -> u32;
}

static WINDOW: AtomicIsize = AtomicIsize::new(0);
static ICON: AtomicIsize = AtomicIsize::new(0);
static QUIT: AtomicBool = AtomicBool::new(false);
static TIP: OnceLock<String> = OnceLock::new();
static TASKBAR_CREATED: OnceLock<u32> = OnceLock::new();

fn wide(text: &str) -> Vec<u16> {
    text.encode_utf16().chain(Some(0)).collect()
}

fn fill(out: &mut [u16], text: &str) {
    let max = out.len() - 1;
    let mut n = 0;
    for c in text.chars() {
        let mut units = [0u16; 2];
        let units = c.encode_utf16(&mut units);
        if n + units.len() > max {
            break;
        }
        out[n..n + units.len()].copy_from_slice(units);
        n += units.len();
    }
    out[n] = 0;
}

fn show(window: Hwnd) {
    unsafe {
        // SW_RESTORE for a minimized window, SW_SHOW for one hidden in the tray.
        ShowWindow(window, if IsIconic(window) != 0 { 9 } else { 5 });
        SetForegroundWindow(window);
    }
}

/// False when this UI file is already open; that window is brought to the front.
pub fn claim(ui: &Path, title: &str) -> bool {
    use std::hash::{Hash, Hasher};
    let mut h = std::collections::hash_map::DefaultHasher::new();
    ui.canonicalize().unwrap_or_else(|_| ui.to_owned()).to_string_lossy().to_lowercase().hash(&mut h);
    let name = wide(&format!("Local\\mui-native-{:016x}", h.finish()));
    // The handle is kept open until the process ends.
    let mutex = unsafe { CreateMutexW(std::ptr::null(), 0, name.as_ptr()) };
    if mutex.is_null() || unsafe { GetLastError() } != 183 {
        return true;
    }
    let title = wide(title);
    let other = unsafe { FindWindowExW(0, 0, std::ptr::null(), title.as_ptr()) };
    if other != 0 {
        show(other);
    }
    false
}

fn data(window: Hwnd, flags: u32) -> NotifyIconData {
    // SAFETY: an all-zero NOTIFYICONDATAW is a valid empty value.
    let mut d: NotifyIconData = unsafe { std::mem::zeroed() };
    d.size = std::mem::size_of::<NotifyIconData>() as u32;
    d.window = window;
    d.id = 1;
    d.flags = flags;
    d.callback = TRAY_MSG;
    d.icon = ICON.load(Ordering::Relaxed);
    if let Some(tip) = TIP.get() {
        fill(&mut d.tip, tip);
    }
    d
}

fn add_icon(window: Hwnd) {
    unsafe { Shell_NotifyIconW(NIM_ADD, &data(window, NIF_MESSAGE | NIF_ICON | NIF_TIP)) };
}

unsafe extern "system" fn proc(window: Hwnd, msg: u32, wparam: usize, lparam: isize, _id: usize, _data: usize) -> isize {
    if msg == WM_CLOSE && !QUIT.load(Ordering::Relaxed) {
        ShowWindow(window, 0);
        return 0;
    }
    if msg == WM_CLOSE {
        Shell_NotifyIconW(NIM_DELETE, &data(window, 0));
    }
    // Explorer restarted: the icon has to be added again.
    if Some(&msg) == TASKBAR_CREATED.get() {
        add_icon(window);
    }
    if msg == TRAY_MSG {
        match lparam as u32 & 0xffff {
            WM_LBUTTONUP | NIN_BALLOONUSERCLICK => show(window),
            WM_RBUTTONUP => {
                let menu = CreatePopupMenu();
                AppendMenuW(menu, 0, 1, wide("Abrir").as_ptr());
                AppendMenuW(menu, 0, 2, wide("Sair").as_ptr());
                let mut at = Point { x: 0, y: 0 };
                GetCursorPos(&mut at);
                SetForegroundWindow(window);
                // TPM_RETURNCMD | TPM_RIGHTBUTTON
                let picked = TrackPopupMenu(menu, 0x0100 | 0x0002, at.x, at.y, 0, window, std::ptr::null());
                DestroyMenu(menu);
                if picked == 1 {
                    show(window);
                } else if picked == 2 {
                    QUIT.store(true, Ordering::Relaxed);
                    PostMessageW(window, WM_CLOSE, 0, 0);
                }
            }
            _ => {}
        }
        return 0;
    }
    DefSubclassProc(window, msg, wparam, lparam)
}

/// Adds the tray icon once the window exists. Must run on the UI thread.
pub fn attach(title: &str, tip: &str, icon: &Path) {
    if WINDOW.load(Ordering::Relaxed) != 0 {
        return;
    }
    let name = wide(title);
    let me = unsafe { GetCurrentProcessId() };
    let mut window = 0;
    loop {
        window = unsafe { FindWindowExW(0, window, std::ptr::null(), name.as_ptr()) };
        if window == 0 {
            return;
        }
        let mut pid = 0;
        unsafe { GetWindowThreadProcessId(window, &mut pid) };
        if pid == me {
            break;
        }
    }
    let _ = TIP.set(tip.to_owned());
    let file = wide(&icon.to_string_lossy());
    // IMAGE_ICON from a file, else the stock application icon.
    // A packaged app carries it, in the size the tray shows.
    let (w, h) = unsafe { (GetSystemMetrics(49), GetSystemMetrics(50)) };
    let mut handle = unsafe { LoadImageW(GetModuleHandleW(std::ptr::null()), 101 as *const u16, 1, w, h, 0) };
    if handle == 0 {
        handle = unsafe { LoadImageW(0, file.as_ptr(), 1, w, h, 0x10) };
    }
    if handle == 0 {
        handle = unsafe { LoadIconW(0, 32512 as *const u16) };
    }
    ICON.store(handle, Ordering::Relaxed);
    let _ = TASKBAR_CREATED.set(unsafe { RegisterWindowMessageW(wide("TaskbarCreated").as_ptr()) });
    if unsafe { SetWindowSubclass(window, proc, 0x6d75, 0) } == 0 {
        return;
    }
    WINDOW.store(window, Ordering::Relaxed);
    add_icon(window);
}

/// Raises a system notification unless the window is already in front.
pub fn notify(title: &str, body: &str) {
    let window = WINDOW.load(Ordering::Relaxed);
    if window == 0 || unsafe { GetForegroundWindow() == window && IsWindowVisible(window) != 0 } {
        return;
    }
    let mut d = data(window, NIF_INFO | NIF_ICON | NIF_TIP);
    fill(&mut d.info_title, title);
    fill(&mut d.info, body);
    d.info_flags = 4; // NIIF_USER: the app icon
    unsafe { Shell_NotifyIconW(NIM_MODIFY, &d) };
}

/// Replaces the clipboard's content with this text.
pub fn copy(text: &str) {
    #[link(name = "user32")]
    extern "system" {
        fn OpenClipboard(window: isize) -> i32;
        fn EmptyClipboard() -> i32;
        fn SetClipboardData(format: u32, data: isize) -> isize;
        fn CloseClipboard() -> i32;
    }
    #[link(name = "kernel32")]
    extern "system" {
        fn GlobalAlloc(flags: u32, bytes: usize) -> isize;
        fn GlobalLock(data: isize) -> *mut u16;
        fn GlobalUnlock(data: isize) -> i32;
        fn GlobalFree(data: isize) -> isize;
    }
    const UNICODE_TEXT: u32 = 13;
    const MOVEABLE: u32 = 2;
    let wide: Vec<u16> = text.encode_utf16().chain([0]).collect();
    // SAFETY: the block holds exactly `wide`; the clipboard owns it once SetClipboardData succeeds.
    unsafe {
        let data = GlobalAlloc(MOVEABLE, wide.len() * 2);
        if data == 0 {
            return;
        }
        let to = GlobalLock(data);
        if !to.is_null() {
            std::ptr::copy_nonoverlapping(wide.as_ptr(), to, wide.len());
            GlobalUnlock(data);
        }
        let mut kept = false;
        if !to.is_null() && OpenClipboard(0) != 0 {
            EmptyClipboard();
            kept = SetClipboardData(UNICODE_TEXT, data) != 0;
            CloseClipboard();
        }
        if !kept {
            GlobalFree(data);
        }
    }
}
