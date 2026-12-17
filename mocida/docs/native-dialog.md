# Native modal dialogs

`mui/examples/native_dialog.mui` opens an owned modal using a Win32 window,
GTK3 transient modal, or an AppKit panel. Child controls have their normal
native action bindings. While the card is open, background actions cannot
execute; closing the card restores input to the main form. No SDL window or
custom title bar is involved.

Put one `Dialog` directly in the root stretch `VStack`. Supply a boolean or
integer signal as `visible:` and at least one child button that assigns that
signal to `false` or `0`. A dialog does not consume a layout row. It accepts
`cardWidth`/`cardHeight` (or `width`/`height`) and an optional literal native
window `title`. Children are fixed-width, static native leaf controls arranged
vertically.

This is an OS modal, not a pixel-identical version of SDL's painted dim
backdrop. Custom backdrop/card paint, dismiss-on-backdrop, nesting and arbitrary
positioned card children still use the SDL route. For window behavior within
the macOS host's existing event loop, the AppKit panel uses Apple's public
[`worksWhenModal` property](https://developer.apple.com/documentation/appkit/nspanel/workswhenmodal).

```sh
mui-native --native-probe mui/examples/native_dialog.mui
```

The hidden native tests separately exercise the real dialog buttons,
background-action rejection and restoration through the OS controls. The
probe launches without showing either window or changing desktop focus.

## Non-modal popups and activity indicators

[Export status](../../mui/examples/native_popup.mui) places one `Popup`
**after** the root stack in the entry view. The card stays in the same
client coordinates on resize. Use explicit `x`, `y`, `width`, `height` and
an opaque `background`. Optional `padding` and `gap` apply to a vertical list
of fixed-width `Text` and `Button` children. A literal boolean or integer
signal controls `visible`. Background buttons remain usable while the card
is open. The native subset excludes custom z-order, shadows, arbitrary
children and forms containing Dialog, Canvas, video, WebView or 3D surfaces.

The same example shows an indeterminate `Spinner(radius: 16)`. The radius
is an integer from 8 through 32 logical units. Both dimensions equal twice
the radius. Timing and colors follow the host. GTK uses GtkSpinner, AppKit
uses NSProgressIndicator and Win32 paints an animated trail of dots.

```sh
mui-native --native-probe mui/examples/native_popup.mui
```

The Win32 `native-win32-popup` test compares two painted spinner frames and
exercises opening, background interaction, dismissal and hidden-button suppression.
