import { node, type BoxProps, type Widget } from "./widget.js";
import { keyword, type Reference } from "./syntax.js";

export interface ScrollProps extends BoxProps {
  readonly direction?: "vertical" | "horizontal" | "both";
  readonly gap?: number;
  readonly wheelSpeed?: number;
  readonly dragScroll?: boolean;
  readonly scrollbar?: boolean;
  readonly scrollX?: Reference;
  readonly scrollY?: Reference;
}

export function Scroll({ direction, ...props }: ScrollProps = {}, children: readonly Widget[] = []) {
  return node("Scroll", { ...props, direction: direction === undefined ? undefined : keyword(direction) }, children);
}

export { Grid, GridView, ListView } from "./catalog.generated.js";
