//! Hidden probe or production launch with no SDL fallback and no file poller.
//! Build against the standalone mocida_native archive; see NATIVE_UI.md.
use mui_runtime::native::{self, Options, Outcome};
use std::path::PathBuf;
use std::process::ExitCode;

#[cfg(all(windows, not(mui_native_plain)))]
#[path = "C:\\Users\\hcsbr\\Versailles\\windows\\host\\voice.rs"]
mod versailles_voice;
#[cfg(all(windows, not(mui_native_plain)))]
#[path = "C:\\Users\\hcsbr\\Versailles\\windows\\host\\providers.rs"]
mod versailles_providers;
#[cfg(all(windows, not(mui_native_plain)))]
#[path = "C:\\Users\\hcsbr\\Versailles\\windows\\host\\demo.rs"]
mod versailles_demo;

const USAGE: &str = "usage: mui-native [--native-probe] <file.mui>";

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(message) => {
            eprintln!("mui-native: {message}");
            ExitCode::FAILURE
        }
    }
}

fn run() -> Result<(), String> {
    let mut path = None;
    let mut probe = false;
    for arg in std::env::args_os().skip(1) {
        if arg == "--native-probe" {
            probe = true;
        } else if arg == "--help" || arg == "-h" {
            println!("{USAGE}\nExperimental desktop host, no SDL fallback.");
            return Ok(());
        } else if path.is_some() || arg.to_string_lossy().starts_with('-') {
            return Err(USAGE.into());
        } else {
            path = Some(PathBuf::from(arg));
        }
    }
    let path = path.ok_or(USAGE)?;
    if path.with_file_name("app.bundle").is_file() {
        return Err("app.bundle requires the full host".into());
    }
    for key in [
        "MOCIDA_SCRIPT",
        "MOCIDA_CONTROL",
        "MOCIDA_WINDOW_DISPLAY",
        "MOCIDA_WINDOW_MINIMIZED",
        "MOCIDAD_BENCH_SCREEN",
    ] {
        if std::env::var_os(key).is_some() {
            return Err(format!("{key} requires the full host"));
        }
    }
    let source = std::fs::read_to_string(&path).map_err(|e| format!("{}: {e}", path.display()))?;
    mui_runtime::validate_source(&source)?;
    let doc = mui_syntax::parse(&source);
    let entry = mui_runtime::entry_view(&doc).ok_or("missing entry view")?;
    let cfg = mui_runtime::window_config(&doc, &entry.name);
    native::set_canvas_painter("lagoonGrid", |p| {
        let (w, h) = (p.width(), p.height());
        for j in 0..9 {
            let y = h * 0.5 + (j as f32 - 4.) * 34.;
            let len = if j % 4 == 0 { 16. } else { 7. };
            if !p.fill_rect(28., y, len, 1., 0x8ec4d899)
                || !p.fill_rect(w - 28. - len, y, len, 1., 0x8ec4d899)
            {
                return false;
            }
        }
        let blur = p.signal("blur").unwrap_or_default().clamp(0, 24);
        for i in 0..=24 {
            let x = w - 174. + i as f32 * 6.;
            let size = if i % 6 == 0 { 12. } else { 6. };
            let color = if i <= blur { 0x81f3d6ff } else { 0x63859dff };
            if !p.fill_rect(x, h - 32. - size, 2., size, color) {
                return false;
            }
        }
        p.fill_circle(w - 174. + blur as f32 * 6., h - 24., 3., 0x81f3d6ff)
    });
    native::set_canvas_painter("studioMeter", |p| {
        let w = p.width();
        let yaw = p.signal("heading").unwrap_or_default() as f32;
        let x = w * 0.5 + yaw * (w - 48.) / 60.;
        if !p.fill_rect(0., 0., w, 76., 0x182638ff)
            || !p.line((24., 44.), (w - 24., 44.), 2., 0x68819cff)
        {
            return false;
        }
        for i in 0..=30 {
            let h = if i % 5 == 0 { 12. } else { 5. };
            if !p.fill_rect(23. + i as f32 * (w - 48.) / 30., 44. - h, 2., h, 0x99b1caff) {
                return false;
            }
        }
        p.fill_circle(x, 44., 6., 0x4be2bdff)
            && p.fill_polygon(&[(x - 5., 58.), (x + 5., 58.), (x, 52.)], 0x4be2bdff)
            && p.draw_text("AZIMUTE", "Segoe UI", 12., 22., 7., 0xc7d6ebff)
    });
    let mut ready = |name: &str| eprintln!("mui-native: ui-backend={name}");
    #[cfg(all(windows, not(mui_native_plain)))]
    let is_versailles = path
        .file_name()
        .and_then(|n| n.to_str())
        .is_some_and(|n| n.to_ascii_lowercase().contains("versailles"));
    #[cfg(all(windows, not(mui_native_plain)))]
    let mut voice_host = versailles_voice::VoiceHost::default();
    #[cfg(all(windows, not(mui_native_plain)))]
    let mut provider_host = versailles_providers::ProviderHost::default();
    #[cfg(all(windows, not(mui_native_plain)))]
    let mut demo_host = versailles_demo::DemoHost::default();
    #[cfg(all(windows, not(mui_native_plain)))]
    let mut tick_fn = |b: &mut native::SignalBridge<'_>| {
        if is_versailles && !probe {
            voice_host.tick(b);
            provider_host.tick(b);
            demo_host.tick(b);
        }
    };
    let options = Options {
        base_dir: path.parent(),
        seed: None,
        hidden: std::env::var("MOCIDA_WINDOW_HIDDEN").as_deref() == Ok("1"),
        probe,
        on_ready: Some(&mut ready),
        on_poll: None,
        #[cfg(all(windows, not(mui_native_plain)))]
        on_tick: if is_versailles && !probe {
            Some(&mut tick_fn)
        } else {
            None
        },
        #[cfg(any(not(windows), mui_native_plain))]
        on_tick: None,
    };
    // SAFETY: run() is invoked once, synchronously, from main().
    match unsafe { native::try_run(&doc, &cfg, options) }? {
        Outcome::Closed { events, .. } => {
            if probe {
                eprintln!("mui-native: native-probe ok events={events}");
            }
            Ok(())
        }
        Outcome::Unsupported(reason) => Err(format!("native UI unavailable: {reason}")),
        Outcome::Reload(_) => Err("unexpected reload request".into()),
    }
}
