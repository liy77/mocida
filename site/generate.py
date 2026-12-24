#!/usr/bin/env python3
"""Generate the Mocida documentation site from UIKit headers + markdown guides.

Usage:
  python site/generate.py
  python site/generate.py --serve   # build then serve site/out on :8765
"""

from __future__ import annotations

import argparse
import hashlib
import html
import json
import http.server
import re
import shutil
import socketserver
import sys
import webbrowser
from dataclasses import dataclass, field
from highlight import code_block
from pathlib import Path

SITE = Path(__file__).resolve().parent
MONOREPO = SITE.parent  # Documents/mocida (mui/, site/, mocida/)
LIB = MONOREPO / "mocida"  # engine checkout
ROOT = LIB
OUT = SITE / "out"
STATIC = SITE / "static"
ASSETS = SITE / "assets"
LIB_ASSETS = LIB / "assets"
UIKIT = LIB / "src" / "headers" / "uikit"
DOCS = LIB / "docs"
MUI_DOCS = MONOREPO / "mui"

BRAND_BLUE = "#5271ff"
BRAND_RED = "#ff3131"

MODULE_BLURBS = {
    "app": "Lifecycle, device, event loop, FPS, render quality, pixel density.",
    "window": "SDL window + renderer; OS backdrops; per-frame pass.",
    "widget": "Envelope: size, z, opacity, transform, flex, blur, gradients, clip.",
    "stack": "Flex row/column: align, justify, wrap, gaps, padding.",
    "container": "Grid (fr/span) and Scroll (sticky-top descendants).",
    "rect": "Rounded rects, dashed borders, multi/inset shadows, gradients.",
    "text": "TTF text, glyph gradients, text-shadow, wrap modes.",
    "textarea": "Multi-line editable text.",
    "textfield": "Single-line editable text.",
    "image": "PNG/JPG/BMP/SVG raster, fill modes, tint, rounded.",
    "button": "NORMAL/HOVER/PRESSED/DISABLED + onClick.",
    "glass": "Backdrop-filter materials (acrylic / liquid / vibrancy).",
    "shadow": "CSS-like drop shadow (offset, blur, spread, inset).",
    "anim": "Float tweens + timelines (ease, stagger, loop).",
    "children": "Z-ordered widget list / tree helpers.",
    "alignment": "Align one widget relative to another.",
    "color": "Color helpers and literals.",
    "theme": "Theme tokens.",
    "font": "Font registration and metrics.",
    "event": "Input and UI events.",
    "gesture": "Gesture recognizers.",
    "cursor": "Cursor styles.",
    "backdrop": "Window / region backdrop effects.",
    "chrome": "Window chrome helpers.",
    "overlay": "Overlay layers.",
    "popup": "Popup surfaces.",
    "dialog": "Modal dialogs.",
    "file_dialog": "Native file dialogs.",
    "file_drop": "Drag-and-drop files.",
    "clipboard": "Clipboard read/write.",
    "mouse_area": "Hit / hover regions.",
    "input": "Low-level input routing.",
    "tab": "Tab controls.",
    "controls": "Common controls bundle.",
    "reactive": "Reactive bindings.",
    "bind": "Property binding.",
    "asset": "Asset loading.",
    "bundle": "Asset bundles.",
    "icon": "Icon helpers.",
    "video": "Video playback surface.",
    "sound": "Sound playback.",
    "webview": "Embedded web view.",
    "canvas": "2D canvas surface.",
    "scene3d": "3D scene host.",
    "shader": "Custom shaders.",
    "gpu": "GPU helpers.",
    "screen": "Screen / display info.",
    "device_simulator": "Device frame simulator.",
    "debug": "Debug overlays.",
    "profile": "Profiling hooks.",
    "perf": "Performance counters.",
    "arena": "Arena allocators.",
    "walker": "Tree walkers.",
    "extra": "Extras / misc API.",
    "net": "Networking helpers.",
    "web": "Web utilities.",
    "menu_bar": "Native / custom menu bar.",
    "upscale": "Image upscale helpers.",
    "crash": "Crash reporting hooks.",
}


@dataclass
class ApiMember:
    name: str
    type_sig: str
    doc: str = ""


@dataclass
class ApiEntry:
    name: str
    signature: str
    doc: str = ""
    kind: str = "fn"  # fn | typedef | define | struct | enum
    members: list[ApiMember] = field(default_factory=list)


@dataclass
class Module:
    slug: str
    header: Path
    title: str
    blurb: str
    entries: list[ApiEntry] = field(default_factory=list)


def read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


FN_NAME = re.compile(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*\(")
TYPEDEF_NAME = re.compile(r"\}\s*([A-Za-z_][A-Za-z0-9_]*)\s*;")
STRUCT_TAG = re.compile(r"(?:typedef\s+)?struct(?:\s+([A-Za-z_][A-Za-z0-9_]*))?")
ENUM_TAG = re.compile(r"(?:typedef\s+)?enum(?:\s+([A-Za-z_][A-Za-z0-9_]*))?")
DEFINE_NAME = re.compile(r"#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)")
SKIP_FN = {"if", "for", "while", "switch", "return", "sizeof", "defined"}


def clean_doc_lines(raw: str) -> str:
    """Strip leading * from a javadoc body; keep @tags intact for later."""
    lines = []
    for line in raw.splitlines():
        line = re.sub(r"^\s*\*\s?", "", line)
        # trailing /**< already arrives without stars usually
        lines.append(line.rstrip())
    text = "\n".join(lines).strip()
    # /**< often starts with <
    if text.startswith("<"):
        text = text[1:].lstrip()
    text = re.sub(r"\n{3,}", "\n\n", text)
    return text


def doc_to_html(doc: str, lang: str = "en") -> str:
    """Render header doc comment as HTML (full text, structured @param/@return)."""
    if not doc:
        return ""
    try:
        from i18n import t as _t

        lbl_params = _t(lang, "params")
        lbl_returns = _t(lang, "returns")
        lbl_notes = _t(lang, "notes")
    except Exception:
        lbl_params, lbl_returns, lbl_notes = "Parameters", "Returns", "Notes"

    params: list[tuple[str, str]] = []
    returns: list[str] = []
    notes: list[str] = []
    brief_lines: list[str] = []
    mode = "brief"
    cur_param: str | None = None
    cur_buf: list[str] = []

    def flush_tagged() -> None:
        nonlocal cur_param, cur_buf
        text = " ".join(x.strip() for x in cur_buf if x.strip()).strip()
        cur_buf = []
        if mode == "param" and cur_param is not None:
            params.append((cur_param, text))
            cur_param = None
        elif mode == "return" and text:
            returns.append(text)
        elif mode == "note" and text:
            notes.append(text)

    for raw in doc.splitlines():
        s = raw.strip()
        if s.startswith("@brief"):
            flush_tagged()
            mode = "brief"
            rest = s[len("@brief") :].strip()
            if rest:
                brief_lines.append(rest)
            continue
        if s.startswith("@param"):
            flush_tagged()
            mode = "param"
            m = re.match(r"@param\s+(\S+)\s*(.*)", s)
            cur_param = m.group(1) if m else "?"
            cur_buf = [m.group(2)] if m and m.group(2).strip() else []
            continue
        if s.startswith("@return"):
            flush_tagged()
            mode = "return"
            tag = "@returns" if s.startswith("@returns") else "@return"
            rest = s[len(tag) :].strip()
            cur_buf = [rest] if rest else []
            continue
        if s.startswith("@note") or s.startswith("@warning") or s.startswith("@see"):
            flush_tagged()
            mode = "note"
            rest = re.sub(r"^@(?:note|warning|see)\s*", "", s).strip()
            cur_buf = [rest] if rest else []
            continue
        if s.startswith("@"):
            continue
        if mode == "brief":
            brief_lines.append(raw)
        else:
            cur_buf.append(raw)
    flush_tagged()

    parts: list[str] = []
    brief = "\n".join(brief_lines).strip()
    brief = re.sub(r"^@brief\s*", "", brief)
    if brief:
        for chunk in re.split(r"\n\s*\n", brief):
            text = re.sub(r"\s*\n\s*", " ", chunk).strip()
            if text:
                parts.append(f'<p class="doc">{md_inline(text)}</p>')

    if params:
        items = "".join(
            f"<li><code>{html.escape(n)}</code> — {md_inline(d)}</li>" if d else f"<li><code>{html.escape(n)}</code></li>"
            for n, d in params
        )
        parts.append(
            f'<div class="doc-meta"><div class="doc-label">{html.escape(lbl_params)}</div><ul>{items}</ul></div>'
        )
    if returns:
        parts.append(
            f'<div class="doc-meta"><div class="doc-label">{html.escape(lbl_returns)}</div>'
            + "".join(f"<p>{md_inline(r)}</p>" for r in returns)
            + "</div>"
        )
    if notes:
        parts.append(
            f'<div class="doc-meta"><div class="doc-label">{html.escape(lbl_notes)}</div>'
            + "".join(f"<p>{md_inline(n)}</p>" for n in notes)
            + "</div>"
        )
    return "\n".join(parts)


def _skip_ws_and_line_comments(src: str, i: int) -> int:
    n = len(src)
    while i < n:
        if src[i] in " \t\r\n":
            i += 1
            continue
        if src.startswith("//", i):
            while i < n and src[i] != "\n":
                i += 1
            continue
        if src.startswith("/*", i) and not src.startswith("/**", i):
            end = src.find("*/", i + 2)
            i = n if end < 0 else end + 2
            continue
        break
    return i


def _read_balanced(src: str, i: int, open_ch: str, close_ch: str) -> tuple[str, int]:
    assert src[i] == open_ch
    depth = 0
    start = i
    n = len(src)
    while i < n:
        c = src[i]
        if c == '"':
            i += 1
            while i < n and src[i] != '"':
                if src[i] == "\\":
                    i += 2
                    continue
                i += 1
            i += 1
            continue
        if c == "'":
            i += 1
            while i < n and src[i] != "'":
                if src[i] == "\\":
                    i += 2
                    continue
                i += 1
            i += 1
            continue
        if c == open_ch:
            depth += 1
        elif c == close_ch:
            depth -= 1
            if depth == 0:
                return src[start : i + 1], i + 1
        i += 1
    return src[start:], n


def _parse_members(body: str) -> list[ApiMember]:
    """Parse struct/enum body for fields/enumerators + docs."""
    members: list[ApiMember] = []
    i = 0
    n = len(body)
    # strip outer braces
    body_inner = body.strip()
    if body_inner.startswith("{"):
        body_inner = body_inner[1:]
    if body_inner.endswith("}"):
        body_inner = body_inner[:-1]
    src = body_inner
    n = len(src)
    pending_doc = ""

    while i < n:
        i = _skip_ws_and_line_comments(src, i)
        if i >= n:
            break
        if src.startswith("/**<", i):
            end = src.find("*/", i)
            if end < 0:
                break
            # trailing doc applies to previous member
            tdoc = clean_doc_lines(src[i + 4 : end])
            if members and not members[-1].doc:
                members[-1].doc = tdoc
            pending_doc = ""
            i = end + 2
            continue
        if src.startswith("/**", i):
            end = src.find("*/", i)
            if end < 0:
                break
            pending_doc = clean_doc_lines(src[i + 3 : end])
            i = end + 2
            continue
        if src.startswith("/*", i):
            end = src.find("*/", i)
            i = n if end < 0 else end + 2
            continue
        if src.startswith("#", i):
            while i < n and src[i] != "\n":
                i += 1
            continue

        # read until ; or , (enum) at depth 0
        start = i
        depth = 0
        while i < n:
            c = src[i]
            if c == "/" and i + 1 < n and src[i + 1] == "*":
                # stop before comment — field may continue after /**<
                if src.startswith("/**<", i):
                    break
                end = src.find("*/", i + 2)
                i = n if end < 0 else end + 2
                continue
            if c == "/" and i + 1 < n and src[i + 1] == "/":
                while i < n and src[i] != "\n":
                    i += 1
                continue
            if c in "({[":
                depth += 1
            elif c in ")}]":
                depth -= 1
            elif c in ";," and depth <= 0:
                break
            i += 1
        piece = src[start:i].strip()
        if i < n and src[i] in ";,":
            i += 1
        # trailing /**< on same "logical" line
        j = _skip_ws_and_line_comments(src, i)
        trail = ""
        if j < n and src.startswith("/**<", j):
            end = src.find("*/", j)
            if end >= 0:
                trail = clean_doc_lines(src[j + 4 : end])
                i = end + 2
        if not piece or piece.startswith("}"):
            pending_doc = ""
            continue
        left = piece.split("=")[0].strip()
        # Enumerator: bare identifier (+ optional = value)
        if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", left):
            members.append(
                ApiMember(name=left, type_sig=" ".join(piece.split()), doc=trail or pending_doc)
            )
            pending_doc = ""
            continue

        # Field: type name / type *name / type name[N]
        fm = re.search(r"([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[[^\]]*\])?\s*$", piece)
        if not fm:
            pending_doc = ""
            continue
        name = fm.group(1)
        members.append(
            ApiMember(name=name, type_sig=" ".join(piece.split()), doc=trail or pending_doc)
        )
        pending_doc = ""
    return members


def _proto_name(decl: str) -> str | None:
    head = decl.split("{")[0]
    if "(" not in head:
        return None
    fm = list(FN_NAME.finditer(head))
    if not fm:
        return None
    name = fm[-1].group(1)
    if name in SKIP_FN:
        return None
    return name


def _short_sig(decl: str, limit: int = 240) -> str:
    # Drop function/struct bodies for signature display
    if "{" in decl and "(" in decl and decl.find("(") < decl.find("{"):
        # function with body
        decl = decl[: decl.find("{")].strip().rstrip() + ";"
    elif "{" in decl:
        # struct/enum — show header only
        pre = decl.split("{", 1)[0].strip()
        tail = TYPEDEF_NAME.search(decl)
        if tail:
            decl = f"{pre} {{ … }} {tail.group(1)};"
        else:
            decl = pre + " { … };"
    sig = " ".join(decl.split())
    if len(sig) > limit:
        return sig[: limit - 1] + "…"
    return sig


def parse_header(path: Path) -> list[ApiEntry]:
    src = read_text(path)
    entries: list[ApiEntry] = []
    by_name: dict[str, ApiEntry] = {}
    n = len(src)
    i = 0
    pending_doc = ""

    def add_entry(entry: ApiEntry) -> None:
        if not entry.name or entry.name.startswith("_"):
            return
        prev = by_name.get(entry.name)
        if prev:
            if entry.doc and not prev.doc:
                prev.doc = entry.doc
            if entry.members and not prev.members:
                prev.members = entry.members
            if len(entry.signature) > len(prev.signature) and "…" not in entry.signature:
                prev.signature = entry.signature
            return
        by_name[entry.name] = entry
        entries.append(entry)

    while i < n:
        i = _skip_ws_and_line_comments(src, i)
        if i >= n:
            break

        if src.startswith("/**<", i):
            end = src.find("*/", i)
            i = n if end < 0 else end + 2
            pending_doc = ""
            continue

        if src.startswith("/**", i):
            end = src.find("*/", i)
            if end < 0:
                break
            pending_doc = clean_doc_lines(src[i + 3 : end])
            i = end + 2
            continue

        if src.startswith("/*", i):
            end = src.find("*/", i)
            i = n if end < 0 else end + 2
            continue

        if src.startswith("#", i):
            line_start = i
            while i < n and src[i] != "\n":
                i += 1
            line = src[line_start:i]
            dm = DEFINE_NAME.search(line)
            if dm and pending_doc:
                add_entry(
                    ApiEntry(
                        name=dm.group(1),
                        signature=" ".join(line.split()),
                        doc=pending_doc,
                        kind="define",
                    )
                )
            pending_doc = ""
            continue

        # extern "C" { ... } — enter the block, don't swallow the file
        if src.startswith("extern", i):
            j = _skip_ws_and_line_comments(src, i + 6)
            if j < n and src[j] == '"':
                j += 1
                while j < n and src[j] != '"':
                    j += 1
                j = _skip_ws_and_line_comments(src, j + 1)
                if j < n and src[j] == "{":
                    i = j + 1
                    continue
            # plain extern decl — fall through as normal declaration

        # Closing brace of extern "C" / random scope
        if src[i] == "}":
            i += 1
            pending_doc = ""
            continue

        # Capture a declaration starting at an identifier / keyword
        if not (src[i].isalpha() or src[i] == "_"):
            pending_doc = ""
            i += 1
            continue

        start = i
        # read until ; at depth 0, allowing { } for structs/enums/inlines
        depth = 0
        while i < n:
            c = src[i]
            if c == '"' or c == "'":
                q = c
                i += 1
                while i < n and src[i] != q:
                    if src[i] == "\\":
                        i += 2
                        continue
                    i += 1
                i += 1
                continue
            if src.startswith("//", i):
                while i < n and src[i] != "\n":
                    i += 1
                continue
            if src.startswith("/*", i):
                end = src.find("*/", i + 2)
                i = n if end < 0 else end + 2
                continue
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
            elif c == ";" and depth == 0:
                i += 1
                break
            i += 1
        decl = src[start:i].strip()
        doc = pending_doc
        pending_doc = ""

        # Skip includes leftovers / empty / linkage leftovers
        if not decl or decl.startswith("#"):
            continue
        if decl.startswith("extern") and "{" in decl and "(" not in decl.split("{")[0]:
            continue

        # enum
        if re.match(r"(?:typedef\s+)?enum\b", decl):
            brace = decl.find("{")
            members: list[ApiMember] = []
            name = ""
            if brace >= 0:
                body, _ = _read_balanced(decl, brace, "{", "}")
                members = _parse_members(body)
                tm = TYPEDEF_NAME.search(decl)
                em = ENUM_TAG.search(decl)
                name = (tm.group(1) if tm else "") or (em.group(1) if em and em.group(1) else "")
            if name:
                add_entry(
                    ApiEntry(
                        name=name,
                        signature=_short_sig(decl),
                        doc=doc,
                        kind="enum",
                        members=members,
                    )
                )
            continue

        # struct
        if re.match(r"(?:typedef\s+)?struct\b", decl):
            brace = decl.find("{")
            members = []
            name = ""
            if brace >= 0:
                body, _ = _read_balanced(decl, brace, "{", "}")
                members = _parse_members(body)
                tm = TYPEDEF_NAME.search(decl)
                sm = STRUCT_TAG.search(decl)
                name = (tm.group(1) if tm else "") or (sm.group(1) if sm and sm.group(1) else "")
            if not name:
                tm = TYPEDEF_NAME.search(decl)
                if tm:
                    name = tm.group(1)
            if name:
                add_entry(
                    ApiEntry(
                        name=name,
                        signature=_short_sig(decl),
                        doc=doc,
                        kind="struct",
                        members=members,
                    )
                )
            continue

        # other typedef
        if decl.startswith("typedef") and "(" not in decl.split("{")[0]:
            tm = re.search(r"([A-Za-z_][A-Za-z0-9_]*)\s*;\s*$", decl)
            if tm:
                add_entry(
                    ApiEntry(
                        name=tm.group(1),
                        signature=_short_sig(decl),
                        doc=doc,
                        kind="typedef",
                    )
                )
            continue

        # function / static inline
        fname = _proto_name(decl)
        if not fname:
            continue
        if "static " in decl.split("(")[0] and not doc:
            continue  # skip undocumented statics
        if not (
            fname.startswith("UI")
            or fname.startswith("widg")
            or fname.startswith("mocida")
            or fname.startswith("Mocida")
        ):
            if not doc:
                continue
        add_entry(
            ApiEntry(
                name=fname,
                signature=_short_sig(decl),
                doc=doc,
                kind="fn",
            )
        )
        continue

    # Kind order: types first, then functions
    kind_rank = {"struct": 0, "enum": 1, "typedef": 2, "define": 3, "fn": 4}
    entries.sort(key=lambda e: (kind_rank.get(e.kind, 9), e.name.lower()))
    return entries


def discover_modules() -> list[Module]:
    if not UIKIT.is_dir():
        raise SystemExit(f"UIKit headers not found: {UIKIT}")
    mods: list[Module] = []
    for path in sorted(UIKIT.glob("*.h")):
        slug = path.stem
        title = slug.replace("_", " ").title()
        if slug == "uikit":
            title = "UIKit"
        blurb = MODULE_BLURBS.get(slug, f"API surface from `{path.name}`.")
        entries = parse_header(path)
        mods.append(Module(slug=slug, header=path, title=title, blurb=blurb, entries=entries))
    return mods


def md_inline(text: str) -> str:
    text = html.escape(text)
    text = re.sub(r"`([^`]+)`", r"<code>\1</code>", text)
    text = re.sub(r"\*\*([^*]+)\*\*", r"<strong>\1</strong>", text)
    text = re.sub(r"(?<!\*)\*([^*]+)\*(?!\*)", r"<em>\1</em>", text)
    text = re.sub(
        r"\[([^\]]+)\]\(([^)]+)\)",
        r'<a href="\2">\1</a>',
        text,
    )
    return text


def preprocess_md(md: str) -> str:
    """Normalize Doxygen-ish markdown before rendering."""
    md = re.sub(r"\s*\{#[^}]+\}", "", md)
    md = re.sub(r"@ref\s+([A-Za-z0-9_./-]+)", r"`\1`", md)
    md = re.sub(r"\]\(VISUAL\.md\)", "](visual.html)", md)
    md = re.sub(r"\]\([^)]*STYLE\.md\)", "](style.html)", md)
    md = md.replace("](../mocida/README.md)", "](guide.html)").replace("](examples/)", "](../play/examples.html)")
    md = re.sub(r"\]\(\.\./mocida/([^)]*)\)", r"](https://github.com/liy77/mocida/blob/main/mocida/\1)", md)
    md = re.sub(r"\]\((SPEC|ARCHITECTURE)\.md\)", r"](https://github.com/liy77/mocida/blob/main/mui/\1.md)", md)
    return md


def markdown_to_html(md: str) -> str:
    """Small Markdown subset → HTML (enough for our docs)."""
    md = preprocess_md(md)
    lines = md.replace("\r\n", "\n").split("\n")
    out: list[str] = []
    i = 0
    in_code = False
    code_lang = ""
    code_buf: list[str] = []
    in_ul = False
    in_ol = False
    in_table = False
    table_rows: list[list[str]] = []

    def close_lists():
        nonlocal in_ul, in_ol
        if in_ul:
            out.append("</ul>")
            in_ul = False
        if in_ol:
            out.append("</ol>")
            in_ol = False

    def flush_table():
        nonlocal in_table, table_rows
        if not table_rows:
            in_table = False
            return
        out.append("<table>")
        for ri, row in enumerate(table_rows):
            tag = "th" if ri == 0 else "td"
            if ri == 1 and all(re.fullmatch(r":?-+:?", c.strip()) for c in row):
                continue
            out.append("<tr>" + "".join(f"<{tag}>{md_inline(c.strip())}</{tag}>" for c in row) + "</tr>")
        out.append("</table>")
        table_rows = []
        in_table = False

    while i < len(lines):
        line = lines[i]
        if line.startswith("```"):
            if in_code:
                out.append(code_block("\n".join(code_buf), code_lang))
                code_buf = []
                in_code = False
                code_lang = ""
            else:
                close_lists()
                flush_table()
                in_code = True
                code_lang = line[3:].strip()
            i += 1
            continue
        if in_code:
            code_buf.append(line)
            i += 1
            continue

        if "|" in line and line.strip().startswith("|"):
            close_lists()
            cells = [c for c in line.strip().strip("|").split("|")]
            if not in_table:
                in_table = True
                table_rows = []
            table_rows.append(cells)
            i += 1
            continue
        elif in_table:
            flush_table()

        if not line.strip():
            close_lists()
            i += 1
            continue

        if line.startswith("#"):
            close_lists()
            level = len(line) - len(line.lstrip("#"))
            level = min(level, 4)
            title = line[level:].strip()
            anchor = re.sub(r"[^a-z0-9]+", "-", title.lower()).strip("-")
            out.append(f'<h{level} id="{anchor}">{md_inline(title)}</h{level}>')
            i += 1
            continue

        if re.match(r"^[-*]\s+", line):
            if not in_ul:
                close_lists()
                out.append("<ul>")
                in_ul = True
            out.append(f"<li>{md_inline(line[2:].strip())}</li>")
            i += 1
            continue

        if re.match(r"^\d+\.\s+", line):
            if not in_ol:
                close_lists()
                out.append("<ol>")
                in_ol = True
            out.append(f"<li>{md_inline(line.split('.', 1)[1].strip())}</li>")
            i += 1
            continue

        if line.startswith(">"):
            close_lists()
            quote = []
            while i < len(lines) and lines[i].startswith(">"):
                quote.append(lines[i].lstrip("> ").strip())
                i += 1
            out.append(f"<blockquote><p>{md_inline(' '.join(quote))}</p></blockquote>")
            continue

        if re.fullmatch(r"-{3,}|_{3,}|\*{3,}", line.strip()):
            close_lists()
            out.append("<hr>")
            i += 1
            continue

        close_lists()
        paragraph = [line.strip()]
        i += 1
        while i < len(lines) and lines[i].strip() and not re.match(
            r"^\s*(?:[#>|]|[-*]\s|\d+\.\s|```|---|___|\*\*\*)", lines[i]
        ):
            paragraph.append(lines[i].strip())
            i += 1
        out.append(f"<p>{md_inline(' '.join(paragraph))}</p>")

    close_lists()
    flush_table()
    if in_code:
        out.append(code_block("\n".join(code_buf), code_lang))
    return "\n".join(out)


from i18n import HTML_LANG, LANG_LABELS, LANGS, t


def lang_switcher(lang: str, page: str) -> str:
    links = []
    for code in LANGS:
        label = LANG_LABELS[code]
        cur = ' aria-current="page"' if code == lang else ""
        links.append(f'<a href="../{code}/{page}"{cur} hreflang="{code}">{label}</a>')
    return '<div class="lang-switch" role="navigation" aria-label="Language">' + "".join(links) + "</div>"


def page_shell(
    title: str,
    body: str,
    *,
    lang: str,
    page: str,
    active: str = "",
    description: str = "Mocida — UI toolkit docs",
    extra_head: str = "",
) -> str:
    ui = lambda k: t(lang, k)
    site_css_version = hashlib.sha256((STATIC / "site.css").read_bytes()).hexdigest()[:12]

    def nav_link(slug: str, label: str, href: str) -> str:
        cur = ' aria-current="page"' if active == slug else ""
        return f'<a data-ui="{slug}" href="{href}"{cur}>{label}</a>'

    return f"""<!DOCTYPE html>
<html lang="{HTML_LANG[lang]}">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>{html.escape(title)} · Mocida</title>
<meta name="description" content="{html.escape(description)}">
<link rel="icon" href="../assets/cube.svg" type="image/svg+xml">
<link rel="alternate" hreflang="en" href="../en/{page}">
<link rel="alternate" hreflang="pt" href="../pt/{page}">
<link rel="alternate" hreflang="ja" href="../ja/{page}">
<link rel="stylesheet" href="../play/mui.css">
<link rel="stylesheet" href="../site.css?v={site_css_version}">
<link rel="stylesheet" href="../highlight.css">
{extra_head}
<script>
(() => {{
  try {{
    const here = location.pathname.split('/').filter(Boolean);
    const lang = here.find(p => ['en','pt','ja'].includes(p));
    if (lang) localStorage.setItem('mocida-docs-lang', lang);
  }} catch (_) {{}}
}})();
</script>
</head>
<body data-page="{active}" data-copy="{ui('copy')}" data-copied="{ui('copied')}">
<div id="docs">
<header class="nav">
  <div class="wrap nav-inner">
    <a class="brand" data-ui="brand" href="index.html">Mocida</a>
    <nav id="topics" class="nav-links" aria-label="{ui('guides')}">
      {nav_link("guide", ui("nav_guide"), "guide.html")}
      {nav_link("mui", "MocidaUI", "mui.html")}
      {nav_link("style", ui("nav_style"), "style.html")}
      {nav_link("visual", ui("nav_visual"), "visual.html")}
      {nav_link("api", ui("nav_api"), "api.html")}
    </nav>
    <div class="finder">
      <input data-ui="query" type="search" autocomplete="off" aria-label="{ui('search')}" placeholder="{ui('search')}" aria-controls="results">
      <kbd>/</kbd><div id="results" hidden data-empty="{ui('nothing')}"></div>
    </div>
    {lang_switcher(lang, page)}
    <a class="github" href="https://github.com/liy77/mocida" aria-label="GitHub">
      <svg viewBox="0 0 24 24" fill="currentColor" aria-hidden="true"><path d="M12 1a11 11 0 0 0-3.5 21.4c.56.1.75-.24.75-.53v-2.06c-3.07.66-3.71-1.31-3.71-1.31-.5-1.27-1.23-1.61-1.23-1.61-1-.69.08-.68.08-.68 1.1.08 1.69 1.14 1.69 1.14.98 1.68 2.57 1.2 3.2.92.1-.71.38-1.2.69-1.47-2.45-.28-5.02-1.22-5.02-5.45 0-1.2.43-2.18 1.13-2.95-.11-.28-.49-1.4.11-2.91 0 0 .93-.29 3.03 1.13a10.45 10.45 0 0 1 5.56 0c2.1-1.42 3.02-1.13 3.02-1.13.61 1.51.23 2.63.12 2.91.7.77 1.13 1.75 1.13 2.95 0 4.24-2.58 5.16-5.04 5.43.4.35.75 1.02.75 2.06v3.04c0 .29.2.64.76.53A11 11 0 0 0 12 1Z"/></svg>
    </a>
    <button class="menu" data-ui="menu" aria-controls="topics" aria-expanded="false" aria-label="Menu" hidden>Menu</button>
  </div>
</header>
{body}
<footer class="footer wrap">
  <a href="../" class="brand">Mocida</a>
  <a href="../play/examples.html">{ui('examples')} ↗</a>
  <a href="https://github.com/liy77/mocida/blob/main/LICENSE.md">MITNC-1.0</a>
</footer>
</div>
<div id="runtime"></div>
<script type="module" src="../docs.js?v=2"></script>
</body>
</html>
"""


def side_nav(modules: list[Module], active: str, lang: str) -> str:
    ui = lambda k: t(lang, k)

    def link(href: str, label: str, slug: str) -> str:
        cur = ' aria-current="page"' if active == slug else ""
        return f'<a href="{href}"{cur}>{html.escape(label)}</a>'

    links = [
        f"<h4>{html.escape(ui('api'))}</h4>",
        link("api.html", ui("overview"), "api"),
    ]
    for m in modules:
        if not m.entries and m.slug != "uikit":
            continue
        links.append(link(f"api-{m.slug}.html", m.title, m.slug))
    links.append(f"<h4>{html.escape(ui('guides'))}</h4>")
    for slug, label, href in [
        ("guide", ui("nav_guide"), "guide.html"),
        ("style", ui("nav_style"), "style.html"),
        ("visual", ui("nav_visual"), "visual.html"),
        ("mui", "MocidaUI", "mui.html"),
    ]:
        links.append(link(href, label, slug))
    return '<aside class="side">' + "\n".join(links) + "</aside>"


def write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")
    print(f"  wrote {path.relative_to(OUT)}")


COUNTER = """view Counter() {
  mut count = signal(0)
  VStack(spacing: 12) {
    Text("${count}")
    Button("+1", onClick: { count += 1 })
  }
}"""


def build_home(modules: list[Module], lang: str) -> str:
    ui = lambda k: html.escape(t(lang, k))
    n_mod = sum(1 for m in modules if m.entries)
    cards = ""
    for key, title, desc, icon in [
        ("mui", "MocidaUI", ui("mui_intro"), "M7 7 2 12l5 5m10-10 5 5-5 5M14 4l-4 16"),
        ("style", ui("nav_style"), ui("style_intro"), "M3 6h8m5 0h5M3 18h5m5 0h8M13.5 3.5a2.5 2.5 0 1 0 .01 5 2.5 2.5 0 0 0 0-5M10.5 15.5a2.5 2.5 0 1 0 .01 5 2.5 2.5 0 0 0 0-5"),
        ("visual", ui("nav_visual"), ui("visual_intro"), "M12 2 2 7l10 5 10-5-10-5ZM2 12l10 5 10-5M2 17l10 5 10-5"),
        ("api", "UIKit API", ui("api_intro").format(n=n_mod), "M9 4H5a2 2 0 0 0-2 2v14h7l2 1 2-1h7V6a2 2 0 0 0-2-2h-4l-3 1-3-1Zm3 1v16"),
    ]:
        cards += f"""<a class="card card-{key}" href="{key}.html">
          <svg viewBox="0 0 24 24" aria-hidden="true"><path d="{icon}"/></svg>
          <h3>{title}</h3><p>{desc}</p></a>"""
    body = f"""
<main class="home wrap">
  <section class="hero">
    <div class="intro">
      <div class="eyebrow"><i></i>{ui("hero_eyebrow")}</div>
      <h1>Mocida <span>{ui("short_docs")}</span></h1>
      <p class="hero-lead">{ui("hero_copy")}</p>
      <div class="hero-actions">
        <a data-ui="start" class="btn primary" href="guide.html">{ui("hero_start")}</a>
        <a data-ui="explore" class="btn" href="api.html">{ui("explore")}</a>
      </div>
    </div>
    <div class="hero-mark">
      <div class="orbit" aria-hidden="true"></div>
      <img data-ui="cube" src="../assets/cube.svg" alt="" width="400" height="400">
      <button class="motion" hidden data-ui="motion" data-pause="{ui('pause')}" data-play="{ui('play')}"></button>
    </div>
  </section>
  <section class="section">
    <h2>{ui("map_title")}</h2>
    <div class="cards">{cards}</div>
  </section>
    <section id="mikasa" class="integration">
      <div>
        <div class="eyebrow">MocidaUI × Mikasa</div>
        <h2>{ui('mikasa_title')}</h2>
        <p>{ui('mikasa_body')}</p>
        <p>{ui('mikasa_build')}</p>
        <div class="resources"><a href="https://liy77.github.io/mikasa/">Mikasa ↗</a>
        <a href="https://liy77.github.io/mikasa/docs/{'pt-br/' if lang == 'pt' else ''}mocidaui/">Mikasa × MocidaUI ↗</a>
        <a href="https://github.com/liy77/mikasa">GitHub ↗</a>
        <a href="../play/?example=counter">{ui('counter')} ↗</a></div>
      </div>
      <div class="demo">
        {code_block(COUNTER, 'mui')}
        <div class="live" hidden><span aria-live="polite"><span data-ui="count">0</span></span>
          <button data-ui="increment">+1</button></div>
      </div>
    </section>
</main>"""
    return page_shell(ui("docs_title"), body, lang=lang, page="index.html", active="home")


def build_guide_page(
    title: str,
    md_path: Path | None,
    active: str,
    modules: list[Module],
    lang: str,
    page: str,
    fallback_md: str = "",
    *,
    note: bool = False,
) -> str:
    if md_path and md_path.is_file():
        md = read_text(md_path)
    else:
        md = fallback_md
    note_html = f'<p class="tech-note">{html.escape(t(lang, "tech_en_note"))}</p>' if note else ""
    body = f"""
<main class="wrap docs-layout">
  {side_nav(modules, active, lang)}
  <article class="content">
    {note_html}
    {'<p class="related"><a href="index.html#mikasa">MocidaUI × Mikasa ↗</a></p>' if active in ("mui", "style") else ""}
    {markdown_to_html(md)}
  </article>
</main>
"""
    return page_shell(title, body, lang=lang, page=page, active=active)


def build_api_index(modules: list[Module], lang: str) -> str:
    ui = lambda k: t(lang, k)
    cards = []
    for m in modules:
        if not m.entries and m.slug != "uikit":
            continue
        n = len(m.entries)
        cards.append(
            f'<a class="module-card" href="api-{html.escape(m.slug)}.html">'
            f"<strong>{html.escape(m.title)}</strong>"
            f"<span>{n} {html.escape(ui('symbols'))} · {html.escape(m.header.name)}</span></a>"
        )
    body = f"""
<main class="wrap docs-layout">
  {side_nav(modules, "api", lang)}
  <article class="content">
    <div class="eyebrow">{html.escape(ui("chip_ref"))}</div>
    <h1>{html.escape(ui("api_title"))}</h1>
    <p>{md_inline(ui("api_lead"))}</p>
    <div class="module-grid">
      {"".join(cards)}
    </div>
  </article>
</main>
"""
    return page_shell(ui("nav_api"), body, lang=lang, page="api.html", active="api")


def build_api_module(mod: Module, modules: list[Module], lang: str) -> str:
    ui = lambda k: t(lang, k)
    items = []
    for e in mod.entries:
        sig = html.escape(e.signature)
        sig = sig.replace(html.escape(e.name), f'<span class="fn">{html.escape(e.name)}</span>', 1)
        kind_chip = f'<span class="kind-chip">{html.escape(e.kind)}</span>'
        doc_html = doc_to_html(e.doc, lang=lang)
        members_html = ""
        if e.members:
            rows = []
            for mem in e.members:
                if mem.name.startswith("__") and not mem.doc:
                    continue
                desc = md_inline(mem.doc) if mem.doc else '<span class="dim">—</span>'
                rows.append(
                    "<tr>"
                    f'<td class="member-name"><code>{html.escape(mem.name)}</code></td>'
                    f'<td class="member-type"><code>{html.escape(mem.type_sig)}</code></td>'
                    f'<td class="member-doc-cell">{desc}</td>'
                    "</tr>"
                )
            if rows:
                members_html = (
                    f'<div class="members"><div class="doc-label">{html.escape(ui("members"))}</div>'
                    f'<table><thead><tr><th>{html.escape(ui("col_name"))}</th>'
                    f'<th>{html.escape(ui("col_type"))}</th>'
                    f'<th>{html.escape(ui("col_desc"))}</th></tr></thead>'
                    f"<tbody>{''.join(rows)}</tbody></table></div>"
                )
        search_blob = " ".join(
            [e.name.lower(), e.doc.lower()] + [m.name.lower() + " " + m.doc.lower() for m in e.members]
        )
        items.append(
            f'<div class="api-item" id="{html.escape(e.name)}" data-name="{html.escape(search_blob)}">'
            f'<div class="sig-row">{kind_chip}<div class="sig">{sig}</div></div>'
            f"{doc_html}{members_html}</div>"
        )
    ph = html.escape(ui("filter"))
    search = f"""
<input data-ui="filter" class="search" type="search" placeholder="{ph}" aria-label="{ph}" id="api-filter" autocomplete="off">
"""
    body = f"""
<main class="wrap docs-layout">
  {side_nav(modules, mod.slug, lang)}
  <article class="content">
    <div class="eyebrow">{html.escape(ui("module"))}</div>
    <h1>{html.escape(mod.title)}</h1>
    <p>{html.escape(mod.blurb)}</p>
    <p><code>{html.escape(str(mod.header.relative_to(ROOT)).replace(chr(92), '/'))}</code>
    · {len(mod.entries)} {html.escape(ui("symbols"))}</p>
    {search}
    <div class="api-list">
      {"".join(items) if items else "<p>—</p>"}
    </div>
  </article>
</main>
"""
    return page_shell(f"{ui('nav_api')} · {mod.title}", body, lang=lang, page=f"api-{mod.slug}.html", active="api")


def find_guide(*candidates: Path) -> Path | None:
    for p in candidates:
        if p.is_file():
            return p
    return None


ROOT_REDIRECT = """<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Mocida Docs</title>
<link rel="icon" href="assets/cube.svg" type="image/svg+xml">
<script>
(function () {
  var supported = ['en', 'pt', 'ja'];
  var saved = null;
  try { saved = localStorage.getItem('mocida-docs-lang'); } catch (e) {}
  var nav = (navigator.language || navigator.userLanguage || 'en').toLowerCase();
  var lang = 'en';
  if (saved && supported.indexOf(saved) >= 0) lang = saved;
  else if (nav.indexOf('ja') === 0) lang = 'ja';
  else if (nav.indexOf('pt') === 0) lang = 'pt';
  location.replace(lang + '/index.html');
})();
</script>
<meta http-equiv="refresh" content="0; url=en/index.html">
</head>
<body>
<p><a href="en/index.html">English</a> · <a href="pt/index.html">Português</a> · <a href="ja/index.html">日本語</a></p>
</body>
</html>
"""


def generate() -> None:
    print("Mocida docs generator")
    print(f"  root: {ROOT}")
    if OUT.exists():
        shutil.rmtree(OUT)
    OUT.mkdir(parents=True)
    (OUT / "assets").mkdir()

    ASSETS.mkdir(parents=True, exist_ok=True)
    logo_src = None
    for cand in [
        ASSETS / "logo.jpg",
        ASSETS / "logo.png",
        ASSETS / "logo.svg",
        LIB_ASSETS / "logo.jpg",
        LIB_ASSETS / "logo.png",
        LIB_ASSETS / "logo.svg",
    ]:
        if cand.is_file():
            logo_src = cand
            break
    if logo_src:
        shutil.copy2(logo_src, OUT / "assets" / logo_src.name)
        # always also expose canonical names used by HTML
        for name in ("logo.jpg", "logo.png", "logo.svg"):
            src = ASSETS / name
            if src.is_file():
                shutil.copy2(src, OUT / "assets" / name)
    else:
        print("  warn: logo missing — add site/assets/logo.jpg")

    for src_dir in (ASSETS, LIB_ASSETS):
        if not src_dir.is_dir():
            continue
        for extra in src_dir.glob("*"):
            if not extra.is_file():
                continue
            if extra.suffix.lower() not in {".svg", ".png", ".jpg", ".webp", ".ico"}:
                continue
            dst = OUT / "assets" / extra.name
            if not dst.exists():
                shutil.copy2(extra, dst)

    for asset in ("site.css", "docs.js", "cube.js", "docs.mui", "highlight.css"):
        shutil.copy2(STATIC / asset, OUT / asset)
    # Both the standalone docs build and Pages use the actual web host.
    web = OUT / "play"
    shutil.copytree(MONOREPO / "mocida-rs" / "mui-dev" / "web", web)
    for asset in ("mui-web.js", "mui_web.wasm"):
        shutil.copy2(SITE / "runtime" / asset, web)
    for notice in (MONOREPO / "LICENSE.md", LIB / "licenses" / "Rune-MIT.txt"):
        shutil.copy2(notice, web)
    sys.path.insert(0, str(MONOREPO))
    from build import package_mui_examples
    sys.path.pop(0)
    package_mui_examples(MONOREPO / "mui" / "examples", web)

    modules = discover_modules()
    print(f"  modules: {len(modules)} · symbols: {sum(len(m.entries) for m in modules)}")

    style = find_guide(MUI_DOCS / "STYLE.md", DOCS / "STYLE.md", ROOT / "STYLE.md")
    visual = find_guide(DOCS / "VISUAL.md", MUI_DOCS / "VISUAL.md")
    mui_readme = find_guide(MUI_DOCS / "README.md", MUI_DOCS / "SPEC.md")
    getting = find_guide(DOCS / "mainpage.md", DOCS / "README.md", ROOT / "README.md")

    write(OUT / "index.html", ROOT_REDIRECT)

    search = [[e.name, m.title, f"api-{m.slug}.html#{e.name}"]
              for m in modules for e in m.entries]
    write(OUT / "symbols.json", json.dumps(search, ensure_ascii=False))
    for lang in LANGS:
        base = OUT / lang
        write(base / "index.html", build_home(modules, lang))
        write(base / "api.html", build_api_index(modules, lang))
        for m in modules:
            if not m.entries and m.slug != "uikit":
                continue
            write(base / f"api-{m.slug}.html", build_api_module(m, modules, lang))

        if lang == "en" and getting:
            write(
                base / "guide.html",
                build_guide_page(
                    t(lang, "nav_guide"), getting, "guide", modules, lang, "guide.html"
                ),
            )
        else:
            write(
                base / "guide.html",
                build_guide_page(
                    t(lang, "nav_guide"),
                    None,
                    "guide",
                    modules,
                    lang,
                    "guide.html",
                    fallback_md=t(lang, "guide_fallback"),
                ),
            )

        write(
            base / "style.html",
            build_guide_page("STYLE", style, "style", modules, lang, "style.html", note=True),
        )
        write(
            base / "visual.html",
            build_guide_page("VISUAL", visual, "visual", modules, lang, "visual.html", note=True),
        )
        write(
            base / "mui.html",
            build_guide_page("MocidaUI", mui_readme, "mui", modules, lang, "mui.html", note=True),
        )

    write(
        OUT / "meta.json",
        "{\n"
        + f'  "modules": {len(modules)},\n'
        + f'  "symbols": {sum(len(m.entries) for m in modules)},\n'
        + f'  "langs": {json.dumps(list(LANGS))},\n'
        + f'  "brand": {{"blue": "{BRAND_BLUE}", "red": "{BRAND_RED}"}}\n'
        + "}\n",
    )
    print(f"Done → {OUT}")


def serve(port: int = 8765) -> None:
    class Handler(http.server.SimpleHTTPRequestHandler):
        def __init__(self, *a, **k):
            super().__init__(*a, directory=str(OUT), **k)

        def log_message(self, fmt, *args):
            sys.stderr.write("%s - %s\n" % (self.address_string(), fmt % args))

    url = f"http://127.0.0.1:{port}/"
    print(f"Serving {OUT} at {url}")
    webbrowser.open(url)
    with socketserver.TCPServer(("127.0.0.1", port), Handler) as httpd:
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print("\nstopped")


def main() -> None:
    ap = argparse.ArgumentParser(description="Generate Mocida docs site")
    ap.add_argument("--serve", action="store_true", help="Build and serve on :8765")
    ap.add_argument("--port", type=int, default=8765)
    args = ap.parse_args()
    generate()
    from document.pages import build as compile_views
    compile_views(OUT)
    if args.serve:
        serve(args.port)


if __name__ == "__main__":
    main()
