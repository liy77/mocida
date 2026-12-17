# Native pointer gestures

`mui/examples/native_gestures.mui` demonstrates strict-native pointer
coordinates: tap its first empty zone, then drag in the second. The gesture
surfaces remain invisible unless the app draws something around them.

The SDL-free host supports the six spellings `GestureArea`, `TapGesture`,
`SpatialTapGesture`, `LongPressGesture`, `DragGesture` and `SwipeGesture` as
leaf surfaces with explicit heights. They share one small recognizer fed by
Win32, GTK3 or AppKit pointer events. No SDL initialization, idle animation,
thread or permanent timer is needed. A held pointer arms a one-shot timer only
when a long-press callback is registered.

- Single/double tap, hold, drag start/change/end, swipe, and pointer enter/leave.
- Local MUI integer actions and tap coordinates, total drag translation,
  or swipe direction written to named integer signals. Coordinates are
  relative to the window, top-left origin, in logical points.
- Optional integer long-press duration (default 500 ms) and drag threshold
  (default 8 DIP). Continuous drag wins over swipe where both are requested;
  canceled capture does not synthesize a tap.

Native gesture areas are standalone primary-pointer surfaces. They do not
currently arbitrate nested children, compose with scroll/overlays, dispatch
touch-specific gestures, provide long-press progress or accept every recognizer
threshold. Those documents still use SDL. Ordinary keyboard-accessible actions
should use a Button rather than a hidden gesture surface.

```sh
mui-native --native-probe mui/examples/native_gestures.mui
```

The native unit test covers recognition with a deterministic clock. Separate
host tests drive actual widget pointer handlers and check the emitted actions
and coordinates without injecting system-wide input.
