//! Build script for `mocida-sys`.
//!
//! Discovers the mocida install via env vars and:
//!   1. Runs `bindgen` on `wrapper.h` against the mocida public headers.
//!   2. Emits `cargo:rustc-link-search` + `cargo:rustc-link-lib` so the
//!      generated `extern "C"` calls resolve at link time.
//!
//! Required env vars:
//!   MOCIDA_INCLUDE_DIR  Path containing the `uikit/` header tree
//!                       (e.g. <repo>/src/headers).
//!   MOCIDA_LIB_DIR      Path containing the import lib / static lib
//!                       (e.g. <repo>/build).
//!
//! Optional:
//!   MOCIDA_LIB_NAME     Library base name passed to `-l` (default
//!                       "mocida"). On MSVC the linker looks for
//!                       <name>.lib; on GNU for lib<name>.a/.so.
//!   MOCIDA_STATIC       "1" to link statically (`static=`), anything
//!                       else for dynamic (default dynamic).
//!   SDL3_INCLUDE_DIR    Additional include path for SDL3 headers, used
//!                       when the `sdl3-headers` feature is enabled.

use std::env;
use std::path::PathBuf;

fn main() {
    let target = env::var("TARGET").unwrap_or_default();
    let is_web = target == "wasm32-unknown-emscripten";

    println!("cargo:rerun-if-changed=wrapper.h");
    if let Ok(dir) = std::env::var("MOCIDA_INCLUDE_DIR") {
        println!("cargo:rerun-if-changed={dir}/uikit/net.h");
        println!("cargo:rerun-if-changed={dir}/uikit/upscale.h");
        println!("cargo:rerun-if-changed={dir}/uikit/input.h");
        println!("cargo:rerun-if-changed={dir}/uikit/native.h");
        println!("cargo:rerun-if-changed={dir}/uikit/canvas_painter.h");
        println!("cargo:rerun-if-changed={dir}/uikit/appearance.h");
        println!("cargo:rerun-if-changed={dir}/uikit/theme.h");
        println!("cargo:rerun-if-changed={dir}/uikit/window.h");
        println!("cargo:rerun-if-changed={dir}/uikit/widget.h");
        println!("cargo:rerun-if-changed={dir}/uikit/glass.h");
    }
    println!("cargo:rerun-if-changed=build.rs");
    println!("cargo:rerun-if-env-changed=MOCIDA_INCLUDE_DIR");
    println!("cargo:rerun-if-env-changed=MOCIDA_LIB_DIR");
    println!("cargo:rerun-if-env-changed=MOCIDA_LIB_NAME");
    println!("cargo:rerun-if-env-changed=MOCIDA_STATIC");
    println!("cargo:rerun-if-env-changed=SDL3_INCLUDE_DIR");

    // docs.rs / `--features docs-only`: skip everything, ship the
    // pre-generated bindings shipped in src/bindings_prebuilt.rs.
    if env::var_os("CARGO_FEATURE_DOCS_ONLY").is_some() || env::var_os("DOCS_RS").is_some() {
        println!("cargo:warning=mocida-sys: docs-only build, skipping bindgen and link.");
        return;
    }

    // Resolve the include directory:
    //   1. honor MOCIDA_INCLUDE_DIR explicitly if set,
    //   2. otherwise read it straight from HKCU\Environment on
    //      Windows (covers the common case where the user already
    //      configured it at OS level but the current shell snapshot
    //      missed the update),
    //   3. otherwise fall back to the standard installer location
    //      (%LOCALAPPDATA%\Programs\Mocida\include).
    let include_dir = resolve_dir("MOCIDA_INCLUDE_DIR", "include").unwrap_or_else(|| {
        panic!(
            "MOCIDA_INCLUDE_DIR could not be resolved.\n\n\
                 Tried (in order):\n\
                 - $env:MOCIDA_INCLUDE_DIR\n\
                 - HKCU:\\Environment\\MOCIDA_INCLUDE_DIR (Windows)\n\
                 - %LOCALAPPDATA%\\Programs\\Mocida\\include\n\n\
                 Point any of these at the directory containing the `uikit/` header tree, \
                 or build with `--features docs-only` to skip native wiring."
        )
    });

    let lib_dir = resolve_dir("MOCIDA_LIB_DIR", "lib");
    let lib_name = env::var("MOCIDA_LIB_NAME").unwrap_or_else(|_| "mocida".to_string());
    let link_static = env::var("MOCIDA_STATIC").map(|v| v == "1").unwrap_or(false);

    if let Some(lib_dir) = &lib_dir {
        println!("cargo:rustc-link-search=native={}", lib_dir.display());
        // Mirror every .dll from the lib dir into the cargo target
        // dirs that hold binaries/examples/tests, so Windows finds
        // them at run-time without the user having to copy by hand.
        // Cargo only refreshes the build script when an input
        // changes — we register each DLL with `rerun-if-changed`
        // below so a new mocida release triggers a re-copy.
        if cfg!(target_os = "windows") && !is_web {
            stage_runtime_dlls(lib_dir);
        }
    } else {
        println!(
            "cargo:warning=mocida-sys: MOCIDA_LIB_DIR not set; relying on \
             the linker's default search paths."
        );
    }

    // Emit the link directive. We use `link-arg=-l<name>` (bare -l, no kind
    // prefix) instead of the more idiomatic `rustc-link-lib=dylib=<name>`.
    // The macOS linker doesn't understand the `dylib=` flavor that Cargo
    // passes through to `-l`, so we'd see `library 'dylib=mocida' not
    // found`. The bare `-l<name>` form works on every platform because
    // clang searches the `-L` (rustc-link-search) dirs for `lib<name>.dylib`
    // / `.so` / `.a` in that order, preferring the dynamic lib when both
    // exist.
    if let Some(lib_dir) = &lib_dir {
        let _ = lib_dir; // link-search above already tells clang where to look
        let _ = link_static; // currently unused; the bare -l form wins
                             // The macOS ld (clang) does NOT understand `-l dylib=mocida`
                             // (the kind prefix becomes part of the name), so we can't use
                             // `rustc-link-lib=dylib=mocida` here. The bare -lmocida form
                             // works because clang's default search order on the
                             // `link-search` dir is `lib<name>.dylib` first, then `.a`.
                             // On Linux the same -l<name> form resolves to lib<name>.so
                             // then lib<name>.a. On Windows (handled separately) the
                             // build script copies the .dll next to the binary, and
                             // .lib is in the link-search dir.
        println!("cargo:rustc-link-lib={}", lib_name);
    } else {
        // No lib dir configured — fall back to the bare -l form too
        // (the lib search path comes from the system's default linker
        // config, which usually covers /usr/local/lib etc).
        println!("cargo:rustc-link-lib={}", lib_name);
    }

    if env::var_os("CARGO_FEATURE_NATIVE_SCENE3D").is_some() {
        println!("cargo:rerun-if-env-changed=MOCIDA_NATIVE_SCENE3D_LIB_DIR");
        let dir = env::var_os("MOCIDA_NATIVE_SCENE3D_LIB_DIR")
            .map(PathBuf::from)
            .expect("native-scene3d requires MOCIDA_NATIVE_SCENE3D_LIB_DIR pointing to the CMake build archive");
        let archive = if target.contains("windows-msvc") {
            "mocida_native_scene3d.lib"
        } else {
            "libmocida_native_scene3d.a"
        };
        assert!(dir.join(archive).is_file(), "missing {}", dir.join(archive).display());
        println!("cargo:rerun-if-changed={}", dir.join(archive).display());
        println!("cargo:rustc-link-search=native={}", dir.display());
        println!("cargo:rustc-link-lib=static=mocida_native_scene3d");
        if target.contains("windows") {
            for lib in ["d3d12", "dxgi", "d3dcompiler", "user32"] {
                println!("cargo:rustc-link-lib={lib}");
            }
        } else if target.contains("darwin") {
            for framework in ["Metal", "QuartzCore", "Foundation"] {
                println!("cargo:rustc-link-lib=framework={framework}");
            }
            println!("cargo:rustc-link-lib=c++");
        } else if target.contains("linux") {
            for lib in ["vulkan", "X11", "stdc++"] {
                println!("cargo:rustc-link-lib={lib}");
            }
            println!("cargo:rerun-if-env-changed=MOCIDA_NATIVE_SCENE3D_WAYLAND");
            if env::var("MOCIDA_NATIVE_SCENE3D_WAYLAND").as_deref() == Ok("1") {
                println!("cargo:rustc-link-lib=wayland-client");
            }
        }
    }

    // A few SDL symbols are part of the generated bindings (timing helpers in
    // `profile.rs`: SDL_GetPerformanceCounter / *Frequency / GetTicks). When
    // mocida is a shared lib, its import lib does NOT re-export SDL — SDL is
    // linked into mocida.dll privately — so those FFI calls are unresolved
    // unless we also link SDL3's own import lib. A source/`--shared` build
    // drops it at `<lib_dir>/SDL/SDL3.lib`; the installer layout keeps SDL3.dll
    // beside mocida.dll with the import lib next to it. Search both and link
    // SDL3 by name (harmless if the linker finds the symbols elsewhere).
    //
    // For wasm32-unknown-emscripten, SDL is linked through Emscripten flags
    // rather than a platform import lib, so skip this search entirely.
    let native_only = lib_name == "mocida_native";
    if !is_web && !native_only {
        if let Some(lib_dir) = &lib_dir {
            let sdl_subdir = lib_dir.join("SDL");
            let sdl3_direct = lib_dir.join("SDL3.lib");
            let sdl3_nested = sdl_subdir.join("SDL3.lib");
            // A missing input invalidates every Cargo build. Watch the
            // parent for new import libraries on single-layout installs.
            if target.contains("windows") {
                if sdl3_direct.is_file() && sdl3_nested.is_file() {
                    println!("cargo:rerun-if-changed={}", sdl3_direct.display());
                    println!("cargo:rerun-if-changed={}", sdl3_nested.display());
                } else {
                    println!("cargo:rerun-if-changed={}", lib_dir.display());
                }
            }
            if sdl3_nested.exists()
                || sdl_subdir.join("libSDL3.so").exists()
                || sdl_subdir.join("libSDL3.dylib").exists()
            {
                println!("cargo:rustc-link-search=native={}", sdl_subdir.display());
            }
            // A shared Mocida does not re-export SDL's timer functions. The
            // Rust wrapper calls them directly, so link the matching shared
            // SDL3 library on Linux/macOS as well as the Windows import lib.
            let has_shared_sdl3 = if target.contains("linux") {
                lib_dir.join("libSDL3.so").exists() || sdl_subdir.join("libSDL3.so").exists()
            } else if target.contains("darwin") {
                lib_dir.join("libSDL3.dylib").exists()
                    || sdl_subdir.join("libSDL3.dylib").exists()
            } else {
                sdl3_direct.exists() || sdl3_nested.exists()
            };
            if !link_static && has_shared_sdl3 {
                println!("cargo:rustc-link-lib=SDL3");
            }
        }
    }

    // CMake's PRIVATE link dependencies do not travel inside a static
    // archive. Mirror the system controls dependencies, not the SDL stack.
    if native_only {
        println!("cargo:rerun-if-env-changed=MOCIDA_NATIVE_WEBVIEW");
        println!("cargo:rerun-if-env-changed=MOCIDA_WEBVIEW2_NUGET_DIR");
        if env::var("MOCIDA_NATIVE_WEBVIEW").as_deref() == Ok("1") {
            if target.contains("darwin") {
                println!("cargo:rustc-link-lib=framework=WebKit");
            } else if target.contains("windows-msvc") {
                let sdk = env::var("MOCIDA_WEBVIEW2_NUGET_DIR")
                    .expect("MOCIDA_NATIVE_WEBVIEW=1 requires MOCIDA_WEBVIEW2_NUGET_DIR on Windows");
                let arch = if target.starts_with("aarch64") { "arm64" }
                    else if target.starts_with("x86_64") { "x64" } else { "x86" };
                let loader = std::path::Path::new(&sdk).join("build/native").join(arch);
                assert!(loader.join("WebView2LoaderStatic.lib").is_file(),
                    "Official WebView2 loader is missing from the configured SDK");
                println!("cargo:rustc-link-search=native={}", loader.display());
                println!("cargo:rustc-link-lib=WebView2LoaderStatic");
                println!("cargo:rustc-link-lib=shlwapi");
            } else if target.contains("linux") {
                let pkg = env::var_os("PKG_CONFIG").unwrap_or_else(|| "pkg-config".into());
                let flags = ["webkit2gtk-4.1", "webkit2gtk-4.0"].into_iter()
                    .filter_map(|name| std::process::Command::new(&pkg).args(["--libs", name]).output().ok())
                    .find(|result| result.status.success())
                    .expect("MOCIDA_NATIVE_WEBVIEW=1 requires WebKitGTK development files");
                for flag in String::from_utf8_lossy(&flags.stdout).split_whitespace() {
                    if let Some(dir) = flag.strip_prefix("-L") {
                        println!("cargo:rustc-link-search=native={dir}");
                    } else if let Some(lib) = flag.strip_prefix("-l") {
                        println!("cargo:rustc-link-lib={lib}");
                    }
                }
            }
        }
        if let Some(dir) = &lib_dir {
            let archive = if target.contains("windows-msvc") {
                "mocida_native.lib"
            } else {
                "libmocida_native.a"
            };
            println!("cargo:rerun-if-changed={}", dir.join(archive).display());
        }
        if target.contains("darwin") {
            for framework in ["Cocoa", "CoreFoundation", "CoreGraphics", "CoreText", "ImageIO", "QuartzCore",
                              "AVFoundation", "CoreMedia", "CoreVideo"] {
                println!("cargo:rustc-link-lib=framework={framework}");
            }
            println!("cargo:rustc-link-lib=objc");
            println!("cargo:rustc-link-lib=c++");
            link_apple_glass_builtins();
        }
    }
    if target.contains("linux") && (native_only || link_static) {
        println!("cargo:rerun-if-env-changed=PKG_CONFIG");
        println!("cargo:rerun-if-env-changed=PKG_CONFIG_PATH");
        let pkg_config = env::var_os("PKG_CONFIG").unwrap_or_else(|| "pkg-config".into());
        // The C target is a portable stub when GTK development files are
        // absent, so missing pkg-config is not itself a build failure.
        let native_packages: &[&[&str]] = &[
            &["gtk+-3.0 >= 3.22", "pangocairo", "pangoft2 >= 1.38", "fontconfig >= 2.12.5"],
            &["gstreamer-app-1.0 >= 1.16", "gstreamer-video-1.0 >= 1.16"],
        ];
        for &packages in native_packages {
            let Ok(result) = std::process::Command::new(&pkg_config)
                .arg("--libs")
                .args(packages)
                .output()
            else { continue };
            if result.status.success() {
                for flag in String::from_utf8_lossy(&result.stdout).split_whitespace() {
                    if let Some(dir) = flag.strip_prefix("-L") {
                        println!("cargo:rustc-link-search=native={dir}");
                    } else if let Some(lib) = flag.strip_prefix("-l") {
                        println!("cargo:rustc-link-lib={lib}");
                    }
                }
            }
        }
    }

    // macOS: mocida's static lib bundles SDL3/SDL3_image/SDL3_ttf (also static)
    // and references WebKit, AVFoundation, CoreMedia, curl, and other OS libs.
    // Surface them here so consumers don't have to thread them through manually.
    if cfg!(target_os = "macos") && !is_web && !native_only {
        if let Some(lib_dir) = &lib_dir {
            // Every directory that contains one of the .a files below.
            let extra_dirs = [
                lib_dir.join("SDL"),
                lib_dir.join("SDL_image"),
                lib_dir.join("SDL_image/external/libwebp"),
                lib_dir.join("SDL_ttf"),
                lib_dir.join("SDL_ttf/external/freetype"),
                lib_dir.join("SDL_ttf/external/harfbuzz"),
                lib_dir.join("SDL_ttf/external/plutosvg"),
                lib_dir.join("SDL_ttf/external/plutovg"),
                lib_dir.join("mimalloc"),
            ];
            for d in &extra_dirs {
                if d.exists() {
                    println!("cargo:rustc-link-search=native={}", d.display());
                }
            }

            // Static libs — link those that are present in the build tree.
            let static_libs = [
                ("SDL/libSDL3.a",                          "SDL3"),
                ("SDL/libSDL_uclibc.a",                    "SDL_uclibc"),
                ("SDL_image/libSDL3_image.a",              "SDL3_image"),
                ("SDL_image/external/libwebp/libsharpyuv.a","sharpyuv"),
                ("SDL_ttf/libSDL3_ttf.a",                  "SDL3_ttf"),
                ("SDL_ttf/external/freetype/libfreetype.a","freetype"),
                ("SDL_ttf/external/harfbuzz/libharfbuzz.a","harfbuzz"),
                ("SDL_ttf/external/plutosvg/libplutosvg.a","plutosvg"),
                ("SDL_ttf/external/plutovg/libplutovg.a",  "plutovg"),
                ("mimalloc/libmimalloc.a",                 "mimalloc"),
            ];
            for (rel, name) in &static_libs {
                if lib_dir.join(rel).exists() {
                    println!("cargo:rustc-link-lib=static={}", name);
                }
            }
        }

        // OS frameworks required by mocida (WebView, AV, Metal, etc.)
        for fw in ["WebKit", "AppKit", "Foundation", "CoreGraphics", "CoreText", "ImageIO",
                   "IOKit", "CoreFoundation", "Security", "Metal", "QuartzCore",
                   "UniformTypeIdentifiers", "AVFoundation", "CoreMedia",
                   "CoreVideo", "CoreAudio", "AudioToolbox", "GameController",
                   "ForceFeedback", "Carbon", "CoreHaptics", "CoreBluetooth"] {
            println!("cargo:rustc-link-lib=framework={}", fw);
        }
        // System dylibs.
        println!("cargo:rustc-link-lib=dylib=curl");
        println!("cargo:rustc-link-lib=dylib=z");
        println!("cargo:rustc-link-lib=dylib=iconv");
        println!("cargo:rustc-link-lib=dylib=bz2");
    }

    // Mocida pulls in WebView2, Media Foundation, DirectComposition, ...
    // Surface the most common Win32 system libs so consumers don't have
    // to repeat them. Harmless when unused (the linker drops them).
    if cfg!(target_os = "windows") && !is_web {
        for lib in [
            "user32",
            "gdi32",
            "comctl32",
            "shell32",
            "ole32",
            "oleaut32",
            "uuid",
            "shcore",
            "advapi32",
            "dwmapi",
            "windowscodecs",
            "msimg32",
            "dwrite",
            "d2d1",
            "d3d11",
            "dxgi",
            "imm32",
            "version",
            "winmm",
            "setupapi",
            "mfplat",
            "mfreadwrite",
            "mfuuid",
            "mf",
        ] {
            println!("cargo:rustc-link-lib=dylib={}", lib);
        }
    }

    let out_dir = PathBuf::from(env::var_os("OUT_DIR").expect("OUT_DIR set by cargo"));
    let bindings_path = out_dir.join("bindings.rs");

    let mut builder = bindgen::Builder::default()
        .header("wrapper.h")
        .clang_arg(format!("-I{}", include_dir.display()))
        .derive_default(true)
        .derive_debug(true)
        .derive_copy(true)
        .layout_tests(false)
        .generate_comments(true)
        .prepend_enum_name(false)
        .default_enum_style(bindgen::EnumVariation::NewType {
            is_bitfield: false,
            is_global: true,
        })
        .parse_callbacks(Box::new(bindgen::CargoCallbacks::new()))
        // Public mocida API only; don't pull every SDL/Windows symbol.
        .allowlist_function("UI.*|ui_.*|widgc.*|MOCIDA_.*|SDL_GetPerformanceCounter|SDL_GetPerformanceFrequency|SDL_GetTicks")
        .allowlist_type("UI.*|FontStyle|FontEntry|HWND|HWND__")
        .allowlist_var("UI_.*|MOCIDA_.*");

    // Bindgen parses headers with the *host* clang. When cargo's TARGET is
    // wasm32-unknown-emscripten, bindgen otherwise passes that to libclang and
    // drops every `UI*` function (types-only bindings). Force a host triple.
    if is_web {
        if cfg!(target_os = "macos") {
            if let Ok(sdk) = std::process::Command::new("xcrun")
                .args(["--show-sdk-path"])
                .output()
            {
                if sdk.status.success() {
                    let path = String::from_utf8_lossy(&sdk.stdout).trim().to_string();
                    if !path.is_empty() {
                        builder = builder.clang_arg(format!("-isysroot{path}"));
                    }
                }
            }
            let host = if cfg!(target_arch = "aarch64") {
                "aarch64-apple-darwin"
            } else {
                "x86_64-apple-darwin"
            };
            builder = builder.clang_arg(format!("--target={host}"));
        } else if cfg!(target_os = "linux") {
            builder = builder.clang_arg("--target=x86_64-unknown-linux-gnu");
        } else if cfg!(target_os = "windows") {
            builder = builder.clang_arg("--target=x86_64-pc-windows-msvc");
        }
    }

    if env::var_os("CARGO_FEATURE_SDL3_HEADERS").is_some() {
        if let Some(sdl) = env::var_os("SDL3_INCLUDE_DIR") {
            builder = builder.clang_arg(format!("-I{}", PathBuf::from(sdl).display()));
        }
    } else {
        // No SDL3 on disk: synthesize a tiny `SDL3/` and `SDL3_ttf/`
        // stub tree and put it on the include path BEFORE the real
        // mocida headers. The stubs declare just the opaque types the
        // public API touches (SDL_Window, SDL_Surface, SDL_Scancode,
        // Uint16, Uint64); enabling `sdl3-headers` swaps them for the
        // real definitions.
        let stub_root = out_dir.join("sdl_stub");
        let sdl3_dir = stub_root.join("SDL3");
        let ttf_dir = stub_root.join("SDL3_ttf");
        let img_dir = stub_root.join("SDL3_image");
        std::fs::create_dir_all(&sdl3_dir).expect("mkdir SDL3 stub");
        std::fs::create_dir_all(&ttf_dir).expect("mkdir SDL3_ttf stub");
        std::fs::create_dir_all(&img_dir).expect("mkdir SDL3_image stub");
        // Stubs are content-addressed: we only touch them when the
        // bytes change. Re-writing identical content would bump
        // their mtime and trick cargo into thinking the build
        // script's outputs are stale, forcing a useless rebuild of
        // every downstream crate on every `cargo build`.
        write_if_changed(&sdl3_dir.join("SDL.h"), sdl_shim());
        let satellite = |guard: &str| {
            format!(
                "#ifndef {guard}\n\
                 #define {guard}\n\
                 #include <SDL3/SDL.h>\n\
                 #endif\n"
            )
        };
        write_if_changed(&sdl3_dir.join("SDL_stdinc.h"), &satellite("SDL_stdinc_h_"));
        write_if_changed(&sdl3_dir.join("SDL_timer.h"), &satellite("SDL_timer_h_"));
        write_if_changed(&ttf_dir.join("SDL_ttf.h"), &satellite("SDL_ttf_h_"));
        write_if_changed(&img_dir.join("SDL_image.h"), &satellite("SDL_image_h_"));

        builder = builder.clang_arg(format!("-I{}", stub_root.display()));
    }

    match builder.generate() {
        Ok(bindings) => {
            bindings
                .write_to_file(&bindings_path)
                .expect("write bindings.rs");
        }
        Err(e) => {
            panic!(
                "bindgen failed: {e}\n\n\
                 Verify MOCIDA_INCLUDE_DIR points at the directory \
                 containing `uikit/*.h`. Current value: {}",
                include_dir.display()
            );
        }
    }
}

/// Write `contents` to `path`, but only if the file doesn't exist
/// or its current bytes differ. Lets the SDL stub headers stay on a
/// stable mtime across builds, which keeps cargo's fingerprint
/// happy and avoids spurious "everything is stale" rebuilds.
fn write_if_changed(path: &std::path::Path, contents: &str) {
    use std::fs;
    if let Ok(existing) = fs::read(path) {
        if existing == contents.as_bytes() {
            return;
        }
    }
    fs::write(path, contents).expect("write stub header");
}

/// Copy every `.dll` from `lib_dir` into the cargo target dirs
/// (`target/<profile>/`, `target/<profile>/examples/`,
/// `target/<profile>/deps/`) so Windows finds them next to whichever
/// `.exe` cargo just built.
///
/// Each DLL is registered with `cargo:rerun-if-changed=`, so the
/// build script re-runs (and the copy re-happens) whenever the user
/// upgrades the upstream Mocida install — no more "the C side
/// shipped a fix but my .exe still uses the old DLL" surprises.
fn stage_runtime_dlls(lib_dir: &PathBuf) {
    let is_web = env::var("TARGET").unwrap_or_default() == "wasm32-unknown-emscripten";
    if is_web {
        return;
    }

    use std::fs;

    let entries = match fs::read_dir(lib_dir) {
        Ok(e) => e,
        Err(_) => return,
    };
    let dlls: Vec<PathBuf> = entries
        .flatten()
        .map(|e| e.path())
        .filter(|p| {
            p.extension()
                .and_then(|s| s.to_str())
                .map(|s| s.eq_ignore_ascii_case("dll"))
                .unwrap_or(false)
        })
        .collect();
    if dlls.is_empty() {
        return;
    }

    // Walk OUT_DIR up to the cargo target root: OUT_DIR is
    // `<target>/<profile>/build/<crate>-<hash>/out`, so four
    // ancestors gets us to `<target>/<profile>/`.
    let out_dir = match env::var_os("OUT_DIR") {
        Some(v) => PathBuf::from(v),
        None => return,
    };
    let profile_dir = match out_dir.ancestors().nth(3) {
        Some(p) => p.to_path_buf(),
        None => return,
    };

    let dest_dirs = [
        profile_dir.clone(),
        profile_dir.join("examples"),
        profile_dir.join("deps"),
    ];

    for dest in &dest_dirs {
        let _ = fs::create_dir_all(dest);
    }

    for src in &dlls {
        println!("cargo:rerun-if-changed={}", src.display());
        let Some(name) = src.file_name() else {
            continue;
        };
        for dest_dir in &dest_dirs {
            let dest = dest_dir.join(name);
            // Only copy when the destination is missing or older —
            // avoids unnecessary writes (cheap modification-time
            // check on Windows).
            let needs_copy = match (fs::metadata(&dest), fs::metadata(src)) {
                (Ok(dm), Ok(sm)) => match (dm.modified(), sm.modified()) {
                    (Ok(dt), Ok(st)) => st > dt,
                    _ => true,
                },
                _ => true,
            };
            if needs_copy {
                let _ = fs::copy(src, &dest);
            }
        }
    }
}

/// Resolve a directory used by the build (`include` or `lib`).
///
/// Looks in three places, in order:
///
///   1. The named env var (`MOCIDA_INCLUDE_DIR` / `MOCIDA_LIB_DIR`).
///   2. On Windows, the same name under `HKCU\Environment` —
///      catches the very common case where the user configured it
///      at OS level but the current shell didn't refresh its env
///      snapshot.
///   3. The installer's standard layout under
///      `%LOCALAPPDATA%\Programs\Mocida\<subdir>`.
///
/// Returns `None` only when none of those resolve to an existing
/// directory.
///
/// The `installer_subdir` parameter is only consumed by the Windows branch
/// below; on other targets it is reserved for future use, so silence the
/// cross-platform build's "unused variable" warning.
#[allow(unused_variables)]
fn resolve_dir(env_name: &str, installer_subdir: &str) -> Option<PathBuf> {
    if let Some(v) = env::var_os(env_name) {
        let p = PathBuf::from(v);
        if p.is_dir() {
            return Some(p);
        }
    }

    #[cfg(target_os = "windows")]
    if let Some(p) = read_hkcu_env(env_name) {
        if p.is_dir() {
            println!(
                "cargo:warning=mocida-sys: {env_name} resolved from HKCU\\Environment ({})",
                p.display()
            );
            return Some(p);
        }
    }

    #[cfg(target_os = "windows")]
    if let Some(local) = env::var_os("LOCALAPPDATA") {
        let p = PathBuf::from(local)
            .join("Programs")
            .join("Mocida")
            .join(installer_subdir);
        if p.is_dir() {
            println!(
                "cargo:warning=mocida-sys: {env_name} auto-detected at {} (installer default)",
                p.display()
            );
            return Some(p);
        }
    }

    None
}

/// Read the current user SDK setting without launching a shell per directory.
#[cfg(target_os = "windows")]
fn read_hkcu_env(name: &str) -> Option<PathBuf> {
    use std::ffi::OsString;
    use std::os::windows::ffi::OsStringExt;
    use windows_sys::Win32::System::Registry::{
        RegGetValueW, HKEY_CURRENT_USER, RRF_RT_REG_EXPAND_SZ, RRF_RT_REG_SZ,
    };

    let key: Vec<_> = "Environment\0".encode_utf16().collect();
    let value: Vec<_> = name.encode_utf16().chain([0]).collect();
    let mut buffer = vec![0u16; 32768];
    let mut bytes = (buffer.len() * 2) as u32;
    // SAFETY: both input strings are NUL terminated. The output slice stays
    // allocated and writable for the full byte count throughout RegGetValueW.
    let status = unsafe {
        RegGetValueW(
            HKEY_CURRENT_USER,
            key.as_ptr(),
            value.as_ptr(),
            RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
            std::ptr::null_mut(),
            buffer.as_mut_ptr().cast(),
            &mut bytes,
        )
    };
    if status != 0 || bytes <= 2 {
        return None;
    }
    let path = OsString::from_wide(&buffer[..bytes as usize / 2 - 1]);
    Some(PathBuf::from(path))
}

/// Minimal stand-ins for SDL/Win32 symbols referenced by the public
/// mocida headers. These let bindgen parse the headers without a full
/// SDL3 install. The Rust side treats them as opaque pointers, so the
/// concrete shape doesn't have to match SDL's.
fn sdl_shim() -> &'static str {
    // Header guard matches what SDL3's real SDL.h uses (`SDL_h_`) so
    // mocida headers that include <SDL3/SDL.h> repeatedly only parse
    // the body once.
    r#"
#ifndef SDL_h_
#define SDL_h_

#include <stdint.h>
#include <stddef.h>

typedef uint8_t  Uint8;
typedef uint16_t Uint16;
typedef uint32_t Uint32;
typedef uint64_t Uint64;
typedef int8_t   Sint8;
typedef int16_t  Sint16;
typedef int32_t  Sint32;
typedef int64_t  Sint64;

typedef struct SDL_Window       SDL_Window;
typedef struct SDL_Renderer     SDL_Renderer;
typedef struct SDL_Texture      SDL_Texture;
typedef struct SDL_Surface      SDL_Surface;
typedef struct SDL_AudioStream  SDL_AudioStream;
typedef struct SDL_FRect        SDL_FRect;
typedef int SDL_Scancode;
typedef Uint32 SDL_Keycode;
typedef Uint32 SDL_BlendMode;

/* A few function prototypes referenced by `static inline` helpers in
 * the public headers. Only the signatures matter — bindgen records
 * them but the link is satisfied by the real mocida/SDL3 binary. */
extern Uint64 SDL_GetPerformanceCounter(void);
extern Uint64 SDL_GetPerformanceFrequency(void);
extern Uint64 SDL_GetTicks(void);

#endif /* SDL_h_ */
"#
}

// Apple Clang emits __isPlatformVersionAtLeast for the AppKit 26
// @available guard. Unlike a regular CMake link, rustc passes -nodefaultlibs,
// so the static native backend must name the selected toolchain's builtins.
fn link_apple_glass_builtins() {
    use std::process::Command;

    for key in ["DEVELOPER_DIR", "SDKROOT", "TOOLCHAINS"] {
        println!("cargo:rerun-if-env-changed={key}");
    }
    let xcrun = |args: &[&str]| -> String {
        let result = Command::new("xcrun")
            .args(["--sdk", "macosx"])
            .args(args)
            .output()
            .unwrap_or_else(|e| panic!("mocida-sys: could not invoke xcrun {args:?}: {e}"));
        assert!(
            result.status.success(),
            "mocida-sys: xcrun {args:?} failed: {}",
            String::from_utf8_lossy(&result.stderr).trim()
        );
        String::from_utf8(result.stdout)
            .expect("mocida-sys: xcrun returned non-UTF-8 output")
            .trim()
            .to_owned()
    };
    let sdk = xcrun(&["--show-sdk-version"]);
    let major = sdk
        .split('.')
        .next()
        .and_then(|value| value.parse::<u32>().ok())
        .unwrap_or_else(|| panic!("mocida-sys: invalid macOS SDK version from xcrun: {sdk:?}"));
    if major < 26 {
        return;
    }
    let runtime = PathBuf::from(xcrun(&["clang", "--print-resource-dir"])).join("lib/darwin");
    let archive = runtime.join("libclang_rt.osx.a");
    assert!(
        archive.is_file(),
        "mocida-sys: AppKit 26 static linking needs Apple Clang builtins, not found at {}",
        archive.display()
    );
    println!("cargo:rerun-if-changed={}", archive.display());
    println!("cargo:rustc-link-search=native={}", runtime.display());
    println!("cargo:rustc-link-lib=static:-bundle=clang_rt.osx");
}
