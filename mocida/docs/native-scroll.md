# Native scroll viewports

`mui/examples/native_nested_scroll.mui` opens in the SDL-free `mui-native`
launcher. Scrolls use Win32 scrollbars, GTK3 scrolled windows, or AppKit scroll
views. The existing SDL backend still accepts the same .mui document.

- Set explicit integer `width` and `height`, and set `dragScroll: false`.
- Use `direction: vertical` (the default), `horizontal`, or `both`.
- Give each child a fixed width. Scroll children retain their own viewport size
  and document coordinates as the containing window resizes. Nest at most
  eight viewports. Documents retain the existing vertical stacking order even
  in horizontal-only mode.
- In horizontal-only mode, the children must fit the height with 24 DIP
  reserved for the OS scrollbar. In vertical-only mode, children must fit the
  authored width with the same clearance.
- Win32 supports both scrollbar axes, horizontal-wheel and Shift+wheel input,
  keyboard focus reveal, and wheel chaining to a scrollable ancestor when the
  inner bar hits its limit. GTK3 and AppKit use their toolkit event handling.

The native route does not silently ignore drag-to-pan, authored scrollbar
styles, custom wheel speed, or signal-driven offsets. These require the SDL
route. Arbitrary dynamic layouts inside the viewport are not implemented
here. Platform scrollbars intentionally follow the user's system settings.

For a headless build smoke, run from the repository root:

```sh
mui-native --native-probe mui/examples/native_nested_scroll.mui
```

The hidden Win32 C regression verifies independent scrollbar ranges, native
clipping/child placement, focus reveal, wheel chaining, and a nested button's
routed callback. The common C probe verifies basic mount and callback routing
also on GTK3 and AppKit, without assuming their wheel settings or appearance.
