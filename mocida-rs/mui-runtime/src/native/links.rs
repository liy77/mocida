//! Trusted authors may bind a literal URL to a stock native link. Mounting
//! a document, re-layout, and automated button probes do not open it.
use super::*;

pub(super) fn url(el: &Element) -> Result<CString, String> {
    only(el, &["width", "height", "to", "href", "url"])?;
    let label = el.positional.as_ref().ok_or("native Link needs a text label")?;
    let label = assets::literal(label)
        .map_err(|_| "native Link label must be literal plain text")?;
    if label.len() > 1024 || label.contains(['<', '>']) {
        return Err("native Link label must be plain text without angle brackets".into());
    }
    let url = assets::value(el, &["to", "href", "url"], None)?.unwrap_or(label);
    let url = CString::new(url).map_err(|_| "NUL in native Link destination")?;
    // SAFETY: CString remains live and is bounded/validated by the shared policy.
    if unsafe { ffi::UINative_LinkUrlAllowed(url.as_ptr()) } != 1 {
        return Err("native Link needs a literal http(s) URL with no credentials".into());
    }
    Ok(url)
}

pub(super) fn activate(uri: &CStr, value: i32, text: &str, open: impl FnOnce(&CStr))
    -> Result<(), &'static str> {
    if value != 1 || uri.to_bytes() != text.as_bytes() ||
        unsafe { ffi::UINative_LinkUrlAllowed(uri.as_ptr()) } != 1 {
        return Err("invalid native Link activation");
    }
    open(uri);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn authored_aliases_mount_without_open_and_only_matching_activation_calls_opener() {
        let source = include_str!("../../../../mui/examples/native_links.mui");
        let doc = mui_syntax::parse(source);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let cfg = crate::window_config(&doc, "NativeLinks");
        let form = Form::prepare(&doc, &cfg).expect("Link aliases must preflight");
        let mut urls = Vec::new();
        for (slot, control) in form.slots.iter().zip(&form.controls) {
            let Binding::Link(uri) = &slot.binding else { continue };
            assert_eq!(control.kind, ffi::UI_NATIVE_LINK.0 as i32);
            assert_eq!(control.assetPath, uri.as_ptr());
            let s = uri.to_str().unwrap();
            assert!(activate(uri, 0, s, |_| panic!("opened before activation")).is_err());
            assert!(activate(uri, 1, "https://unexpected.test", |_| panic!("opened wrong URL")).is_err());
            activate(uri, 1, s, |u| urls.push(u.to_str().unwrap().to_owned())).unwrap();
        }
        assert_eq!(urls, [
            "https://example.test/guide",
            "http://example.test:8080/?page=2&lang=pt",
            "https://example.test/reference",
        ]);
        for invalid in [
            source.replace("https://example.test/guide", "file:///etc/passwd"),
            source.replace(r#"to: "https://example.test/guide""#, "to: destination"),
            source.replace("Read guide", "</a><a>fake"),
        ] {
            let doc = mui_syntax::parse(&invalid);
            assert!(Form::prepare(&doc, &cfg).is_err());
        }
    }
}
