//! `UIRectangle` wrapper.

use mocida_sys as sys;

use crate::color::Color;
use crate::error::{Error, Result};
use crate::shadow::Shadow;
use crate::widget::Widget;

/// Filled, optionally rounded rectangle with an optional border and
/// drop shadow. Use [`Rectangle::into_widget`] to lift it into a
/// [`Widget`] that can be added to an app or container.
pub struct Rectangle {
    ptr: *mut sys::UIRectangle,
    /// Set once the rectangle has been moved into a [`Widget`]; from
    /// that point on the widget owns the allocation.
    moved: bool,
}

impl Rectangle {
    /// Allocates a new rectangle (mirrors `UIRectangle_Create`).
    pub fn new() -> Result<Self> {
        let ptr = unsafe { sys::UIRectangle_Create() };
        if ptr.is_null() {
            return Err(Error::Null("UIRectangle_Create"));
        }
        Ok(Self { ptr, moved: false })
    }

    /// Borrow the raw `UIRectangle*` (e.g. to drive its fill reactively).
    #[inline]
    pub fn as_ptr(&self) -> *mut sys::UIRectangle {
        self.ptr
    }

    /// Sets the corner radius. Equal to `min(w, h) / 2` to draw a circle.
    pub fn radius(self, radius: f32) -> Self {
        unsafe {
            sys::UIRectangle_SetRadius(self.ptr, radius);
        }
        self
    }

    /// Sets the border width (0 = no border).
    pub fn border_width(self, width: f32) -> Self {
        unsafe {
            sys::UIRectangle_SetBorderWidth(self.ptr, width);
        }
        self
    }

    /// Sets the fill color.
    pub fn color(self, color: Color) -> Self {
        unsafe {
            sys::UIRectangle_SetColor(self.ptr, color.into_raw());
        }
        self
    }

    /// Fills with a 2-stop linear gradient (`c1`→`c2`); `horizontal` true = left→right.
    pub fn gradient(self, c1: Color, c2: Color, horizontal: bool) -> Self {
        unsafe {
            sys::UIRectangle_SetGradient(self.ptr, c1.into_raw(), c2.into_raw(), horizontal as i32);
        }
        self
    }

    /// Gradient with explicit direction: 0=V, 1=H, 2=diag TL→BR, 3=diag TR→BL, 4=radial.
    pub fn gradient_mode(self, c1: Color, c2: Color, mode: i32) -> Self {
        unsafe {
            sys::UIRectangle_SetGradientMode(self.ptr, c1.into_raw(), c2.into_raw(), mode);
        }
        self
    }

    /// Radial fill (center → edge).
    pub fn gradient_radial(self, center: Color, edge: Color) -> Self {
        unsafe {
            sys::UIRectangle_SetGradientRadial(self.ptr, center.into_raw(), edge.into_raw());
        }
        self
    }

    /// Per-corner radius (CSS `border-radius` four-value form).
    pub fn corner_radii(self, tl: f32, tr: f32, br: f32, bl: f32) -> Self {
        unsafe {
            sys::UIRectangle_SetCornerRadii(self.ptr, tl, tr, br, bl);
        }
        self
    }

    /// Border stroke style: 0=solid, 1=dashed, 2=dotted.
    pub fn border_style(self, style: i32) -> Self {
        unsafe {
            sys::UIRectangle_SetBorderStyle(self.ptr, style);
        }
        self
    }

    /// Per-side border widths (top, right, bottom, left).
    pub fn border_widths(self, t: f32, r: f32, b: f32, l: f32) -> Self {
        unsafe {
            sys::UIRectangle_SetBorderWidths(self.ptr, t, r, b, l);
        }
        self
    }

    /// Secondary drop shadow layer.
    pub fn shadow2(self, shadow: Shadow) -> Self {
        unsafe {
            sys::UIRectangle_SetShadow2(self.ptr, shadow.into_raw());
        }
        self
    }

    pub fn clear_shadow2(self) -> Self {
        unsafe {
            sys::UIRectangle_ClearShadow2(self.ptr);
        }
        self
    }

    /// Sets the border color (only painted when `border_width > 0`).
    pub fn border_color(self, color: Color) -> Self {
        unsafe {
            sys::UIRectangle_SetBorderColor(self.ptr, color.into_raw());
        }
        self
    }

    /// Sets the outer margins (left, top, right, bottom).
    pub fn margins(self, left: f32, top: f32, right: f32, bottom: f32) -> Self {
        unsafe {
            sys::UIRectangle_SetMargins(self.ptr, left, top, right, bottom);
        }
        self
    }

    /// Attaches a drop shadow.
    pub fn shadow(self, shadow: Shadow) -> Self {
        unsafe {
            sys::UIRectangle_SetShadow(self.ptr, shadow.into_raw());
        }
        self
    }

    /// Clears any previously configured shadow.
    pub fn clear_shadow(self) -> Self {
        unsafe {
            sys::UIRectangle_ClearShadow(self.ptr);
        }
        self
    }

    /// Adds a child widget, turning the rectangle into a container. The
    /// rectangle takes ownership of `child` and lays its children out
    /// top-to-bottom inside its padding box, separated by [`gap`].
    ///
    /// [`gap`]: Rectangle::gap
    pub fn add_child(&mut self, child: Widget) {
        let raw = child.into_raw();
        unsafe {
            sys::UIRectangle_AddChild(self.ptr, raw);
        }
    }

    /// Sets the inner padding applied to the rectangle's children
    /// (left, top, right, bottom).
    pub fn padding(self, left: f32, top: f32, right: f32, bottom: f32) -> Self {
        unsafe {
            sys::UIRectangle_SetPadding(self.ptr, left, top, right, bottom);
        }
        self
    }

    /// Sets the vertical gap inserted between consecutive children.
    pub fn gap(self, gap: f32) -> Self {
        unsafe {
            sys::UIRectangle_SetGap(self.ptr, gap);
        }
        self
    }

    /// Consume the wrapper and hand the raw `UIRectangle*` to a C API
    /// that takes ownership (e.g. `UIText_SetBackground`). Suppresses
    /// the Rust-side destructor.
    pub(crate) fn into_raw(mut self) -> *mut sys::UIRectangle {
        self.moved = true;
        self.ptr
    }

    /// Lift the rectangle into a [`Widget`] (auto-sized).
    pub fn into_widget(mut self) -> Result<Widget> {
        self.moved = true;
        unsafe { Widget::new(self.ptr as *mut _) }
    }

    /// Lift the rectangle into a [`Widget`] with an explicit size.
    pub fn into_widget_sized(mut self, width: f32, height: f32) -> Result<Widget> {
        self.moved = true;
        unsafe { Widget::with_size(self.ptr as *mut _, width, height) }
    }
}

impl Drop for Rectangle {
    fn drop(&mut self) {
        if !self.moved && !self.ptr.is_null() {
            // The user dropped the rectangle without attaching it to a
            // widget — free the underlying C allocation.
            unsafe {
                sys::UIRectangle_Destroy(self.ptr);
            }
        }
    }
}
