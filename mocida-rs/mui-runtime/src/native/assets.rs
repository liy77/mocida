//! Path and typography checks for one native form. Files never become global
//! search paths, and the controls borrow immutable NUL-terminated strings.
use super::*;
use std::path::{Component, PathBuf};

/// Ask the selected OS decoder for the source-pixel dimensions of a local
/// PNG or JPEG. Native-disabled hosts and unsupported files return None.
pub fn image_dimensions(path: &Path) -> Option<(i32, i32)> {
    let path = CString::new(path.to_str()?).ok()?;
    let (mut w, mut h) = (0, 0);
    // SAFETY: the three distinct pointers are valid until this returns.
    (unsafe { ffi::UINative_ImageSize(path.as_ptr(), &mut w, &mut h) } == 1).then_some((w, h))
}

pub(super) fn literal(expr: &Expr) -> Result<String, String> {
    let mut expr = expr;
    if let ExprKind::Call { callee, args, .. } = &expr.kind {
        if is_format_call(callee) && args.len() == 1 {
            expr = &args[0];
        }
    }
    let ExprKind::Literal(Literal::Str(t)) = &expr.kind else {
        return Err("expected a literal asset name".into());
    };
    let mut out = String::new();
    for part in &t.parts {
        let StrPart::Lit(s) = part else {
            return Err("dynamic assets require SDL".into());
        };
        out.push_str(s);
    }
    if out.trim().is_empty() || out.contains(['\r', '\n', '\0']) {
        return Err("empty or invalid asset name".into());
    }
    Ok(out)
}

pub(super) fn value(el: &Element, keys: &[&str], mut arg: Option<String>) -> Result<Option<String>, String> {
    for key in keys {
        if let Some(prop) = find_prop(el, key) {
            let PropValue::Expr(expr) = &prop.value else {
                return Err(format!("{}: {key} must be a literal", el.name));
            };
            if arg.replace(literal(expr)?).is_some() {
                return Err(format!("{}: specify only one {}", el.name, keys[0]));
            }
        }
    }
    Ok(arg)
}

#[derive(Default)]
pub(super) struct Assets {
    root: Option<PathBuf>,
    pub(super) fonts: Vec<ffi::UINativeFont>,
    strings: Vec<CString>,
    font_paths: Vec<String>,
    image_paths: Vec<(usize, String)>,
    icon_paths: Vec<(usize, String)>,
    video_path: Option<(usize, String)>,
}

impl Assets {
    pub(super) fn new(doc: &Document, base: Option<&Path>) -> Result<Self, String> {
        let mut assets = Assets {
            root: base.map(|p| {
                if p.as_os_str().is_empty() {
                    PathBuf::from(".")
                } else {
                    p.to_owned()
                }
            }),
            ..Self::default()
        };
        let Some(app) = &doc.app else {
            return Ok(assets);
        };
        if app.fonts.len() > 16 {
            return Err("at most 16 native font faces per form".into());
        }
        let mut seen = HashSet::new();
        for face in &app.fonts {
            if face.family.trim().is_empty()
                || face.family.contains(['\r', '\n', '\0'])
                || !seen.insert(&face.family)
            {
                return Err("FontFace needs a unique nonempty alias".into());
            }
            Self::supported(&face.src, &["ttf", "otf"])?;
            assets.font_paths.push(face.src.clone());
            let family = assets.store(&face.family)?;
            let path = std::ptr::null();
            assets.fonts.push(ffi::UINativeFont { family, path });
        }
        Ok(assets)
    }

    // Moving CString handles within this Vec does not move their buffers.
    fn store(&mut self, s: &str) -> Result<*const c_char, String> {
        let s = CString::new(s).map_err(|_| "NUL in asset")?;
        let ptr = s.as_ptr();
        self.strings.push(s);
        Ok(ptr)
    }

    fn supported(src: &str, extensions: &[&str]) -> Result<(), String> {
        let rel = Path::new(src);
        if src.contains([':', '\0', '\r', '\n'])
            || src.starts_with(['/', '\\'])
            || rel
                .components()
                .any(|part| !matches!(part, Component::Normal(_) | Component::CurDir))
            || !rel
                .extension()
                .and_then(|e| e.to_str())
                .is_some_and(|ext| extensions.iter().any(|e| ext.eq_ignore_ascii_case(e)))
        {
            return Err(format!(
                "expected a local, document-relative {} asset",
                extensions.join("/")
            ));
        }
        Ok(())
    }

    #[cfg(feature = "native-scene3d")]
    pub(super) fn resolve_scene_asset(
        &self,
        src: &str,
        format: &str,
        limit: u64,
    ) -> Result<PathBuf, String> {
        Self::supported(src, &[format])?;
        let dir = self
            .root
            .as_ref()
            .ok_or("scene assets require a document directory")?;
        let base = dir
            .canonicalize()
            .map_err(|_| "cannot open document directory")?;
        Self::resolve(&base, src, limit)
    }

    fn resolve(base: &Path, src: &str, limit: u64) -> Result<PathBuf, String> {
        let file = base
            .join(src)
            .canonicalize()
            .map_err(|_| format!("missing native asset: {src}"))?;
        if !file.starts_with(base) {
            return Err("asset escapes the document directory".into());
        }
        let meta = file
            .metadata()
            .map_err(|_| format!("cannot read native asset: {src}"))?;
        if !meta.is_file() || !(1..=limit).contains(&meta.len()) {
            return Err(format!("empty, oversized or non-file asset: {src}"));
        }
        Ok(file)
    }

    pub(super) fn image(
        &mut self,
        el: &Element,
        c: &mut ffi::UINativeControl,
        index: usize,
    ) -> Result<(), String> {
        let src = value(
            el,
            &["source", "src"],
            el.positional.as_ref().map(literal).transpose()?,
        )?
        .ok_or("missing image source")?;
        c.imageFit = match style::enum_member(el, "fillMode").as_deref() {
            None if find_prop(el, "fillMode").is_none() => ffi::UI_NATIVE_FIT_INTRINSIC,
            Some("none") => ffi::UI_NATIVE_FIT_INTRINSIC,
            Some("center") => ffi::UI_NATIVE_FIT_CENTER,
            Some("fit") => ffi::UI_NATIVE_FIT_CONTAIN,
            Some("cover") => ffi::UI_NATIVE_FIT_COVER,
            Some("stretch" | "scale") => ffi::UI_NATIVE_FIT_STRETCH,
            _ => return Err("unsupported native image fillMode".into()),
        }
        .0 as i32;
        Self::supported(&src, &["png", "jpg", "jpeg"])?;
        self.image_paths.push((index, src));
        Ok(())
    }

    pub(super) fn icon<'a>(
        &mut self,
        el: &'a Element,
        c: &mut ffi::UINativeControl,
        index: usize,
        size: i32,
    ) -> Result<Option<&'a Expr>, String> {
        only(el, &["width", "height", "size", "name", "source", "src", "tint", "color",
            "fallback", "image", "glyph", "fontFamily", "font", "antialiasing", "radius"])?;
        if find_prop(el, "tint").is_some() && find_prop(el, "color").is_some() {
            return Err("Icon: specify the tint only once".into());
        }
        let tint_key = if find_prop(el, "color").is_some() { "color" } else { "tint" };
        let tint = if find_prop(el, tint_key).is_some() {
            let rgb = style::color_prop(el, tint_key).ok_or("Icon requires literal tint")?;
            u32::from_be_bytes([rgb.a, rgb.r, rgb.g, rgb.b])
        } else { 0xffffffff };
        let name = value(el, &["name", "source", "src"], el.positional.as_ref().map(literal).transpose()?)?;
        let fallback = value(el, &["fallback", "image"], None)?;
        if let Some(glyph) = find_prop(el, "glyph") {
            let PropValue::Expr(expr) = &glyph.value else { return Err("Icon requires a literal glyph".into()) };
            let _ = literal(expr)?;
            if name.is_some() || fallback.is_some() || find_prop(el, "radius").is_some() ||
                find_prop(el, "antialiasing").is_some() || tint >> 24 != 255 {
                return Err("native glyph Icon needs an opaque tint, without raster or symbol options".into());
            }
            c.fontSize = size;
            c.textColor = tint;
            let family = value(el, &["fontFamily", "font"], None)?
                .unwrap_or_else(|| if cfg!(target_os = "macos") { "system".into() } else { "sans-serif".into() });
            c.fontFamily = self.store(&family)?;
            return Ok(Some(expr));
        }
        if find_prop(el, "fontFamily").is_some() || find_prop(el, "font").is_some() {
            return Err("native Icon fonts require a literal glyph".into());
        }
        let mut src = name.ok_or("missing Icon source")?;
        let explicit = src.strip_prefix("sf://").or_else(|| src.strip_prefix("symbol://"));
        let symbol = explicit.unwrap_or(&src);
        let stock = !symbol.starts_with('.') && !symbol.is_empty() && symbol.len() <= 128 &&
            symbol.bytes().all(|c| c.is_ascii_alphanumeric() || b"._-".contains(&c)) &&
            (explicit.is_some() || !Path::new(symbol).extension().and_then(|s| s.to_str()).is_some_and(|s|
                ["png", "jpg", "jpeg", "svg", "gif", "webp", "bmp", "ico"].iter().any(|ext| s.eq_ignore_ascii_case(ext))));
        c.minimum = metric(el, "radius", 0, 0, 512)?;
        c.maximum = match find_prop(el, "antialiasing") {
            Some(_) => i32::from(!style::bool_prop(el, "antialiasing").ok_or("Icon antialiasing requires a literal bool")?),
            None => 0,
        };
        c.imageFit = ffi::UI_NATIVE_FIT_CONTAIN.0 as i32;
        // SDL uses a white identity tint for a transparent raster tint.
        c.textColor = if tint >> 24 == 0 { 0xffffffff } else { tint };
        if stock && cfg!(target_os = "macos") {
            c.value = 1;
            c.assetPath = self.store(symbol)?;
            return Ok(None);
        }
        if stock {
            src = if let Some(fallback) = fallback { fallback } else {
                let safe = CString::new(symbol).map_err(|_| "NUL in Icon symbol")?;
                // SAFETY: simple symbol string; output is null or static UTF-8.
                let key = unsafe { ffi::UINative_IconFallbackKey(safe.as_ptr()) };
                if key.is_null() { format!("mocida://icons/{symbol}.png") }
                else {
                    let key = unsafe { CStr::from_ptr(key) }.to_str().map_err(|_| "bad Icon fallback key")?;
                    format!("mocida://{key}")
                }
            };
        }
        Self::supported(src.strip_prefix("mocida://").unwrap_or(&src), &["png", "jpg", "jpeg"])?;
        self.icon_paths.push((index, src));
        Ok(None)
    }

    pub(super) fn video(
        &mut self,
        el: &Element,
        c: &mut ffi::UINativeControl,
        index: usize,
    ) -> Result<(), String> {
        only(el, &["width", "height", "src", "source", "fillMode", "autoplay",
            "repeat", "loop", "muted", "volume", "radius"])?;
        if self.video_path.is_some() {
            return Err("native forms support one Video".into());
        }
        let src = value(el, &["source", "src"], el.positional.as_ref().map(literal).transpose()?)?
            .ok_or("missing video source")?;
        Self::supported(&src, &["mp4", "m4v", "mov", "webm", "mkv", "ogv"])?;
        c.imageFit = match style::enum_member(el, "fillMode").as_deref() {
            None if find_prop(el, "fillMode").is_none() => ffi::UI_NATIVE_FIT_CONTAIN,
            Some("fit") => ffi::UI_NATIVE_FIT_CONTAIN,
            Some("cover") => ffi::UI_NATIVE_FIT_COVER,
            Some("stretch" | "scale") => ffi::UI_NATIVE_FIT_STRETCH,
            _ => return Err("Video: native fillMode requires fit, cover or stretch".into()),
        }.0 as i32;
        let boolean = |name| {
            if find_prop(el, name).is_none() { return Ok(false); }
            style::bool_prop(el, name).ok_or_else(|| format!("Video: {name} requires a literal bool"))
        };
        if find_prop(el, "repeat").is_some() && find_prop(el, "loop").is_some() {
            return Err("Video: specify repeat only once".into());
        }
        let number = |name, default, max| {
            if find_prop(el, name).is_none() { return Ok(default); }
            style::f32_prop(el, name).filter(|n| (0.0..=max).contains(n))
                .ok_or_else(|| format!("Video: {name} must be a fixed number in 0..={max}"))
        };
        for (enabled, flag) in [
            (boolean("autoplay")?, ffi::UI_NATIVE_VIDEO_AUTOPLAY),
            (boolean("repeat")? || boolean("loop")?, ffi::UI_NATIVE_VIDEO_REPEAT),
            (boolean("muted")?, ffi::UI_NATIVE_VIDEO_MUTED),
        ] {
            if enabled { c.value |= flag.0 as i32; }
        }
        c.minimum = number("radius", 0.0, 512.0)?.round() as i32;
        c.maximum = (number("volume", 1.0, 1.0)? * 1000.0).round() as i32;
        self.video_path = Some((index, src));
        Ok(())
    }

    // Separate format/shape checks from filesystem and decoder errors.
    // Unsupported trees can go to SDL without touching any assets. Once
    // eligible, a failed read during hot reload leaves the old form intact.
    pub(super) fn load(&mut self, controls: &mut [ffi::UINativeControl]) -> Result<(), String> {
        if self.font_paths.is_empty() && self.image_paths.is_empty() &&
            self.icon_paths.is_empty() && self.video_path.is_none() {
            return Ok(());
        }
        let base = self
            .root
            .as_ref()
            .ok_or("native assets need a document directory")?
            .canonicalize()
            .map_err(|_| "cannot open document directory")?;
        for (i, src) in std::mem::take(&mut self.font_paths).into_iter().enumerate() {
            let path = Self::resolve(&base, &src, 16 << 20)?;
            self.fonts[i].path = self.store(path.to_str().ok_or("non-UTF8 font path")?)?;
        }
        if let Some((i, src)) = self.video_path.take() {
            // This constant C capability check does not open any files or OS windows.
            if unsafe { ffi::UINative_VideoAvailable() } == 0 {
                return Err("native Video was not built for this host".into());
            }
            let file = Self::resolve(&base, &src, 256 << 20)?;
            controls[i].assetPath = self.store(file.to_str().ok_or("non-UTF8 video path")?)?;
        }
        let mut images = HashMap::new();
        let mut pixels = 0_i64;
        let paths = std::mem::take(&mut self.image_paths).into_iter().map(|(i, src)| (i, src, false))
            .chain(std::mem::take(&mut self.icon_paths).into_iter().map(|(i, src)| (i, src, true)));
        for (i, src, icon) in paths {
            let path = if let Some(key) = src.strip_prefix("mocida://") {
                // Same local fallback order as the bundle convention, without
                // an SDL registry, external sources or a process cwd change.
                if base.join(key).symlink_metadata().is_ok() {
                    Self::resolve(&base, key, 64 << 20)?
                } else {
                    Self::resolve(&base, &format!("assets/{key}"), 64 << 20)?
                }
            } else { Self::resolve(&base, &src, 64 << 20)? };
            let c = &mut controls[i];
            let (p, w, h) = if let Some(&(p, w, h)) = images.get(&path) { (p, w, h) }
            else {
                let (w, h) = image_dimensions(&path)
                    .ok_or_else(|| format!("unsupported or oversized PNG/JPEG: {src}"))?;
                pixels += i64::from(w) * i64::from(h);
                if pixels > 33_554_432 {
                    return Err("native form exceeds decoded image budget".into());
                }
                let p = self.store(path.to_str().ok_or("non-UTF8 image path")?)?;
                images.insert(path, (p, w, h));
                (p, w, h)
            };
            if icon && (w > 512 || h > 512) { return Err("native Icon source exceeds 512×512 pixels".into()); }
            c.assetPath = p;
        }
        Ok(())
    }

    pub(super) fn typography(
        &mut self,
        el: &Element,
        c: &mut ffi::UINativeControl,
        default: i32,
    ) -> Result<(), String> {
        if find_prop(el, "size").is_some() && find_prop(el, "fontSize").is_some() {
            return Err("duplicate font size".into());
        }
        let size = if find_prop(el, "size").is_some() {
            "size"
        } else {
            "fontSize"
        };
        c.fontSize = metric(el, size, default, 1, 512)?;
        if let Some(name) = value(el, &["font", "fontFamily"], None)? {
            c.fontFamily = self.store(&name)?;
        }
        for name in ["bold", "italic"] {
            if find_prop(el, name).is_some() && style::bool_prop(el, name).is_none() {
                return Err(format!("expected literal {name}"));
            }
        }
        if find_prop(el, "weight").is_some()
            && !matches!(
                style::enum_member(el, "weight").as_deref(),
                Some("bold" | "normal" | "regular")
            )
        {
            return Err("unsupported text weight".into());
        }
        if find_prop(el, "fontStyle").is_some()
            && !matches!(
                style::enum_member(el, "fontStyle").as_deref(),
                Some("bold" | "normal" | "italic" | "oblique")
            )
        {
            return Err("unsupported native fontStyle".into());
        }
        let bits = style::font_style_bits(el);
        c.bold = i32::from(bits & style::FONT_BOLD != 0);
        c.italic = i32::from(bits & style::FONT_ITALIC != 0);
        if find_prop(el, "color").is_some() {
            let rgb = style::color_prop(el, "color")
                .filter(|c| c.a == 255)
                .ok_or("expected opaque text color")?;
            c.textColor = u32::from_be_bytes([255, rgb.r, rgb.g, rgb.b]);
        }
        Ok(())
    }
}
