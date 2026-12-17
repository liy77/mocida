import { node, type BoxProps, type Widget } from "./widget.js";
import type { Action, Label, Reference } from "./syntax.js";

export interface SelectionProps extends BoxProps {
  readonly selected?: number | Reference;
  readonly onChange?: Action;
}

export interface SegmentedControlProps extends SelectionProps {
  readonly material?: "system-liquid-glass";
}

export const TabItem = (label: Label) => node("TabItem", {}, [], [label]);
export const Segment = (label: Label) => node("Segment", {}, [], [label]);

export function TabBar(props: SelectionProps, tabs: readonly Widget<"TabItem" | "Tab" | "Item">[]) {
  return node("TabBar", { ...props }, tabs);
}

export function SegmentedControl(props: SegmentedControlProps, segments: readonly Widget<"Segment" | "SegmentItem" | "Item">[]) {
  return node("SegmentedControl", { ...props }, segments);
}

export { NavBar } from "./catalog.generated.js";
