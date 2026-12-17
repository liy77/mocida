//! Swift-style layout primitives backed by the existing native Stack renderer.
//! Nothing is expanded into a second view tree or reevaluated on each frame.
use super::{
    apply_anchor, build_reactive_env, color_eval, dim_prop, find_prop, finish_placed, place, style,
    to_color, Anchor, Color, Ctx, Element, HAnchor, Layout, Node, Reactive, Rectangle, Result,
    StackAlign, VAnchor, Widget,
};

/// The full spacing parser formats six side keys and the platform environment
/// clones live signals. Neither is needed for absent or uniform numeric insets.
pub(super) fn spacing(
    el: &Element,
    base: &str,
    reactive: Option<&Reactive>,
) -> Option<(f32, f32, f32, f32)> {
    let mut props = el.props.iter().filter(|p| p.name.starts_with(base));
    let first = props.next()?;
    if first.name == base && props.next().is_none() {
        if let Some(n) = style::f32_prop(el, base) {
            return Some((n, n, n, n));
        }
    }
    let env = reactive.map(build_reactive_env);
    style::box_spacing_reactive(el, base, env.as_ref())
}

/// Available content along either logical axis (before backend pixel scaling).
pub(super) fn inner_axis(extent: f32, leading: f32, trailing: f32) -> f32 {
    (extent - leading - trailing).max(0.0)
}

/// Portable single-line height for both the SDL and native desktop forms.
pub(super) fn default_text_line(size: f32) -> f32 {
    let padding = mocida::sys::UI_APPEARANCE_TEXT_LINE_PADDING.0 as f32;
    let minimum = mocida::sys::UI_APPEARANCE_TEXT_LINE_MIN.0 as f32;
    // Scalable font ascenders and descenders do not grow by a fixed number
    // of DIPs. Reserve a little more room for large/default headline fonts;
    // authored heights still win, and native preflight still checks the face.
    (size + padding).max(minimum).max((size * 1.45).ceil())
}

/// Match portable control row heights without changing an explicit height.
pub(super) fn default_control_line(size: f32, minimum: f32) -> f32 {
    minimum.max(default_text_line(size) + 4.0)
}

pub(super) fn authored_font_size(el: &Element) -> Option<f32> {
    style::f32_prop(el, "size").or_else(|| style::f32_prop(el, "fontSize"))
}

/// The Swift-style parser and both desktop previews use one set of keywords.
pub(super) fn cross_keyword(name: &str) -> Option<StackAlign> {
    match name {
        "center" | "middle" => Some(StackAlign::Center),
        "end" | "trailing" | "right" | "bottom" => Some(StackAlign::End),
        "stretch" => Some(StackAlign::Stretch),
        "start" | "leading" | "left" | "top" => Some(StackAlign::Start),
        _ => None,
    }
}

/// A linear stack's alignment is independent of its own position in its
/// parent. Keep the older `align` spelling eligible for parent-fill behavior.
pub(super) fn cross_alignment(el: &Element) -> Option<StackAlign> {
    let swift = matches!(el.name.as_str(), "HStack" | "VStack");
    let name = style::enum_member(el, "align").or_else(|| {
        if swift {
            style::enum_member(el, "alignment")
        } else {
            None
        }
    });
    name.as_deref().and_then(cross_keyword).or_else(|| swift.then_some(StackAlign::Center))
}

pub(super) fn layer_anchor(el: &Element) -> Anchor {
    let name = style::enum_member(el, "alignment").or_else(|| style::enum_member(el, "align"));
    let (vertical, horizontal) = match name.as_deref() {
        Some("topleading" | "topleft") => (VAnchor::Top, HAnchor::Left),
        Some("top" | "topcenter") => (VAnchor::Top, HAnchor::Center),
        Some("toptrailing" | "topright") => (VAnchor::Top, HAnchor::Right),
        Some("leading" | "left" | "centerleft") => (VAnchor::Center, HAnchor::Left),
        Some("trailing" | "right" | "centerright") => (VAnchor::Center, HAnchor::Right),
        Some("bottomleading" | "bottomleft") => (VAnchor::Bottom, HAnchor::Left),
        Some("bottom" | "bottomcenter") => (VAnchor::Bottom, HAnchor::Center),
        Some("bottomtrailing" | "bottomright") => (VAnchor::Bottom, HAnchor::Right),
        _ => (VAnchor::Center, HAnchor::Center),
    };
    Anchor {
        vertical: Some(vertical),
        horizontal: Some(horizontal),
    }
}

/// Preserve explicit coordinates and anchors, including those forwarded by
/// components. A parent-relative anchor is resolved by the native renderer
/// against the inner rectangle each frame, even when the parent resizes.
pub(super) fn place_layer(node: &Node, widget: Widget, anchor: Anchor) -> (Widget, f32, f32) {
    let absolute = matches!(node, Node::Element(el)
        if find_prop(el, "x").is_some() || find_prop(el, "y").is_some());
    // The widget is still owned here. Read before passing it to Stack::add.
    let raw = unsafe { &*widget.as_ptr() };
    if !raw.alignment.is_null() {
        (widget, 0.0, 0.0)
    } else if absolute || raw.x != 0.0 || raw.y != 0.0 {
        (widget, raw.x.max(0.0), raw.y.max(0.0))
    } else {
        (apply_anchor(widget, anchor), 0.0, 0.0)
    }
}

/// A transparent flex item consumes slack on the enclosing stack's main axis.
/// A fixed length opts out of growth. No input surface is introduced.
pub(super) fn spacer(ctx: &Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let horizontal = ctx.parent_horizontal == Some(true);
    let min_length = dim_prop(ctx, el, "minLength").unwrap_or(0.0).max(0.0);
    let width = dim_prop(ctx, el, "width");
    let height = dim_prop(ctx, el, "height");
    let fixed = if horizontal { width } else { height }.is_some();
    let (min_w, min_h) = if horizontal {
        (min_length, 0.0)
    } else {
        (0.0, min_length)
    };
    let w = width.unwrap_or(min_w).max(min_w);
    let h = height.unwrap_or(min_h).max(min_h);
    let (x, y) = place(el, layout, w, h);
    let widget = Rectangle::new()?
        .color(Color::TRANSPARENT)
        .into_widget_sized(w, h)?
        .position(x, y)
        .min_size(min_w, min_h)
        .flex(if fixed { 0.0 } else { 1.0 }, 1.0)
        .propagating_events(true);
    Ok(finish_placed(ctx, el, widget))
}

/// Stretch perpendicular to the main axis without making an auto-sized
/// parent as wide as its *grandparent*. Explicit lengths remain supported.
pub(super) fn divider(ctx: &Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let horizontal = ctx.parent_horizontal == Some(true);
    let thickness = dim_prop(ctx, el, "thickness").unwrap_or(1.0).max(0.0);
    let width = dim_prop(ctx, el, "width");
    let height = dim_prop(ctx, el, "height");
    let stretch = if horizontal { height } else { width }.is_none();
    let w = width
        .unwrap_or(if horizontal { thickness } else { 0.0 })
        .max(0.0);
    let h = height
        .unwrap_or(if horizontal { 0.0 } else { thickness })
        .max(0.0);
    let (x, y) = place(el, layout, w, h);
    let color = color_eval(ctx, el, "color")
        .or_else(|| color_eval(ctx, el, "background"))
        .map(to_color)
        .unwrap_or_else(|| Color::rgba(128, 128, 140, 0.35));
    let mut widget = Rectangle::new()?
        .color(color)
        .into_widget_sized(w, h)?
        .position(x, y)
        .flex(0.0, 0.0)
        .propagating_events(true);
    if stretch {
        // UIWidget::selfAlign uses 0 for inherit, then StackAlign + 1.
        widget = widget.self_align(StackAlign::Stretch as i32 + 1);
    }
    Ok(finish_placed(ctx, el, widget))
}
