//! Styled paragraphs: chat markup, line breaks and clickable links in one wrapped text,
//! measured by the platform's own layout so a bubble fits its words exactly.
use super::*;

const BOLD: u32 = 1;
const ITALIC: u32 = 2;
const STRIKE: u32 = 4;
const MONO: u32 = 8;
const LINK: u32 = 16;

#[repr(C)]
#[derive(Clone, Copy)]
struct Span {
    start: u32,
    length: u32,
    style: u32,
}
#[cfg(windows)]
extern "C" {
    fn UIRich_Create(text: *const u16, length: u32, spans: *const Span, count: u32, size: f32, max: f32) -> *mut std::ffi::c_void;
    fn UIRich_Destroy(rich: *mut std::ffi::c_void);
    fn UIRich_Metrics(rich: *mut std::ffi::c_void, length: u32, out: *mut f32) -> i32;
    fn UIRich_Range(rich: *mut std::ffi::c_void, start: u32, length: u32, out: *mut f32, capacity: i32) -> i32;
    fn UIRich_Draw(p: *const ffi::UICanvasPainter, rich: *mut std::ffi::c_void, x: f32, y: f32, scale: f32, clip: *const f32, color: u32, link: u32) -> i32;
}
pub(super) struct Rich {
    #[cfg(windows)]
    raw: *mut std::ffi::c_void,
    pub width: f32,
    pub height: f32,
    /// Where the last line ends, and its top and height.
    pub end: (f32, f32, f32),
    /// Boxes of each link, relative to the text, and its address.
    pub links: Vec<(Vec<Rect>, String)>,
    pub blocks: Vec<(f32, f32)>,
}
impl Drop for Rich {
    fn drop(&mut self) {
        #[cfg(windows)]
        unsafe {
            UIRich_Destroy(self.raw)
        }
    }
}
impl Rich {
    #[cfg(windows)]
    fn new(source: &str, size: f32, max: f32) -> Option<Self> {
        let parsed = parse(source);
        let size = if parsed.emoji { size * 2.4 } else { size };
        let text: Vec<u16> = parsed.text.encode_utf16().take(60_000).collect();
        let length = text.len() as u32;
        let raw = unsafe {
            UIRich_Create(text.as_ptr(), length, parsed.spans.as_ptr(), parsed.spans.len() as u32, size, max.max(1.))
        };
        if raw.is_null() {
            return None;
        }
        let mut out = Self { raw, width: 0., height: 0., end: (0., 0., 0.), blocks: Vec::new(), links: Vec::new() };
        let mut m = [0f32; 5];
        if unsafe { UIRich_Metrics(raw, length, m.as_mut_ptr()) } == 0 {
            return None;
        }
        (out.width, out.height, out.end) = (m[0].ceil(), m[1].ceil(), (m[2].ceil(), m[3], m[4]));
        // Measure after line wrapping, including a fence still being streamed.
        for (first, last) in parsed.blocks {
            let mut a = [0f32; 4];
            let mut b = [0f32; 4];
            if first < length && last > first && unsafe {
                UIRich_Range(raw, first, 1, a.as_mut_ptr(), 1) > 0
                    && UIRich_Range(raw, last.min(length) - 1, 1, b.as_mut_ptr(), 1) > 0
            } {
                out.blocks.push((a[1], b[1] + b[3] - a[1]));
            }
        }
        for (start, length, url) in parsed.links {
            let mut boxes = [0f32; 64];
            let n = unsafe { UIRich_Range(raw, start, length, boxes.as_mut_ptr(), 16) } as usize;
            let boxes = boxes.chunks_exact(4).take(n).map(|b| Rect::new(b[0], b[1], b[2], b[3])).collect();
            out.links.push((boxes, url));
        }
        Some(out)
    }
    #[cfg(not(windows))]
    fn new(_: &str, _: f32, _: f32) -> Option<Self> {
        None
    }
    #[allow(clippy::too_many_arguments)]
    pub fn draw(&self, p: &mut CanvasPainter<'_>, x: f32, y: f32, scale: f32, clip: [f32; 4], color: u32, link: u32) -> bool {
        #[cfg(windows)]
        unsafe {
            UIRich_Draw(p.raw(), self.raw, x, y, scale, clip.as_ptr(), color, link) != 0
        }
        #[cfg(not(windows))]
        {
            let _ = (p, x, y, scale, clip, color, link);
            true
        }
    }
}

type Key = (String, u32, u32);
thread_local! {
    static LAID: RefCell<(u64, HashMap<Key, (Rc<Rich>, u64)>)> = RefCell::default();
}
/// The paragraph laid out at this size and width. Recent ones are kept between frames.
pub(super) fn layout(text: &str, size: f32, max: f32) -> Option<Rc<Rich>> {
    let key = (text.to_owned(), size.to_bits(), max.to_bits());
    LAID.with(|l| {
        let l = &mut *l.borrow_mut();
        l.0 += 1;
        let now = l.0;
        if let Some((rich, used)) = l.1.get_mut(&key) {
            *used = now;
            return Some(rich.clone());
        }
        if l.1.len() > 400 {
            l.1.retain(|_, v| now - v.1 < 200);
        }
        let rich = Rc::new(Rich::new(text, size, max)?);
        l.1.insert(key, (rich.clone(), now));
        Some(rich)
    })
}

struct Parsed {
    text: String,
    blocks: Vec<(u32, u32)>,
    spans: Vec<Span>,
    links: Vec<(u32, u32, String)>,
    /// One to three emoji and nothing else, shown larger.
    emoji: bool,
}
fn is_emoji(c: char) -> bool {
    matches!(c as u32, 0x1F000..=0x1FAFF | 0x2600..=0x27BF | 0x2B00..=0x2BFF | 0x2190..=0x21FF | 0x2300..=0x23FF)
}
/// The address behind a word, if it is one: a full URL, `www.`, a mail address or a known domain.
fn address(word: &str) -> Option<String> {
    let lower = word.to_ascii_lowercase();
    if lower.starts_with("http://") || lower.starts_with("https://") {
        return (lower.len() > 10).then(|| word.to_owned());
    }
    if !word.is_ascii() {
        return None;
    }
    let host = lower.split(['/', '?', '#']).next().unwrap_or("");
    let labels: Vec<&str> = host.rsplit('@').next()?.split('.').collect();
    let known = ["com", "br", "net", "org", "io", "me", "gg", "tv", "app", "dev", "gov", "edu", "ly", "co", "be", "store", "shop", "info"];
    let named = labels.len() >= 2
        && labels.iter().all(|l| !l.is_empty() && l.chars().all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_'))
        && known.contains(labels.last()?)
        && labels[0].chars().any(|c| c.is_ascii_alphabetic());
    if !named {
        return None;
    }
    if host.contains('@') {
        return (host.matches('@').count() == 1 && !host.starts_with('@')).then(|| format!("mailto:{word}"));
    }
    Some(format!("https://{word}"))
}
fn parse(source: &str) -> Parsed {
    let c: Vec<char> = source.replace("\r\n", "\n").replace('\u{2028}', "\n").chars().collect();
    let mut style = vec![0u32; c.len()];
    let mut hidden = vec![false; c.len()];
    let mut links = Vec::new();
    let mut blocks = Vec::new();
    let mut open = None;
    let mut start = 0;
    while start < c.len() {
        let end = start + c[start..].iter().position(|&v| v == '\n').unwrap_or(c.len() - start);
        let p = start + c[start..end].iter().take_while(|&&v| v == ' ').take(3).count();
        let mark = c.get(p).copied().unwrap_or(' ');
        let run = c[p..end].iter().take_while(|&&v| v == mark).count();
        if let Some((marker, width, first)) = open {
            if marker == mark && run >= width && c[p + run..end].iter().all(|v| v.is_whitespace()) {
                hidden[start..end].fill(true);
                blocks.push((first, start.saturating_sub(1).max(first)));
                open = None;
            } else {
                style[start..end].fill(MONO);
            }
        } else if (mark == '`' || mark == '~') && run >= 3 {
            hidden[start..p + run].fill(true);
            style[p + run..end].fill(BOLD | MONO);
            open = Some((mark, run, p + run));
        } else if mark == '#' && run <= 6 && c.get(p + run) == Some(&' ') {
            hidden[p..p + run + 1].fill(true);
            style[p + run + 1..end].fill(BOLD);
        } else if mark == '>' && c.get(p + 1) == Some(&' ') {
            style[p..end].fill(ITALIC);
        }
        start = end + 1;
    }
    if let Some((_, _, first)) = open {
        blocks.push((first, c.len()));
    }
    // Links first: their own _ and ~ are not markup.
    let mut i = 0;
    while i < c.len() {
        if c[i].is_whitespace() || style[i] & MONO != 0 || hidden[i] {
            i += 1;
            continue;
        }
        let mut end = i;
        while end < c.len() && !c[end].is_whitespace() {
            end += 1;
        }
        let next = end;
        while i < end && matches!(c[i], '*' | '_' | '~' | '(' | '[' | '"' | '\'' | '<') {
            i += 1;
        }
        while end > i && matches!(c[end - 1], '*' | '_' | '~' | ')' | ']' | '"' | '\'' | '>' | '.' | ',' | ';' | ':' | '!' | '?') {
            end -= 1;
        }
        if i > 0 && c[i - 1] == '[' {
            let label = i - 1;
            if let Some(mid) = c[i..].iter().take(512).take_while(|&&v| v != '\n' && v != '[').position(|&v| v == ']') {
                let mid = i + mid;
                if c.get(mid + 1) == Some(&'(') {
                    let first = mid + 2;
                    if let Some(n) = c[first..].iter().take(4096).take_while(|v| !v.is_whitespace()).position(|&v| v == ')') {
                        let url: String = c[first..first + n].iter().collect();
                        if url.starts_with("https://") || url.starts_with("http://") {
                            hidden[label] = true;
                            hidden[mid..=first + n].fill(true);
                            style[i..mid].fill(LINK);
                            links.push((i, mid, url));
                            i = first + n + 1;
                            continue;
                        }
                    }
                }
            }
        }
        let word: String = c[i..end].iter().collect();
        if let Some(url) = address(&word) {
            style[i..end].fill(LINK);
            links.push((i, end, url));
        }
        i = next;
    }
    let loose = |k: Option<&char>| k.is_none_or(|k| !k.is_alphanumeric());
    let mut i = 0;
    while i < c.len() {
        let line_start = i == 0 || c[i - 1] == '\n';
        if line_start && style[i] & MONO == 0 && matches!(c[i], '*' | '-') && c.get(i + 1) == Some(&' ') {
            style[i] |= 1 << 30;
            i += 1;
            continue;
        }
        if hidden[i] || style[i] & (LINK | MONO) != 0 {
            i += 1;
            continue;
        }
        let (mark, kind) = match c[i] {
            '*' | '_' if c.get(i + 1) == Some(&c[i]) => (2, BOLD),
            '~' if c.get(i + 1) == Some(&c[i]) => (2, STRIKE),
            '*' => (1, BOLD),
            '_' => (1, ITALIC),
            '~' => (1, STRIKE),
            '`' if c[i..].starts_with(&['`'; 3]) => (3, MONO),
            '`' => (1, MONO),
            _ => {
                i += 1;
                continue;
            }
        };
        let from = i + mark;
        let block = mark == 3;
        let opens = loose(i.checked_sub(1).map(|k| &c[k])) && c.get(from).is_some_and(|k| (block || !k.is_whitespace()) && *k != c[i]);
        let close = opens.then(|| {
            (from + 1..c.len())
                .take_while(|&k| block || c[k] != '\n')
                .find(|&k| {
                    c[k..].starts_with(&c[i..from])
                        && style[k] & LINK == 0
                        && (block || !c[k - 1].is_whitespace())
                        && loose(c.get(k + mark))
                })
        });
        if let Some(Some(k)) = close {
            hidden[i..from].fill(true);
            hidden[k..k + mark].fill(true);
            for s in &mut style[from..k] {
                *s |= kind;
            }
        }
        i = from;
    }
    let mut text = String::new();
    let mut spans: Vec<Span> = Vec::new();
    // UTF-16 position of every character, as the platform counts.
    let mut at = vec![0u32; c.len() + 1];
    let mut pos = 0;
    for i in 0..c.len() {
        at[i] = pos;
        if hidden[i] {
            continue;
        }
        let ch = if style[i] >> 30 != 0 { '•' } else { c[i] };
        let n = ch.len_utf16() as u32;
        let kind = style[i] & 31;
        text.push(ch);
        if kind != 0 {
            match spans.last_mut() {
                Some(s) if s.style == kind && s.start + s.length == pos => s.length += n,
                _ => spans.push(Span { start: pos, length: n, style: kind }),
            }
        }
        pos += n;
    }
    at[c.len()] = pos;
    let shown = c.iter().filter(|k| is_emoji(**k) && !('\u{1F3FB}'..='\u{1F3FF}').contains(*k)).count();
    let joined = c.iter().filter(|k| **k == '\u{200D}').count();
    let emoji = shown > 0
        && shown.saturating_sub(joined) <= 3
        && c.iter().all(|k| is_emoji(*k) || matches!(*k, '\u{200D}' | '\u{FE0F}' | ' '));
    let links = links.into_iter().map(|(a, b, url)| (at[a], at[b] - at[a], url)).collect();
    let blocks = blocks.into_iter().map(|(a, b)| (at[a], at[b])).collect();
    Parsed { text, spans, links, emoji, blocks }
}

/// Opens a link the user clicked, with the default application.
pub(super) fn open(url: &str) {
    let lower = url.to_ascii_lowercase();
    if !(lower.starts_with("https://") || lower.starts_with("http://") || lower.starts_with("mailto:")) {
        return;
    }
    #[cfg(windows)]
    {
        #[link(name = "shell32")]
        extern "system" {
            fn ShellExecuteW(w: *mut std::ffi::c_void, verb: *const u16, file: *const u16, args: *const u16, dir: *const u16, show: i32) -> isize;
        }
        let wide = |s: &str| s.encode_utf16().chain([0]).collect::<Vec<u16>>();
        let (verb, file) = (wide("open"), wide(url));
        unsafe { ShellExecuteW(std::ptr::null_mut(), verb.as_ptr(), file.as_ptr(), std::ptr::null(), std::ptr::null(), 1) };
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn chat_markup_becomes_styles() {
        let p = parse("*Manual* via Shopee _bom_ 2*3*4 https://s.shopee.com.br/A_b_C*\n- item");
        assert_eq!(p.text, "Manual via Shopee bom 2*3*4 https://s.shopee.com.br/A_b_C*\n• item");
        assert_eq!((p.spans[0].start, p.spans[0].length, p.spans[0].style), (0, 6, BOLD));
        assert_eq!(p.spans[1].style, ITALIC);
        assert_eq!(p.links.len(), 1);
        assert_eq!(p.links[0].2, "https://s.shopee.com.br/A_b_C");
    }
    #[test]
    fn bold_domain_is_a_link_and_loses_its_marks() {
        let p = parse("*Faça parte ofertasnintendo.com.br*");
        assert_eq!(p.text, "Faça parte ofertasnintendo.com.br");
        assert_eq!(p.links[0].2, "https://ofertasnintendo.com.br");
        assert!(parse("oi.tudo bem 3.5").links.is_empty());
    }
    #[test]
    fn few_emoji_alone_are_large() {
        assert!(parse("😂😂").emoji);
        assert!(!parse("😂 oi").emoji);
        assert!(!parse("😂😂😂😂").emoji);
    }
}

#[test]
fn markdown_fences_are_literal_and_incremental() {
    let p = parse("## Title\n**bold** and [the docs](https://example.org)\n```py\n- *a* https://test.org\n```\n~~~rs\nfoo()");
    assert_eq!(p.blocks.len(), 2);
    assert_eq!(p.links.len(), 1);
    assert!(p.text.starts_with("Title\nbold and the docs\npy\n- *a* https://test.org"));
}
