# Native fixed-cell collections

The SDL-free hosts can lay out fixed-size, static `Grid`, `ListView` and
`GridView` collections using the same OS controls and native scroll viewports
as a regular form. See `mui/examples/native_grids_and_lists.mui` for all three.

- `Grid`: integer `columns` (1–16), `gap`, `cellHeight`, explicit `width`.
- `ListView`: fixed `itemHeight`, explicit viewport `width` and `height`.
- `GridView`: integer `columns`, `cellWidth`/`cellHeight` or `cellSize`,
  explicit viewport `width` and `height`.

Give each item a fixed `width` (and an appropriate `height`) and leave room for
the OS scrollbar in the two scrolling collections. Controls keep their usual
state bindings, button actions and keyboard focus. Collections have at most
64 rows, keep their authored geometry during window resize and are clipped
by their native scroll window.

Fractional grid tracks, spanning or nested cells, generated children and
list virtualization are not implemented by this subset. Unsupported props
require the existing SDL route rather than silently losing content.

```sh
mui-native --native-probe mui/examples/native_grids_and_lists.mui
```
