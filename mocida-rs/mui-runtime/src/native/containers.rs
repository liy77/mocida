//! Clipped, fixed-document native scroll viewports and stock index bars.
//! A TabBar renders static selections, not page content or the dynamic Canvas tab strip.

use super::*;
use std::ptr;

pub(super) fn is_index_bar(kind: i32) -> bool {
    kind == ffi::UI_NATIVE_TABS.0 as i32
        || kind == ffi::UI_NATIVE_TABS_DYNAMIC.0 as i32
        || kind == ffi::UI_NATIVE_SEGMENTED.0 as i32
        || kind == ffi::UI_NATIVE_SEGMENTED_SYSTEM_GLASS.0 as i32
}

pub(super) fn root_item() -> ffi::UINativeContainerInfo {
    ffi::UINativeContainerInfo {
        parent: -1,
        contentHeight: 0,
        items: ptr::null(),
        itemCount: 0,
    }
}

/// Own both tables passed to C. Moving this struct cannot move either table
/// or mutate its C string pointers.
pub(super) struct TabLabels {
    _text: Box<[CString]>,
    pointers: Box<[*const c_char]>,
}

impl TabLabels {
    fn new(labels: Vec<CString>) -> Self {
        let pointers = labels.iter().map(|label| label.as_ptr()).collect();
        Self {
            _text: labels.into_boxed_slice(),
            pointers,
        }
    }

    fn info(&self) -> ffi::UINativeContainerInfo {
        ffi::UINativeContainerInfo {
            items: self.pointers.as_ptr(),
            itemCount: self.pointers.len() as i32,
            ..root_item()
        }
    }
}

fn literal_flag(el: &Element, prop: &str) -> Option<bool> {
    match find_prop(el, prop).map(|p| &p.value) {
        Some(PropValue::Expr(e)) => match &e.kind {
            ExprKind::Literal(Literal::Bool(value)) => Some(*value),
            _ => None,
        },
        _ => None,
    }
}

fn label_expr(item: &Element) -> Result<&Expr, String> {
    only(item, &["title", "label"])?;
    if !item.children.is_empty() {
        return Err("native selection labels cannot contain page content".into());
    }
    let props = ["title", "label"]
        .into_iter()
        .filter_map(|key| find_prop(item, key));
    let mut value = item.positional.as_ref();
    for prop in props {
        if value.is_some() {
            return Err("native selection item requires exactly one title".into());
        }
        value = match &prop.value {
            PropValue::Expr(expr) => Some(expr),
            _ => return Err("native selection item title must be a string".into()),
        };
    }
    let label = value.ok_or("native selection item requires a title")?;
    if !matches!(&label.kind, ExprKind::Literal(Literal::Str(template))
        if template.parts.iter().all(|p| matches!(p, StrPart::Lit(_))))
    {
        return Err("native selection item requires a static title".into());
    }
    Ok(label)
}

pub(super) fn item_title(item: &Element, env: &Env) -> Result<CString, String> {
    let title = render_label(label_expr(item)?, env);
    if title.is_empty() || title.len() > 256 || title.contains(['\r', '\n', '\0']) {
        return Err("native selection item title must be a nonempty single line".into());
    }
    CString::new(title).map_err(|_| "NUL in tab title".into())
}

impl<'a> Form<'a> {
    pub(super) fn container(
        &mut self,
        control: ffi::UINativeControl,
        info: ffi::UINativeContainerInfo,
        binding: Binding,
    ) -> Result<usize, String> {
        let index = self.controls.len();
        if index >= 1024 {
            return Err("native forms support at most 1024 controls".into());
        }
        self.controls.push(control);
        self.info.push(info);
        self.slots.push(Slot {
            label: None,
            depends_on: Vec::new(),
            binding,
            fixed_width: None, // containing stretch column controls the actual viewport
            trailing: None,
            bottom: None,
            text: CString::default(),
        });
        self.has_tree = true;
        Ok(index)
    }

    pub(super) fn push_scroll(
        &mut self,
        el: &'a Element,
        x: i32,
        y: i32,
        width: i32,
    ) -> Result<i32, String> {
        self.scroll_at(el, x, y, width, -1, 0)
    }

    fn scroll_at(
        &mut self,
        el: &'a Element,
        x: i32,
        y: i32,
        width: i32,
        parent: i32,
        depth: u8,
    ) -> Result<i32, String> {
        only(
            el,
            &[
                "width",
                "height",
                "gap",
                "dragScroll",
                "direction",
                "scrollbar",
            ],
        )?;
        if depth >= 8
            || el.positional.is_some()
            || el.children.is_empty()
            || literal_flag(el, "dragScroll") != Some(false)
            || (find_prop(el, "scrollbar").is_some() && literal_flag(el, "scrollbar") != Some(true))
            || find_prop(el, "width").is_none()
            || find_prop(el, "height").is_none()
        {
            return Err("native Scroll needs explicit dimensions, at most eight nested levels, a scrollbar and dragScroll: false".into());
        }
        let axes = match style::enum_member(el, "direction").as_deref() {
            None if find_prop(el, "direction").is_none() => ffi::UI_NATIVE_SCROLL_VERTICAL,
            Some("vertical") => ffi::UI_NATIVE_SCROLL_VERTICAL,
            Some("horizontal") => ffi::UI_NATIVE_SCROLL_HORIZONTAL,
            Some("both") => ffi::UI_NATIVE_SCROLL_BOTH,
            _ => return Err("native Scroll direction must be vertical, horizontal or both".into()),
        };
        let horizontal = axes.0 & ffi::UI_NATIVE_SCROLL_HORIZONTAL.0 != 0;
        let vertical = axes.0 & ffi::UI_NATIVE_SCROLL_VERTICAL.0 != 0;
        let gutter = ffi::UI_NATIVE_SCROLL_GUTTER.0 as i32;
        let authored = metric(el, "width", 0, if vertical { gutter + 1 } else { 1 }, width)?;
        let height = metric(el, "height", 0, 36, 32767)?;
        let gap = metric(el, "gap", 8, 0, 32767)?;
        let index = self.container(
            ffi::UINativeControl {
                kind: ffi::UI_NATIVE_SCROLL.0 as i32,
                x,
                y,
                width: if parent < 0 { width } else { authored },
                height,
                value: axes.0 as i32,
                ..ffi::UINativeControl::default()
            },
            ffi::UINativeContainerInfo {
                parent,
                ..root_item()
            },
            Binding::None,
        )?;
        let content_limit = if horizontal { 32767 } else { authored - gutter };
        let mut top = 0i32;
        let mut widest = 0;
        for node in &el.children {
            let Node::Element(child) = node else {
                return Err("native Scroll content must be static controls".into());
            };
            let child_index = self.controls.len();
            let child_height = match child.name.as_str() {
                "Scroll" => {
                    self.scroll_at(child, 0, top, content_limit, index as i32, depth + 1)?
                }
                _ if find_prop(child, "width").is_none() || !child.children.is_empty() => {
                    return Err(
                        "native Scroll children need fixed widths; only Scroll may nest".into(),
                    );
                }
                _ => {
                    let height = self.push(child, 0, top, content_limit)?;
                    self.info[child_index].parent = index as i32;
                    height
                }
            };
            widest = widest.max(self.controls[child_index].width);
            top += child_height + gap;
            if top - gap > 32767 {
                return Err("native Scroll document is too tall".into());
            }
        }
        let document_height = top - gap;
        if !vertical && document_height > height - gutter {
            return Err("horizontal-only native Scroll children exceed its fixed height".into());
        }
        self.info[index].contentHeight = document_height;
        if horizontal {
            self.controls[index].minimum = widest;
        }
        if parent < 0 {
            let required = if horizontal {
                if vertical {
                    gutter + 1
                } else {
                    1
                }
            } else {
                widest + gutter
            };
            self.min_width = self.min_width.max(2 * x + required);
        }
        Ok(height)
    }

    // Collections use the same stock widgets and clipped scroll hosts as
    // ordinary form rows. Only their fixed local geometry is specialized.
    pub(super) fn push_collection(
        &mut self,
        el: &'a Element,
        x: i32,
        y: i32,
        available: i32,
    ) -> Result<i32, String> {
        let scrolling = el.name != "Grid";
        let gutter = if scrolling {
            ffi::UI_NATIVE_SCROLL_GUTTER.0 as i32
        } else {
            0
        };
        if el.positional.is_some() || el.children.is_empty() || find_prop(el, "width").is_none() {
            return Err("native collections need explicit width and nonempty static items".into());
        }
        let width = metric(el, "width", 0, gutter + 1, available)?;
        let (columns, padding, gap_x, gap_y, cell_w, cell_h) = match el.name.as_str() {
            "Grid" => {
                only(el, &["width", "height", "columns", "gap", "cellHeight"])?;
                let columns = metric(el, "columns", 2, 1, 16)?;
                let gap = metric(el, "gap", 8, 0, 1024)?;
                let cell_h = metric(el, "cellHeight", 60, 1, 32767)?;
                (columns, 0, gap, gap, None, cell_h)
            }
            "ListView" => {
                only(el, &["width", "height", "itemHeight"])?;
                let cell_h = metric(el, "itemHeight", 40, 1, 32767)?;
                (1, 8, 0, 6, None, cell_h)
            }
            "GridView" => {
                only(
                    el,
                    &[
                        "width",
                        "height",
                        "columns",
                        "cellSize",
                        "cellWidth",
                        "cellHeight",
                    ],
                )?;
                let columns = metric(el, "columns", 2, 1, 16)?;
                let size = metric(el, "cellSize", 120, 1, 32767)?;
                let cell_w = metric(el, "cellWidth", size, 1, 32767)?;
                let cell_h = metric(el, "cellHeight", size, 1, 32767)?;
                (columns, 12, 10, 10, Some(cell_w), cell_h)
            }
            _ => return Err("unknown native collection".into()),
        };
        let rows = el.children.len().div_ceil(columns as usize);
        let inner = width - gutter - 2 * padding - gap_x * (columns - 1);
        if rows > 64 || inner < columns || cell_w.is_some_and(|w| w * columns > inner) {
            return Err("native collection cells must fit the width and at most 64 rows".into());
        }
        let rows = rows as i32;
        let document_height = 2 * padding + rows * cell_h + (rows - 1) * gap_y;
        if document_height > 32767 {
            return Err("native collection is too tall".into());
        }
        if scrolling && find_prop(el, "height").is_none() {
            return Err("native scrolling collections need explicit height".into());
        }
        let height = metric(
            el,
            "height",
            document_height,
            if scrolling { 36 } else { document_height },
            32767,
        )?;
        let parent = if scrolling {
            let index = self.container(
                ffi::UINativeControl {
                    kind: ffi::UI_NATIVE_SCROLL.0 as i32,
                    x,
                    y,
                    width,
                    height,
                    ..ffi::UINativeControl::default()
                },
                ffi::UINativeContainerInfo {
                    contentHeight: document_height,
                    ..root_item()
                },
                Binding::None,
            )?;
            self.slots[index].fixed_width = Some(width);
            index as i32
        } else {
            -1
        };
        for (i, node) in el.children.iter().enumerate() {
            let Node::Element(item) = node else {
                return Err("native collections require static items".into());
            };
            if find_prop(item, "width").is_none() {
                return Err("native collection items need fixed widths".into());
            }
            let column = i as i32 % columns;
            let row = i as i32 / columns;
            let cell_start = |col| cell_w.map_or(inner * col / columns, |w| w * col);
            let left = padding + gap_x * column + cell_start(column);
            let top = padding + row * (cell_h + gap_y);
            let index = self.controls.len();
            let height = self.push(
                item,
                if scrolling { left } else { x + left },
                if scrolling { top } else { y + top },
                cell_start(column + 1) - cell_start(column),
            )?;
            if height > cell_h {
                return Err("native collection item exceeds its cell height".into());
            }
            self.info[index].parent = parent;
        }
        self.min_width = self.min_width.max(2 * x + width);
        Ok(height)
    }

    pub(super) fn push_popup(&mut self, el: &'a Element) -> Result<(), String> {
        only(el, &["x", "y", "width", "height", "padding", "gap", "visible"])?;
        if el.positional.is_some() || el.children.is_empty()
            || self.controls.iter().any(|c| c.kind == ffi::UI_NATIVE_POPUP.0 as i32)
        {
            return Err("native forms support one nonmodal popup with static controls".into());
        }
        let x = metric(el, "x", 0, 0, 32767)?;
        let y = metric(el, "y", 0, 0, 32767)?;
        let width = metric(el, "width", 260, 48, 32767)?;
        let height = metric(el, "height", 160, 48, 32767)?;
        if x + width > self.client_width || y + height > self.client_height {
            return Err("native Popup is outside the initial window".into());
        }
        let (binding, visible) = if find_prop(el, "visible").is_none() {
            (Binding::None, true)
        } else if let Some(value) = literal_flag(el, "visible") {
            (Binding::None, value)
        } else {
            let signal = ident(el, "visible")?;
            if !self.integers.contains(signal) {
                return Err("native Popup visible needs a Boolean or a 0/1 signal".into());
            }
            (Binding::Number(signal.to_owned()), self.env.get(signal) == Some("1"))
        };
        let inset = metric(el, "padding", 12, 0, (width.min(height) - 1) / 2)?;
        let gap = metric(el, "gap", crate::layout::ROW_GAP as i32, 0, 512)?;
        let text = CString::new("Popup").unwrap();
        let index = self.container(
            ffi::UINativeControl {
                kind: ffi::UI_NATIVE_POPUP.0 as i32, x, y, width, height,
                value: i32::from(visible), maximum: 1, text: text.as_ptr(),
                ..ffi::UINativeControl::default()
            },
            root_item(),
            binding,
        )?;
        self.slots[index].text = text;
        self.slots[index].fixed_width = Some(width);
        let mut row = inset;
        for node in &el.children {
            let Node::Element(child) = node else {
                return Err("native Popup children must be static stock controls".into());
            };
            if !matches!(child.name.as_str(), "Text" | "Label" | "Button" | "TextField" | "Input"
                | "Toggle" | "Checkbox" | "CheckBox" | "Slider" | "Image"
                | "Progress" | "ProgressBar" | "TextArea") || find_prop(child, "width").is_none()
            {
                return Err("native Popup children must be fixed-width stock leaves".into());
            }
            let slot = self.controls.len();
            row += self.push(child, inset, row, width - inset * 2)?;
            if row > height - inset {
                return Err("native Popup content exceeds its card height".into());
            }
            self.info[slot].parent = index as i32;
            row += gap;
        }
        self.min_width = self.min_width.max(x + width);
        self.min_height = self.min_height.max(y + height);
        Ok(())
    }

    pub(super) fn push_dialog(&mut self, el: &'a Element) -> Result<(), String> {
        only(
            el,
            &[
                "title",
                "visible",
                "cardWidth",
                "cardHeight",
                "width",
                "height",
                "dismissOnBackdrop",
            ],
        )?;
        if el.positional.is_some()
            || el.children.is_empty()
            || (find_prop(el, "dismissOnBackdrop").is_some()
                && literal_flag(el, "dismissOnBackdrop") != Some(false))
            || self
                .controls
                .iter()
                .any(|c| c.kind == ffi::UI_NATIVE_DIALOG.0 as i32)
        {
            return Err("native forms support one modal card with explicit dismiss buttons".into());
        }
        let name = ident(el, "visible")?;
        if !self.integers.contains(name) {
            return Err("native Dialog visible needs a boolean signal".into());
        }
        let visible = self
            .env
            .get(name)
            .and_then(|v| v.parse::<i32>().ok())
            .unwrap_or(0);
        let width = metric(
            el,
            "cardWidth",
            metric(el, "width", 360, 64, 32767)?,
            64,
            32767,
        )?;
        let height = metric(
            el,
            "cardHeight",
            metric(el, "height", 200, 64, 32767)?,
            64,
            32767,
        )?;
        let title = match find_prop(el, "title").map(|p| &p.value) {
            None => CString::new("Dialog").unwrap(),
            Some(PropValue::Expr(expr))
                if matches!(&expr.kind, ExprKind::Literal(Literal::Str(s))
                if s.parts.iter().all(|p| matches!(p, StrPart::Lit(_)))) =>
            {
                let label = render_label(expr, &self.env);
                if label.is_empty() || label.len() > 256 || label.contains(['\r', '\n', '\0']) {
                    return Err("native Dialog title must be a nonempty single line".into());
                }
                CString::new(label).map_err(|_| "NUL in dialog title")?
            }
            _ => return Err("native Dialog title must be a literal string".into()),
        };
        let index = self.container(
            ffi::UINativeControl {
                kind: ffi::UI_NATIVE_DIALOG.0 as i32,
                width,
                height,
                value: i32::from(visible != 0),
                maximum: 1,
                text: title.as_ptr(),
                ..ffi::UINativeControl::default()
            },
            root_item(),
            Binding::Number(name.to_owned()),
        )?;
        self.slots[index].text = title;
        let mut row = 0i32;
        let mut has_close = false;
        for node in &el.children {
            let Node::Element(child) = node else {
                return Err("native Dialog needs static child controls".into());
            };
            if find_prop(child, "width").is_none() {
                return Err("native Dialog children need fixed widths".into());
            }
            let slot = self.slots.len();
            row += self.push(child, 0, row, width)?;
            if row > height {
                return Err("native Dialog content exceeds card height".into());
            }
            row += crate::layout::ROW_GAP as i32;
            self.info[slot].parent = index as i32;
            has_close |= matches!(&self.slots[slot].binding,
                Binding::Click(HandlerAction::SetInt { name: target, value: 0 }) if target == name);
        }
        if !has_close {
            return Err(
                "native Dialog needs a Button that sets its visible signal to false".into(),
            );
        }
        self.min_width = self.min_width.max(width);
        self.min_height = self.min_height.max(height);
        Ok(())
    }

    pub(super) fn push_index_bar(
        &mut self,
        el: &'a Element,
        x: i32,
        y: i32,
        width: i32,
    ) -> Result<i32, String> {
        let tabs = el.name == "TabBar";
        if tabs {
            only(el, &["height", "selected", "onChange"])?;
        } else {
            only(el, &["height", "selected", "onChange", "material"])?;
        }
        // The opt-in follows this authored node through layout and reload.
        // It does not change a sibling or the window's portable backdrop.
        let glass = match find_prop(el, "material").map(|p| &p.value) {
            None => false,
            Some(PropValue::Expr(e))
                if matches!(&e.kind,
                ExprKind::Literal(Literal::Str(s)) if s.parts.iter().all(|p| matches!(p, StrPart::Lit(_))))
                    && render_label(e, &self.env) == "system-liquid-glass" =>
            {
                true
            }
            Some(_) => {
                return Err(
                    "native Segmented material must be the literal system-liquid-glass".into(),
                )
            }
        };
        let count = el.children.len();
        let component = el.name.as_str();
        let dynamic = tabs
            && el
                .children
                .iter()
                .any(|node| matches!(node, Node::If { .. }));
        if el.positional.is_some()
            || (!dynamic
                && !(ffi::UI_NATIVE_TABS_MIN.0 as usize..=ffi::UI_NATIVE_TABS_MAX.0 as usize)
                    .contains(&count))
        {
            return Err(format!(
                "native {component} needs two to eight static labels"
            ));
        }
        let name = ident(el, "selected")?;
        if !self.integers.contains(name) {
            return Err(format!(
                "native {component} selected needs a declared integer signal"
            ));
        }
        if find_prop(el, "onChange").is_some() {
            let h = handler(el, "onChange")?;
            if h.params.len() != 1
                || !matches!(parse_str_actions(h).as_slice(), [StrAction::TwoWay { name: n }] if n == name)
            {
                return Err(format!(
                    "native {component} onChange can only assign its selected signal"
                ));
            }
        }
        if dynamic {
            let index = self.controls.len();
            let (mut bar, maximum) = dynamic_tabs::DynamicTabs::prepare(self, el, index, name)?;
            let minimum_width = maximum as i32 * 48;
            if width < minimum_width {
                return Err("native TabBar cannot fit all conditional tabs".into());
            }
            let height = metric(el, "height", 56, 40, 32767)?;
            let mut control = ffi::UINativeControl {
                kind: ffi::UI_NATIVE_TABS_DYNAMIC.0 as i32,
                x,
                y,
                width,
                height,
                ..ffi::UINativeControl::default()
            };
            let mut info = root_item();
            bar.write_model(&self.env, &mut control, &mut info);
            self.container(control, info, Binding::Number(name.to_owned()))?;
            self.dynamic_tabs.push(bar);
            self.min_width = self.min_width.max(2 * x + minimum_width);
            return Ok(height);
        }
        let value = self
            .env
            .get(name)
            .and_then(|s| s.parse::<i32>().ok())
            .ok_or_else(|| format!("native {component} selected needs an integer value"))?;
        // Both SDL selection bars start at zero; its setter ignores invalid
        // indices without changing the backing MUI signal.
        let value = if (0..count as i32).contains(&value) {
            value
        } else {
            0
        };
        let mut titles = Vec::with_capacity(count);
        for node in &el.children {
            let Node::Element(item) = node else {
                return Err(format!("native {component} choices must be literal items"));
            };
            let valid = if tabs {
                matches!(item.name.as_str(), "TabItem" | "Tab" | "Item")
            } else {
                matches!(item.name.as_str(), "Segment" | "SegmentItem" | "Item")
            };
            if !valid {
                return Err(format!(
                    "native {component} does not support pages or arbitrary children"
                ));
            }
            titles.push(item_title(item, &self.env)?);
        }
        let labels = TabLabels::new(titles);
        let minimum_width = count as i32 * 48;
        if width < minimum_width {
            return Err(format!("native {component} does not fit the window"));
        }
        let height = metric(
            el,
            "height",
            if tabs {
                56
            } else if glass {
                48
            } else {
                36
            },
            if tabs {
                40
            } else if glass {
                42
            } else {
                30
            },
            32767,
        )?;
        self.container(
            ffi::UINativeControl {
                kind: if tabs {
                    ffi::UI_NATIVE_TABS
                } else if glass {
                    ffi::UI_NATIVE_SEGMENTED_SYSTEM_GLASS
                } else {
                    ffi::UI_NATIVE_SEGMENTED
                }
                .0 as i32,
                x,
                y,
                width,
                height,
                value,
                minimum: 0,
                maximum: count as i32 - 1,
                ..ffi::UINativeControl::default()
            },
            labels.info(),
            Binding::Number(name.to_owned()),
        )?;
        self.tab_labels.push(labels);
        self.min_width = self.min_width.max(2 * x + minimum_width);
        Ok(height)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const DOCUMENT: &str = include_str!("../../../../mui/examples/native_scroll_tabs.mui");

    fn form(doc: &Document) -> Result<Form<'_>, String> {
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        Form::prepare(doc, &crate::window_config(doc, "ActivityLog"))
    }

    #[test]
    fn scroll_preserves_document_coordinates_and_tab_signal() {
        let doc = mui_syntax::parse(DOCUMENT);
        let mut model = form(&doc).unwrap();
        assert!(model.has_tree);
        let tabs = model
            .controls
            .iter()
            .position(|c| c.kind == ffi::UI_NATIVE_TABS.0 as i32)
            .unwrap();
        let scroll = model
            .controls
            .iter()
            .position(|c| c.kind == ffi::UI_NATIVE_SCROLL.0 as i32)
            .unwrap();
        let first = scroll + 1;
        let last = scroll + 6;
        assert_eq!(model.info[tabs].itemCount, 2);
        assert_eq!(model.controls[tabs].value, 0);
        // The existing SDL TabBar ignores out-of-range programmatic values;
        // other consumers still read the changed signal.
        model.update("channel".into(), "3".into()).unwrap();
        assert_eq!(model.env.get("channel"), Some("3"));
        assert_eq!(model.controls[tabs].value, 0);
        assert_eq!(model.info[scroll].contentHeight, 272);
        assert_eq!(model.info[last].parent, scroll as i32);
        assert_eq!((model.controls[first].x, model.controls[first].y), (0, 0));
        assert_eq!(
            (model.controls[last].width, model.controls[last].y),
            (296, 236)
        );
        let parent_y = model.controls[scroll].y;
        model.layout(640, 420);
        assert_eq!(
            (model.controls[scroll].width, model.controls[scroll].y),
            (592, parent_y)
        );
        assert_eq!(
            (model.controls[last].width, model.controls[last].y),
            (296, 236)
        );
        model.event(tabs, 1, "").unwrap();
        assert_eq!(model.controls[tabs].value, 1);
        assert!(model
            .slots
            .iter()
            .any(|s| s.text.as_bytes() == b"Channel: 1"));
        model.event(last, 1, "").unwrap();
        assert!(model
            .slots
            .iter()
            .any(|s| s.text.as_bytes() == b"Opened: 1"));
    }

    #[test]
    fn tab_bars_sharing_a_signal_keep_their_own_valid_selection() {
        let source = r#"
App() {
  title: "Tab selection"
  width: 440
  height: 320
  entry: Selection
}
view Selection() {
  mut channel = signal(5)
  VStack(width: Window.width, height: Window.height, alignment: stretch, padding: 24) {
    TabBar(selected: channel) {
      TabItem("First")
      TabItem("Second")
    }
    TabBar(selected: channel, onChange: { |v| channel = v }) {
      TabItem("First")
      TabItem("Second")
      TabItem("Third")
    }
    Text("Channel: ${channel}")
  }
}
"#;
        let doc = mui_syntax::parse(source);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let mut model = Form::prepare(&doc, &crate::window_config(&doc, "Selection")).unwrap();
        assert_eq!(model.env.get("channel"), Some("5"));
        assert_eq!([model.controls[0].value, model.controls[1].value], [0, 0]);
        model.event(0, 1, "").unwrap();
        assert_eq!([model.controls[0].value, model.controls[1].value], [1, 1]);
        model.event(1, 2, "").unwrap();
        assert_eq!(model.env.get("channel"), Some("2"));
        assert_eq!([model.controls[0].value, model.controls[1].value], [1, 2]);
        model.event(0, 0, "").unwrap();
        assert_eq!([model.controls[0].value, model.controls[1].value], [0, 0]);
    }

    #[test]
    fn segmented_aliases_share_selection_but_keep_a_distinct_native_kind() {
        let source = r#"
App() {
  width: 400
  height: 240
  entry: Segments
}
view Segments() {
  mut mode = signal(1)
  VStack(width: Window.width, height: Window.height, alignment: stretch, padding: 16) {
    SegmentedControl(selected: mode, onChange: { |v| mode = v }) {
      Segment("Overview")
      SegmentItem(title: "Assets")
      Item(label: "History")
    }
    Text("Mode: ${mode}")
  }
}
"#;
        for name in ["SegmentedControl", "Segmented"] {
            let src = source.replace("SegmentedControl", name);
            let doc = mui_syntax::parse(&src);
            let cfg = crate::window_config(&doc, "Segments");
            let mut model = Form::prepare(&doc, &cfg).unwrap();
            assert_eq!(model.controls[0].kind, ffi::UI_NATIVE_SEGMENTED.0 as i32);
            assert_eq!(model.controls[0].height, 36);
            assert_eq!(model.controls[0].value, 1);
            assert_eq!(model.info[0].itemCount, 3);
            model.event(0, 2, "").unwrap();
            assert_eq!(model.env.get("mode"), Some("2"));
            assert_eq!(model.slots[1].text.to_str().unwrap(), "Mode: 2");
            model.update("mode".into(), "3".into()).unwrap();
            assert_eq!(model.controls[0].value, 2);
            assert_eq!(model.slots[1].text.to_str().unwrap(), "Mode: 3");
        }
        for (before, after) in [
            (
                "Segment(\"Overview\")",
                "Segment(\"Overview\", symbol: \"O\")",
            ),
            ("Segment(\"Overview\")", "Segment(\"${mode}\")"),
            ("mode = v", "mode = 0"),
        ] {
            let src = source.replace(before, after);
            assert_ne!(src, source);
            let doc = mui_syntax::parse(&src);
            assert!(doc.errors.is_empty(), "{:?}", doc.errors);
            assert!(Form::prepare(&doc, &crate::window_config(&doc, "Segments")).is_err());
        }
    }

    #[test]
    fn system_glass_follows_only_explicit_authored_segmented_controls() {
        let source = r#"
App() {
  width: 400
  height: 320
  entry: GlassOptions
}
view GlassOptions() {
  mut mode = signal(1)
  VStack(width: Window.width, height: Window.height, alignment: stretch, padding: 16) {
    SegmentedControl(selected: mode) {
      Segment("Day")
      Segment("Night")
    }
    SegmentedControl(selected: mode, material: "system-liquid-glass") {
      Segment("Day")
      Segment("Night")
    }
    Segmented(selected: mode, material: "system-liquid-glass", height: 49) {
      Segment("Day")
      Segment("Night")
    }
  }
}
"#;
        let doc = mui_syntax::parse(source);
        let mut model = Form::prepare(&doc, &crate::window_config(&doc, "GlassOptions")).unwrap();
        assert_eq!(model.material, ffi::UI_NATIVE_MATERIAL_NONE.0 as i32);
        assert_eq!(model.controls[0].kind, ffi::UI_NATIVE_SEGMENTED.0 as i32);
        assert_eq!(model.controls[0].height, 36);
        for c in &model.controls[1..] {
            assert_eq!(c.kind, ffi::UI_NATIVE_SEGMENTED_SYSTEM_GLASS.0 as i32);
        }
        assert_eq!(model.controls[1].height, 48);
        assert_eq!(model.controls[2].height, 49);
        model.event(1, 0, "").unwrap();
        assert!(model.controls.iter().all(|c| c.value == 0));
        for (old, new) in [
            ("system-liquid-glass", "unknown"),
            ("height: 49", "height: 40"),
            ("system-liquid-glass", "${mode}"),
        ] {
            let unusable = mui_syntax::parse(&source.replace(old, new));
            assert!(
                Form::prepare(&unusable, &crate::window_config(&unusable, "GlassOptions")).is_err()
            );
        }
    }

    #[test]
    fn nested_scroll_keeps_local_document_geometry_on_resize() {
        let doc = mui_syntax::parse(include_str!(
            "../../../../mui/examples/native_nested_scroll.mui"
        ));
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let cfg = crate::window_config(&doc, "WorkspaceBrowser");
        let mut model = Form::prepare(&doc, &cfg).unwrap();
        let scrolls: Vec<_> = model
            .controls
            .iter()
            .enumerate()
            .filter_map(|(i, c)| (c.kind == ffi::UI_NATIVE_SCROLL.0 as i32).then_some(i))
            .collect();
        let [outer, inner, gallery]: [usize; 3] = scrolls.try_into().unwrap();
        assert_eq!(model.info[inner].parent, outer as i32);
        let c = &model.controls[inner];
        assert_eq!(
            (c.x, c.y, c.width, c.height, c.minimum),
            (0, 46, 344, 100, 532)
        );
        assert_eq!(model.info[inner].contentHeight, 136);
        let archive = inner + 3;
        assert_eq!(model.info[archive].parent, inner as i32);
        assert_eq!(model.controls[archive].y, 100);
        assert_eq!(model.controls[gallery].minimum, 684);
        assert_eq!(model.info[gallery].contentHeight, 36);
        model.layout(630, 450);
        assert_eq!(model.controls[outer].width, 582);
        assert_eq!(model.controls[inner].width, 344);
        assert_eq!(model.controls[archive].width, 532);
        model.event(archive, 1, "").unwrap();
        assert_eq!(model.slots.last().unwrap().text.to_bytes(), b"Opened: 1");
    }

    #[test]
    fn conditional_tabs_change_membership_without_losing_supported_selection() {
        let source = include_str!("../../../../mui/examples/native_dynamic_tabs.mui");
        let doc = mui_syntax::parse(source);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let mut form = Form::prepare(&doc, &crate::window_config(&doc, "WorkspaceTabs")).unwrap();
        let choices = |model: &Form<'_>| {
            let m = &model.info[0];
            // SAFETY: the prepared Form keeps its label table and strings alive.
            unsafe { std::slice::from_raw_parts(m.items, m.itemCount as usize) }
                .iter()
                .map(|&p| unsafe { CStr::from_ptr(p) }.to_str().unwrap().to_owned())
                .collect::<Vec<_>>()
        };
        assert_eq!(choices(&form), ["Overview", "History"]);
        assert_eq!(form.controls[0].value, 1);
        form.event(2, 1, "").unwrap();
        assert_eq!(choices(&form), ["Overview", "History", "Archive"]);
        assert_eq!(form.controls[0].value, 1);
        form.event(0, 2, "").unwrap();
        form.event(3, 1, "").unwrap();
        assert_eq!(choices(&form), ["Overview", "History"]);
        assert_eq!(form.controls[0].value, 0);
        assert_eq!(form.env.get("selected"), Some("2"));
    }

    #[test]
    fn fixed_grid_and_scrolling_collections_route_native_children() {
        let source = include_str!("../../../../mui/examples/native_grids_and_lists.mui");
        let doc = mui_syntax::parse(source);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let cfg = crate::window_config(&doc, "Collection");
        let mut model = Form::prepare(&doc, &cfg).unwrap();
        assert_eq!((model.controls[1].x, model.controls[2].x), (24, 236));
        assert_eq!(model.controls[1].y, model.controls[2].y);
        assert_eq!(model.info[3].contentHeight, 154);
        assert_eq!(model.info[6].parent, 3);
        assert_eq!((model.controls[6].x, model.controls[6].y), (8, 104));
        assert_eq!(model.info[7].contentHeight, 126);
        assert_eq!(model.info[9].parent, 7);
        assert_eq!((model.controls[9].x, model.controls[10].y), (186, 68));
        model.layout(640, 490);
        assert_eq!(model.controls[7].width, 416);
        assert_eq!(model.controls[2].x, 236);
        model.event(10, 1, "").unwrap();
        assert_eq!(model.slots.last().unwrap().text.to_bytes(), b"Opened: 1");

        let oversized = source.replace("width: 148", "width: 180");
        let doc = mui_syntax::parse(&oversized);
        assert!(Form::prepare(&doc, &cfg).is_err());
    }

    #[test]
    fn nonmodal_popup_keeps_absolute_geometry_and_tracks_a_signal() {
        let source = include_str!("../../../../mui/examples/native_popup.mui");
        let doc = mui_syntax::parse(source);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let cfg = crate::window_config(&doc, "PopupForm");
        let mut model = Form::prepare(&doc, &cfg).expect("popup model");
        let index = model.controls.iter().position(|c| c.kind == ffi::UI_NATIVE_POPUP.0 as i32).unwrap();
        assert_eq!(model.controls[index].value, 0);
        assert_eq!(model.info[index + 2].parent, index as i32);
        let before = model.controls[index];
        assert_eq!(before.width, 272);
        model.event(1, 1, "").unwrap(); // Open options
        assert_eq!(model.controls[index].value, 1);
        model.layout(cfg.width + 80, cfg.height + 30);
        let after = model.controls[index];
        assert_eq!((before.x, before.y, before.width), (after.x, after.y, after.width));
        model.event(index + 2, 1, "").unwrap(); // Close options
        assert_eq!(model.controls[index].value, 0);
        let start = source.find("    Popup(").unwrap();
        let end = start + source[start..].find("\n    }\n").unwrap() + "\n    }\n".len();
        let insert = source.find("    Text(").unwrap();
        let reordered = format!("{}{}{}{}", &source[..insert], &source[start..end],
                                &source[insert..start], &source[end..]);
        let reordered = mui_syntax::parse(&reordered);
        assert!(reordered.errors.is_empty(), "{:?}", reordered.errors);
        let reordered = Form::prepare(&reordered, &cfg).expect("first-in-source popup");
        assert_eq!(reordered.controls[index].kind, ffi::UI_NATIVE_POPUP.0 as i32);
        assert!(reordered.info[(index + 1)..].iter().all(|child| child.parent == index as i32));
        for replacement in ["x: 420", "radius: 12", "x: -1"] {
            let malformed = mui_syntax::parse(&source.replace("x: 124", replacement));
            assert!(Form::prepare(&malformed, &cfg).is_err(), "{replacement}");
        }
    }

    #[test]
    fn modal_dialog_centers_and_reacts_to_its_visibility_signal() {
        let source = include_str!("../../../../mui/examples/native_dialog.mui");
        let doc = mui_syntax::parse(source);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let cfg = crate::window_config(&doc, "PublishReview");
        let mut model = Form::prepare(&doc, &cfg).unwrap();
        let dialog = 3;
        assert_eq!(model.controls[dialog].kind, ffi::UI_NATIVE_DIALOG.0 as i32);
        assert_eq!(model.controls[dialog].value, 0);
        assert_eq!(model.slots[dialog].text.to_bytes(), b"Review changes");
        assert_eq!(model.info[dialog + 2].parent, dialog as i32);
        assert_eq!(
            (model.controls[dialog].x, model.controls[dialog].y),
            (63, 53)
        );
        model.event(1, 1, "").unwrap();
        assert_eq!(model.controls[dialog].value, 1);
        model.layout(600, 400);
        assert_eq!(
            (model.controls[dialog].x, model.controls[dialog].y),
            (132, 107)
        );
        model.event(dialog + 2, 1, "").unwrap();
        assert_eq!(model.controls[dialog].value, 0);
    }

    #[test]
    fn unsupported_scroll_and_tab_behavior_fail_closed() {
        for (before, after) in [
            ("dragScroll: false", "dragScroll: true"),
            (
                "dragScroll: false",
                "dragScroll: false, direction: horizontal",
            ),
            ("dragScroll: false", "dragScroll: false, scrollbar: false"),
            ("width: 296", "width: 430"),
            (
                "TabItem(\"History\")",
                "TabItem(\"History\", symbol: \"H\")",
            ),
        ] {
            let src = DOCUMENT.replace(before, after);
            assert_ne!(src, DOCUMENT);
            let doc = mui_syntax::parse(&src);
            assert!(form(&doc).is_err(), "{after}");
        }
    }
}
