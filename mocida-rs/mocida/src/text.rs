//! `UIText` wrapper.

use std::ffi::CString;

use mocida_sys as sys;

use crate::color::Color;
use crate::cursor::Cursor;
use crate::error::{Error, Result};
use crate::rect::Rectangle;
use crate::shadow::Shadow;
use crate::widget::Widget;

/// Font style flags (bitmask). Combine with `|`, e.g.
/// `FontStyle::BOLD | FontStyle::ITALIC`. Mirrors the C `FontStyle`
/// enum and applies to [`Text`], [`Button`](crate::button::Button),
/// text fields and text areas.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct FontStyle(i32);

impl FontStyle {
    /// No styling.
    pub const NORMAL: FontStyle = FontStyle(0);
    /// Bold weight.
    pub const BOLD: FontStyle = FontStyle(1 << 0);
    /// Italic / oblique.
    pub const ITALIC: FontStyle = FontStyle(1 << 1);
    /// Underline.
    pub const UNDERLINE: FontStyle = FontStyle(1 << 2);
    /// Strikethrough.
    pub const STRIKETHROUGH: FontStyle = FontStyle(1 << 3);

    /// Raw bitmask as passed to the C API.
    #[inline]
    pub const fn bits(self) -> i32 {
        self.0
    }

    /// Build a `FontStyle` from a raw bitmask (the inverse of [`bits`]). Bits
    /// outside the four known flags are masked off. Useful for callers that
    /// compute the style as an integer (e.g. MUI's style extraction).
    ///
    /// [`bits`]: FontStyle::bits
    #[inline]
    pub const fn from_bits(bits: i32) -> FontStyle {
        FontStyle(bits & 0b1111)
    }

    /// `true` if every flag in `other` is set.
    #[inline]
    pub const fn contains(self, other: FontStyle) -> bool {
        (self.0 & other.0) == other.0
    }
}

impl std::ops::BitOr for FontStyle {
    type Output = FontStyle;
    #[inline]
    fn bitor(self, rhs: FontStyle) -> FontStyle {
        FontStyle(self.0 | rhs.0)
    }
}

impl std::ops::BitOrAssign for FontStyle {
    #[inline]
    fn bitor_assign(&mut self, rhs: FontStyle) {
        self.0 |= rhs.0;
    }
}

/// Horizontal alignment of the glyph block within the widget bounds.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum TextHAlign {
    /// Align to the left edge.
    Left = 0,
    /// Center horizontally.
    Center = 1,
    /// Align to the right edge.
    Right = 2,
}

/// Vertical alignment of the glyph block within the widget bounds.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum TextVAlign {
    /// Align to the top edge.
    Top = 0,
    /// Center vertically.
    Center = 1,
    /// Align to the bottom edge.
    Bottom = 2,
}

/// Text wrap strategy.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum WrapMode {
    /// Single line; only explicit `\n` introduces breaks.
    None = 0,
    /// Wrap at word boundaries (spaces).
    Word = 1,
    /// Wrap at any character once the width is exceeded.
    Char = 2,
    /// Shrink-to-fit on a single line.
    Fit = 3,
    /// One line, cut with "…" where it stops fitting the width.
    Ellipsis = 4,
}

/// Styled text widget.
pub struct Text {
    ptr: *mut sys::UIText,
    moved: bool,
}

impl Text {
    /// Allocates a new text widget.
    pub fn new(text: &str, font_size: f32) -> Result<Self> {
        let c = CString::new(text)?;
        // UIText_Create takes `char*` (non-const), but only reads it to
        // copy the contents into its own heap buffer. Passing a borrowed
        // CString is safe; the C side strdup's immediately.
        let ptr = unsafe { sys::UIText_Create(c.as_ptr() as *mut _, font_size) };
        if ptr.is_null() {
            return Err(Error::Null("UIText_Create"));
        }
        Ok(Self { ptr, moved: false })
    }

    /// Replaces the displayed text. Invalidates the glyph texture cache.
    pub fn set_text(&mut self, text: &str) -> Result<&mut Self> {
        let c = CString::new(text)?;
        unsafe {
            sys::UIText_SetText(self.ptr, c.as_ptr() as *mut _);
        }
        Ok(self)
    }

    /// Sets the font family by file path (typically obtained via
    /// `UIGetFont("FontName")`).
    pub fn font_family(self, path: &str) -> Result<Self> {
        let c = CString::new(path)?;
        unsafe {
            sys::UIText_SetFontFamily(self.ptr, c.as_ptr() as *mut _);
        }
        Ok(self)
    }

    /// Sets the font size in points. Invalidates the cached glyph texture
    /// so it re-rasterizes — useful for responsive sizing against
    /// [`crate::Screen`].
    /// Extra pixels between glyphs. Negative tightens the run.
    pub fn letter_spacing(self, px: f32) -> Self {
        unsafe { sys::UIText_SetLetterSpacing(self.ptr, px); }
        self
    }

    /// Line box as a multiple of the font size. 0 restores the default.
    pub fn line_height(self, multiple: f32) -> Self {
        unsafe { sys::UIText_SetLineHeight(self.ptr, multiple); }
        self
    }

    pub fn font_size(self, size: f32) -> Self {
        unsafe {
            sys::UIText_SetFontSize(self.ptr, size);
        }
        self
    }

    /// Sets the glyph color.
    pub fn color(self, color: Color) -> Self {
        unsafe {
            sys::UIText_SetColor(self.ptr, color.into_raw());
        }
        self
    }

    /// Text drop shadow (maps to `UIText_SetShadow`).
    pub fn shadow(self, shadow: Shadow) -> Self {
        unsafe {
            sys::UIText_SetShadow(self.ptr, shadow.into_raw());
        }
        self
    }

    /// Outline the glyphs with a color and a width of up to four pixels.
    pub fn stroke(self, color: Color, width: f32) -> Self {
        unsafe { sys::UIText_SetStroke(self.ptr, color.into_raw(), width); }
        self
    }

    /// Fills the glyphs with a 2-stop linear gradient (`c1` → `c2`) instead of
    /// a flat color. `horizontal = false` → vertical (top → bottom); `true` →
    /// left → right.
    pub fn gradient(self, c1: Color, c2: Color, horizontal: bool) -> Self {
        unsafe {
            sys::UIText_SetGradient(self.ptr, c1.into_raw(), c2.into_raw(), horizontal as i32);
        }
        self
    }

    /// Linear gradient direction: 0 vertical, 1 horizontal,
    /// 2 top-left to bottom-right, 3 top-right to bottom-left.
    pub fn gradient_mode(self, c1: Color, c2: Color, mode: i32) -> Self {
        unsafe {
            sys::UIText_SetGradient(self.ptr, c1.into_raw(), c2.into_raw(), mode.clamp(0, 3));
        }
        self
    }

    /// Sets the outer margins (left, top, right, bottom).
    pub fn margins(self, left: f32, top: f32, right: f32, bottom: f32) -> Self {
        unsafe {
            sys::UIText_SetMargins(self.ptr, left, top, right, bottom);
        }
        self
    }

    /// Sets the inner padding (left, top, right, bottom).
    pub fn padding(self, left: f32, top: f32, right: f32, bottom: f32) -> Self {
        unsafe {
            sys::UIText_SetPadding(self.ptr, left, top, right, bottom);
        }
        self
    }

    /// Sets a fixed wrap width in pixels. `0` disables wrapping.
    pub fn wrap_width(self, width: i32) -> Self {
        unsafe {
            sys::UIText_SetWrapWidth(self.ptr, width);
        }
        self
    }

    /// Selects the wrap strategy.
    pub fn wrap_mode(self, mode: WrapMode) -> Self {
        unsafe {
            sys::UIText_SetWrapMode(self.ptr, sys::UIWrapMode(mode as _));
        }
        self
    }

    /// When `true`, wrap follows the widget's explicit width.
    pub fn wrap_to_bounds(self, enabled: bool) -> Self {
        unsafe {
            sys::UIText_SetWrapToBounds(self.ptr, enabled as i32);
        }
        self
    }

    /// Sets horizontal alignment within the widget bounds.
    pub fn h_align(self, align: TextHAlign) -> Self {
        unsafe {
            sys::UIText_SetHAlign(self.ptr, sys::UITextHAlign(align as _));
        }
        self
    }

    /// Sets vertical alignment within the widget bounds.
    pub fn v_align(self, align: TextVAlign) -> Self {
        unsafe {
            sys::UIText_SetVAlign(self.ptr, sys::UITextVAlign(align as _));
        }
        self
    }

    /// Enables interactive text selection.
    pub fn selectable(self, enabled: bool) -> Self {
        unsafe {
            sys::UIText_SetSelectable(self.ptr, enabled as i32);
        }
        self
    }

    /// Sets the font style bitmask (e.g. `FontStyle::BOLD | FontStyle::ITALIC`).
    pub fn font_style(self, style: FontStyle) -> Self {
        unsafe {
            sys::UIText_SetFontStyle(self.ptr, style.bits());
        }
        self
    }

    /// Overlays a background rectangle behind the glyphs. Ownership of
    /// `background` transfers to the text (freed alongside it).
    pub fn background(self, background: Rectangle) -> Self {
        unsafe {
            sys::UIText_SetBackground(self.ptr, background.into_raw());
        }
        self
    }

    /// Sets the highlight color used for selected text.
    pub fn selection_color(self, color: Color) -> Self {
        unsafe {
            sys::UIText_SetSelectionColor(self.ptr, color.into_raw());
        }
        self
    }

    /// Clears the current text selection.
    pub fn clear_selection(&mut self) {
        unsafe {
            sys::UIText_ClearSelection(self.ptr);
        }
    }

    /// Cursor shown while hovering (pairs well with [`Text::selectable`]).
    pub fn cursor(self, cursor: Cursor) -> Self {
        unsafe {
            sys::UIText_SetCursor(self.ptr, cursor.into_raw());
        }
        self
    }

    /// Drops the cached glyph texture, forcing a re-render next frame.
    pub fn destroy_texture(&mut self) {
        unsafe {
            sys::UIText_DestroyTexture(self.ptr);
        }
    }

    /// Borrow the raw `UIText*`. Stays valid as long as `self`
    /// (or, after [`Text::into_widget`], the owning widget tree)
    /// outlives the borrow.
    #[inline]
    pub fn as_ptr(&self) -> *mut sys::UIText {
        self.ptr
    }

    /// Lift the text into a [`Widget`] (auto-sized).
    pub fn into_widget(mut self) -> Result<Widget> {
        self.moved = true;
        unsafe { Widget::new(self.ptr as *mut _) }
    }

    /// Lift the text into a [`Widget`] with an explicit size.
    pub fn into_widget_sized(mut self, width: f32, height: f32) -> Result<Widget> {
        self.moved = true;
        unsafe { Widget::with_size(self.ptr as *mut _, width, height) }
    }
}

impl Drop for Text {
    fn drop(&mut self) {
        if !self.moved && !self.ptr.is_null() {
            unsafe {
                sys::UIText_Destroy(self.ptr);
            }
        }
    }
}

/// Mutate a [`Text`] payload after it has been moved into a
/// [`Widget`]. The wrapper consumes itself in
/// [`Text::into_widget`] / [`Text::into_widget_sized`], so once the
/// widget is parented you only have a raw `*mut UIText`. These
/// helpers keep the raw-pointer interactions in one place and apply
/// the texture-cache invalidations mocida requires.
pub mod by_ptr {
    use std::ffi::CString;

    use mocida_sys as sys;

    use crate::color::Color;
    use crate::error::Result;

    /// Replace the displayed text. `UIText_SetText` already
    /// invalidates the glyph cache, so the new text shows up on the
    /// next render.
    ///
    /// # Safety
    /// `ptr` must point to a live `UIText` (typically obtained from
    /// [`Text::as_ptr`](super::Text::as_ptr) before the wrapper was
    /// consumed by `into_widget`).
    pub unsafe fn set_text(ptr: *mut sys::UIText, text: &str) -> Result<()> {
        if ptr.is_null() {
            return Ok(());
        }
        let c = CString::new(text)?;
        unsafe { sys::UIText_SetText(ptr, c.as_ptr() as *mut _) };
        Ok(())
    }

    /// Replace the glyph color. The next render reflects the new
    /// color directly without rebuilding the cached glyph mask.
    ///
    /// # Safety
    /// Same contract as [`set_text`].
    pub unsafe fn set_color(ptr: *mut sys::UIText, color: Color) {
        if ptr.is_null() {
            return;
        }
        unsafe { sys::UIText_SetColor(ptr, color.into_raw()) };
    }
}

/// Loads the system font registry (mirrors `UISearchFonts`).
///
/// Call once on startup before resolving fonts via [`get_font`].
pub fn search_fonts() {
    unsafe { sys::UISearchFonts() };
}

/// CSS `@font-face`-style registration (mirrors `UIFont_Register`).
///
/// `src` is a filesystem / MEMFS path, a `mocida://` key or an `http(s)://` URL. When `family` is
/// empty, the family name embedded in the font file is used. Returns `true` on
/// success.
pub fn register_font(family: &str, src: &str) -> bool {
    let fam = match std::ffi::CString::new(family) {
        Ok(c) => c,
        Err(_) => return false,
    };
    let path = match std::ffi::CString::new(src) {
        Ok(c) => c,
        Err(_) => return false,
    };
    unsafe { sys::UIFont_Register(fam.as_ptr(), path.as_ptr()) != 0 }
}

/// Register a font from already-loaded bytes (mirrors `UIFont_RegisterData`).
pub fn register_font_data(family: &str, data: &[u8], ext: &str) -> bool {
    let fam = match std::ffi::CString::new(family) {
        Ok(c) => c,
        Err(_) => return false,
    };
    let e = match std::ffi::CString::new(ext) {
        Ok(c) => c,
        Err(_) => return false,
    };
    unsafe {
        sys::UIFont_RegisterData(
            fam.as_ptr(),
            data.as_ptr() as *const _,
            data.len(),
            e.as_ptr(),
        ) != 0
    }
}

/// Measures one line of `text` in logical points with the renderer's font
/// cache (`family` is a font path; `None` = the default font). `None` off
/// the main thread or when the font can't be opened.
pub fn measure(text: &str, size: f32, family: Option<&str>, style: FontStyle) -> Option<(f32, f32)> {
    let t = CString::new(text).ok()?;
    let fam = match family {
        Some(f) => Some(CString::new(f).ok()?),
        None => None,
    };
    let (mut w, mut h) = (0.0_f32, 0.0_f32);
    let ok = unsafe {
        sys::UIText_MeasureString(
            fam.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
            size,
            style.bits(),
            t.as_ptr(),
            &mut w,
            &mut h,
        )
    };
    (ok != 0).then_some((w, h))
}

/// Register a local, remote or mocida:// source under an explicit name.
/// Returns the renderer key for Text::font_family and measure.
pub fn load_font(family: &str, source: &str) -> std::io::Result<String> {
    use std::io::{Error, ErrorKind};
    let family = family.trim();
    if family.is_empty() || family.contains(',') || source.trim().is_empty() {
        return Err(Error::new(
            ErrorKind::InvalidInput,
            "expected one font family and a source",
        ));
    }
    if !register_font(family, source) {
        return Err(Error::new(
            ErrorKind::InvalidData,
            format!("could not load font {family}"),
        ));
    }
    get_font(family).ok_or_else(|| Error::new(ErrorKind::NotFound, family.to_owned()))
}

/// Resolve a single family or an ordered list such as "Display, Japanese".
/// The result is a renderer key. Missing families fall back to the system default.
pub fn get_font(family: &str) -> Option<String> {
    let c = CString::new(family).ok()?;
    let raw = unsafe { sys::UIGetFont(c.as_ptr()) };
    if raw.is_null() {
        return None;
    }
    // SAFETY: the C side returns a pointer into its internal font table
    // (not heap-allocated for this call), so we copy out.
    let s = unsafe { std::ffi::CStr::from_ptr(raw) };
    s.to_str().ok().map(|s| s.to_owned())
}
