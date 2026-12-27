//! An app built by `mikasa build`: this same program, carrying the interface as resources.
use std::ffi::c_void;
use std::path::PathBuf;

pub struct App {
    /// Where the interface would be: its folder is the app's, its name the app's data file.
    pub path: PathBuf,
    pub source: String,
    pub sidecar: Option<String>,
}

#[link(name = "kernel32")]
extern "system" {
    fn FindResourceW(module: isize, name: *const u16, kind: *const u16) -> isize;
    fn LoadResource(module: isize, found: isize) -> isize;
    fn LockResource(data: isize) -> *const c_void;
    fn SizeofResource(module: isize, found: isize) -> u32;
    fn SetStdHandle(which: u32, handle: *mut c_void) -> i32;
}

fn resource(name: &str) -> Option<String> {
    let name: Vec<u16> = name.encode_utf16().chain([0]).collect();
    // SAFETY: RT_RCDATA of this program; the bytes stay mapped while it runs and are copied here.
    let bytes = unsafe {
        let found = FindResourceW(0, name.as_ptr(), 10 as *const u16);
        if found == 0 {
            return None;
        }
        let data = LockResource(LoadResource(0, found));
        if data.is_null() {
            return None;
        }
        std::slice::from_raw_parts(data.cast::<u8>(), SizeofResource(0, found) as usize)
    };
    String::from_utf8(bytes.to_vec()).ok()
}

/// The app this program carries, or None in the plain host.
pub fn app() -> Option<App> {
    let source = resource("MIKA_UI")?;
    let dir = std::env::current_exe().ok()?.parent()?.to_path_buf();
    let _ = std::env::set_current_dir(&dir);
    Some(App { path: dir.join(resource("MIKA_NAME")?), source, sidecar: resource("MIKA_SIDECAR") })
}

/// Without a console, what the host reports goes to `.data/<app>.log`.
pub fn keep_log(app: &App) {
    use std::os::windows::io::IntoRawHandle;
    let data = app.path.with_file_name(".data");
    let _ = std::fs::create_dir_all(&data);
    let name = app.path.with_extension("log");
    let Some(name) = name.file_name() else { return };
    if let Ok(file) = std::fs::File::create(data.join(name)) {
        // SAFETY: the handle is given up here and stays open until the program ends.
        unsafe { SetStdHandle(-12i32 as u32, file.into_raw_handle().cast()) };
    }
}
