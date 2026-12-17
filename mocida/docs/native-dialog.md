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
