# Native multiline editing

`mui/examples/native_textarea.mui` is a plain-text scratchpad with two native
editors bound to the same signal. The SDL-free host uses Win32 EDIT, a GTK3
GtkTextView in a scrolled window, or AppKit NSTextView.

```mui
mut notes = signal("Project notes\nCafé")
TextArea(value: notes, onChange: { |text| notes = text }, wrap: word, height: 126)
```

Use `wrap: word` (default) or `wrap: none`. By default each editor follows its
system's font, focus indication and standard editing commands. Native edits use
UTF-8 and preserve line breaks as LF. The Windows host converts LF to CRLF for
EDIT and normalizes CRLF back to LF before calling the application. Model sync
does not reset a caret when the text already matches.

The strict native route keeps one-line text out of this binding: a signal edited
by TextArea cannot also drive a single-line label or field. Code-editor
extensions (highlighting, line numbers and rich styling) and
arbitrary reactive TextArea options remain on the SDL route.

An optional `onSave: { saved += 1 }` runs on Ctrl+S (Cmd+S on macOS).
The action changes a signal only. It does not write to disk or replace the
edited text.

Run `mui-native --native-probe mui/examples/native_textarea.mui` to test mount
and callback wiring; use the fixture without `--native-probe` to interact with
the editors. The hidden Windows and GTK tests exercise editing actual native
controls and verify Unicode, LF line endings and caret retention. The Windows
test also checks that the edit preserves the undo record.
