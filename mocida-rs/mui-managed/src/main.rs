//! The managed AOT compiler with MocidaUI linked in.

#[cfg(windows)]
fn main() {
    mui_managed::register();
    match mikasa_managed::cli() {
        Ok(status) => std::process::exit(status),
        Err(e) => {
            eprintln!("{e}");
            std::process::exit(1);
        }
    }
}

#[cfg(not(windows))]
fn main() {
    eprintln!("managed code currently requires Windows x64");
    std::process::exit(1);
}
