"""Static syntax colors for the documented languages. Preserve copyable source."""
import html
import re

TOKEN = re.compile(r'''(?P<comment>//[^\n]*|/\*[\s\S]*?\*/)'''
                   r'''|(?P<string>"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')'''
                   r'''|(?P<hex>\#(?:[a-fA-F0-9]{8}|[a-fA-F0-9]{6}|[a-fA-F0-9]{3})\b)'''
                   r'''|(?P<number>\b(?:0x[\da-fA-F]+|\d+(?:\.\d+)?(?:px|rem|vw|vh|ms|f)?)\b%?)'''
                   r'''|(?P<prop>[A-Za-z_]\w*(?=\s*:))'''
                   r'''|(?P<name>\b[A-Za-z_]\w*)'''
                   r'''|(?P<op>=>|\+=|-=|==|!=|[+=<>!|])''')
KEYWORDS = set("view mut if else for in return let fn struct enum void int float char const "
               "static unsigned bool true false null import use include def cd git python cargo".split())


def highlight(source, language):
    out, pos = [], 0
    for match in TOKEN.finditer(source):
        out.append(html.escape(source[pos:match.start()]))
        value, kind = match.group(), match.lastgroup
        pos = match.end()
        if kind == "name":
            if value in KEYWORDS:
                kind = "keyword"
            elif value[0].isupper():
                kind = "type"
            elif source[pos:pos+1] == "(":
                kind = "call"
        extra = f' style="--swatch:{value}"' if kind == "hex" else ""
        escaped = html.escape(value)
        if kind == "string" and language == "mui":
            escaped = re.sub(r"(\$\{[^{}\n]*\})", r'<span class="tok-call">\1</span>', escaped)
        out.append(escaped if kind == "name" else f'<span class="tok-{kind}"{extra}>{escaped}</span>')
    out.append(html.escape(source[pos:]))
    return "".join(out)


def code_block(source, language=""):
    if not language and re.search(r"\b(view\s+\w+|signal\(|Stack\(|Glass\()", source):
        language = "mui"
    lang = html.escape(language)
    return f'<pre data-language="{lang}"><code class="lang-{lang}">{highlight(source, language)}</code></pre>'
