# Native Popup (experimental)

The [native popup example](../../mui/examples/native_popup.mui) uses a floating
card with ordinary controls. Open Options to reveal it, use the Background
Action outside the card without dismissing it, then Close Options.

Native Popup is a real child container, not a modal or a painted placeholder.
The card blocks pointer access to the region it covers, while the remainder of
the form stays interactive. It uses the host's focus and stock input controls
for its children. Hidden children are excluded from input. The popup does not
take space in the root VStack; its coordinates are logical client units and
stay fixed as the window grows.

One popup directly in the root column is supported, in any source order. Give the card integer
`x`, `y`, `width`, `height`, and optional `padding` and `gap`. Each direct child
must be a supported fixed-width stock leaf that fits in the card. `visible`
accepts a literal Boolean or a Boolean/0–1 signal. Visibility changes by an
authored action; Escape or outside-click dismissal is not automatic. Arbitrary
z-index, animation, corner styles, shadows, nested popups and dynamic children
remain SDL-only.

C clients use `UI_NATIVE_POPUP` with `UINative_RunTree`. The popup's `value` is
0 or 1 and children's tree entries have its index as `parent`. Put the popup
and its children after all main form controls for platform stacking. Position popup
children relative to the card. Ctests `native-win32-popup`,
`native-gtk-popup` and `native-appkit-popup` exercise a platform child panel,
visibility-driven input gating and a still-interactive background control.

```sh
mui-native --native-probe mui/examples/native_popup.mui
```
