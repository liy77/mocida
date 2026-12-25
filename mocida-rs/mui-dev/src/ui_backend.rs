//! Desktop host selection. This is independent of the SDL renderer setting.
use super::CliOptions;
use mui_runtime::native::{self, Options, Outcome};
use std::fs;
use std::path::Path;
use std::time::SystemTime;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum Backend {
    Auto,
    Native,
    Sdl,
}

fn preference(cli: Option<&str>, env: Option<&str>, probe: bool) -> Result<Backend, String> {
    match cli.or(env).unwrap_or("auto") {
        "auto" if !probe => Ok(Backend::Auto),
        "native" | "auto" => Ok(Backend::Native),
        "sdl" if probe => Err("--native-probe is incompatible with --ui-backend sdl".into()),
        "sdl" => Ok(Backend::Sdl),
        name => Err(format!(
            "unknown UI backend '{name}': expected auto, native, or sdl"
        )),
    }
}

pub(super) enum Launch {
    Done,
    Reload(String, native::State),
    Sdl,
}

fn sdl_only_reason(opts: &CliOptions, path: Option<&Path>) -> Option<String> {
    if opts.device.is_some()
        || opts.device_frame.is_some()
        || opts.device_color.is_some()
        || opts.device_scale.is_some()
        || opts.landscape
    {
        return Some("device simulator requires SDL".into());
    }
    if opts.minimize || opts.display.is_some() {
        return Some("window placement requires SDL".into());
    }
    if path
        .and_then(Path::parent)
        .is_some_and(|p| p.join("app.bundle").is_file())
    {
        return Some("app.bundle requires SDL".into());
    }
    for key in [
        "MOCIDA_SCRIPT",
        "MOCIDA_CONTROL",
        "MOCIDA_WINDOW_DISPLAY",
        "MOCIDA_WINDOW_MINIMIZED",
        "MOCIDAD_BENCH_SCREEN",
    ] {
        if std::env::var_os(key).is_some() {
            return Some(format!("{key} requires SDL"));
        }
    }
    None
}

fn modified(path: &Path) -> Option<SystemTime> {
    fs::metadata(path).and_then(|m| m.modified()).ok()
}

// Shadow-map declarations cannot be rendered by the legacy SDL scene path.
// Treat even an inactive/invalid declaration conservatively: no silent SDL
// fallback if the strict native renderer cannot mount the document.
fn requires_shadow_map_host(doc: &mui_syntax::ast::Document) -> bool {
    use mui_syntax::ast::Node;
    fn has(nodes: &[Node]) -> bool {
        nodes.iter().any(|node| match node {
            Node::Element(el) => {
                el.props.iter().any(|p| {
                    matches!(
                        p.name.as_str(),
                        "shadowMap"
                            | "shadowMapSize"
                            | "shadowMapBias"
                            | "shadowMapRadius"
                            | "shadowMapStrength"
                    )
                }) || has(&el.children)
            }
            Node::If { then, els, .. } => has(then) || els.as_ref().is_some_and(|nodes| has(nodes)),
            Node::For { body, .. } => has(body),
            Node::Match { arms, .. } => arms.iter().any(|arm| has(&arm.body)),
            _ => false,
        })
    }
    doc.views.iter().any(|view| has(&view.body))
}

pub(super) fn try_launch(
    opts: &CliOptions,
    path: Option<&str>,
    source: &str,
    doc: &mui_syntax::ast::Document,
    cfg: &mui_runtime::WindowConfig,
    seed: Option<&native::State>,
) -> Result<Launch, String> {
    let pref = preference(
        opts.ui_backend.as_deref(),
        std::env::var("MOCIDA_UI_BACKEND").ok().as_deref(),
        opts.native_probe,
    )?;
    let pref = if requires_shadow_map_host(doc) {
        if pref == Backend::Sdl {
            return Err("directional shadow maps require the native Win32 D3D12 host; --ui-backend sdl is unsupported".into());
        }
        Backend::Native
    } else {
        pref
    };
    if pref == Backend::Sdl {
        return Ok(Launch::Sdl);
    }
    let path = path.map(Path::new);
    let mut pending = None;
    let mut stamp = path.and_then(modified);
    let mut poll = || {
        let Some(path) = path else {
            return false;
        };
        let Some(now) = modified(path) else {
            return false;
        };
        if stamp == Some(now) {
            return false;
        }
        let Ok(next) = fs::read_to_string(path) else {
            return false;
        };
        stamp = Some(now);
        if next == source {
            return false;
        }
        if let Err(message) = mui_runtime::validate_source(&next) {
            eprintln!("mui-dev: {message}; keeping the last good native form");
            return false;
        }
        let updated = mui_syntax::parse(&next);
        if !updated.errors.is_empty() || mui_runtime::entry_view(&updated).is_none() {
            eprintln!("mui-dev: invalid source; keeping the last good native form");
            return false;
        }
        let view = mui_runtime::entry_view(&updated).expect("checked entry");
        let cfg = mui_runtime::window_config(&updated, &view.name);
        // SAFETY: native hosts call this poll closure on their UI thread.
        if let Err(reason) =
            unsafe { native::check_reload(&updated, &cfg, path.parent(), pref == Backend::Auto) }
        {
            eprintln!("mui-dev: keeping the last good native form: {reason}");
            return false;
        }
        pending = Some(next);
        true
    };
    let mut ready = |name: &str| eprintln!("mui-dev: ui-backend={name}");
    let outcome = if let Some(reason) = sdl_only_reason(opts, path) {
        Outcome::Unsupported(reason)
    } else {
        let mut options = Options {
            base_dir: path.and_then(Path::parent),
            seed,
            hidden: std::env::var("MOCIDA_WINDOW_HIDDEN").as_deref() == Ok("1"),
            probe: opts.native_probe,
            on_ready: Some(&mut ready),
            on_poll: None,
            on_tick: None,
        };
        if path.is_some() && !opts.native_probe {
            options.on_poll = Some(&mut poll);
        }
        // SAFETY: run() is called synchronously and exclusively from main.
        unsafe { native::try_run(doc, cfg, options) }?
    };
    match outcome {
        Outcome::Unsupported(reason) if pref == Backend::Native => {
            Err(format!("native UI unavailable: {reason}"))
        }
        Outcome::Unsupported(reason) => {
            eprintln!("mui-dev: native UI skipped: {reason}");
            Ok(Launch::Sdl)
        }
        Outcome::Closed { events, .. } => {
            if opts.native_probe {
                eprintln!("mui-dev: native-probe ok events={events}");
            }
            Ok(Launch::Done)
        }
        Outcome::Reload(state) => pending
            .map(|next| Launch::Reload(next, state))
            .ok_or_else(|| "missing reload source".into()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn shadow_maps_have_no_legacy_fallback() {
        let doc = mui_syntax::parse(
            "view Test() { VStack() { Scene3D() { DirectionalLight(shadowMap:true) } } }",
        );
        assert!(doc.errors.is_empty());
        assert!(requires_shadow_map_host(&doc));
        let ordinary =
            mui_syntax::parse("view Test() { Scene3D() { DirectionalLight(castsShadow:true) } }");
        assert!(!requires_shadow_map_host(&ordinary));
    }

    #[test]
    fn cli_takes_precedence_and_probe_is_strict() {
        assert_eq!(preference(None, None, false), Ok(Backend::Auto));
        assert_eq!(preference(None, Some("native"), false), Ok(Backend::Native));
        assert_eq!(
            preference(Some("sdl"), Some("native"), false),
            Ok(Backend::Sdl)
        );
        assert_eq!(preference(None, None, true), Ok(Backend::Native));
        assert!(preference(Some("sdl"), None, true).is_err());
        assert!(preference(Some("unknown"), None, false).is_err());
    }
}
