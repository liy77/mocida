# MUI — the mocida UI language

Declarative UI for the [mocida](../mocida/README.md) toolkit. You write a
`.mui` (or `.mika` view) tree; **mui-runtime** builds a live mocida widget
tree with signals, hot-reload, and native visual polish (gradients, Gaussian
blur, flex-wrap, sticky, …).

## Docs in this folder

| File | What |
| ---- | ---- |
| [`STYLE.md`](STYLE.md) | **Style & layout reference** — colors, units, Stack/Grid, gradients, blur, transforms, overflow, images |
| [`SPEC.md`](SPEC.md) | Language: views, reactivity, grammar, widget mapping |
| [`ARCHITECTURE.md`](ARCHITECTURE.md) | Runtime crates, hot-reload, dual-mode notes |
| [`examples/`](examples/) | Runnable samples |

## Quick start

```sh
# From mocida-rs/ (mocida.dll on PATH or %LOCALAPPDATA%\Programs\Mocida\lib)
cargo run -p mui-dev -- ../mui/examples/hello.mui
cargo run -p mui-dev -- ../mui/examples/css_polish.mui
cargo run -p mui-dev -- ../mui/examples/css_rest.mui
cargo run -p mui-dev -- ../mui/examples/visual_fx.mui
cargo run -p mui-dev -- ../mui/examples/glass.mui
```

Edit + save → hot-reload (mtime watch). Window config comes from `App(…) { … }`
inside the entry `view`.

## Shape

```mui
view Counter(start: int = 0) {
  mut count = signal(start)

  App(title: "Counter", width: 360, height: 220, background: #0b0b0f) {
    Stack(orientation: vertical, gap: 12, padding: 24, align: center) {
      Text("Count: ${count}", size: 24, color: #f5f5f7)
      Button("+", onClick: { count += 1 })
    }
  }
}
```

- **Components** = `view Name(props) { … }`
- **State** = `mut x = signal(…)` (no `let` — Mikasa/Copper binding style)
- **Props** = camelCase; elements = PascalCase
- **Styling** = props on the element (see [`STYLE.md`](STYLE.md)) — no separate CSS file

## File types

| Ext | Role |
| --- | ---- |
| `.mui` | Markup-first views (+ small handlers / signals) |
| `.mika` | Can host a `view` / `App()` as a UI document (`source_is_mui`) |
| `.crm` | Legacy Copper+MUI hybrid — still loads |

## Status

**Shipped:** parser (`mui-syntax`), runtime (`mui-runtime`), host (`mui-dev`),
reactive signals, hot-reload, Glass/backdrops, and the visual/layout surface in
[`STYLE.md`](STYLE.md).

**Still evolving:** richer reconcile-on-hot-reload, full handler interpreter,
grid `minmax()`, sticky insets beyond top, SVG DOM, multi-track keyframes.
