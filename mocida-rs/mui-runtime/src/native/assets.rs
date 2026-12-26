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

// Same precedence as build_icon: a single authored dimension makes a square.
pub(super) fn icon_size(el: &Element) -> Result<i32, String> {
    for key in ["size", "width", "height"] {
        if find_prop(el, key).is_some() {
            return metric(el, key, 18, 1, 32767);
        }
    }
    Ok(18)
}

fn literal(expr: &Expr) -> Result<String, String> {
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

fn value(el: &Element, keys: &[&str], mut arg: Option<String>) -> Result<Option<String>, String> {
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
    pub(super) root: Option<PathBuf>,
    pub(super) browser: bool,
    pub(super) fonts: Vec<ffi::UINativeFont>,
    strings: Vec<CString>,
    font_paths: Vec<String>,
    image_paths: Vec<(usize, String)>,
    video_path: Option<(usize, String)>,
}

impl Assets {
    pub(super) fn new(doc: &Document, base: Option<&Path>, browser: bool) -> Result<Self, String> {
        let mut assets = Assets {
            browser,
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
    pub(super) fn placeholder(&mut self, el: &Element) -> Result<*const c_char, String> {
        match value(el, &["placeholder"], None)? {
            Some(text) => self.store(&text),
            None => Ok(std::ptr::null()),
        }
    }

    pub(super) fn store(&mut self, s: &str) -> Result<*const c_char, String> {
        let s = CString::new(s).map_err(|_| "NUL in asset")?;
        let ptr = s.as_ptr();
        self.strings.push(s);
        Ok(ptr)
    }

    pub(super) fn supported(src: &str, extensions: &[&str]) -> Result<(), String> {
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

    #[cfg(any(feature = "native-scene3d", feature = "webgpu"))]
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

    pub(super) fn resolve_image(&self, src: &str) -> Result<PathBuf, String> {
        Self::supported(src, &["png"])?;
        let base = self
            .root
            .as_ref()
            .ok_or("native assets need a document directory")?
            .canonicalize()
            .map_err(|_| "cannot open document directory")?;
        Self::resolve(&base, src, 64 << 20)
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

    pub(super) fn glyph(
        &mut self,
        el: &Element,
        glyph: &Expr,
        c: &mut ffi::UINativeControl,
        size: i32,
    ) -> Result<(), String> {
        only(el, &["width", "height", "size", "glyph", "font", "fontFamily", "tint", "color"])?;
        if el.positional.is_some() || literal(glyph)?.chars().count() != 1 || size > 512 {
            return Err("native Icon needs one literal glyph and size up to 512".into());
        }
        self.typography(el, c, size)?;
        if find_prop(el, "tint").is_some() {
            if c.textColor != 0 {
                return Err("specify only one Icon tint or color".into());
            }
            let tint = style::color_prop(el, "tint")
                .filter(|c| c.a == 255)
                .ok_or("native Icon requires a static opaque tint")?;
            c.textColor = u32::from_be_bytes([255, tint.r, tint.g, tint.b]);
        } else if c.textColor == 0 {
            c.textColor = 0xffffffff;
        }
        Ok(())
    }

    pub(super) fn image(
        &mut self,
        el: &Element,
        c: &mut ffi::UINativeControl,
        index: usize,
    ) -> Result<(), String> {
        let src = value(
            el,
            &["source", "src", "name"],
            el.positional.as_ref().map(literal).transpose()?,
        )?
        .ok_or("missing image source")?;
        c.imageFit = match style::enum_member(el, "fillMode").as_deref() {
            None if el.name == "Icon" => ffi::UI_NATIVE_FIT_CONTAIN,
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

    pub(super) fn video(
        &mut self,
        el: &Element,
        c: &mut ffi::UINativeControl,
        index: usize,
    ) -> Result<(), String> {
        only(el, &["width", "height", "src", "source", "fillMode", "autoplay",
            "repeat", "loop", "muted", "controls", "volume", "radius"])?;
        if self.video_path.is_some() {
            return Err("native forms support one Video".into());
        }
        let src = value(el, &["source", "src"], el.positional.as_ref().map(literal).transpose()?)?
            .ok_or("missing video source")?;
        Self::supported(&src, &["mp4", "m4v", "mov", "webm", "mkv", "ogv", "m4a", "mp3", "wav"])?;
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
            (boolean("controls")?, ffi::UI_NATIVE_VIDEO_CONTROLS),
        ] {
            if enabled { c.value |= flag.0 as i32; }
        }
        c.minimum = number("radius", 0.0, 512.0)?.round() as i32;
        c.maximum = (number("volume", 1.0, 1.0)? * 1000.0).round() as i32;
        self.video_path = Some((index, src));
        Ok(())
    }

    // Web assets stay relative to the served document. The browser handles
    // decoding. Nothing is resolved against the Emscripten virtual filesystem.
    #[cfg(feature = "webgpu")]
    pub(super) fn browser_paths(&mut self, controls: &mut [ffi::UINativeControl]) -> Result<(), String> {
        for (i, path) in std::mem::take(&mut self.font_paths).into_iter().enumerate() {
            self.fonts[i].path = self.store(&path)?;
        }
        let paths = std::mem::take(&mut self.image_paths);
        for (index, path) in paths.into_iter().chain(self.video_path.take()) {
            if path.contains(['%', '?', '#', '\\']) {
                return Err("web media needs a simple relative asset path".into());
            }
            controls[index].assetPath = self.store(&path)?;
        }
        Ok(())
    }

    // Separate format/shape checks from filesystem and decoder errors.
    // Unsupported trees can go to SDL without touching any assets. Once
    // eligible, a failed read during hot reload leaves the old form intact.
    pub(super) fn load(&mut self, controls: &mut [ffi::UINativeControl]) -> Result<(), String> {
        if self.font_paths.is_empty() && self.image_paths.is_empty() && self.video_path.is_none() {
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
        for (i, src) in std::mem::take(&mut self.image_paths) {
            let path = Self::resolve(&base, &src, 64 << 20)?;
            let c = &mut controls[i];
            if let Some(p) = images.get(&path) {
                c.assetPath = *p;
            } else {
                let (w, h) = image_dimensions(&path)
                    .ok_or_else(|| format!("unsupported or oversized PNG/JPEG: {src}"))?;
                pixels += i64::from(w) * i64::from(h);
                if pixels > 33_554_432 {
                    return Err("native form exceeds decoded image budget".into());
                }
                c.assetPath = self.store(path.to_str().ok_or("non-UTF8 image path")?)?;
                images.insert(path, c.assetPath);
            }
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
