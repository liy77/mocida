# Native loading indicators

`Spinner()` uses a GTK spinner on Linux, an AppKit spinning progress indicator on macOS,
and a stock indeterminate progress control on Windows. Windows presents its system marquee
rather than a custom circular animation. The default allocation is 32 logical pixels;
a literal integer `radius:` (6–40) sets half the allocation. A literal `visible: false`
leaves the allocation in the layout but hides and stops the control. Native runs reject
SDL-specific custom color/thickness/speed and reactive visibility rather than silently
ignoring them. Automatic mode may use SDL for these properties.

The stock animation starts only in a shown, non-minimized native window with an active
indicator. Mounting via `--native-probe` or in a hidden host does not start animation.
No Mocida animation timer or continuous repaint loop is allocated. The layout does not
need polling to drive the animation. No SDL is required by the standalone host.

```mui
VStack {
    Text("Loading files")
    Spinner(radius: 17)
}
```

The C form control `UI_NATIVE_SPINNER` requires `value` 0 (hidden/stopped) or 1 (active).
It emits no input event. The Windows regression verifies the stock control and no timer or
paint activity over 600 ms in a hidden form. GTK and AppKit visuals should be tested on their
own desktops; this fixture is not proof of identical animation pixels across platforms.
