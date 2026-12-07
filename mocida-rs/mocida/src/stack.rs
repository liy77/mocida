//! `UIStack` — linear container that lays children along one axis.

use mocida_sys as sys;

use crate::error::{Error, Result};
use crate::widget::Widget;

/// Layout axis of a [`Stack`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum StackOrientation {
    /// Lay children top-to-bottom.
    Vertical = 0,
    /// Lay children left-to-right.
    Horizontal = 1,
}

/// Cross-axis alignment of a [`Stack`]'s items within its content box.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum StackAlign {
    /// Left (vertical) / top (horizontal) — the default.
    Start = 0,
    /// Centered on the cross axis.
    Center = 1,
    /// Right (vertical) / bottom (horizontal).
    End = 2,
    /// Stretch to the cross-axis content box.
    Stretch = 3,
}

/// Main-axis distribution of a [`Stack`]'s items. Needs the stack to be larger
/// than its content on the main axis (explicit size or runtime parent-fill).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum StackJustify {
    /// Packed at the start — the default.
    Start = 0,
    /// Packed, centered on the main axis.
    Center = 1,
    /// Packed at the end.
    End = 2,
    /// First/last item at the edges, even gaps between.
    SpaceBetween = 3,
}

/// Linear container that lays children sequentially along one axis.
pub struct Stack {
    ptr: *mut sys::UIStack,
    moved: bool,
}

impl Stack {
    /// Creates a stack with the given orientation.
    pub fn new(orientation: StackOrientation) -> Result<Self> {
        let ptr = unsafe { sys::UIStack_Create(sys::UIStackOrientation(orientation as _)) };
        if ptr.is_null() {
            return Err(Error::Null("UIStack_Create"));
        }
        Ok(Self { ptr, moved: false })
    }

    /// Sets the gap between consecutive items.
    pub fn spacing(self, spacing: f32) -> Self {
        unsafe { sys::UIStack_SetSpacing(self.ptr, spacing) };
        self
    }

    /// Free layout: render each child at its own explicit x/y instead of
    /// flowing them along an axis (for canvas-style absolute positioning).
    pub fn free_layout(self, enabled: bool) -> Self {
        unsafe { sys::UIStack_SetFreeLayout(self.ptr, enabled as i32) };
        self
    }

    /// Flex-wrap: flow items onto the next line/column when the main axis overflows.
    pub fn wrap(self, enabled: bool) -> Self {
        unsafe { sys::UIStack_SetWrap(self.ptr, enabled as i32) };
        self
    }

    /// Gap between wrapped rows/columns (`0` = use spacing).
    pub fn row_gap(self, gap: f32) -> Self {
        unsafe { sys::UIStack_SetRowGap(self.ptr, gap) };
        self
    }

    /// Sets inner padding (left, top, right, bottom).
    pub fn padding(self, left: f32, top: f32, right: f32, bottom: f32) -> Self {
        unsafe { sys::UIStack_SetPadding(self.ptr, left, top, right, bottom) };
        self
    }

    /// Sets the cross-axis alignment of items (start / center / end).
    pub fn align(self, align: StackAlign) -> Self {
        unsafe { sys::UIStack_SetAlign(self.ptr, sys::UIStackAlign(align as _)) };
        self
    }

    /// Sets the main-axis distribution of items (start / center / end /
    /// space-between).
    pub fn justify(self, justify: StackJustify) -> Self {
        unsafe { sys::UIStack_SetJustify(self.ptr, sys::UIStackJustify(justify as _)) };
        self
    }

    /// Sets a background fill drawn behind the stack's items.
    pub fn background(self, color: crate::Color) -> Self {
        unsafe { sys::UIStack_SetBackground(self.ptr, color.into_raw()) };
        self
    }

    /// 2-stop gradient behind the items (`mode`: 0=V, 1=H, 2/3=diagonal).
    pub fn background_gradient(self, c1: crate::Color, c2: crate::Color, mode: i32) -> Self {
        unsafe {
            sys::UIStack_SetBackgroundGradient(self.ptr, c1.into_raw(), c2.into_raw(), mode);
        }
        self
    }

    /// Radial background fill (center → edge).
    pub fn background_gradient_radial(self, center: crate::Color, edge: crate::Color) -> Self {
        unsafe {
            sys::UIStack_SetBackgroundGradientRadial(self.ptr, center.into_raw(), edge.into_raw());
        }
        self
    }

    /// Sets the corner radius of the background fill / border.
    pub fn radius(self, radius: f32) -> Self {
        unsafe { sys::UIStack_SetRadius(self.ptr, radius) };
        self
    }

    /// Sets a border (color + thickness in pixels) drawn around the stack.
    pub fn border(self, color: crate::Color, width: f32) -> Self {
        unsafe { sys::UIStack_SetBorder(self.ptr, color.into_raw(), width) };
        self
    }

    /// Appends an item. The stack takes ownership of the widget.
    pub fn add(&mut self, item: Widget) -> Result<()> {
        let raw = item.into_raw();
        let rc = unsafe { sys::UIStack_AddItem(self.ptr, raw) };
        if rc != 1 {
            unsafe { sys::UIWidget_Destroy(raw) };
            return Err(Error::Null("UIStack_AddItem"));
        }
        Ok(())
    }

    /// Borrow the raw `UIStack*`.
    #[inline]
    pub fn as_ptr(&self) -> *mut sys::UIStack {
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

impl Drop for Stack {
    fn drop(&mut self) {
        if !self.moved && !self.ptr.is_null() {
            unsafe { sys::UIStack_Destroy(self.ptr) };
        }
    }
}
