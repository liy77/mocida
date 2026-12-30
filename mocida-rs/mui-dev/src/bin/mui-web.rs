//! Emscripten calls the exported functions after asynchronous module initialization.
fn main() {}

#[cfg(target_os = "emscripten")]
mod exports {
    use mui_runtime::native::web;
    use std::ffi::{c_char, CStr};

    // cwrap supplies temporary NUL-terminated UTF-8 strings. Responses
    // remain valid until the next synchronous call into this instance.
    #[no_mangle]
    unsafe extern "C" fn mui_resources(source: *const c_char) -> *const c_char {
        web::resources(unsafe { CStr::from_ptr(source) }.to_string_lossy().as_ref())
    }

    #[no_mangle]
    unsafe extern "C" fn mui_mount(source: *const c_char) -> *const c_char {
        web::mount(unsafe { CStr::from_ptr(source) }.to_string_lossy().as_ref())
    }

    #[no_mangle]
    unsafe extern "C" fn mui_event(index: usize, value: i32, text: *const c_char) -> *const c_char {
        web::event(
            index,
            value,
            unsafe { CStr::from_ptr(text) }.to_string_lossy().as_ref(),
        )
    }

    #[no_mangle]
    extern "C" fn mui_material(index: i32, u: f32, v: f32, scale: f32, reduced: i32) -> *const u32 {
        web::material(index, u, v, scale, reduced)
    }

    #[no_mangle]
    extern "C" fn mui_bridge_take() -> *const c_char {
        web::bridge_take()
    }

    #[no_mangle]
    unsafe extern "C" fn mui_bridge_reply(body: *const c_char, error: *const c_char) -> *const c_char {
        web::bridge_reply(
            unsafe { CStr::from_ptr(body) }.to_string_lossy().as_ref(),
            unsafe { CStr::from_ptr(error) }.to_string_lossy().as_ref(),
        )
    }

    #[no_mangle]
    extern "C" fn mui_density(scale: f32) {
        web::density(scale)
    }

    #[no_mangle]
    extern "C" fn mui_resize(width: i32, height: i32) -> *const c_char {
        web::resize(width, height)
    }
}
