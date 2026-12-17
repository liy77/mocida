//! `UIGlass` — region backdrop container (Acrylic / Liquid Glass / Vibrancy /
//! KDE blur), plus the [`BackdropMaterial`] family shared with the window-level
//! backdrop ([`Window::set_backdrop`](crate::window::Window::set_backdrop)).

use std::ffi::{CStr, CString};

use mocida_sys as sys;

use crate::color::Color;
use crate::error::{Error, Result};
use crate::widget::Widget;

/// Backdrop material family. Mirrors the C `UIBackdropMaterial` enum 1:1.
///
/// `Mica` / `MicaAlt` / `KdeBlurWindow` are *window-wide* (use them with
/// [`Window::set_backdrop`](crate::window::Window::set_backdrop)); the rest are
/// *region* materials usable on a [`Glass`] widget.
///
/// Passing a material that the current platform does not support results in a
/// **silent no-op** — the C layer ignores unsupported variants at runtime. Use
/// [`Auto`](Self::Auto) to let mocida pick the best available effect, or check
/// `cfg!(target_os = …)` before passing a platform-specific variant.
///
/// # Platform availability
///
/// Liquid surfaces below refer to in-app `Glass` elements. Platform-specific
/// window compositor support is separate from their portable material recipe.
///
/// | Material | Windows | macOS | Linux |
/// |---|:---:|:---:|:---:|
/// | `None` / `Auto` | ✓ | ✓ | ✓ |
/// | `Mica`, `MicaAlt` | Win 11+ | — | — |
/// | `Acrylic`, `AcrylicLegacy` | Win 10+ | — | — |
/// | `LiquidGlass`, `LiquidMetal` | yes | yes | yes |
/// | `Vibrancy*` | — | ✓ | — |
/// | `KdeBlurWindow`, `KdeBlurRegion` | — | — | KWin |
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum BackdropMaterial {
    /// No effect.
    None = 0,
    /// Platform default, resolved at runtime (`Mica` on Win11, `LiquidGlass` on
    /// macOS 26+, `KdeBlurWindow` on KWin, `None` elsewhere).
    Auto = 1,
    /// Windows 11 Mica — translucent tinted blur drawing from the desktop
    /// wallpaper. Window-wide; use with [`Window::set_backdrop`](crate::window::Window::set_backdrop).
    Mica = 2,
    /// Windows 11 Mica Alt — stronger tint variant of Mica. Window-wide.
    MicaAlt = 3,
    /// KWin whole-window blur (Linux/KDE). Window-wide.
    KdeBlurWindow = 4,
    /// Windows 11 Acrylic — frosted-glass blur of content behind the window.
    Acrylic = 5,
    /// Windows 10 acrylic blur-behind (legacy API, less smooth than Win11 Acrylic).
    AcrylicLegacy = 6,
    /// Portable in-app glass with optional blur, refraction and light grain.
    /// A platform's window compositor is separate from this region effect.
    LiquidGlass = 7,
    /// macOS sidebar vibrancy (`NSVisualEffectMaterialSidebar`).
    VibrancySidebar = 8,
    /// macOS header / title-bar vibrancy (`NSVisualEffectMaterialHeaderView`).
    VibrancyHeader = 9,
    /// macOS menu vibrancy (`NSVisualEffectMaterialMenu`).
    VibrancyMenu = 10,
    /// macOS popover vibrancy (`NSVisualEffectMaterialPopover`).
    VibrancyPopover = 11,
    /// macOS HUD panel vibrancy (`NSVisualEffectMaterialHUDWindow`).
    VibrancyHud = 12,
    /// KWin per-region blur (Linux/KDE). Use on a [`Glass`] widget.
    KdeBlurRegion = 13,
    /// Portable curved alloy with studio reflections. No backdrop capture.
    LiquidMetal = 14,
    /// Portable authored-background vibrancy; no OS compositor required.
    PortableVibrancy = 15,
}

impl BackdropMaterial {
    /// Parse an `effect:` or `method:` string ("mica", "acrylic", "liquid",
    /// "vibrancy-sidebar", "kde-region", "method:liquid", …) using the C
    /// resolver, so the mapping stays single-sourced. Unknown / empty →
    /// [`Auto`](Self::Auto).
    ///
    /// `method:` is sugar for the macOS 26+ / iOS 26+ Liquid Glass material —
    /// the same enum as `effect: liquid` / `effect: liquid-glass`, kept as
    /// a separate alias so .mui authors can write
    /// `Glass { method: "liquid", … }` and still use `effect:` for the
    /// broader material picker.
    pub fn from_effect(effect: &str) -> Self {
        let c = match CString::new(effect) {
            Ok(c) => c,
            Err(_) => return BackdropMaterial::Auto,
        };
        let raw = unsafe { sys::UIBackdrop_FromString(c.as_ptr()) };
        #[allow(clippy::unnecessary_cast)]
        Self::from_raw(raw.0 as u32)
    }

    /// 1:1 from the raw enum value (out-of-range → [`Auto`](Self::Auto)).
    pub fn from_raw(v: u32) -> Self {
        match v {
            0 => Self::None,
            1 => Self::Auto,
            2 => Self::Mica,
            3 => Self::MicaAlt,
            4 => Self::KdeBlurWindow,
            5 => Self::Acrylic,
            6 => Self::AcrylicLegacy,
            7 => Self::LiquidGlass,
            8 => Self::VibrancySidebar,
            9 => Self::VibrancyHeader,
            10 => Self::VibrancyMenu,
            11 => Self::VibrancyPopover,
            12 => Self::VibrancyHud,
            13 => Self::KdeBlurRegion,
            14 => Self::LiquidMetal,
            15 => Self::PortableVibrancy,
            _ => Self::Auto,
        }
    }

    #[inline]
    pub(crate) fn raw(self) -> sys::UIBackdropMaterial {
        sys::UIBackdropMaterial(self as _)
    }

    /// True for window-wide materials (Mica / Mica Alt / KDE blur-window).
    pub fn is_window_wide(self) -> bool {
        matches!(self, Self::Mica | Self::MicaAlt | Self::KdeBlurWindow)
    }
}

/// Optical preset for the portable Liquid Metal surface.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MetalPreset {
    /// Neutral chrome with a bright studio reflection.
    Chrome,
    /// Warm yellow gold.
    Gold,
    /// Cool blue-gray gunmetal.
    Gunmetal,
    /// Warm rose-toned alloy.
    Rose,
}

impl MetalPreset {
    /// Parse one of the four named presets, ignoring case and outer whitespace.
    pub fn from_name(name: &str) -> Option<Self> {
        let name = name.trim();
        [
            ("chrome", Self::Chrome),
            ("gold", Self::Gold),
            ("gunmetal", Self::Gunmetal),
            ("rose", Self::Rose),
        ]
        .into_iter()
        .find_map(|(label, preset)| name.eq_ignore_ascii_case(label).then_some(preset))
    }

    fn as_cstr(self) -> &'static CStr {
        match self {
            Self::Chrome => c"chrome",
            Self::Gold => c"gold",
            Self::Gunmetal => c"gunmetal",
            Self::Rose => c"rose",
        }
    }
}

/// Material thickness preset (mirrors `UIGlassThickness`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum GlassThickness {
    /// Thin material.
    Thin = 0,
    /// Default material.
    Regular = 1,
    /// Thick material.
    Thick = 2,
}

/// AppKit vibrancy state (mirrors `UIVibrancyState`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum VibrancyState {
    /// Active appearance.
    Active = 0,
    /// Inactive appearance.
    Inactive = 1,
    /// Pressed appearance.
    Pressed = 2,
}

/// Region-backdrop container. Lays children like a vertical [`Stack`](crate::Stack)
/// while drawing a glass background (native OS effect where available, in-app
/// tint otherwise).
pub struct Glass {
    ptr: *mut sys::UIGlass,
    moved: bool,
}

impl Glass {
    /// Creates a glass container with the given material.
    pub fn new(material: BackdropMaterial) -> Result<Self> {
        let ptr = unsafe { sys::UIGlass_Create(material.raw()) };
        if ptr.is_null() {
            return Err(Error::Null("UIGlass_Create"));
        }
        Ok(Self { ptr, moved: false })
    }

    /// Follow local pointer motion and captured left-button drags with portable lighting.
    pub fn pointer_light(self, enabled: bool) -> Self {
        unsafe { sys::UIGlass_SetPointerLight(self.ptr, i32::from(enabled)) };
        self
    }

    /// Corner radius of the glass fill.
    pub fn radius(self, radius: f32) -> Self {
        unsafe { sys::UIGlass_SetRadius(self.ptr, radius) };
        self
    }

    /// Choose the optics and default tint for a Liquid Metal surface.
    /// Has no effect on other materials. A subsequent tint call overrides
    /// the color without replacing the preset's optical parameters.
    pub fn metal_preset(self, preset: MetalPreset) -> Self {
        unsafe { sys::UIGlass_SetMetalPreset(self.ptr, preset.as_cstr().as_ptr()) };
        self
    }

    /// Overlay tint color.
    pub fn tint(self, color: Color) -> Self {
        unsafe { sys::UIGlass_SetTint(self.ptr, color.into_raw()) };
        self
    }

    /// Tint strength, `0.0..=1.0`.
    pub fn tint_opacity(self, opacity: f32) -> Self {
        unsafe { sys::UIGlass_SetTintOpacity(self.ptr, opacity) };
        self
    }

    /// Material thickness preset.
    pub fn thickness(self, thickness: GlassThickness) -> Self {
        unsafe { sys::UIGlass_SetThickness(self.ptr, sys::UIGlassThickness(thickness as _)) };
        self
    }

    /// Backdrop blur radius in pixels (ignored by materials that lack a blur knob).
    pub fn blur(self, px: f32) -> Self {
        unsafe { sys::UIGlass_SetBlur(self.ptr, px) };
        self
    }

    /// Liquid Glass refraction, `0.0..=1.0` (ignored by other materials).
    pub fn refraction(self, refraction: f32) -> Self {
        unsafe { sys::UIGlass_SetRefraction(self.ptr, refraction) };
        self
    }

    /// Acrylic / HUD grain, `0.0..=1.0` (ignored by other materials).
    pub fn noise(self, noise: f32) -> Self {
        unsafe { sys::UIGlass_SetNoise(self.ptr, noise) };
        self
    }

    /// AppKit vibrancy state (ignored by non-vibrancy materials).
    pub fn vibrancy_state(self, state: VibrancyState) -> Self {
        unsafe { sys::UIGlass_SetVibrancyState(self.ptr, sys::UIVibrancyState(state as _)) };
        self
    }

    /// Lay children left-to-right (`true`) instead of top-to-bottom.
    pub fn horizontal(self, horizontal: bool) -> Self {
        unsafe { sys::UIGlass_SetOrientation(self.ptr, horizontal as i32) };
        self
    }

    /// Gap between consecutive items.
    pub fn spacing(self, spacing: f32) -> Self {
        unsafe { sys::UIGlass_SetSpacing(self.ptr, spacing) };
        self
    }

    /// Cross-axis alignment (0 start, 1 center, 2 end).
    pub fn align(self, align: i32) -> Self {
        unsafe { sys::UIGlass_SetAlign(self.ptr, align) };
        self
    }

    /// Main-axis distribution (0 start, 1 center, 2 end, 3 between).
    pub fn justify(self, justify: i32) -> Self {
        unsafe { sys::UIGlass_SetJustify(self.ptr, justify) };
        self
    }

    /// Inner padding (left, top, right, bottom).
    pub fn padding(self, left: f32, top: f32, right: f32, bottom: f32) -> Self {
        unsafe { sys::UIGlass_SetPadding(self.ptr, left, top, right, bottom) };
        self
    }

    /// Absolute-position children instead of flowing them.
    pub fn free_layout(self, enabled: bool) -> Self {
        unsafe { sys::UIGlass_SetFreeLayout(self.ptr, enabled as i32) };
        self
    }

    /// Appends an item. The glass takes ownership of the widget.
    pub fn add(&mut self, item: Widget) -> Result<()> {
        let raw = item.into_raw();
        let rc = unsafe { sys::UIGlass_AddItem(self.ptr, raw) };
        if rc != 1 {
            unsafe { sys::UIWidget_Destroy(raw) };
            return Err(Error::Null("UIGlass_AddItem"));
        }
        Ok(())
    }

    /// Borrow the raw `UIGlass*`.
    #[inline]
    pub fn as_ptr(&self) -> *mut sys::UIGlass {
        self.ptr
    }

    /// Lift into a [`Widget`] (auto-sized).
    pub fn into_widget(mut self) -> Result<Widget> {
        self.moved = true;
        unsafe { Widget::new(self.ptr as *mut _) }
    }

    /// Lift into a [`Widget`] with an explicit size.
    pub fn into_widget_sized(mut self, width: f32, height: f32) -> Result<Widget> {
        self.moved = true;
        unsafe { Widget::with_size(self.ptr as *mut _, width, height) }
    }
}

impl Drop for Glass {
    fn drop(&mut self) {
        if !self.moved && !self.ptr.is_null() {
            unsafe { sys::UIGlass_Destroy(self.ptr) };
        }
    }
}

/// Global glass switch (live, no rebuild). When `false`, every `Glass` widget
/// renders as a SOLID panel (full-opacity tint, no blur) — so a `Glass{}` can
/// double as a plain panel and the app toggles "translucent" at runtime.
pub fn set_glass_enabled(on: bool) {
    unsafe { sys::UIGlass_SetGlobalEnabled(if on { 1 } else { 0 }) };
}

/// Global blur-strength multiplier applied to every `Glass` widget's `blur`
/// (the intensity / "power" knob). 1.0 = as authored.
pub fn set_glass_blur_scale(scale: f32) {
    unsafe { sys::UIGlass_SetGlobalBlurScale(scale) };
}

/// Global tint-opacity multiplier applied to every `Glass` widget's
/// `tintOpacity`. Subtle intensity raises this so weak blur still reads as
/// frost; Strong lowers it so heavy blur shows through.
pub fn set_glass_tint_scale(scale: f32) {
    unsafe { sys::UIGlass_SetGlobalTintScale(scale) };
}
