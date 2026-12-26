# Custom fonts and reusable MUI behavior

## Load fonts once

Declare each file in the entry document. Local paths are relative to the entry file. A `mocida://` URI uses the project's asset registry. Applications can ship their own fonts without installing them on the device.

```mui
App() {
  fonts: [FontFace("Display", "fonts/display.ttf"), FontFace("Japanese", "mocida://jp.ttf")]
}

view Game() {
  Text("Day 1 • 月曜日", fontFamily: "Display, Japanese", size: 24)
}
```

The renderer uses the ordered families for missing glyphs during measurement and drawing. It skips unavailable families and uses the default face when none resolve. Use a comma only between family names. Each cache entry releases its fallback fonts when evicted. Registering a new path for the same alias invalidates the resolver cache. Rebuild existing widgets to pick up a changed alias.

On the UI thread after app initialization, Rust callers can use the same registry directly.

```rust
use mocida::text::{get_font, load_font, measure, FontStyle, Text};

load_font("Display", "fonts/display.ttf")?;
load_font("Japanese", "mocida://jp.ttf")?;
let key = get_font("Display, Japanese").expect("font registry");
let bounds = measure("Day 1 • 月曜日", 24.0, Some(&key), FontStyle::NORMAL);
let label = Text::new("Day 1 • 月曜日", 24.0)?.font_family(&key)?;
```

The C equivalents are `UIFont_Register`, `UIFont_RegisterData` and `UIGetFont`. A stack key is opaque. Copy it before registering more faces. A failed file probe leaves an existing alias intact.

To exercise fallback on a native build, set `MOCIDA_TEST_LATIN` to a Latin face without Japanese glyphs and `MOCIDA_TEST_CJK` to a Japanese face. Run `cargo test -p mocida --test font_stack -- --ignored`.

## Share signals and a clock

```mui
view Game() {
  ClockState()
  Timer(interval: 25) {
    AdvanceClock()
    Action(onTick: { elapsed = elapsed + 25 })
  }
  Text("Tick ${tick}")
}

view ClockState() {
  mut tick = signal(0)
  mut elapsed = signal(0)
}

view AdvanceClock() {
  Action(onTick: { tick = tick + 1 })
}
```

The dev host expands a direct call to a parameterless view ending in `State` when the body contains only bindings. The parent owns those signals before its saved state is restored. Visual views such as `EmptyState` keep their normal layout behavior. Duplicate signal names in an expanded scope are errors.

A timer accepts a single `onTick` or an ordered list of inline actions and parameterless action views. Actions run on the same tick. They can be sibling views or imported from other MUI files. Custom hosts should call `mui_runtime::components::prepare(&mut loaded)?` after parsing imports and before creating the component registry. Use `cargo test -p mui-runtime --lib` to check the composition rules.
