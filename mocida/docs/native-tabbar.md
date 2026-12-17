# Native conditional tabs

The application's `TabBar` can update an ordinary Win32, GTK3 or AppKit tab
control in place. `mui/examples/native_dynamic_tabs.mui` demonstrates showing
and hiding an Archive tab without replacing the window. The same conditional
`TabItem` syntax works on the SDL backend.

```mui
TabBar(selected: selected) {
  TabItem("Overview")
  TabItem("History")
  if showArchive == 1 {
    TabItem("Archive")
  }
}
```

Native conditions may use an integer signal, its negation, or a comparison
(`==` or `!=`) to an integer or boolean literal. `if`/`else` are supported
and every branch combination must leave two to eight tabs. Labels remain
single-line literals. The existing zero-based selection stays selected while
valid; otherwise the control displays the first tab without mutating the
signal or emitting a synthetic select. This is a tab strip, not native page
content, reorderable/closable tabs or `TabBarCanvas`.

Run `mui-native --native-probe mui/examples/native_dynamic_tabs.mui` to mount
and trigger the first state change without showing a window. Win32's separate
C regression verifies real tab counts, labels, selection and keyboard
notification before and after changing the visible members.
