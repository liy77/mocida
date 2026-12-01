# MUI — language specification

> **Status:** implemented in `mui-syntax` + `mui-runtime` + `mui-dev`. This
> document describes the live surface. Visual/layout props are catalogued in
> [`STYLE.md`](STYLE.md). Architecture notes: [`ARCHITECTURE.md`](ARCHITECTURE.md).

MUI is the declarative UI layer for the [mocida](../mocida/README.md) toolkit.
A document describes a tree of mocida widgets; logic and reactivity use
Mikasa/Copper-style bindings (`mut`, `signal`, closures). File types:

| Ext | Analogy | Contents |
| --- | ------- | -------- |
| `.mui`  | `.jsx` | **Markup-first.** One or more `view` functions; bindings and small handlers inline. |
| `.mika` | — | Can declare a `view` / `App()` and be treated as a UI document. |
| `.crm`  | `.tsx` | Legacy Copper + Mocida hybrid — still loads. |

Views share the **same component AST**.

---

## 1. Component model

A component is a `view` function. It takes typed props (with optional
defaults) and its body is a UI tree.

```crm
view Greeting(name: string = "world", big: bool = false) {
  Text("Hi, ${name}", size: big ? 32 : 16)
}
```

- **Props** are the function parameters. Types use Copper types (`int`,
  `string`, `bool`, structs, `fn(...)`, …).
- **Calling** a view renders it: `Greeting(name: "Ada", big: true)`.
- **Body** is one or more elements. Multiple top-level elements form an
  implicit fragment (rendered into the parent's child collection).
- A view returns an opaque `View` value; you never manipulate raw widgets
  from MUI (drop to Rust/`mocida-rs` for that).

### State, effects, computed

State uses **Copper's own binding syntax** — `mut name = value` for a mutable
binding, bare `name = value` for an immutable one. **There is no `let` in
Copper** (and none in MUI).

```crm
mut count   = signal(0)              // reactive cell (mocida Signal)
doubled     = computed { count * 2 } // derived, re-reads when deps change
effect { println!("count is ${count}") }  // side effect, re-runs on change
```

`signal`, `computed`, and `effect` are the only reactivity primitives. They
map onto mocida's existing `Signal` / `bind` system — MUI does not introduce a
second reactivity model.

---

## 2. Elements

```
Widget(positional?, name: value, name2: value) { children }
Widget(name: value)                                  // no children
Widget                                               // no args, no children
```

- **Positional argument** (optional, first) is the element's *primary
  content* — e.g. a label: `Text("hi")`, `Button("Save")`.
- **Named props** map to the widget's setters (`size:` → `SetFontSize`, etc.).
- **Children block** `{ ... }` holds nested elements and control flow.
- Elements are **PascalCase**; props are **camelCase**.

### Event handlers

Handlers are Copper closures supplied as props:

```crm
Button("Save", onClick: { save() })
Slider(min: 0, max: 1, value: t, onChange: { |v| log(v) })
```

A handler with no params uses bare `{ ... }`; with params, `{ |a, b| ... }`.
At codegen they become the C-ABI trampolines `mocida-rs` already uses.

### Bindings

- **Interpolation** `"...${expr}..."` — reactive one-way text.
- **Expression prop** `prop: expr` — `expr` is Copper. If it reads a signal,
  that prop is reactively bound (re-applied on change).
- **Two-way** — input widgets (`Slider`, `TextField`, `Checkbox`, `Switch`,
  `TextArea`, `RadioButton`) treat `value:`/`checked:` bound to a **signal**
  as two-way: user input writes the signal; writing the signal updates the
  widget. Binding a non-signal expression is one-way (display only).

### Keys

`key: expr` gives an element a stable identity for reconciliation (required
inside `for`). See [§6](#6-reconciliation--hot-reload).

### Color & units

- Color literal: `#rrggbb` / `#rrggbbaa`, or `rgba(r, g, b, a)` → `UIColor`.
- Sizes/positions: logical **px** by default; also **`%`**, **`vw`/`vh`**, **`rem`**
  (quoted strings), plus expressions like `Window.width - 40`.
- Full unit/style catalogue: [`STYLE.md`](STYLE.md).

---

## 3. Control flow (in children position)

```crm
if cond { ... } else if other { ... } else { ... }

for item in iterable {            // requires key:
  Row(data: item, key: item.id)
}

match expr {
  some(x) => Text(x),
  none    => Spinner,
}
```

These are the Copper control-flow forms, valid wherever children are. They are
re-evaluated reactively if their condition/collection reads a signal.

---

## 4. Grammar (EBNF, markup layer)

Expressions, types, patterns, and statements are **Copper**; MUI only adds the
element/children/control-flow productions. `EXPR`, `TYPE`, `PATTERN`, `BLOCK`,
and `IDENT` are Copper nonterminals.

```ebnf
document   = { view_decl } ;                 (* .mui: only views + import *)
view_decl  = "view" IDENT "(" [ params ] ")" element_block ;
params     = param { "," param } ;
param      = IDENT ":" TYPE [ "=" EXPR ] ;

element_block = "{" { node } "}" ;
node       = element | control | bind_stmt | effect_stmt | EXPR_stmt ;

element    = IDENT [ "(" [ args ] ")" ] [ element_block ] ;
args       = arg { "," arg } ;
arg        = EXPR                              (* positional, first only *)
           | IDENT ":" arg_value ;
arg_value  = EXPR | handler ;
handler    = "{" [ "|" [ IDENT { "," IDENT } ] "|" ] STMTS "}" ;

control    = if_node | for_node | match_node ;
if_node    = "if" EXPR element_block { "else" "if" EXPR element_block }
             [ "else" element_block ] ;
for_node   = "for" PATTERN "in" EXPR element_block ;   (* children need key: *)
match_node = "match" EXPR "{" { PATTERN "=>" (element | element_block) "," } "}" ;

(* Copper binding syntax — `mut` for mutable, bare for immutable. NO `let`. *)
bind_stmt   = [ "mut" ] IDENT "=" EXPR ;       (* signal/computed/value *)
effect_stmt = "effect" BLOCK ;
```

A `.crm` is the host Copper grammar with `view_decl` added as a top-level item
and `element`/`control` allowed inside `view` bodies.

---

## 5. Reactivity semantics

- A **signal** holds a value of a `SignalValue` type (`int`, `float`, `bool`,
  `string`, or an opaque pointer — same set mocida's `Signal` supports).
- Reading a signal inside a *binding context* (interpolation, prop expr,
  `computed`, `effect`, `if`/`for`/`match` head) registers a **dependency**.
- Writing a signal (`count += 1`, `count.set(x)`, `count.update(f)`) notifies
  dependents; only the bound props / subtrees re-apply. Unrelated widgets are
  untouched (granular updates via mocida `Signal` subscriptions).
- `computed { ... }` is a lazily-cached derived signal.
- `effect { ... }` runs once on mount and again whenever a dep changes.

Update ordering and two-way loops: a signal write triggers at most one
re-apply per dependent per tick; two-way inputs guard against feedback by
not re-writing a signal with an equal value.

---

## 6. Reconciliation / hot-reload

mocida is **retained-mode**: the widget tree persists between frames. On a
hot-reload (a `.mui`/`.crm` file changed) the dev runtime re-parses, produces a
new component tree, and **diffs it against the live tree**:

- Nodes are matched by **key** (explicit `key:`) or, absent a key, by their
  structural path + element type.
- Matched nodes are **reused** (their bound signals keep their values, so app
  state survives a reload); changed props are re-applied; added/removed nodes
  are created/destroyed.
- Matching leans on mocida's `UIWidget_SetId` / `UIWidget_FindByData` /
  `walker` to locate live nodes.

`for` requires `key:` so list items reconcile correctly.

---

## 7. Widget mapping

Element → mocida type. Layout/visual props that apply to many widgets are in
[`STYLE.md`](STYLE.md) (gradients, blur, flex, position, overflow, …).

| MUI element | mocida type | Common props |
| ----------- | ----------- | ------------ |
| `Stack` | `UIStack` | `orientation`, `gap`, `rowGap`, `wrap`, `align` (incl. `stretch`), `justify`, `padding`, `freeLayout`, bg/gradient/radius/border |
| `Glass` | `UIGlass` | `effect`, `radius`, `tint`, `tintOpacity`, `blur`, `refraction`, `noise`, `state` + Stack layout |
| `Rectangle` / `Rect` / `Box` / `Gradient` | `UIRectangle` | `fill`/`background`, `radius` / per-corner, `border*`, `shadow`/`shadow2`, gradients, children |
| `Grid` / `GridView` | `UIGrid` / `UIGridView` | `columns` (int or `"1fr 2fr"`), `gap`, `cellHeight`; children `colSpan`/`rowSpan` |
| `ListView` | `UIListView` | `gap` |
| `Scroll` | `UIScroll` | `direction`, padding; hosts sticky children |
| `Text` / `Label` | `UIText` | *(label)*, `size`, `color`, `align`, `wrap`, glyph `gradient*`, `textShadow` |
| `Button` | `UIButton` | *(label)*, colors, `radius`, `shadow`, `onClick`, focus ring |
| `Image` | `UIImage` | `source`/`src`, `srcset`, `fillMode`, `tint`, `radius` |
| `Checkbox` | `UICheckbox` | `value`, `onChange` |
| `Switch` | `UISwitch` | `value`, `onChange` |
| `RadioButton` | `UIRadioButton` | `group`, `value`, `onChange` |
| `Slider` | `UISlider` | `min`, `max`, `value`, `onChange` |
| `ProgressBar` | `UIProgressBar` | `value`, `indeterminate` |
| `Spinner` | `UISpinner` | `radius`, `color` |
| `TextField` / `Input` | `UITextField` | `value`, `placeholder`, `onChange` |
| `TextArea` | `UITextArea` | `value`, `placeholder` (multi-line) |
| `Dropdown` / `Menu` / `Tooltip` | matching UI* | items, `onSelect` |
| `Dialog` / `Popup` | `UIDialog` / … | `open`, `onClose` |
| `TabView` / `TabBar` / `NavBar` | matching | tabs / nav |
| `Video` | `UIVideo` | `source`, `fillMode`, `autoplay`, `repeat`, `muted` |
| `WebView` | `UIWebView` | `url`, `radius` |
| `MouseArea` / `GestureArea` | matching | pointer / gesture handlers |
| `Canvas` | `UICanvas` | immediate-mode 2D |
| `Scene3D` / `Scene25D` | `UIScene3D` | sprites, lights, shaders |
| `FileDrop` | `UIFileDrop` | drop targets |

`App(title:, width:, height:, background:, backdrop:, fonts:)` configures the
host window (not a painted widget).

### 7.1 Glass & window backdrops

Two surfaces opt into OS "glass":

**`app { backdrop: ... }`** — a *window-wide* effect the compositor draws behind
the whole window. Values: `auto` (platform default — Mica on Win11, vibrancy on
macOS, KDE blur on Linux, opaque elsewhere), `off`/`none`, `mica`, `mica-alt`,
`acrylic`, `acrylic-legacy`, `kde-window`. Pair with a transparent
`background: #0000` so the backdrop shows through. Where no native compositor
effect exists the window stays opaque and the request is a no-op.

```mui
app { title: "Glassy", width: 1000, height: 700, background: #0000, backdrop: "auto" }
```

**`Glass { ... }`** — a *region* container (lays children like a `Stack`) that
paints a glass surface: the native region effect where wired, otherwise an
in-app tinted approximation that is also the universal fallback.

```mui
Glass(effect: "acrylic", radius: 12, tint: #ffffff[20], tintOpacity: 0.5, blur: 24) {
  Stack(gap: 8) { Text("Frosted panel") }
}
```

Props are *effect-aware*: universal ones (`radius`, `tint`, `tintOpacity`,
`thickness`) always apply; effect-specific ones are best-effort — `blur` (KDE),
`refraction` (Liquid Glass), `noise` (Acrylic/HUD), `state`
(`active`/`inactive`/`pressed`, AppKit vibrancy) — and are ignored by materials
that don't expose them. Effect values: `auto`, `acrylic`, `acrylic-legacy`,
`liquid`, `vibrancy-sidebar`/`-header`/`-menu`/`-popover`/`-hud`, `kde-region`.
The *window-wide* materials (`mica`, `mica-alt`, `kde-window`) belong in
`app { backdrop }`, not a `Glass` widget — used on `Glass` they warn and fall
back to the in-app paint.

---

## 8. Non-goals

- No separate CSS stylesheet language — styling is **props** (see [`STYLE.md`](STYLE.md)).
- No HTML/DOM compatibility (embed HTML via `WebView` when needed).
- No raw-widget manipulation from MUI (use `mocida-rs` / C for that).
- Markup only describes mocida trees, not arbitrary documents.

## 9. Roadmap / open

- Slots / children-as-prop for container components.
- Scoped theme overrides per subtree.
- Full sticky insets (bottom/left/right); grid `minmax()` / areas.
- Multi-track `@keyframes` + stagger timelines from MUI.
- Module/namespacing for view libraries.
- Richer hot-reload reconcile (preserve more live state).
