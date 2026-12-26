# Native file drop

`mui/examples/native_file_drop.mui` mounts a stock OS drop target and displays
the latest absolute path. It uses Win32 shell drops, GTK3 `text/uri-list`, or
AppKit file-URL drag data, without an SDL window or filesystem imports.

```mui
mut recent = signal("")
FileDrop(prompt: "Drop a local file here", onDrop: "recent", height: 120)
Text("Path: ${recent}")
```

Place the target in the form outside scrolling and dialog content. The native
props are a literal `prompt`, a literal `onDrop` naming a string signal, and
dimensions. The host delivers up to 128 local UTF-8 absolute paths per drop, in
order; the MUI signal then contains the last one. Remote URLs/hosts and invalid
or newline-containing paths are ignored. The host never opens, moves, deletes
or copies the indicated files. App code decides what to do after a drop.

This subset omits custom drop colors, font styling and virtual files that
would need to be downloaded/materialized first. Native indicators differ by
platform; Win32 shell drops have no enter/leave highlight.

```sh
mui-native --native-probe mui/examples/native_file_drop.mui
```

The Win32 test feeds two paths through the real shell `HDROP` message, GTK3
checks toolkit registration and the actual local URI parser, and the AppKit
test uses a private pasteboard. None uses desktop-wide input or touches the
files whose paths appear in the tests.

## Picking, dropping and pasting in composed views

A composed view takes files without a drop target of its own:

```mui
mut files = signal("")
Button("Attach", pickFile: "files", pickFilter: "Pictures|*.png;*.jpg", pickMany: true)
TextField(value: draft, filesSignal: "files", onFiles: { count += 1 })
```

`pickFile` opens the system picker; with `pickMany: true` several files may be
chosen. `filesSignal` names the string signal that receives files dropped
anywhere on the window, and files or a picture pasted into a text field. A
pasted picture arrives as a file in the temporary folder. In both cases the
paths come together in one string, apart by `|`, and the actions run after the
signal is set. Use one `filesSignal` per window. The picker, drop and paste
are Win32 only; other hosts ignore them.
