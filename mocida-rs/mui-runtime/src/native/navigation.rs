//! Standalone links and in-content NavBar with OS radio groups and independent
//! brand and menu actions.
use super::*;

fn text(el: &Element, prop: &str) -> Result<Option<String>, String> {
    let Some(p) = find_prop(el, prop) else {
        return Ok(None);
    };
    let PropValue::Expr(e) = &p.value else {
        return Err(format!("{}: {prop} needs a static label", el.name));
    };
    static_text(e)
        .map(Some)
        .ok_or_else(|| format!("{}: {prop} needs a static label", el.name))
}

fn static_text(expr: &Expr) -> Option<String> {
    let ExprKind::Literal(Literal::Str(template)) = &expr.kind else {
        return None;
    };
    let parts: Option<Vec<_>> = template
        .parts
        .iter()
        .map(|part| match part {
            StrPart::Lit(s) => Some(s.as_str()),
            _ => None,
        })
        .collect();
    let value = parts?.concat();
    (!value.is_empty() && value.len() <= 256 && !value.contains(['\n', '\r', '\0']))
        .then_some(value)
}

fn title(el: &Element) -> Result<String, String> {
    if !el.children.is_empty() {
        return Err("native navigation items cannot contain content".into());
    }
    let mut name = match el.positional.as_ref() {
        Some(expr) => Some(static_text(expr).ok_or("native navigation labels must be literal")?),
        None => None,
    };
    for key in ["title", "label"] {
        if let Some(label) = text(el, key)? {
            if name.is_some() {
                return Err("native navigation item needs one label".into());
            }
            name = Some(label);
        }
    }
    name.ok_or_else(|| "missing native navigation item label".into())
}

fn alias(el: &Element, keys: &[&str]) -> Result<Option<String>, String> {
    let mut result = None;
    for &key in keys {
        if let Some(value) = text(el, key)? {
            if result.replace(value).is_some() {
                return Err(format!("{} has duplicate aliases", el.name));
            }
        }
    }
    Ok(result)
}

fn flag(el: &Element, props: &[&str]) -> Result<bool, String> {
    let mut values = props.iter().filter_map(|prop| find_prop(el, prop));
    let Some(p) = values.next() else {
        return Ok(false);
    };
    if values.next().is_some() {
        return Err("duplicate native navigation menu properties".into());
    }
    if let PropValue::Expr(e) = &p.value {
        if let ExprKind::Literal(Literal::Bool(flag)) = e.kind {
            return Ok(flag);
        }
    }
    Err("native NavBar menu visibility must be a literal Boolean".into())
}

fn page_signal(el: &Element, form: &Form<'_>) -> Result<Option<String>, String> {
    let has_page = find_prop(el, "page").is_some();
    let name = if has_page {
        text(el, "page")?
    } else if form.env.get("page").is_some() && !form.integers.contains("page") {
        Some("page".into())
    } else {
        None
    };
    if let Some(name) = name.as_ref() {
        if form.integers.contains(name) || form.env.get(name).is_none() {
            return Err("native NavBar page requires a string signal name".into());
        }
    }
    Ok(name)
}

/// The external address of a composed `Button(href: ...)`.
pub(super) fn button_href(el: &Element) -> Result<Option<String>, String> {
    let Some(target) = text(el, "href")? else {
        return Ok(None);
    };
    if el.name != "Button" {
        return Err(format!("{}: href is only supported on Button", el.name));
    }
    let mail = target.strip_prefix("mailto:").is_some_and(|address| {
        let (user, host) = address.split_once('@').unwrap_or(("", ""));
        !user.is_empty()
            && host.contains('.')
            && address
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || b"@._+-".contains(&b))
            && !host.contains('@')
    });
    let web = target != "about:blank" && native_web_url(&target) && !target.contains('"');
    if !mail && !web {
        return Err("Button href needs a literal HTTP(S) or mailto address".into());
    }
    Ok(Some(target))
}

pub(super) struct Link {
    // Keeps the immutable assetPath alive across the synchronous native call.
    url: Option<CString>,
    pub(super) topic: Option<String>,
    pub(super) action: Option<HandlerAction>,
}

impl Form<'_> {
    pub(super) fn link(&self, el: &Element, c: &mut ffi::UINativeControl) -> Result<Link, String> {
        only(el, &["width", "height", "to", "href", "url", "onClick"])?;
        let label = title(el)?;
        let target = alias(el, &["to", "href", "url"])?.unwrap_or(label);
        let (topic, href) = crate::resolve_link_href(&target);
        let action = self.nav_action(el, &["onClick"])?;
        let url = if let Some(topic) = topic.as_deref() {
            if topic.is_empty()
                || !topic.bytes().all(|b| b.is_ascii_alphanumeric() || b"-_/.".contains(&b))
                || (action.is_none() && !["docs_topic", "page"].iter().any(|&name| {
                    self.env.get(name).is_some() && !self.integers.contains(name)
                }))
            {
                return Err("native docs link needs a topic and a navigation signal or callback".into());
            }
            None
        } else if native_web_url(&href) && href != "about:blank" && !href.contains('"') {
            Some(CString::new(href).map_err(|_| "NUL in link")?)
        } else {
            return Err("native links require a literal docs topic or HTTP(S) URL".into());
        };
        let link = Link { url, topic, action };
        if let Some(url) = &link.url {
            c.assetPath = url.as_ptr();
        }
        c.fontSize = 15;
        Ok(link)
    }

    fn nav_action(&self, el: &Element, aliases: &[&str]) -> Result<Option<HandlerAction>, String> {
        let mut props = aliases
            .iter()
            .copied()
            .filter(|key| find_prop(el, key).is_some());
        let Some(key) = props.next() else {
            return Ok(None);
        };
        if props.next().is_some() {
            return Err("duplicate native NavBar callbacks".into());
        }
        let h = handler(el, key)?;
        match h.action() {
            Some(a @ (HandlerAction::SetInt { .. } | HandlerAction::AddAssign { .. }))
                if h.params.is_empty() && self.integers.contains(a.name()) =>
            {
                Ok(Some(a))
            }
            _ => Err(format!(
                "native {} {key} needs a simple integer-signal action", el.name
            )),
        }
    }

    fn nav_slot(
        &mut self,
        mut control: ffi::UINativeControl,
        label: String,
        binding: Binding,
        right: Option<i32>,
    ) -> Result<(), String> {
        if self.controls.len() >= 1024 {
            return Err("native forms support at most 1024 controls".into());
        }
        let text = CString::new(label).map_err(|_| "NUL in label")?;
        control.text = text.as_ptr();
        self.slots.push(Slot {
            label: None,
            depends_on: Vec::new(),
            binding,
            fixed_width: Some(control.width),
            trailing: right,
            bottom: None,
            text,
        });
        self.controls.push(control);
        self.info.push(containers::root_item());
        Ok(())
    }

    pub(super) fn push_navigation(
        &mut self,
        el: &Element,
        x: i32,
        y: i32,
        width: i32,
    ) -> Result<i32, String> {
        only(
            el,
            &[
                "brand",
                "title",
                "selected",
                "onChange",
                "page",
                "onBrandClick",
                "onLogoClick",
                "onMenuClick",
                "menu",
                "menuVisible",
                "height",
            ],
        )?;
        if el.positional.is_some() {
            return Err("native NavBar expects named properties".into());
        }
        let selection = ident(el, "selected")?;
        if !self.integers.contains(selection) {
            return Err("native NavBar selected needs an integer signal".into());
        }
        if find_prop(el, "onChange").is_some() {
            let h = handler(el, "onChange")?;
            if h.params.len() != 1
                || !matches!(parse_str_actions(h).as_slice(),
                [StrAction::TwoWay { name }] if name == selection)
            {
                return Err("native NavBar onChange can bind the selected signal".into());
            }
        }
        let index = self
            .env
            .get(selection)
            .and_then(|n| n.parse::<usize>().ok())
            .ok_or("invalid initial navigation selection")?;
        let page = page_signal(el, self)?;
        let mut brand = alias(el, &["brand", "title"])?.unwrap_or_else(|| "App".into());
        let mut override_present = false;
        let mut nav_items = Vec::new();
        for child in &el.children {
            let Node::Element(child) = child else {
                return Err("native navigation expects static items".into());
            };
            match child.name.as_str() {
                "NavBrand" if !override_present => {
                    only(child, &["title", "label"])?;
                    brand = title(child)?;
                    override_present = true;
                }
                "NavItem" | "Item" | "Link" => {
                    only(child, &["title", "label", "value", "page", "id"])?;
                    let label = title(child)?;
                    let value = alias(child, &["value", "page", "id"])?;
                    nav_items.push((label, value));
                }
                _ => {
                    return Err(format!(
                        "unsupported native navigation child: {}",
                        child.name
                    ))
                }
            }
        }
        if !(2..=8).contains(&nav_items.len()) || index >= nav_items.len() {
            return Err("native NavBar needs 2..8 links and a valid initial index".into());
        }
        let brand_action = self.nav_action(el, &["onBrandClick", "onLogoClick"])?;
        let show_menu = flag(el, &["menu", "menuVisible"])?;
        let menu_action = self.nav_action(el, &["onMenuClick"])?;
        if show_menu != menu_action.is_some() {
            return Err("native NavBar menu needs menu: true and onMenuClick".into());
        }
        let height = metric(el, "height", 56, 36, 90)?;
        let standard_width = |label: &str| (label.chars().count() as i32 * 9 + 30).max(64);
        let brand_width = standard_width(&brand).max(96);
        let gap = 8;
        let menu_width = if show_menu { 82 } else { 0 };
        let links = nav_items
            .iter()
            .map(|(label, _)| standard_width(label) + gap)
            .sum::<i32>();
        let needed = brand_width + links + menu_width + if show_menu { gap } else { 0 };
        if needed > width {
            return Err("native NavBar links do not fit".into());
        }
        self.min_width = self.min_width.max(2 * x + needed);
        let group = self.group_for(&format!("\0nav:{}", self.controls.len()), selection)?;
        let mut left = x;
        let brand_kind = if brand_action.is_some() {
            ffi::UI_NATIVE_BUTTON
        } else {
            ffi::UI_NATIVE_TEXT
        };
        self.nav_slot(
            ffi::UINativeControl {
                kind: brand_kind.0 as i32,
                x: left,
                y,
                width: brand_width,
                height,
                bold: 1,
                ..Default::default()
            },
            brand,
            brand_action.map_or(Binding::None, Binding::Click),
            None,
        )?;
        left += brand_width + gap;
        for (i, (label, value)) in nav_items.into_iter().enumerate() {
            let width = standard_width(&label);
            self.nav_slot(
                ffi::UINativeControl {
                    kind: ffi::UI_NATIVE_RADIO.0 as i32,
                    x: left,
                    y,
                    width,
                    height,
                    minimum: group,
                    maximum: ffi::UI_NATIVE_RADIO_LINK.0 as i32,
                    value: i32::from(i == index),
                    ..Default::default()
                },
                label,
                Binding::Radio(radios::Choice {
                    signal: selection.to_owned(),
                    value: i.to_string(),
                    group,
                    page: page.clone().zip(value),
                }),
                None,
            )?;
            left += width + gap;
        }
        if let Some(action) = menu_action {
            self.nav_slot(
                ffi::UINativeControl {
                    kind: ffi::UI_NATIVE_BUTTON.0 as i32,
                    x: x + width - menu_width,
                    y,
                    width: menu_width,
                    height,
                    ..Default::default()
                },
                "Menu".into(),
                Binding::Click(action),
                Some(x + menu_width),
            )?;
        }
        Ok(height)
    }
}

#[test]
fn standalone_links_route_topics_and_validate_targets() {
    let source = include_str!("../../../../mui/examples/native_links.mui");
    let doc = mui_syntax::parse(source);
    assert!(doc.errors.is_empty(), "{:?}", doc.errors);
    let cfg = crate::window_config(&doc, "GuideLinks");
    let mut form = Form::prepare(&doc, &cfg).unwrap();
    for control in &form.controls[1..=3] {
        assert_eq!(control.kind, ffi::UI_NATIVE_LINK.0 as i32);
    }
    assert!(form.controls[1].assetPath.is_null());
    assert!(form.controls[2].assetPath.is_null());
    assert!(!form.controls[3].assetPath.is_null());
    assert!(form.event(1, 0, "").is_err());
    form.event(1, 1, "").unwrap();
    assert_eq!(form.env.get("docs_nav"), Some("0"));
    assert_eq!(form.slots[0].text.to_str().unwrap(), "Guide / docs / install / visits 1");
    form.event(2, 1, "").unwrap();
    assert_eq!(form.slots[0].text.to_str().unwrap(), "Guide / docs / packages / visits 2");
    for target in [
        "file:///tmp/local",
        "mailto:a@example.com",
        "about:blank",
        "https://user@example.org/",
        "https://a b",
        "https://${page}",
        "javascript:alert(1)",
    ] {
        let bad = mui_syntax::parse(&source.replace("https://github.com/liy77/mocida", target));
        assert!(Form::prepare(&bad, &cfg).is_err(), "{target}");
    }
}
